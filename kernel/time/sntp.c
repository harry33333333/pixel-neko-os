/* Phase A4: kernel SNTP client. Uses the existing UDP + DNS stack while the
 * network worker holds g_net_lock. Wall clock is adjusted through neko_time
 * and the corrected local time is written back to the CMOS RTC. */
#include "sntp.h"
#include "net_internal.h"
#include "neko_time.h"
#include "cpu.h"
#include "string.h"
#include "log.h"
#include "random.h"
#include "pxe.h"

#define SNTP_PORT                  123u
#define SNTP_LOCAL_PORT            12345u
#define SNTP_PACKET_LEN            48u
#define SNTP_MAX_SERVERS           8
#define SNTP_MAX_HOST              128
#define SNTP_RESOLVE_TIMEOUT_MS    5000u
#define SNTP_REPLY_TIMEOUT_MS      3000u
#define SNTP_SEND_RETRY_MS         200u
#define SNTP_ATTEMPTS_PER_SERVER   2
#define SNTP_RETRY_AFTER_FAIL_MS   (60u * 1000u)
#define SNTP_NTP_UNIX_DELTA        2208988800u

typedef enum {
    SNTP_ST_IDLE = 0,
    SNTP_ST_RESOLVE,
    SNTP_ST_WAIT
} sntp_state_t;

typedef struct {
    int          enabled;
    uint32_t     interval_sec;
    char         servers_cfg[NEKO_NTP_SERVER_MAX];

    sntp_state_t state;
    int          server_count;
    int          server_index;
    int          attempt;
    char         hosts[SNTP_MAX_SERVERS][SNTP_MAX_HOST];
    char         cur_host[SNTP_MAX_HOST];
    uint32_t     server_ip;
    int          dns_query;
    uint64_t     phase_deadline_ns;
    uint64_t     last_send_attempt_ns;
    uint64_t     sent_mono_ns;
    uint64_t     next_sync_ns;
    uint8_t      req[SNTP_PACKET_LEN];

    int          synced;
    uint32_t     sync_count;
    uint32_t     fail_count;
    uint64_t     last_sync_unix_ms;
    int64_t      last_offset_ms;
    char         server[128];
} sntp_ctx_t;

static sntp_ctx_t g_sntp;

static uint32_t sntp_read32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void sntp_write32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* Parse a dotted-quad IPv4 literal. Returns 0 if not a literal. */
static int sntp_parse_ipv4(const char* s, uint32_t* out) {
    uint32_t ip = 0;
    for (int part = 0; part < 4; ++part) {
        unsigned v = 0, n = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (unsigned)(*s++ - '0');
            if (++n > 3 || v > 255) return 0;
        }
        if (!n || (part < 3 && *s != '.') || (part == 3 && *s != 0)) return 0;
        if (part < 3) ++s;
        ip = (ip << 8) | v;
    }
    *out = ip;
    return 1;
}

static void sntp_parse_servers(void) {
    g_sntp.server_count = 0;
    const char* p = g_sntp.servers_cfg;
    while (*p && g_sntp.server_count < SNTP_MAX_SERVERS) {
        while (*p == ' ' || *p == ',' || *p == '\t') ++p;
        if (!*p) break;
        size_t len = 0;
        while (p[len] && p[len] != ',' && p[len] != ' ' && p[len] != '\t') ++len;
        if (len > 0 && len < SNTP_MAX_HOST) {
            char* dst = g_sntp.hosts[g_sntp.server_count];
            memcpy(dst, p, len);
            dst[len] = 0;
            g_sntp.server_count++;
        }
        p += len;
    }
}

void sntp_reload_config(void) {
    int enabled = 1;
    uint32_t interval = 21600;
    char servers[NEKO_NTP_SERVER_MAX];
    memset(servers, 0, sizeof(servers));
    net_config_get_ntp(&enabled, servers, &interval);
    g_sntp.enabled = enabled;
    g_sntp.interval_sec = interval;
    strncpy(g_sntp.servers_cfg, servers, sizeof(g_sntp.servers_cfg) - 1);
    g_sntp.servers_cfg[sizeof(g_sntp.servers_cfg) - 1] = 0;
    sntp_parse_servers();
}

