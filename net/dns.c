/* DNS resolver: primary/secondary failover, TTL + negative cache (256 names,
 * up to 8 A records each), 32 concurrent queries, UDP->TCP fallback. */
#include "net_internal.h"
#include "dns_parse.h"
#include "string.h"
#include "cpu.h"
#include "random.h"
#include "scheduler.h"

#define DNS_MAX_NAME 253
#define DNS_CACHE_SIZE 256
#define DNS_QUERY_MAX 32
#define DNS_MAX_IPS 8
#define DNS_NEG_TTL 30u
#define DNS_ORPHAN_MAX 32
#define DNS_CACHE_TTL_MIN 30u
#define DNS_CACHE_TTL_MAX 86400u

typedef struct {
    int      used;
    int      negative;
    char     name[DNS_MAX_NAME + 1];
    uint32_t ip[DNS_MAX_IPS];
    uint8_t  ip_count;
    uint8_t  pad[3];
    uint64_t expires_ns;
} dns_cache_entry_t;

typedef struct {
    int      used;
    int      id;
    char     name[DNS_MAX_NAME + 1];
    int      state;          /* 0 pending, 1 done, negative errno */
    uint32_t ip;
    uint32_t ips[DNS_MAX_IPS];
    uint8_t  ip_count;
    uint8_t  autoclose;
    uint8_t  pad[2];
    uint32_t ttl;
    uint32_t server;
    uint16_t txid;
    uint16_t port;
    int      server_index;
    int      attempts;
    uint64_t retry_at;
    uint8_t  req[288];
    size_t   req_len;
    int      iface_id;
    int      use_tcp;
    int      tcp_fd;
    int      tcp_state;      /* 0 connecting, 1 sending, 2 receiving */
    size_t   tcp_sent;
    uint8_t  tcp_pkt[2048];
    size_t   tcp_len;
} dns_query_t;

static dns_cache_entry_t g_dns_cache[DNS_CACHE_SIZE];
static dns_query_t g_dns_queries[DNS_QUERY_MAX];
static int g_dns_next_id = 1;
static int g_dns_orphan_fds[DNS_ORPHAN_MAX];
static int g_dns_orphan_count = 0;

int net_dns_valid_name(const char* name, size_t len) {
    return dns_hostname_valid(name, len);
}

static void dns_normalize_name(const char* in, char* out, size_t cap) {
    dns_name_normalize(in, out, cap);
}

static int dns_cache_lookup(const char* name, uint64_t now, uint32_t* out_ips,
                            int max_ips, int* out_count, uint32_t* out_ttl) {
    for (int i = 0; i < DNS_CACHE_SIZE; ++i) {
        dns_cache_entry_t* e = &g_dns_cache[i];
        if (!e->used || strcmp(e->name, name) != 0) continue;
        if (now >= e->expires_ns) {
            e->used = 0;
            return 0;
        }
        if (e->negative) return -1;
        int n = e->ip_count > 0 ? e->ip_count : 0;
        if (n > max_ips) n = max_ips;
        for (int k = 0; k < n; ++k) out_ips[k] = e->ip[k];
        if (out_count) *out_count = n;
        if (out_ttl) {
            uint64_t remaining = (e->expires_ns - now) / NET_S;
            *out_ttl = (uint32_t)(remaining > 0 ? remaining : 1);
        }
        return 1;
    }
    return 0;
}

/* Public cache probe used by NET_CTRL_RESOLVE_ALL. Returns 1 positive hit,
 * -1 negative hit, 0 miss. `name` is normalized internally. */
int net_dns_cache_resolve(const char* name, uint32_t* out_ips, int max_ips,
                          int* out_count, uint32_t* out_ttl) {
    if (!name || !out_ips || max_ips <= 0) return 0;
    char norm[DNS_MAX_NAME + 1];
    dns_normalize_name(name, norm, sizeof(norm));
    return dns_cache_lookup(norm, cpu_monotonic_ns(), out_ips, max_ips, out_count, out_ttl);
}

