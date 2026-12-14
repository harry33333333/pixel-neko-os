/* Legacy syscall 80..83 support layered on top of the new socket stack. */
#include "net_internal.h"
#include "string.h"
#include "cpu.h"
#include "random.h"
#include "log.h"

#define LEGACY_JOBS 16

typedef struct {
    int      used;
    uint32_t handle;
    uint64_t owner;
    uint32_t op;
    int      status;
    uint32_t value;
    uint32_t ip;
    uint16_t port;
    uint64_t deadline;
    uint64_t retry_at;
    uint64_t ping_time;
    uint64_t ping_token;
    uint32_t iface_id;
    int      attempts;
    /* Legacy TCP bridge */
    int      fd;
    int      phase;
    uint8_t  req[NEKO_NET_REQUEST_MAX];
    size_t   req_len;
    size_t   req_sent;
    uint8_t* response;
    size_t   received;
    /* DNS */
    int      dns_query;
} legacy_job_t;

static legacy_job_t g_legacy[LEGACY_JOBS];
static spinlock_t g_legacy_lock = SPINLOCK_INIT;
static uint32_t g_legacy_next_handle = 1;

typedef struct {
    uint32_t src;
    uint64_t token;
    uint64_t when;
} ping_reply_t;
static ping_reply_t g_ping_replies[16];
static volatile uint32_t g_pr_tail = 0;
static volatile uint32_t g_pr_head = 0;

void net_legacy_ping_reply(uint32_t src, uint64_t token) {
    uint32_t next = (g_pr_tail + 1u) % 16u;
    if (next == g_pr_head) return;
    g_ping_replies[g_pr_tail].src = src;
    g_ping_replies[g_pr_tail].token = token;
    g_ping_replies[g_pr_tail].when = cpu_monotonic_ns();
    __atomic_store_n(&g_pr_tail, next, __ATOMIC_RELEASE);
}

static legacy_job_t* find_job_locked(uint64_t owner, uint32_t handle) {
    for (int i = 0; i < LEGACY_JOBS; ++i) {
        legacy_job_t* j = &g_legacy[i];
        if (j->used && j->handle == handle && (owner == 0 || j->owner == owner)) return j;
    }
    return NULL;
}

static void legacy_finish_tcp(legacy_job_t* j, int status) {
    if (j->fd > 0) {
        (void)net_socket_close(j->owner ? (uint32_t)j->owner : 0, j->fd);
        j->fd = 0;
    }
    j->status = status;
}

static void legacy_free_job(legacy_job_t* j) {
    if (!j || !j->used) return;
    if (j->fd > 0) {
        (void)net_socket_close(j->owner ? (uint32_t)j->owner : 0, j->fd);
        j->fd = 0;
    }
    if (j->dns_query > 0) {
        int q = j->dns_query;
        j->dns_query = 0;
        /* Caller must hold g_net_lock for the DNS table. */
        uint64_t flags = spin_lock_irqsave(&g_net_lock);
        net_dns_query_close(q);
        spin_unlock_irqrestore(&g_net_lock, flags);
    }
    if (j->response) kfree(j->response);
    memset(j, 0, sizeof(*j));
}