void sntp_init(void) {
    memset(&g_sntp, 0, sizeof(g_sntp));
    g_sntp.dns_query = -1;
    sntp_reload_config();
    g_sntp.next_sync_ns = 0;
    g_sntp.state = SNTP_ST_IDLE;
    log_printf("[SNTP] client ready (servers=%d interval=%us)\n",
               g_sntp.server_count, (unsigned)g_sntp.interval_sec);
}

static void sntp_build_request(uint64_t utc_ms) {
    memset(g_sntp.req, 0, sizeof(g_sntp.req));
    g_sntp.req[0] = 0x23; /* LI=0, VN=4, Mode=3 (client) */
    uint64_t unix_sec = utc_ms / 1000ULL;
    uint32_t ntp_sec = (uint32_t)unix_sec + SNTP_NTP_UNIX_DELTA;
    uint32_t frac = (uint32_t)((((utc_ms % 1000ULL) * 0x100000000ULL) / 1000ULL));
    /* Mix random low bits so concurrent/retried requests are distinguishable. */
    frac ^= (random_u32() & 0xFFFFu);
    sntp_write32(g_sntp.req + 40, ntp_sec);
    sntp_write32(g_sntp.req + 44, frac);
}

static void sntp_close_dns(void) {
    if (g_sntp.dns_query >= 0) {
        net_dns_query_close(g_sntp.dns_query);
        g_sntp.dns_query = -1;
    }
}

static void sntp_next_server(uint64_t now) {
    sntp_close_dns();
    g_sntp.server_index++;
    g_sntp.attempt = 0;
    g_sntp.sent_mono_ns = 0;
    if (g_sntp.server_index >= g_sntp.server_count) {
        g_sntp.fail_count++;
        g_sntp.server_index = 0;
        g_sntp.state = SNTP_ST_IDLE;
        g_sntp.next_sync_ns = now + (uint64_t)SNTP_RETRY_AFTER_FAIL_MS * NET_MS;
        log_printf("[SNTP] all servers failed (%u), retry in %us\n",
                   (unsigned)g_sntp.fail_count,
                   (unsigned)(SNTP_RETRY_AFTER_FAIL_MS / 1000u));
        return;
    }
    g_sntp.state = SNTP_ST_RESOLVE;
    g_sntp.phase_deadline_ns = now + (uint64_t)SNTP_RESOLVE_TIMEOUT_MS * NET_MS;
    strncpy(g_sntp.cur_host, g_sntp.hosts[g_sntp.server_index],
            sizeof(g_sntp.cur_host) - 1);
    g_sntp.cur_host[sizeof(g_sntp.cur_host) - 1] = 0;
    strncpy(g_sntp.server, g_sntp.cur_host, sizeof(g_sntp.server) - 1);
    g_sntp.server[sizeof(g_sntp.server) - 1] = 0;
    uint32_t literal = 0;
    if (sntp_parse_ipv4(g_sntp.cur_host, &literal)) {
        g_sntp.server_ip = literal;
        g_sntp.state = SNTP_ST_WAIT;
        g_sntp.phase_deadline_ns = now + (uint64_t)SNTP_REPLY_TIMEOUT_MS * NET_MS;
        g_sntp.sent_mono_ns = 0;
        g_sntp.last_send_attempt_ns = 0;
        return;
    }
    g_sntp.dns_query = net_dns_query_start(g_sntp.cur_host);
    if (g_sntp.dns_query < 0) {
        g_sntp.dns_query = -1;
        sntp_next_server(now);
    }
}

static void sntp_start_sync(uint64_t now) {
    if (g_sntp.server_count <= 0) {
        g_sntp.next_sync_ns = now + 10ULL * NET_S;
        return;
    }
    sntp_parse_servers();
    if (g_sntp.server_count <= 0) {
        g_sntp.next_sync_ns = now + 10ULL * NET_S;
        return;
    }
    g_sntp.server_index = 0;
    g_sntp.attempt = 0;
    sntp_next_server(now);
}