static void dns_cache_store(const char* name, const uint32_t* ips, int count,
                            uint32_t ttl, uint64_t now) {
    int negative = count <= 0;
    if (negative) {
        ttl = DNS_NEG_TTL;
    } else {
        if (ttl < DNS_CACHE_TTL_MIN) ttl = DNS_CACHE_TTL_MIN;
        if (ttl > DNS_CACHE_TTL_MAX) ttl = DNS_CACHE_TTL_MAX;
        if (count > DNS_MAX_IPS) count = DNS_MAX_IPS;
    }
    int slot = -1;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < DNS_CACHE_SIZE; ++i) {
        dns_cache_entry_t* e = &g_dns_cache[i];
        if (e->used && strcmp(e->name, name) == 0) { slot = i; break; }
        if (!e->used && slot < 0) slot = i;
        if (e->used && e->expires_ns < oldest) { oldest = e->expires_ns; slot = i; }
    }
    if (slot < 0) return;
    dns_cache_entry_t* e = &g_dns_cache[slot];
    memset(e, 0, sizeof(*e));
    e->used = 1;
    e->negative = negative;
    strncpy(e->name, name, DNS_MAX_NAME);
    e->name[DNS_MAX_NAME] = 0;
    e->ip_count = (uint8_t)(negative ? 0 : count);
    for (int i = 0; i < (negative ? 0 : count); ++i) e->ip[i] = ips[i];
    e->expires_ns = now + (uint64_t)ttl * NET_S;
}

static int dns_build_query(dns_query_t* q) {
    uint8_t* packet = q->req;
    memset(packet, 0, 12);
    packet[0] = (uint8_t)(q->txid >> 8);
    packet[1] = (uint8_t)q->txid;
    packet[2] = 0x01; /* RD */
    packet[3] = 0x00;
    packet[5] = 1; /* QDCOUNT=1 */
    size_t pos = 12;
    const char* name = q->name;
    size_t len = strlen(name), i = 0;
    while (i < len) {
        size_t start = i;
        while (i < len && name[i] != '.') ++i;
        size_t llen = i - start;
        if (llen == 0 || llen > 63 || pos + 1 + llen + 5 >= sizeof(q->req)) return -1;
        packet[pos++] = (uint8_t)llen;
        memcpy(packet + pos, name + start, llen);
        pos += llen;
        if (i < len) ++i;
    }
    packet[pos++] = 0;
    packet[pos++] = 0; packet[pos++] = 1; /* A */
    packet[pos++] = 0; packet[pos++] = 1; /* IN */
    q->req_len = pos;
    return 0;
}

static uint16_t read16(const uint8_t* p) { return ((uint16_t)p[0] << 8) | p[1]; }


static int dns_query_start_ex(const char* name, int autoclose) {
    if (!name) return -NEKO_EINVAL;
    size_t n = strlen(name);
    if (!net_dns_valid_name(name, n)) return -NEKO_EINVAL;
    char norm[DNS_MAX_NAME + 1];
    dns_normalize_name(name, norm, sizeof(norm));
    uint64_t now = cpu_monotonic_ns();
    uint32_t cached_ips[DNS_MAX_IPS];
    int cached_count = 0;
    uint32_t cached_ttl = 0;
    int hit = dns_cache_lookup(norm, now, cached_ips, DNS_MAX_IPS, &cached_count, &cached_ttl);
    if (hit == -1) return -NEKO_ENOENT;
    if (hit == 1) {
        if (autoclose) return -NEKO_ENOENT; /* caller uses cache directly */
        /* Legacy callers expect a query handle even for a cached answer. */
    }
    int slot = -1;
    for (int i = 0; i < DNS_QUERY_MAX; ++i) {
        if (!g_dns_queries[i].used) { slot = i; break; }
    }
    if (slot < 0) return -NEKO_ENOMEM;
    dns_query_t* q = &g_dns_queries[slot];
    memset(q, 0, sizeof(*q));
    q->used = 1;
    q->id = g_dns_next_id++;
    if (g_dns_next_id <= 0) g_dns_next_id = 1;
    strncpy(q->name, norm, DNS_MAX_NAME);
    q->tcp_fd = -1;
    q->state = 0;
    q->server_index = 0;
    q->retry_at = 0;
    q->autoclose = (uint8_t)(autoclose ? 1 : 0);
    if (hit == 1) {
        q->state = 1;
        q->ip = cached_ips[0];
        for (int i = 0; i < cached_count; ++i) q->ips[i] = cached_ips[i];
        q->ip_count = (uint8_t)cached_count;
        q->ttl = cached_ttl;
        return q->id;
    }
    uint32_t seed = random_u32();
    q->txid = (uint16_t)(seed >> 16);
    q->port = (uint16_t)(49152 + (seed & 0x3fff));
    if (dns_build_query(q) != 0) {
        q->used = 0;
        return -NEKO_EINVAL;
    }
    return q->id;
}

