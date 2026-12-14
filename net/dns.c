/* DNS resolver: primary/secondary failover, TTL cache, UDP->TCP fallback. */
#include "net_internal.h"
#include "string.h"
#include "cpu.h"
#include "random.h"
#include "scheduler.h"

#define DNS_MAX_NAME 253
#define DNS_CACHE_SIZE 64
#define DNS_QUERY_MAX 8

typedef struct {
    int      used;
    char     name[DNS_MAX_NAME + 1];
    uint32_t ip;
    uint64_t expires_ns;
} dns_cache_entry_t;

typedef struct {
    int      used;
    int      id;
    char     name[DNS_MAX_NAME + 1];
    int      state;          /* 0 pending, 1 done, negative errno */
    uint32_t ip;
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
static int g_dns_orphan_fds[8];
static int g_dns_orphan_count = 0;

static char dns_lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static int label_char(char c) {
    c = dns_lower(c);
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
}

int net_dns_valid_name(const char* name, size_t len) {
    if (!name || !len || len > DNS_MAX_NAME + 1) return 0;
    if (name[len - 1] == '.') --len;
    if (!len || len > DNS_MAX_NAME) return 0;
    unsigned label = 0;
    for (size_t i = 0; i < len; ++i) {
        char c = name[i];
        if (c == '.') {
            if (!label || name[i - 1] == '-') return 0;
            label = 0;
        } else if (!label_char(c) || (!label && c == '-') || ++label > 63) {
            return 0;
        }
    }
    return label && name[len - 1] != '-';
}

static void dns_normalize_name(const char* in, char* out, size_t cap) {
    size_t n = strlen(in);
    if (n && in[n - 1] == '.') n--;
    if (n >= cap) n = cap - 1;
    for (size_t i = 0; i < n; ++i) out[i] = dns_lower(in[i]);
    out[n] = 0;
}

static int dns_cache_lookup(const char* name, uint64_t now, uint32_t* out_ip) {
    for (int i = 0; i < DNS_CACHE_SIZE; ++i) {
        dns_cache_entry_t* e = &g_dns_cache[i];
        if (!e->used) continue;
        if (now < e->expires_ns && strcmp(e->name, name) == 0) {
            if (out_ip) *out_ip = e->ip;
            return 1;
        }
    }
    return 0;
}

static void dns_cache_store(const char* name, uint32_t ip, uint32_t ttl,
                            uint64_t now) {
    if (ttl < 30) ttl = 30;
    if (ttl > 86400) ttl = 86400;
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
    e->used = 1;
    strncpy(e->name, name, DNS_MAX_NAME);
    e->name[DNS_MAX_NAME] = 0;
    e->ip = ip;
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

static int read_name(const uint8_t* p, size_t len, size_t* off,
                     char out[DNS_MAX_NAME + 1]) {
    size_t at = *off, count = 0;
    unsigned jumps = 0;
    while (at < len) {
        unsigned n = p[at++];
        if ((n & 192u) == 192u) {
            if (at >= len || jumps == 32) return -1;
            size_t target = ((n & 63u) << 8) | p[at++];
            if (target < 12 || target >= at - 2) return -1;
            if (!jumps++) *off = at;
            at = target;
        } else if (!n) {
            if (!jumps) *off = at;
            out[count] = 0;
            return 0;
        } else {
            if (n > 63 || n > len - at || count + n + (count != 0) > DNS_MAX_NAME) return -1;
            if (count) out[count++] = '.';
            while (n--) {
                char c = (char)p[at++];
                if (!label_char(c)) return -1;
                out[count++] = dns_lower(c);
            }
        }
    }
    return -1;
}

/* Returns 1 on A record, 0 on NXDOMAIN/error. TTL is the smallest answer TTL. */
static int dns_parse_response(const uint8_t* p, size_t len, const char* want,
                              uint32_t* out_ip, uint32_t* out_ttl) {
    if (len < 12) return 0;
    uint16_t flags = read16(p + 2), answers = read16(p + 6);
    if ((flags & 0x8000u) == 0 || (flags & 15u) != 0 || answers > 64) return 0;
    char wanted[DNS_MAX_NAME + 1], name[DNS_MAX_NAME + 1], alias[DNS_MAX_NAME + 1];
    strncpy(wanted, want, DNS_MAX_NAME);
    wanted[DNS_MAX_NAME] = 0;
    size_t start = 12;
    if (read_name(p, len, &start, name) || strcmp(wanted, name) ||
        len - start < 4) return 0;
    if (read16(p + start) != 1 || read16(p + start + 2) != 1) return 0;
    start += 4;
    uint32_t ttl_min = 0;
    for (unsigned hop = 0; hop < 8; ++hop) {
        size_t off = start;
        uint32_t ip = 0;
        alias[0] = 0;
        for (unsigned i = 0; i < answers; ++i) {
            if (read_name(p, len, &off, name) || len - off < 10) return 0;
            uint16_t type = read16(p + off), cls = read16(p + off + 2);
            uint32_t ttl = ((uint32_t)read16(p + off + 4) << 16) | read16(p + off + 6);
            uint16_t size = read16(p + off + 8);
            off += 10;
            if (size > len - off) return 0;
            if (cls == 1 && strcmp(name, wanted) == 0) {
                if (ttl_min == 0 || ttl < ttl_min) ttl_min = ttl;
                if (!ip && type == 1 && size == 4) {
                    uint32_t address = ((uint32_t)read16(p + off) << 16) | read16(p + off + 2);
                    if (net_is_unicast(address)) ip = address;
                } else if (!alias[0] && type == 5 && size) {
                    size_t end = off;
                    if (read_name(p, len, &end, alias) || end != off + size) return 0;
                }
            }
            off += size;
        }
        if (ip && !alias[0]) {
            *out_ip = ip;
            *out_ttl = ttl_min ? ttl_min : 60;
            return 1;
        }
        if (ip || !alias[0] || !strcmp(alias, wanted)) break;
        strncpy(wanted, alias, DNS_MAX_NAME);
        wanted[DNS_MAX_NAME] = 0;
    }
    return 0;
}

int net_dns_query_start(const char* name) {
    if (!name) return -NEKO_EINVAL;
    size_t n = strlen(name);
    if (!net_dns_valid_name(name, n)) return -NEKO_EINVAL;
    char norm[DNS_MAX_NAME + 1];
    dns_normalize_name(name, norm, sizeof(norm));
    uint64_t now = cpu_monotonic_ns();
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
    uint32_t cached;
    if (dns_cache_lookup(norm, now, &cached)) {
        q->state = 1;
        q->ip = cached;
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

void net_dns_query_close(int query_id) {
    dns_query_t* q = find_query(query_id);
    if (!q) return;
    if (q->tcp_fd >= 0 && g_dns_orphan_count < 8) {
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
                continue;
            }
        }
        uint32_t server = q->server_index == 0 ? (nif->dns1 ? nif->dns1 : nif->dns2) : nif->dns2;
        if (!net_is_unicast(server)) {
            q->state = -NEKO_ENOENT;
            continue;
        }
        q->server = server;
        q->iface_id = nif->id;
        int rc = net_udp_send_on(nif, nif->ip, server, q->port, 53, q->req, q->req_len);
        if (rc == 0) q->attempts++;
        q->retry_at = now + 600 * NET_MS;
    }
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
        uint32_t ip = 0, ttl = 0;
        if (dns_parse_response(p, len, q->name, &ip, &ttl)) {
            q->ip = ip;
            q->state = 1;
            dns_cache_store(q->name, ip, ttl, cpu_monotonic_ns());
        } else {
            q->state = -NEKO_ENOENT;
        }
        return;
    }
}

/* TCP fallback is serviced outside g_net_lock because the socket API takes
 * that lock itself. Only the worker thread calls this function. */
void net_dns_tcp_poll(void) {
    if (g_dns_orphan_count > 0) {
        int fds[8];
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
        size_t rxlen = q->tcp_len;
        uint8_t req[288];
        memcpy(req, q->req, req_len);
        int query_id = q->id;
        spin_unlock_irqrestore(&g_net_lock, flags);

        if (fd < 0) {
            int nfd = net_socket_open(0, NEKO_SOCK_STREAM);
            if (nfd < 0) {
                flags = spin_lock_irqsave(&g_net_lock);
                q->state = -NEKO_ENOMEM;
                spin_unlock_irqrestore(&g_net_lock, flags);
                continue;
            }
            int rc = net_socket_connect(0, nfd, server, 53);
            if (rc < 0) {
                (void)net_socket_close(0, nfd);
                flags = spin_lock_irqsave(&g_net_lock);
                q->state = rc;
                spin_unlock_irqrestore(&g_net_lock, flags);
                continue;
            }
            flags = spin_lock_irqsave(&g_net_lock);
            if (q->used && q->id == query_id && q->tcp_fd < 0) q->tcp_fd = nfd;
            else g_dns_orphan_fds[g_dns_orphan_count++] = nfd;
            spin_unlock_irqrestore(&g_net_lock, flags);
            continue;
        }
        neko_pollfd_t pfd = { .fd = fd, .events = NEKO_POLLIN | NEKO_POLLOUT, .revents = 0 };
        (void)net_socket_poll(0, &pfd, 1);
        if (pfd.revents & (NEKO_POLLERR | NEKO_POLLHUP | NEKO_POLLNVAL)) {
            (void)net_socket_close(0, fd);
            flags = spin_lock_irqsave(&g_net_lock);
            if (q->used && q->id == query_id) { q->tcp_fd = -1; q->state = -NEKO_ECONNREFUSED; }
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
                    if (q->used && q->id == query_id) q->state = -NEKO_ECONNRESET;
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
                uint32_t ip = 0, ttl = 0;
                if (dns_parse_response(q->tcp_pkt + 2, want - 2, q->name, &ip, &ttl)) {
                    q->ip = ip;
                    q->state = 1;
                    dns_cache_store(q->name, ip, ttl, cpu_monotonic_ns());
                } else {
                    q->state = -NEKO_ENOENT;
                }
                complete = 1;
            }
        }
        int close_fd = complete && q->used && q->id == query_id;
        if (close_fd) q->tcp_fd = -1;
        spin_unlock_irqrestore(&g_net_lock, flags);
        if (close_fd) (void)net_socket_close(0, fd);
    }
}