static void sntp_try_send(uint64_t now) {
    if (g_sntp.last_send_attempt_ns &&
        now - g_sntp.last_send_attempt_ns < (uint64_t)SNTP_SEND_RETRY_MS * NET_MS)
        return;
    g_sntp.last_send_attempt_ns = now;
    netif_t* nif = net_get_default_iface();
    if (!nif || !nif->link_up || !nif->ip) return;
    sntp_build_request(time_get_unix_ms());
    int rc = net_udp_send_on(nif, nif->ip, g_sntp.server_ip, SNTP_LOCAL_PORT,
                             SNTP_PORT, g_sntp.req, sizeof(g_sntp.req));
    if (rc == 0) {
        g_sntp.sent_mono_ns = now;
        g_sntp.phase_deadline_ns = now + (uint64_t)SNTP_REPLY_TIMEOUT_MS * NET_MS;
    }
}

void sntp_tick(uint64_t now_ns) {
    if (!g_sntp.enabled) {
        if (g_sntp.state != SNTP_ST_IDLE) {
            sntp_close_dns();
            g_sntp.state = SNTP_ST_IDLE;
        }
        return;
    }
    switch (g_sntp.state) {
        case SNTP_ST_IDLE: {
            if (now_ns < g_sntp.next_sync_ns) break;
            netif_t* nif = net_get_default_iface();
            if (!nif || !nif->link_up || !nif->ip ||
                !(nif->flags & NEKO_NET_IFACE_RUNNING)) {
                g_sntp.next_sync_ns = now_ns + 1ULL * NET_S;
                break;
            }
            sntp_start_sync(now_ns);
            break;
        }
        case SNTP_ST_RESOLVE: {
            if (now_ns >= g_sntp.phase_deadline_ns) {
                sntp_next_server(now_ns);
                break;
            }
            uint32_t ip = 0;
            int st = g_sntp.dns_query >= 0
                ? net_dns_query_status(g_sntp.dns_query, &ip) : -NEKO_ENOENT;
            if (st == 0) break;
            if (st > 0) {
                sntp_close_dns();
                g_sntp.server_ip = ip;
                g_sntp.state = SNTP_ST_WAIT;
                g_sntp.sent_mono_ns = 0;
                g_sntp.last_send_attempt_ns = 0;
                g_sntp.phase_deadline_ns = now_ns + (uint64_t)SNTP_RESOLVE_TIMEOUT_MS * NET_MS;
            } else {
                sntp_next_server(now_ns);
            }
            break;
        }
        case SNTP_ST_WAIT: {
            if (g_sntp.sent_mono_ns == 0) {
                sntp_try_send(now_ns);
                if (now_ns >= g_sntp.phase_deadline_ns) {
                    /* Could not even transmit (no ARP / no route): try next. */
                    sntp_next_server(now_ns);
                }
                break;
            }
            if (now_ns >= g_sntp.phase_deadline_ns) {
                g_sntp.attempt++;
                if (g_sntp.attempt < SNTP_ATTEMPTS_PER_SERVER) {
                    g_sntp.sent_mono_ns = 0;
                    g_sntp.last_send_attempt_ns = 0;
                    g_sntp.phase_deadline_ns = now_ns + (uint64_t)SNTP_RESOLVE_TIMEOUT_MS * NET_MS;
                } else {
                    sntp_next_server(now_ns);
                }
            }
            break;
        }
        default:
            g_sntp.state = SNTP_ST_IDLE;
            break;
    }
}

static int64_t sntp_ts_to_unix_ms(const uint8_t* p) {
    uint32_t sec = sntp_read32(p);
    uint32_t frac = sntp_read32(p + 4);
    if (sec < 2208988800u) return -1;
    uint64_t unix_sec = (uint64_t)(sec - 2208988800u);
    if (unix_sec < 946684800ULL) return -1; /* before 2000: bogus */
    uint32_t ms = (uint32_t)(((uint64_t)frac * 1000ULL) >> 32);
    return (int64_t)(unix_sec * 1000ULL + ms);
}