int net_dns_query_start(const char* name) {
    return dns_query_start_ex(name, 0);
}

/* Phase A3: start a shared, auto-releasing query (used by RESOLVE_ALL). */
int net_dns_query_start_auto(const char* name) {
    return dns_query_start_ex(name, 1);
}

/* Returns the id of an in-flight query for `name`, or 0. */
int net_dns_query_find_pending(const char* name) {
    if (!name) return 0;
    char norm[DNS_MAX_NAME + 1];
    dns_normalize_name(name, norm, sizeof(norm));
    for (int i = 0; i < DNS_QUERY_MAX; ++i) {
        if (g_dns_queries[i].used && g_dns_queries[i].state == 0 &&
            strcmp(g_dns_queries[i].name, norm) == 0)
            return g_dns_queries[i].id;
    }
    return 0;
}

static dns_query_t* find_query(int id) {
    for (int i = 0; i < DNS_QUERY_MAX; ++i) {
        if (g_dns_queries[i].used && g_dns_queries[i].id == id) return &g_dns_queries[i];
    }
    return NULL;
}

int net_dns_query_status(int query_id, uint32_t* out_ip) {
    dns_query_t* q = find_query(query_id);
    if (!q) return -NEKO_ENOENT;
    if (q->state == 0) return 0;
    if (q->state > 0) {
        if (out_ip) *out_ip = q->ip;
        return 1;
    }
    return q->state;
}

int net_dns_query_status_all(int query_id, uint32_t* out_ips, int max_ips,
                             int* out_count, uint32_t* out_ttl) {
    dns_query_t* q = find_query(query_id);
    if (!q) return -NEKO_ENOENT;
    if (q->state == 0) return 0;
    if (q->state < 0) return q->state;
    int n = q->ip_count;
    if (n > max_ips) n = max_ips;
    for (int i = 0; i < n; ++i) out_ips[i] = q->ips[i];
    if (out_count) *out_count = n;
    if (out_ttl) *out_ttl = q->ttl;
    return 1;
}

void net_dns_query_close(int query_id) {
    dns_query_t* q = find_query(query_id);
    if (!q) return;
    if (q->tcp_fd >= 0 && g_dns_orphan_count < DNS_ORPHAN_MAX) {
        g_dns_orphan_fds[g_dns_orphan_count++] = q->tcp_fd;
    }
    memset(q, 0, sizeof(*q));
}

void net_dns_tick_all(uint64_t now) {
    for (int i = 0; i < DNS_QUERY_MAX; ++i) {
        dns_query_t* q = &g_dns_queries[i];
        if (!q->used || q->state != 0 || q->use_tcp) continue;
        if (now < q->retry_at) continue;
        netif_t* nif = net_get_default_iface();
        if (!nif || !nif->link_up || !nif->ip) {
            q->retry_at = now + 200 * NET_MS;
            continue;
        }
        if (q->attempts >= 2) {
            if (q->server_index == 0 && nif->dns2 && nif->dns2 != nif->dns1) {
                q->server_index = 1;
                q->attempts = 0;
            } else {
                q->state = -NEKO_ETIMEDOUT;
                if (q->autoclose) memset(q, 0, sizeof(*q));
                continue;
            }
        }
        uint32_t server = q->server_index == 0 ? (nif->dns1 ? nif->dns1 : nif->dns2) : nif->dns2;
        if (!net_is_unicast(server)) {
            q->state = -NEKO_ENOENT;
            if (q->autoclose) memset(q, 0, sizeof(*q));
            continue;
        }
        q->server = server;
        q->iface_id = nif->id;
        int rc = net_udp_send_on(nif, nif->ip, server, q->port, 53, q->req, q->req_len);
        if (rc == 0) q->attempts++;
        q->retry_at = now + 600 * NET_MS;
    }
}

