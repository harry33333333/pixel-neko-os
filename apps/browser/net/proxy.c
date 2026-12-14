#include "proxy.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pxe/sys.h>

#include "browser_net.h"
#include "netutil.h"

/* =========================================================================
 * Kernel proxy configuration + bypass matching
 * ========================================================================= */

int bnet_proxy_read_config(bnet_proxy_t* cfg) {
    if (!cfg) return 0;
    memset(cfg, 0, sizeof(*cfg));
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_GET_PROXY);
    if (pxe_net_ctrl(&req) != 0) return 0;
    cfg->configured = (int)req.proxy_type;
    cfg->type = (req.proxy_type == PXE_NET_PROXY_HTTP) ? BNET_PROXY_HTTP :
                (req.proxy_type == PXE_NET_PROXY_SOCKS5) ? BNET_PROXY_SOCKS5 : BNET_PROXY_NONE;
    snprintf(cfg->host, sizeof(cfg->host), "%.63s", req.proxy_host);
    snprintf(cfg->user, sizeof(cfg->user), "%.32s", req.proxy_user);
    snprintf(cfg->pass, sizeof(cfg->pass), "%.32s", req.proxy_pass);
    snprintf(cfg->bypass, sizeof(cfg->bypass), "%.127s", req.proxy_bypass);
    if (req.proxy_port > 65535u) cfg->port = 0;
    else cfg->port = (uint16_t)req.proxy_port;
    cfg->has_auth = cfg->user[0] || cfg->pass[0];
    if (cfg->type == BNET_PROXY_NONE || cfg->host[0] == '\0' || cfg->port == 0) {
        cfg->type = BNET_PROXY_NONE;
        return 0;
    }
    return 1;
}

static int parse_ipv4_local(const char* s, uint8_t out[4]) {
    if (!s) return 0;
    int part = 0, val = 0, digits = 0;
    for (const char* p = s; ; p++) {
        if (*p >= '0' && *p <= '9') {
            val = val * 10 + (*p - '0');
            if (val > 255) return 0;
            digits++;
        } else if (*p == '.' || *p == '\0') {
            if (digits == 0 || part >= 4) return 0;
            out[part++] = (uint8_t)val;
            val = 0;
            digits = 0;
            if (*p == '\0') break;
        } else if (*p == ':' || *p == '\0') {
            return 0;
        } else {
            return 0;
        }
    }
    return part == 4;
}

static void lower_copy(char* dst, size_t cap, const char* src) {
    size_t i = 0;
    if (!dst || cap == 0) return;
    if (src) {
        for (; src[i] && i + 1 < cap; i++) dst[i] = (char)tolower((unsigned char)src[i]);
    }
    dst[i] = '\0';
}

static int host_matches_domain(const char* host, const char* domain) {
    size_t hl = strlen(host), dl = strlen(domain);
    if (dl == 0) return 0;
    if (hl == dl && strcmp(host, domain) == 0) return 1;
    if (hl > dl + 1 && host[hl - dl - 1] == '.' && strcmp(host + hl - dl, domain) == 0) return 1;
    return 0;
}