void sntp_on_udp(struct netif* nif, uint32_t src_ip, uint16_t src_port,
                 uint16_t dst_port, const void* data, size_t len) {
    (void)nif;
    if (dst_port != SNTP_LOCAL_PORT || src_port != SNTP_PORT) return;
    if (g_sntp.state != SNTP_ST_WAIT || g_sntp.sent_mono_ns == 0) return;
    if (!data || len < SNTP_PACKET_LEN) return;
    if (src_ip != g_sntp.server_ip) return;
    const uint8_t* p = (const uint8_t*)data;
    uint8_t mode = (uint8_t)(p[0] & 0x07u);
    if (mode != 4) return;            /* server reply only */
    if ((p[0] & 0xC0u) == 0xC0u) return; /* unsynchronized server */
    if (p[1] == 0) return;            /* kiss-o'-death / unspecified stratum */
    if (memcmp(p + 24, g_sntp.req + 40, 8) != 0) return; /* originate mismatch */

    int64_t t1 = sntp_ts_to_unix_ms(p + 24);
    int64_t t2 = sntp_ts_to_unix_ms(p + 32);
    int64_t t3 = sntp_ts_to_unix_ms(p + 40);
    int64_t t4 = (int64_t)time_get_unix_ms();
    if (t1 <= 0 || t2 <= 0 || t3 <= 0) return;
    int64_t offset = ((t2 - t1) + (t3 - t4)) / 2;
    int64_t delay = (t4 - t1) - (t3 - t2);
    /* Apply the corrected UTC directly so even a dead/incorrect CMOS RTC is
     * fixed in one step. Reject only timestamps outside [2000, 2200]. */
    int64_t corrected = t4 + offset;
    if (corrected < 946684800000LL || corrected > 7258118400000LL) return;
    time_set_utc_ms(corrected);
    pxe_kern_sync_rtc_from_local();
    uint64_t now_ns = cpu_monotonic_ns();
    g_sntp.synced = 1;
    g_sntp.sync_count++;
    g_sntp.last_offset_ms = offset;
    g_sntp.last_sync_unix_ms = time_get_unix_ms();
    g_sntp.state = SNTP_ST_IDLE;
    g_sntp.server_index = 0;
    g_sntp.attempt = 0;
    g_sntp.sent_mono_ns = 0;
    uint32_t interval = g_sntp.interval_sec ? g_sntp.interval_sec : 21600u;
    if (interval < 600u) interval = 600u;
    g_sntp.next_sync_ns = now_ns + (uint64_t)interval * NET_S;
    log_printf("[SNTP] synced via %s: offset=%lld ms delay=%lld ms next=%us\n",
               g_sntp.cur_host, (long long)offset, (long long)delay,
               (unsigned)interval);
}

void sntp_get_status(neko_time_status_t* out) {
    if (!out) return;
    uint64_t lflags = spin_lock_irqsave(&g_net_lock);
    memset(out, 0, sizeof(*out));
    out->size = sizeof(*out);
    out->synced = (uint32_t)g_sntp.synced;
    out->last_sync_unix_ms = (int64_t)g_sntp.last_sync_unix_ms;
    out->last_offset_ms = g_sntp.last_offset_ms;
    out->utc_now_ms = (int64_t)time_get_unix_ms();
    out->tz_offset_min = time_get_tz_offset_min();
    strncpy(out->tz_name, time_get_tz_name(), sizeof(out->tz_name) - 1);
    out->sntp_enabled = g_sntp.enabled ? 1 : 0;
    out->sntp_interval_sec = (int32_t)g_sntp.interval_sec;
    out->sync_count = g_sntp.sync_count;
    out->fail_count = g_sntp.fail_count;
    uint64_t now = cpu_monotonic_ns();
    out->next_sync_in_sec = (g_sntp.state == SNTP_ST_IDLE && g_sntp.next_sync_ns > now)
        ? (uint32_t)((g_sntp.next_sync_ns - now) / NET_S) : 0;
    strncpy(out->server, g_sntp.cur_host[0] ? g_sntp.cur_host : g_sntp.server,
            sizeof(out->server) - 1);
    spin_unlock_irqrestore(&g_net_lock, lflags);
}