/* Returns 1 when an autoclose query slot was released. */
static int dns_finish_query(dns_query_t* q, int ok, uint32_t* ips, int count,
                            uint32_t ttl, int negative, uint64_t now) {
    if (ok && count > 0) {
        q->ip = ips[0];
        q->ip_count = (uint8_t)count;
        for (int i = 0; i < count; ++i) q->ips[i] = ips[i];
        q->ttl = ttl;
        q->state = 1;
        dns_cache_store(q->name, ips, count, ttl, now);
    } else if (negative == 1) {
        q->state = -NEKO_ENOENT;
        dns_cache_store(q->name, NULL, 0, DNS_NEG_TTL, now);
    } else {
        q->state = -NEKO_ENOENT;
    }
    if (q->autoclose) {
        memset(q, 0, sizeof(*q));
        return 1;
    }
    return 0;
}

void net_dns_input(netif_t* nif, uint32_t src, uint32_t dst,
                   uint16_t sport, uint16_t dport,
                   const void* packet, size_t len) {
    (void)dst; (void)sport;
    if (!packet || len < 12) return;
    const uint8_t* p = (const uint8_t*)packet;
    uint16_t txid = read16(p);
    for (int i = 0; i < DNS_QUERY_MAX; ++i) {
        dns_query_t* q = &g_dns_queries[i];
        if (!q->used || q->state != 0 || q->use_tcp) continue;
        if (q->port != dport || q->server != src || q->txid != txid) continue;
        if (q->iface_id != 0xff && nif && q->iface_id != nif->id) continue;
        uint16_t flags = read16(p + 2);
        if ((flags & 0xf000u) != 0x8000u && (flags & 0x8000u) == 0) continue;
        if (flags & 0x0200u) { /* truncated: retry over TCP */
            q->use_tcp = 1;
            q->tcp_fd = -1;
            q->tcp_state = 0;
            q->tcp_sent = 0;
            q->tcp_len = 0;
            return;
        }
        uint32_t ips[DNS_MAX_IPS];
        int count = 0, negative = 0;
        uint32_t ttl = 0;
        int r = dns_parse_a_records(p, len, q->name, ips, DNS_MAX_IPS, &count,
                                   &ttl, &negative);
        if (r < 0) continue; /* malformed: ignore, let retransmit happen */
        uint64_t now = cpu_monotonic_ns();
        (void)dns_finish_query(q, r == 1, ips, count, ttl, negative, now);
        return;
    }
}

/* TCP fallback is serviced outside g_net_lock because the socket API takes
 * that lock itself. Only the worker thread calls this function. */