int net_begin(uint64_t owner, const neko_net_request_t* req) {
    if (!req || req->length > NEKO_NET_REQUEST_MAX || req->timeout_ms > 12000)
        return -NEKO_EINVAL;
    switch (req->operation) {
        case NEKO_NET_RESOLVE:
            if (!net_dns_valid_name(req->data, req->length)) return -NEKO_EINVAL;
            break;
        case NEKO_NET_TCP_EXCHANGE:
        case NEKO_NET_TCP_PROBE:
            if (!req->port || req->port > 65535 ||
                (req->operation == NEKO_NET_TCP_EXCHANGE) != (req->length != 0))
                return -NEKO_EINVAL;
            /* fall through */
        case NEKO_NET_PING:
            if (!net_is_unicast(req->ip)) return -NEKO_EINVAL;
            break;
        case NEKO_NET_DHCP:
            break;
        default:
            return -NEKO_EINVAL;
    }
    uint64_t lflags = spin_lock_irqsave(&g_legacy_lock);
    legacy_job_t* job = NULL;
    for (int i = 0; i < LEGACY_JOBS; ++i) {
        if (!g_legacy[i].used) { job = &g_legacy[i]; break; }
    }
    if (!job) {
        spin_unlock_irqrestore(&g_legacy_lock, lflags);
        return -NEKO_EAGAIN;
    }
    memset(job, 0, sizeof(*job));
    job->used = 1;
    job->handle = g_legacy_next_handle++;
    if (!g_legacy_next_handle) g_legacy_next_handle = 1;
    job->owner = owner;
    job->op = req->operation;
    job->ip = req->ip;
    job->port = (uint16_t)req->port;
    uint64_t now = cpu_monotonic_ns();
    uint64_t timeout_ms = req->timeout_ms ? req->timeout_ms : 4000;
    job->deadline = now + timeout_ms * NET_MS;
    job->ping_token = ((uint64_t)0x50494e47u << 32) ^ job->handle ^ random_u64();
    if (req->length) {
        memcpy(job->req, req->data, req->length);
        job->req_len = req->length;
    }
    int rc = (int)job->handle;
    if (req->operation == NEKO_NET_DHCP) {
        job->ip = 0;
    } else if (req->operation == NEKO_NET_RESOLVE) {
        uint64_t flags = spin_lock_irqsave(&g_net_lock);
        int q = net_dns_query_start(req->data);
        spin_unlock_irqrestore(&g_net_lock, flags);
        if (q < 0) {
            job->used = 0;
            spin_unlock_irqrestore(&g_legacy_lock, lflags);
            return q;
        }
        job->dns_query = q;
    } else if (req->operation == NEKO_NET_TCP_PROBE ||
               req->operation == NEKO_NET_TCP_EXCHANGE) {
        if (req->operation == NEKO_NET_TCP_EXCHANGE) {
            job->response = (uint8_t*)kmalloc(NEKO_NET_REPLY_MAX);
            if (!job->response) {
                job->used = 0;
                spin_unlock_irqrestore(&g_legacy_lock, lflags);
                return -NEKO_ENOMEM;
            }
        }
        int fd = net_socket_open(owner ? (uint32_t)owner : 0, NEKO_SOCK_STREAM);
        if (fd < 0) {
            if (job->response) { kfree(job->response); job->response = NULL; }
            job->used = 0;
            spin_unlock_irqrestore(&g_legacy_lock, lflags);
            return fd;
        }
        job->fd = fd;
        int crc = net_socket_connect(owner ? (uint32_t)owner : 0, fd, req->ip, (uint16_t)req->port);
        if (crc < 0) {
            (void)net_socket_close(owner ? (uint32_t)owner : 0, fd);
            job->fd = 0;
            if (job->response) { kfree(job->response); job->response = NULL; }
            job->used = 0;
            spin_unlock_irqrestore(&g_legacy_lock, lflags);
            return crc;
        }
        job->phase = 1; /* connecting */
    } else if (req->operation == NEKO_NET_PING) {
        job->retry_at = 0;
    }
    spin_unlock_irqrestore(&g_legacy_lock, lflags);
    return rc;
}

int net_status(uint64_t owner, uint32_t handle, uint32_t* value) {
    uint64_t lflags = spin_lock_irqsave(&g_legacy_lock);
    legacy_job_t* job = find_job_locked(owner, handle);
    if (!job) {
        spin_unlock_irqrestore(&g_legacy_lock, lflags);
        return -NEKO_ENOENT;
    }
    int rc = job->status;
    if (rc >= 0 && value) {
        if (job->op == NEKO_NET_TCP_EXCHANGE) *value = (uint32_t)job->received;
        else *value = job->value;
    }
    spin_unlock_irqrestore(&g_legacy_lock, lflags);
    return rc;
}

int net_read(uint64_t owner, uint32_t handle, size_t offset, void* dst, size_t cap) {
    if (!dst && cap) return -NEKO_EINVAL;
    uint64_t lflags = spin_lock_irqsave(&g_legacy_lock);
    legacy_job_t* job = find_job_locked(owner, handle);
    if (!job || job->op != NEKO_NET_TCP_EXCHANGE || job->status < 0 || !job->response) {
        spin_unlock_irqrestore(&g_legacy_lock, lflags);
        return -NEKO_ENOENT;
    }
    size_t avail = job->received;
    int rc = 0;
    if (offset < avail) {
        if (cap > avail - offset) cap = avail - offset;
        memcpy(dst, job->response + offset, cap);
        rc = (int)cap;
    }
    spin_unlock_irqrestore(&g_legacy_lock, lflags);
    return rc;
}