static int match_one_rule(const char* rule, const char* host) {
    if (!rule || !*rule) return 0;
    if (strcmp(rule, "*") == 0) return 1;

    const char* slash = strchr(rule, '/');
    if (slash) {
        uint8_t netb[4], hostb[4];
        char net[32];
        size_t nl = (size_t)(slash - rule);
        if (nl >= sizeof(net)) return 0;
        memcpy(net, rule, nl);
        net[nl] = '\0';
        if (!parse_ipv4_local(net, netb) || !parse_ipv4_local(host, hostb)) return 0;
        int bits = atoi(slash + 1);
        if (bits < 0 || bits > 32) return 0;
        uint32_t n = ((uint32_t)netb[0] << 24) | ((uint32_t)netb[1] << 16) |
                     ((uint32_t)netb[2] << 8) | netb[3];
        uint32_t h = ((uint32_t)hostb[0] << 24) | ((uint32_t)hostb[1] << 16) |
                     ((uint32_t)hostb[2] << 8) | hostb[3];
        uint32_t mask = bits == 0 ? 0u : (0xFFFFFFFFu << (32 - bits));
        return (n & mask) == (h & mask);
    }

    size_t rl = strlen(rule);
    if (rule[0] == '*') {
        if (rl >= 2 && rule[1] == '.') {
            return host_matches_domain(host, rule + 2);
        }
        const char* suffix = rule + 1;
        size_t sl = rl - 1;
        size_t hl = strlen(host);
        return hl >= sl && strcmp(host + hl - sl, suffix) == 0;
    }
    if (rule[rl - 1] == '*') {
        size_t pl = rl - 1;
        return strncmp(host, rule, pl) == 0;
    }
    if (rule[0] == '.') {
        return host_matches_domain(host, rule + 1);
    }
    if (rule[rl - 1] == '.') {
        return strncmp(host, rule, rl) == 0;
    }
    return host_matches_domain(host, rule);
}

int bnet_proxy_bypass_match(const char* rules, const char* host) {
    if (!rules || !rules[0] || !host || !host[0]) return 0;
    char host_l[256];
    lower_copy(host_l, sizeof(host_l), host);
    size_t hlen = strlen(host_l);
    while (hlen > 0 && host_l[hlen - 1] == '.') host_l[--hlen] = '\0';

    const char* p = rules;
    while (*p) {
        while (*p == ',' || *p == ';' || isspace((unsigned char)*p)) p++;
        if (!*p) break;
        const char* start = p;
        while (*p && *p != ',' && *p != ';' && !isspace((unsigned char)*p)) p++;
        size_t len = (size_t)(p - start);
        if (len > 0 && len < 128) {
            char rule[128];
            lower_copy(rule, sizeof(rule), start);
            /* lower_copy copies until NUL; trim to token length instead */
            rule[len] = '\0';
            if (match_one_rule(rule, host_l)) return 1;
        }
    }
    return 0;
}

void bnet_proxy_select(const bnet_proxy_t* cfg, const char* target_host, bnet_proxy_t* out) {
    if (!out) return;
    if (!cfg) {
        memset(out, 0, sizeof(*out));
        return;
    }
    *out = *cfg;
    if (out->type != BNET_PROXY_NONE && target_host &&
        bnet_proxy_bypass_match(out->bypass, target_host)) {
        out->type = BNET_PROXY_NONE;
    }
}

void bnet_proxy_resolve(const char* target_host, bnet_proxy_t* out) {
    bnet_proxy_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    (void)bnet_proxy_read_config(&cfg);
    bnet_proxy_select(&cfg, target_host, out);
}

/* =========================================================================
 * Base64 / Proxy-Authorization
 * ========================================================================= */

static int b64_encode(const uint8_t* in, size_t len, char* out, size_t cap) {
    static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t need = ((len + 2) / 3) * 4 + 1;
    if (!out || cap < need) return -1;
    size_t o = 0, i = 0;
    while (i + 3 <= len) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[o++] = tab[(v >> 18) & 63];
        out[o++] = tab[(v >> 12) & 63];
        out[o++] = tab[(v >> 6) & 63];
        out[o++] = tab[v & 63];
        i += 3;
    }
    if (i < len) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < len) v |= (uint32_t)in[i + 1] << 8;
        out[o++] = tab[(v >> 18) & 63];
        out[o++] = tab[(v >> 12) & 63];
        out[o++] = i + 1 < len ? tab[(v >> 6) & 63] : '=';
        out[o++] = '=';
    }
    out[o] = '\0';
    return (int)o;
}