void net_dns_tcp_poll(void) {
    if (g_dns_orphan_count > 0) {
        int fds[DNS_ORPHAN_MAX];
        int count = g_dns_orphan_count;
        uint64_t flags = spin_lock_irqsave(&g_net_lock);
        for (int i = 0; i < count; ++i) fds[i] = g_dns_orphan_fds[i];
        g_dns_orphan_count = 0;
        spin_unlock_irqrestore(&g_net_lock, flags);
        for (int i = 0; i < count; ++i) (void)net_socket_close(0, fds[i]);
    }
    for (int i = 0; i < DNS_QUERY_MAX; ++i) {
        uint64_t flags = spin_lock_irqsave(&g_net_lock);
        dns_query_t* q = &g_dns_queries[i];
        if (!q->used || q->state != 0 || !q->use_tcp) { spin_unlock_irqrestore(&g_net_lock, flags); continue; }
        int fd = q->tcp_fd;
        int tcp_state = q->tcp_state;
        uint32_t server = q->server;
        size_t req_len = q->req_len;
        size_t sent = q->tcp_sent;
        uint8_t req[288];
        memcpy(req, q->req, req_len);
        int query_id = q->id;
        spin_unlock_irqrestore(&g_net_lock, flags);

        if (fd < 0) {
            int nfd = net_socket_open(0, NEKO_SOCK_STREAM);
            if (nfd < 0) {
                flags = spin_lock_irqsave(&g_net_lock);
                q->state = -NEKO_ENOMEM;
                if (q->autoclose) memset(q, 0, sizeof(*q));
                spin_unlock_irqrestore(&g_net_lock, flags);
                continue;
            }
            int rc = net_socket_connect(0, nfd, server, 53);
            if (rc < 0) {
                (void)net_socket_close(0, nfd);
                flags = spin_lock_irqsave(&g_net_lock);
                q->state = rc;
                if (q->autoclose) memset(q, 0, sizeof(*q));
                spin_unlock_irqrestore(&g_net_lock, flags);
                continue;
            }
            flags = spin_lock_irqsave(&g_net_lock);
            if (q->used && q->id == query_id && q->tcp_fd < 0) q->tcp_fd = nfd;
            else if (g_dns_orphan_count < DNS_ORPHAN_MAX) g_dns_orphan_fds[g_dns_orphan_count++] = nfd;
            spin_unlock_irqrestore(&g_net_lock, flags);
            continue;
        }
        neko_pollfd_t pfd = { .fd = fd, .events = NEKO_POLLIN | NEKO_POLLOUT, .revents = 0 };
        (void)net_socket_poll(0, &pfd, 1);
        if (pfd.revents & (NEKO_POLLERR | NEKO_POLLHUP | NEKO_POLLNVAL)) {
            (void)net_socket_close(0, fd);
            flags = spin_lock_irqsave(&g_net_lock);
            if (q->used && q->id == query_id) {
                q->tcp_fd = -1;
                q->state = -NEKO_ECONNREFUSED;
                q->use_tcp = 0;
                if (q->autoclose) memset(q, 0, sizeof(*q));
            }
            spin_unlock_irqrestore(&g_net_lock, flags);
            continue;
        }
        if (tcp_state == 0) {
            if (pfd.revents & NEKO_POLLOUT) {
                uint8_t frame[300];
                frame[0] = (uint8_t)(req_len >> 8);
                frame[1] = (uint8_t)(req_len & 0xff);
                memcpy(frame + 2, req, req_len);
                int n = net_socket_send(0, fd, frame, req_len + 2);
                if (n > 0) {
                    sent += (size_t)n;
                    flags = spin_lock_irqsave(&g_net_lock);
                    if (q->used && q->id == query_id) {
                        q->tcp_sent = sent;
                        if (sent >= req_len + 2) q->tcp_state = 2;
                    }
                    spin_unlock_irqrestore(&g_net_lock, flags);
                }
            }
        } else if (tcp_state == 2) {
            if (pfd.revents & NEKO_POLLIN) {
                uint8_t chunk[512];
                int n = net_socket_recv(0, fd, chunk, sizeof(chunk));
                if (n > 0) {
                    flags = spin_lock_irqsave(&g_net_lock);
                    if (q->used && q->id == query_id && q->tcp_len + (size_t)n <= sizeof(q->tcp_pkt)) {
                        memcpy(q->tcp_pkt + q->tcp_len, chunk, (size_t)n);
                        q->tcp_len += (size_t)n;
                    }
                    spin_unlock_irqrestore(&g_net_lock, flags);
                } else if (n == 0 || n == -NEKO_ECONNRESET) {
                    flags = spin_lock_irqsave(&g_net_lock);
                    if (q->used && q->id == query_id) {
                        q->state = -NEKO_ECONNRESET;
                        q->use_tcp = 0;
                        if (q->autoclose) memset(q, 0, sizeof(*q));
                    }
                    spin_unlock_irqrestore(&g_net_lock, flags);
                }
            }
        }
        flags = spin_lock_irqsave(&g_net_lock);
        q = &g_dns_queries[i];
        int complete = 0;
        if (q->used && q->id == query_id && q->tcp_len >= 2) {
            size_t want = 2u + (((size_t)q->tcp_pkt[0] << 8) | q->tcp_pkt[1]);
            if (q->tcp_len >= want) {
                uint32_t ips[DNS_MAX_IPS];
                int count = 0, negative = 0;
                uint32_t ttl = 0;
                int r = dns_parse_a_records(q->tcp_pkt + 2, want - 2, q->name, ips,
                                           DNS_MAX_IPS, &count, &ttl, &negative);
                if (r >= 0) {
                    q->use_tcp = 0;
                    q->tcp_len = 0;
                    complete = 1;
                    int released = dns_finish_query(q, r == 1, ips, count, ttl,
                                                    negative, cpu_monotonic_ns());
                    if (released) {
                        spin_unlock_irqrestore(&g_net_lock, flags);
                        (void)net_socket_close(0, fd);
                        continue;
                    }
                }
            }
        }
        int close_fd = complete && q->used && q->id == query_id;
        if (close_fd) q->tcp_fd = -1;
        spin_unlock_irqrestore(&g_net_lock, flags);
        if (close_fd) (void)net_socket_close(0, fd);
    }
}