int net_close(uint64_t owner, uint32_t handle) {
    uint64_t lflags = spin_lock_irqsave(&g_legacy_lock);
    legacy_job_t* job = find_job_locked(owner, handle);
    if (!job) {
        spin_unlock_irqrestore(&g_legacy_lock, lflags);
        return -NEKO_ENOENT;
    }
    legacy_free_job(job);
    spin_unlock_irqrestore(&g_legacy_lock, lflags);
    return 0;
}

void net_release_owner(uint64_t owner) {
    if (!owner) return;
    uint64_t lflags = spin_lock_irqsave(&g_legacy_lock);
    for (int i = 0; i < LEGACY_JOBS; ++i) {
        if (g_legacy[i].used && g_legacy[i].owner == owner) legacy_free_job(&g_legacy[i]);
    }
    spin_unlock_irqrestore(&g_legacy_lock, lflags);
    net_socket_release_owner((uint32_t)owner);
}

void net_legacy_on_iface_removed(netif_t* nif) {
    if (!nif) return;
    uint64_t lflags = spin_lock_irqsave(&g_legacy_lock);
    for (int i = 0; i < LEGACY_JOBS; ++i) {
        legacy_job_t* j = &g_legacy[i];
        if (!j->used || j->status != 0) continue;
        if (j->iface_id == nif->id) {
            j->status = -NEKO_ENETUNREACH;
            if (j->fd > 0) {
                (void)net_socket_close(j->owner ? (uint32_t)j->owner : 0, j->fd);
                j->fd = 0;
            }
        }
    }
    spin_unlock_irqrestore(&g_legacy_lock, lflags);
}

static void legacy_pump_ping_replies(legacy_job_t* jobs) {
    uint32_t head = g_pr_head;
    uint32_t tail = __atomic_load_n(&g_pr_tail, __ATOMIC_ACQUIRE);
    while (head != tail) {
        ping_reply_t r = g_ping_replies[head];
        head = (head + 1u) % 16u;
        for (int i = 0; i < LEGACY_JOBS; ++i) {
            legacy_job_t* j = &jobs[i];
            if (!j->used || j->status != 0 || j->op != NEKO_NET_PING) continue;
            if (j->ping_token == r.token && j->ip == r.src) {
                uint64_t rtt_ns = r.when > j->ping_time ? r.when - j->ping_time : 0;
                j->value = (uint32_t)(rtt_ns / NET_MS);
                j->status = 1;
                break;
            }
        }
    }
    g_pr_head = head;
}