int bnet_proxy_basic_auth(const char* user, const char* pass, char* out, size_t cap) {
    if (!out || cap < 8) return -1;
    char raw[160];
    int n = snprintf(raw, sizeof(raw), "%s:%s", user ? user : "", pass ? pass : "");
    if (n <= 0 || (size_t)n >= sizeof(raw)) return -1;
    char b64[256];
    if (b64_encode((const uint8_t*)raw, (size_t)n, b64, sizeof(b64)) < 0) return -1;
    int m = snprintf(out, cap, "Basic %s", b64);
    return (m > 0 && (size_t)m < cap) ? m : -1;
}

void bnet_proxy_format_key(const bnet_proxy_t* p, char* out, size_t cap) {
    if (!out || cap == 0) return;
    if (!p || p->type == BNET_PROXY_NONE) {
        snprintf(out, cap, "direct");
        return;
    }
    snprintf(out, cap, "%s:%u", p->host, (unsigned)p->port);
}

/* =========================================================================
 * HTTP CONNECT tunnel
 * ========================================================================= */

static int map_fd_error(int rc, int is_read, char* err, size_t cap) {
    if (rc == -1) {
        bnet_copy_error(err, cap, "proxy timed out");
        return BNET_ERR_TIMEOUT;
    }
    if (rc == -2) {
        bnet_copy_error(err, cap, "proxy negotiation canceled");
        return BNET_ERR_ABORTED;
    }
    bnet_copy_error(err, cap, is_read ? "proxy closed connection" : "proxy write failed");
    return BNET_ERR_PROXY;
}

int bnet_proxy_http_tunnel_open(const bnet_proxy_t* proxy,
                                const char* target_host, uint16_t target_port,
                                uint64_t deadline_ms, int (*canceled)(void*), void* cu,
                                char* err, size_t err_cap) {
    if (!proxy || proxy->type != BNET_PROXY_HTTP) {
        bnet_copy_error(err, err_cap, "no HTTP proxy configured");
        return BNET_ERR_PROXY;
    }
    int fd = bnet_tcp_connect(proxy->host, proxy->port, deadline_ms, canceled, cu, err, err_cap);
    if (fd < 0) return fd;

    char req[768];
    int n = snprintf(req, sizeof(req),
                     "CONNECT %s:%u HTTP/1.1\r\n"
                     "Host: %s:%u\r\n"
                     "Proxy-Connection: Keep-Alive\r\n"
                     "User-Agent: NekoBrowse/2.0\r\n",
                     target_host, (unsigned)target_port, target_host, (unsigned)target_port);
    if (n <= 0 || (size_t)n >= sizeof(req)) {
        pxe_sock_close(fd);
        bnet_copy_error(err, err_cap, "proxy CONNECT request too large");
        return BNET_ERR_PROXY;
    }
    if (proxy->has_auth) {
        char auth[320];
        if (bnet_proxy_basic_auth(proxy->user, proxy->pass, auth, sizeof(auth)) > 0) {
            int m = snprintf(req + n, sizeof(req) - (size_t)n, "Proxy-Authorization: %s\r\n", auth);
            if (m > 0 && (size_t)(n + m) < sizeof(req)) n += m;
        }
    }
    n += snprintf(req + n, sizeof(req) - (size_t)n, "\r\n");

    int rc = bnet_fd_write_all(fd, req, (size_t)n, deadline_ms, canceled, cu);
    if (rc != 0) {
        pxe_sock_close(fd);
        return map_fd_error(rc, 0, err, err_cap);
    }

    char resp[2048];
    size_t len = 0;
    int status = 0;
    for (;;) {
        if (len + 1 >= sizeof(resp)) {
            pxe_sock_close(fd);
            bnet_copy_error(err, err_cap, "proxy CONNECT response too large");
            return BNET_ERR_PROXY;
        }
        int r = bnet_fd_read_some(fd, resp + len, 1, deadline_ms, canceled, cu);
        if (r != 1) {
            pxe_sock_close(fd);
            return map_fd_error(r, 1, err, err_cap);
        }
        len++;
        if (len >= 4 && memcmp(resp + len - 4, "\r\n\r\n", 4) == 0) break;
    }
    resp[len] = '\0';
    if (strncmp(resp, "HTTP/", 5) != 0) {
        pxe_sock_close(fd);
        bnet_copy_error(err, err_cap, "proxy sent a malformed CONNECT response");
        return BNET_ERR_PROXY;
    }
    const char* sp = strchr(resp, ' ');
    if (sp) status = atoi(sp + 1);
    if (status < 200 || status > 299) {
        pxe_sock_close(fd);
        if (status == 407)
            bnet_copy_error(err, err_cap, "proxy authentication required (HTTP 407)");
        else if (err && err_cap)
            snprintf(err, err_cap, "proxy CONNECT failed (HTTP %d)", status);
        return BNET_ERR_PROXY;
    }
    return fd;
}