void net_legacy_tick_all(uint64_t now) {
    uint64_t lflags = spin_lock_irqsave(&g_legacy_lock);
    legacy_pump_ping_replies(g_legacy);
    for (int i = 0; i < LEGACY_JOBS; ++i) {
        legacy_job_t* j = &g_legacy[i];
        if (!j->used || j->status != 0) continue;
        if (j->deadline && now >= j->deadline) {
            if (j->op == NEKO_NET_TCP_EXCHANGE || j->op == NEKO_NET_TCP_PROBE) {
                if (j->fd > 0) {
                    (void)net_socket_close(j->owner ? (uint32_t)j->owner : 0, j->fd);
                    j->fd = 0;
                }
                j->status = -NEKO_ETIMEDOUT;
            } else {
                j->status = -NEKO_ETIMEDOUT;
            }
            if (j->dns_query > 0) {
                int q = j->dns_query;
                j->dns_query = 0;
                uint64_t flags = spin_lock_irqsave(&g_net_lock);
                net_dns_query_close(q);
                spin_unlock_irqrestore(&g_net_lock, flags);
            }
            continue;
        }
        switch (j->op) {
            case NEKO_NET_PING: {
                if (now < j->retry_at) break;
                netif_t* nif = net_get_default_iface();
                if (!nif || !nif->link_up || !nif->ip) { j->retry_at = now + 200 * NET_MS; break; }
                uint32_t hop = net_route_next_hop(nif, j->ip);
                uint8_t mac[6];
                if (!hop || !net_arp_resolve(nif, hop, mac, now)) {
                    j->retry_at = now + 250 * NET_MS;
                    break;
                }
                if (net_ping_send_raw(nif, nif->ip, j->ip, mac, j->ping_token) == 0) {
                    if (!j->attempts) j->ping_time = cpu_monotonic_ns();
                    j->attempts++;
                    j->iface_id = nif->id;
                }
                j->retry_at = now + 300 * NET_MS;
                break;
            }
            case NEKO_NET_DHCP: {
                netif_t* nif = net_get_default_iface();
                if (!nif) { j->status = -NEKO_ENOENT; break; }
                if (net_dhcp_bound(nif)) { j->value = nif->ip; j->status = 1; break; }
                if (j->attempts == 0) {
                    net_dhcp_start(nif, 1);
                    j->attempts = 1;
                    j->iface_id = nif->id;
                }
                break;
            }
            case NEKO_NET_RESOLVE: {
                uint32_t ip = 0;
                int st;
                {
                    uint64_t flags = spin_lock_irqsave(&g_net_lock);
                    st = net_dns_query_status(j->dns_query, &ip);
                    if (st != 0) {
                        int q = j->dns_query;
                        j->dns_query = 0;
                        net_dns_query_close(q);
                    }
                    spin_unlock_irqrestore(&g_net_lock, flags);
                }
                if (st == 1) { j->value = ip; j->status = 1; }
                else if (st < 0) j->status = st;
                break;
            }
            case NEKO_NET_TCP_PROBE:
            case NEKO_NET_TCP_EXCHANGE: {
                if (j->fd <= 0) { j->status = -NEKO_ENOENT; break; }
                uint32_t uid = j->owner ? (uint32_t)j->owner : 0;
                neko_pollfd_t pfd = { .fd = j->fd,
                    .events = NEKO_POLLIN | NEKO_POLLOUT, .revents = 0 };
                (void)net_socket_poll(uid, &pfd, 1);
                if (pfd.revents & NEKO_POLLNVAL) {
                    j->fd = 0;
                    j->status = -NEKO_ENOENT;
                    break;
                }
                if (j->phase == 1) {
                    if (pfd.revents & (NEKO_POLLERR | NEKO_POLLHUP)) {
                        int err = 0;
                        (void)net_socket_state(uid, j->fd, &err);
                        legacy_finish_tcp(j, err ? err : -NEKO_ECONNREFUSED);
                        break;
                    }
                    if (pfd.revents & NEKO_POLLOUT) {
                        if (j->op == NEKO_NET_TCP_PROBE) {
                            legacy_finish_tcp(j, 1);
                            j->value = 1;
                        } else {
                            j->phase = 2;
                        }
                    }
                }
                if (j->status != 0) break;
                if (j->phase == 2) {
                    while (j->req_sent < j->req_len) {
                        int n = net_socket_send(uid, j->fd, j->req + j->req_sent,
                                                j->req_len - j->req_sent);
                        if (n > 0) j->req_sent += (size_t)n;
                        else if (n == -NEKO_EAGAIN) break;
                        else { legacy_finish_tcp(j, n); break; }
                    }
                    if (j->status == 0 && j->req_sent >= j->req_len) j->phase = 3;
                }
                if (j->status == 0 && (j->phase == 2 || j->phase == 3)) {
                    for (int budget = 0; budget < 8; ++budget) {
                        uint8_t buf[2048];
                        size_t space = NEKO_NET_REPLY_MAX - j->received;
                        size_t cap = space < sizeof(buf) ? space : sizeof(buf);
                        if (!cap) { j->status = -NEKO_ENOSPC; break; }
                        int n = net_socket_recv(uid, j->fd, buf, cap);
                        if (n > 0) {
                            memcpy(j->response + j->received, buf, (size_t)n);
                            j->received += (size_t)n;
                        } else if (n == 0) {
                            legacy_finish_tcp(j, 1);
                            j->value = (uint32_t)j->received;
                            break;
                        } else if (n == -NEKO_EAGAIN) {
                            break;
                        } else {
                            legacy_finish_tcp(j, n);
                            break;
                        }
                    }
                }
                break;
            }
            default:
                j->status = -NEKO_EINVAL;
                break;
        }
    }
    spin_unlock_irqrestore(&g_legacy_lock, lflags);
}