/* =========================================================================
 * SOCKS5 (RFC 1928 / RFC 1929)
 * ========================================================================= */

static int socks5_fail(int fd, int code, char* err, size_t cap, const char* msg) {
    pxe_sock_close(fd);
    bnet_copy_error(err, cap, msg);
    return code;
}

int bnet_proxy_socks5_open(const bnet_proxy_t* proxy,
                           const char* target_host, uint16_t target_port,
                           uint64_t deadline_ms, int (*canceled)(void*), void* cu,
                           char* err, size_t err_cap) {
    if (!proxy || proxy->type != BNET_PROXY_SOCKS5) {
        bnet_copy_error(err, err_cap, "no SOCKS5 proxy configured");
        return BNET_ERR_PROXY;
    }
    if (!target_host || !target_host[0] || strlen(target_host) > 255) {
        bnet_copy_error(err, err_cap, "invalid SOCKS5 target host");
        return BNET_ERR_INVALID;
    }
    int fd = bnet_tcp_connect(proxy->host, proxy->port, deadline_ms, canceled, cu, err, err_cap);
    if (fd < 0) return fd;
    int rc;
    uint8_t buf[512];

    /* Greeting */
    size_t o = 0;
    buf[o++] = 5;
    buf[o++] = proxy->has_auth ? 2 : 1;
    buf[o++] = 0;
    if (proxy->has_auth) buf[o++] = 2;
    rc = bnet_fd_write_all(fd, buf, o, deadline_ms, canceled, cu);
    if (rc != 0) return socks5_fail(fd, map_fd_error(rc, 0, err, err_cap), err, err_cap,
                                    rc == -1 ? "SOCKS5 proxy timed out" : "SOCKS5 proxy write failed");
    rc = bnet_fd_read_exact(fd, buf, 2, deadline_ms, canceled, cu);
    if (rc != 0) return socks5_fail(fd, map_fd_error(rc, 1, err, err_cap), err, err_cap,
                                    rc == -1 ? "SOCKS5 proxy timed out" : "SOCKS5 proxy closed connection");
    if (buf[0] != 5) return socks5_fail(fd, BNET_ERR_PROXY, err, err_cap, "SOCKS5: bad greeting reply");
    if (buf[1] == 0xFF) return socks5_fail(fd, BNET_ERR_PROXY, err, err_cap,
                                           "SOCKS5: no acceptable authentication method");
    if (buf[1] == 2) {
        if (!proxy->has_auth) return socks5_fail(fd, BNET_ERR_PROXY, err, err_cap,
                                                 "SOCKS5: proxy requires username/password");
        size_t ul = strlen(proxy->user), pl = strlen(proxy->pass);
        if (ul > 255 || pl > 255) return socks5_fail(fd, BNET_ERR_PROXY, err, err_cap,
                                                     "SOCKS5: credentials too long");
        o = 0;
        buf[o++] = 1;
        buf[o++] = (uint8_t)ul;
        memcpy(buf + o, proxy->user, ul); o += ul;
        buf[o++] = (uint8_t)pl;
        memcpy(buf + o, proxy->pass, pl); o += pl;
        rc = bnet_fd_write_all(fd, buf, o, deadline_ms, canceled, cu);
        if (rc != 0) return socks5_fail(fd, map_fd_error(rc, 0, err, err_cap), err, err_cap,
                                        "SOCKS5: auth write failed");
        rc = bnet_fd_read_exact(fd, buf, 2, deadline_ms, canceled, cu);
        if (rc != 0) return socks5_fail(fd, map_fd_error(rc, 1, err, err_cap), err, err_cap,
                                        "SOCKS5: auth read failed");
        if (buf[0] != 1 || buf[1] != 0) return socks5_fail(fd, BNET_ERR_PROXY, err, err_cap,
                                                           "SOCKS5: username/password rejected");
    } else if (buf[1] != 0) {
        return socks5_fail(fd, BNET_ERR_PROXY, err, err_cap, "SOCKS5: unsupported auth method");
    }

    /* CONNECT request with domain address */
    size_t hl = strlen(target_host);
    o = 0;
    buf[o++] = 5;
    buf[o++] = 1; /* CONNECT */
    buf[o++] = 0;
    buf[o++] = 3; /* ATYP domain */
    buf[o++] = (uint8_t)hl;
    memcpy(buf + o, target_host, hl); o += hl;
    buf[o++] = (uint8_t)(target_port >> 8);
    buf[o++] = (uint8_t)(target_port & 0xFF);
    rc = bnet_fd_write_all(fd, buf, o, deadline_ms, canceled, cu);
    if (rc != 0) return socks5_fail(fd, map_fd_error(rc, 0, err, err_cap), err, err_cap,
                                    "SOCKS5: connect write failed");
    rc = bnet_fd_read_exact(fd, buf, 4, deadline_ms, canceled, cu);
    if (rc != 0) return socks5_fail(fd, map_fd_error(rc, 1, err, err_cap), err, err_cap,
                                    "SOCKS5: connect reply failed");
    if (buf[0] != 5) return socks5_fail(fd, BNET_ERR_PROXY, err, err_cap, "SOCKS5: bad reply version");
    if (buf[1] != 0) {
        const char* msg = "SOCKS5: request failed";
        switch (buf[1]) {
            case 1: msg = "SOCKS5: general failure"; break;
            case 2: msg = "SOCKS5: connection not allowed"; break;
            case 3: msg = "SOCKS5: network unreachable"; break;
            case 4: msg = "SOCKS5: host unreachable"; break;
            case 5: msg = "SOCKS5: connection refused"; break;
            case 6: msg = "SOCKS5: TTL expired"; break;
            case 7: msg = "SOCKS5: command not supported"; break;
            case 8: msg = "SOCKS5: address type not supported"; break;
            default: break;
        }
        return socks5_fail(fd, BNET_ERR_PROXY, err, err_cap, msg);
    }
    size_t rest = 0;
    if (buf[3] == 1) rest = 4 + 2;
    else if (buf[3] == 4) rest = 16 + 2;
    else if (buf[3] == 3) {
        uint8_t alen = 0;
        rc = bnet_fd_read_exact(fd, &alen, 1, deadline_ms, canceled, cu);
        if (rc != 0) return socks5_fail(fd, map_fd_error(rc, 1, err, err_cap), err, err_cap,
                                        "SOCKS5: address read failed");
        rest = (size_t)alen + 2;
    } else {
        return socks5_fail(fd, BNET_ERR_PROXY, err, err_cap, "SOCKS5: invalid address type");
    }
    uint8_t skip[260];
    if (rest > sizeof(skip)) rest = sizeof(skip);
    rc = bnet_fd_read_exact(fd, skip, rest, deadline_ms, canceled, cu);
    if (rc != 0) return socks5_fail(fd, map_fd_error(rc, 1, err, err_cap), err, err_cap,
                                    "SOCKS5: bind address read failed");
    return fd;
}
