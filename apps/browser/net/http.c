/*
 * HTTP/1.1 client for Neko Browse v2.
 *
 * Features: URL parsing/resolution, GET/POST, keep-alive connection pool,
 * redirects, chunked + Content-Length + close-delimited bodies, streaming
 * decode of gzip/deflate (miniz) and br (vendored Brotli), kernel proxy
 * configuration (HTTP proxy absolute-form / CONNECT, SOCKS5), CookieJar,
 * streaming + buffered body delivery and progress/cancel callbacks.
 */
#include "http.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <pxe/sys.h>
#include <pxe/thread.h>

#include "bnet_platform.h"
#include "cache.h"
#include "cookie.h"
#include "cors.h"
#include "hsts.h"
#include "netutil.h"
#include "policy.h"
#include "proxy.h"
#include "tls.h"
#include "transport.h"

#include "miniz.h"
#include <brotli/decode.h>

/* =========================================================================
 * Small helpers
 * ========================================================================= */

static const char* default_err_text(int rc) {
    switch (rc) {
        case BNET_ERR_INVALID: return "invalid URL or request";
        case BNET_ERR_NOMEM: return "out of memory";
        case BNET_ERR_DNS: return "DNS lookup failed";
        case BNET_ERR_CONNECT: return "connection failed";
        case BNET_ERR_TIMEOUT: return "request timed out";
        case BNET_ERR_TLS: return "TLS error";
        case BNET_ERR_CERT: return "certificate verification failed";
        case BNET_ERR_PROXY: return "proxy negotiation failed";
        case BNET_ERR_HTTP: return "malformed HTTP response";
        case BNET_ERR_TOO_LARGE: return "response body too large";
        case BNET_ERR_DECODE: return "content decoding failed";
        case BNET_ERR_ABORTED: return "request aborted";
        case BNET_ERR_IO: return "connection I/O error";
        case BNET_ERR_UNSUPPORTED: return "unsupported feature";
        case BNET_ERR_BLOCKED: return "blocked by security policy";
        case BNET_ERR_CORS: return "blocked by CORS policy";
        case BNET_ERR_LIMIT: return "per-tab network limit exceeded";
        case BNET_ERR_CACHE_MISS: return "resource not in cache";
        case BNET_ERR_QUOTA: return "quota exceeded";
        default: return "network error";
    }
}

static int http_fail(bnet_request_t* req, int code, const char* msg) {
    if (req) {
        bnet_copy_error(req->error, sizeof(req->error), msg ? msg : default_err_text(code));
    }
    return code;
}

void bnet_free(void* ptr) { free(ptr); }

void bnet_request_init(bnet_request_t* req) {
    if (!req) return;
    memset(req, 0, sizeof(*req));
    req->method = BNET_METHOD_GET;
    req->follow_redirects = 1;
    req->max_redirects = BNET_DEFAULT_MAX_REDIRECTS;
    req->timeout_ms = BNET_DEFAULT_TIMEOUT_MS;
    req->content_length = -1;
    /* v3 defaults: legacy/v2 behaviour unless the caller sets the new fields. */
    req->resource_type = BNET_RT_DOCUMENT;
    req->priority = -1; /* derived from resource_type at fetch time */
    req->referrer_policy = BNET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
}

static int http_method_has_body(int method) {
    return method == BNET_METHOD_POST || method == BNET_METHOD_PUT ||
           method == BNET_METHOD_PATCH;
}

static const char* http_method_name(int method) {
    switch (method) {
        case BNET_METHOD_POST: return "POST";
        case BNET_METHOD_HEAD: return "HEAD";
        case BNET_METHOD_OPTIONS: return "OPTIONS";
        case BNET_METHOD_PUT: return "PUT";
        case BNET_METHOD_DELETE: return "DELETE";
        case BNET_METHOD_PATCH: return "PATCH";
        case BNET_METHOD_GET:
        default: return "GET";
    }
}

static int http_method_valid(int method) {
    return method >= BNET_METHOD_GET && method <= BNET_METHOD_PATCH;
}

const char* bnet_strerror(int rc) {
    switch (rc) {
        case BNET_OK: return "ok";
        case BNET_ERR_INVALID: return "invalid URL or arguments";
        case BNET_ERR_NOMEM: return "out of memory";
        case BNET_ERR_DNS: return "DNS resolution failed";
        case BNET_ERR_CONNECT: return "TCP connection failed";
        case BNET_ERR_TIMEOUT: return "timeout";
        case BNET_ERR_TLS: return "TLS handshake or record error";
        case BNET_ERR_CERT: return "certificate verification failed";
        case BNET_ERR_PROXY: return "proxy negotiation failed";
        case BNET_ERR_HTTP: return "malformed HTTP response";
        case BNET_ERR_TOO_LARGE: return "response body exceeds size cap";
        case BNET_ERR_DECODE: return "content decoding failed";
        case BNET_ERR_ABORTED: return "aborted";
        case BNET_ERR_IO: return "socket I/O error";
        case BNET_ERR_UNSUPPORTED: return "unsupported URL scheme or encoding";
        case BNET_ERR_BLOCKED: return "blocked by security policy";
        case BNET_ERR_CORS: return "blocked by CORS policy";
        case BNET_ERR_LIMIT: return "per-tab network limit exceeded";
        case BNET_ERR_CACHE_MISS: return "resource not in cache";
        case BNET_ERR_QUOTA: return "storage quota exceeded";
        default: return "unknown network error";
    }
}

static int deadline_remaining(uint64_t deadline) {
    uint64_t now = bnet_now_ms();
    if (now >= deadline) return 0;
    uint64_t rem = deadline - now;
    return rem > 0x7fffffffu ? 0x7fffffff : (int)rem;
}

/* =========================================================================
 * URL parsing / resolution
 * (v3: moved to net/url.c; old copy disabled until the legacy backend is
 *  removed after v3 acceptance)
 * ========================================================================= */
#if 0

int bnet_parse_ipv4(const char* s, uint32_t* out_ip) {
    if (!s || !out_ip) return 0;
    uint32_t parts[4];
    int idx = 0, digits = 0;
    uint32_t val = 0;
    for (const char* p = s; ; p++) {
        if (*p >= '0' && *p <= '9') {
            val = val * 10u + (uint32_t)(*p - '0');
            if (val > 255u) return 0;
            digits++;
        } else if (*p == '.' || *p == '\0') {
            if (digits == 0 || idx >= 4) return 0;
            parts[idx++] = val;
            val = 0;
            digits = 0;
            if (*p == '\0') break;
        } else {
            return 0;
        }
    }
    if (idx != 4) return 0;
    *out_ip = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    return 1;
}

static int path_normalize(const char* in, char* out, size_t cap) {
    if (cap < 2) return -1;
    size_t o = 0;
    out[o++] = '/';
    const char* p = in;
    while (*p == '/') p++;
    while (*p) {
        const char* seg = p;
        while (*p && *p != '/') p++;
        size_t sl = (size_t)(p - seg);
        const char* q = p;
        while (*q == '/') q++;
        int trailing_slash = (*p == '/') && (*q == '\0');
        if (sl == 1 && seg[0] == '.') {
            if (!*q) trailing_slash = 1;
        } else if (sl == 2 && seg[0] == '.' && seg[1] == '.') {
            if (o > 1) {
                if (out[o - 1] == '/') o--;
                while (o > 1 && out[o - 1] != '/') o--;
            }
            if (!*q) trailing_slash = 1;
        } else if (sl > 0) {
            if (out[o - 1] != '/') {
                if (o + 1 >= cap) return -1;
                out[o++] = '/';
            }
            if (o + sl >= cap) return -1;
            memcpy(out + o, seg, sl);
            o += sl;
        }
        p = q;
        if (!*p) {
            if (trailing_slash && out[o - 1] != '/') {
                if (o + 1 >= cap) return -1;
                out[o++] = '/';
            }
            break;
        }
    }
    out[o] = '\0';
    return 0;
}

int bnet_url_parse(const char* url, bnet_url_t* out) {
    if (!url || !out) return BNET_ERR_INVALID;
    memset(out, 0, sizeof(*out));
    while (*url == ' ' || *url == '\t' || *url == '\r' || *url == '\n') url++;
    const char* p = url;
    const char* colon = NULL;
    for (const char* q = p; *q; q++) {
        if (*q == ':') { colon = q; break; }
        if (*q == '/' || *q == '?' || *q == '#') break;
    }
    if (!colon) return BNET_ERR_INVALID;
    size_t sl = (size_t)(colon - p);
    if (sl == 4 && strncasecmp(p, "http", 4) == 0) {
        out->https = 0;
        out->port = 80;
        memcpy(out->scheme, "http", 5);
    } else if (sl == 5 && strncasecmp(p, "https", 5) == 0) {
        out->https = 1;
        out->port = 443;
        memcpy(out->scheme, "https", 6);
    } else {
        return BNET_ERR_UNSUPPORTED;
    }
    p = colon + 1;
    if (p[0] != '/' || p[1] != '/') return BNET_ERR_INVALID;
    p += 2;
    const char* auth_end = p;
    while (*auth_end && *auth_end != '/' && *auth_end != '?' && *auth_end != '#') auth_end++;
    if (auth_end == p) return BNET_ERR_INVALID;
    const char* host_start = p;
    for (const char* q = p; q < auth_end; q++) {
        if (*q == '@') host_start = q + 1;
    }
    if (host_start >= auth_end) return BNET_ERR_INVALID;
    if (*host_start == '[') return BNET_ERR_UNSUPPORTED; /* IPv6 unsupported by the IPv4 stack */
    const char* host_end = auth_end;
    const char* port_colon = NULL;
    for (const char* q = host_start; q < auth_end; q++) {
        if (*q == ':') port_colon = q;
    }
    if (port_colon) {
        host_end = port_colon;
        if (port_colon + 1 >= auth_end) return BNET_ERR_INVALID;
        unsigned port = 0;
        for (const char* q = port_colon + 1; q < auth_end; q++) {
            if (*q < '0' || *q > '9') return BNET_ERR_INVALID;
            port = port * 10u + (unsigned)(*q - '0');
            if (port > 65535u) return BNET_ERR_INVALID;
        }
        if (port == 0) return BNET_ERR_INVALID;
        out->port = (uint16_t)port;
    }
    size_t hl = (size_t)(host_end - host_start);
    if (hl == 0 || hl >= sizeof(out->host)) return BNET_ERR_INVALID;
    for (size_t i = 0; i < hl; i++) {
        unsigned char c = (unsigned char)host_start[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_'))
            return BNET_ERR_INVALID;
        out->host[i] = (char)c;
    }
    out->host[hl] = '\0';
    while (hl > 0 && out->host[hl - 1] == '.') out->host[--hl] = '\0';
    if (hl == 0) return BNET_ERR_INVALID;

    const char* path = auth_end;
    const char* path_end = path;
    while (*path_end && *path_end != '#') path_end++;
    if (path == path_end) {
        out->path[0] = '/';
        out->path[1] = '\0';
        return BNET_OK;
    }
    char raw[BNET_MAX_URL];
    size_t pl = (size_t)(path_end - path);
    if (*path == '?') {
        if (1 + pl >= sizeof(raw)) return BNET_ERR_INVALID;
        raw[0] = '/';
        memcpy(raw + 1, path, pl);
        raw[1 + pl] = '\0';
    } else {
        if (pl >= sizeof(raw)) return BNET_ERR_INVALID;
        memcpy(raw, path, pl);
        raw[pl] = '\0';
    }
    for (const char* q = raw; *q; q++) {
        unsigned char c = (unsigned char)*q;
        if (c <= 0x20 || c == 0x7f) return BNET_ERR_INVALID;
    }
    char* qm = strchr(raw, '?');
    size_t path_part_len = qm ? (size_t)(qm - raw) : strlen(raw);
    if (path_part_len >= BNET_MAX_URL) return BNET_ERR_INVALID;
    char pathpart[BNET_MAX_URL];
    memcpy(pathpart, raw, path_part_len);
    pathpart[path_part_len] = '\0';
    char norm[BNET_MAX_URL];
    if (path_normalize(pathpart, norm, sizeof(norm)) != 0) return BNET_ERR_INVALID;
    int n = snprintf(out->path, sizeof(out->path), "%s%s", norm, qm ? qm : "");
    if (n <= 0 || (size_t)n >= sizeof(out->path)) return BNET_ERR_INVALID;
    return BNET_OK;
}

static int url_serialize(const bnet_url_t* u, char* out, size_t cap) {
    int default_port = u->https ? 443 : 80;
    int n;
    if (u->port != default_port)
        n = snprintf(out, cap, "%s://%s:%u%s", u->scheme, u->host,
                     (unsigned)u->port, u->path);
    else
        n = snprintf(out, cap, "%s://%s%s", u->scheme, u->host, u->path);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

static int scheme_like(const char* s) {
    if (!s || !isalpha((unsigned char)s[0])) return 0;
    for (const char* p = s + 1; *p; p++) {
        if (*p == ':') return 1;
        if (!(isalnum((unsigned char)*p) || *p == '+' || *p == '-' || *p == '.'))
            return 0;
    }
    return 0;
}

int bnet_resolve_url(const char* base, const char* ref, char* out, size_t out_cap) {
    if (!base || !ref || !out || out_cap == 0) return BNET_ERR_INVALID;
    while (*ref == ' ' || *ref == '\t' || *ref == '\r' || *ref == '\n') ref++;
    char joined[BNET_MAX_URL + 512];
    if (ref[0] == '/' && ref[1] == '/') {
        bnet_url_t b;
        int rc = bnet_url_parse(base, &b);
        if (rc != BNET_OK) return rc;
        snprintf(joined, sizeof(joined), "%s:%s", b.scheme, ref);
    } else if (scheme_like(ref)) {
        int n = snprintf(joined, sizeof(joined), "%s", ref);
        if (n <= 0 || (size_t)n >= sizeof(joined)) return BNET_ERR_INVALID;
    } else {
        bnet_url_t b;
        int rc = bnet_url_parse(base, &b);
        if (rc != BNET_OK) return rc;
        char rb[BNET_MAX_URL];
        size_t rl = 0;
        for (const char* p = ref; *p && *p != '#'; p++) {
            if (rl + 1 >= sizeof(rb)) return BNET_ERR_INVALID;
            rb[rl++] = *p;
        }
        rb[rl] = '\0';
        char origin[300];
        int default_port = b.https ? 443 : 80;
        if (b.port != default_port)
            snprintf(origin, sizeof(origin), "%s://%s:%u", b.scheme, b.host, (unsigned)b.port);
        else
            snprintf(origin, sizeof(origin), "%s://%s", b.scheme, b.host);
        if (rb[0] == '\0') {
            snprintf(joined, sizeof(joined), "%s%s", origin, b.path);
        } else if (rb[0] == '/') {
            snprintf(joined, sizeof(joined), "%s%s", origin, rb);
        } else if (rb[0] == '?') {
            char bp[BNET_MAX_URL];
            snprintf(bp, sizeof(bp), "%s", b.path);
            char* q = strchr(bp, '?');
            if (q) *q = '\0';
            snprintf(joined, sizeof(joined), "%s%s%s", origin, bp, rb);
        } else {
            char bp[BNET_MAX_URL];
            snprintf(bp, sizeof(bp), "%s", b.path);
            char* q = strchr(bp, '?');
            if (q) *q = '\0';
            char* last = strrchr(bp, '/');
            if (last) last[1] = '\0';
            else snprintf(bp, sizeof(bp), "/");
            snprintf(joined, sizeof(joined), "%s%s%s", origin, bp, rb);
        }
    }
    bnet_url_t u;
    int rc = bnet_url_parse(joined, &u);
    if (rc != BNET_OK) return rc;
    if (url_serialize(&u, out, out_cap) != 0) return BNET_ERR_INVALID;
    return BNET_OK;
}

#endif /* 0: URL helpers moved to net/url.c */

/* =========================================================================
 * String builder
 * ========================================================================= */

typedef struct {
    char* p;
    size_t len;
    size_t cap;
    int oom;
} sb_t;

static int sb_reserve(sb_t* sb, size_t extra) {
    if (sb->oom) return -1;
    if (extra > (size_t)-1 - sb->len - 1) { sb->oom = 1; return -1; }
    size_t need = sb->len + extra + 1;
    if (need <= sb->cap) return 0;
    size_t cap = sb->cap ? sb->cap : 512;
    while (cap < need) {
        if (cap > (1u << 20)) { sb->oom = 1; return -1; }
        cap *= 2;
    }
    char* np = (char*)realloc(sb->p, cap);
    if (!np) { sb->oom = 1; return -1; }
    sb->p = np;
    sb->cap = cap;
    return 0;
}

static void sb_append_n(sb_t* sb, const char* s, size_t n) {
    if (sb_reserve(sb, n) != 0) return;
    if (n) memcpy(sb->p + sb->len, s, n);
    sb->len += n;
    sb->p[sb->len] = '\0';
}

static void sb_append(sb_t* sb, const char* s) {
    sb_append_n(sb, s, strlen(s));
}

static void sb_printf(sb_t* sb, const char* fmt, ...) {
    char tmp[768];
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) {
        if ((size_t)n < sizeof(tmp)) {
            sb_append_n(sb, tmp, (size_t)n);
        } else {
            char* big = (char*)malloc((size_t)n + 1u);
            if (!big) {
                sb->oom = 1;
            } else {
                int m = vsnprintf(big, (size_t)n + 1u, fmt, ap2);
                if (m > 0) sb_append_n(sb, big, (size_t)m);
                free(big);
            }
        }
    }
    va_end(ap2);
}

/* =========================================================================
 * Connection stream abstraction
 * ========================================================================= */

typedef struct {
    int fd;
    bnet_tls_t* tls;
    int is_tls;
} net_stream_t;

static void stream_close(net_stream_t* s) {
    if (!s) return;
    if (s->tls) {
        bnet_tls_close(s->tls);
        s->tls = NULL;
        s->fd = -1;
    } else if (s->fd >= 0) {
        pxe_sock_close(s->fd);
        s->fd = -1;
    }
    s->is_tls = 0;
}

static int stream_write(net_stream_t* s, const void* data, size_t len, uint64_t deadline,
                        bnet_request_t* req) {
    if (len == 0) return BNET_OK;
    if (bnet_is_canceled(req->is_canceled, req->cancel_user)) return BNET_ERR_ABORTED;
    if (s->is_tls && s->tls) {
        int rem = deadline_remaining(deadline);
        if (rem <= 0) return BNET_ERR_TIMEOUT;
        bnet_tls_set_cancel(s->tls, req->is_canceled, req->cancel_user);
        int rc = bnet_tls_write(s->tls, data, len, rem);
        if (rc == (int)len) return BNET_OK;
        if (rc == BNET_TLS_ERR_TIMEOUT) return BNET_ERR_TIMEOUT;
        if (rc == BNET_TLS_ERR_ABORTED) return BNET_ERR_ABORTED;
        return BNET_ERR_IO;
    }
    int rc = bnet_fd_write_all(s->fd, data, len, deadline, req->is_canceled, req->cancel_user);
    if (rc == 0) return BNET_OK;
    if (rc == -1) return BNET_ERR_TIMEOUT;
    if (rc == -2) return BNET_ERR_ABORTED;
    return BNET_ERR_IO;
}

/* Returns >0 bytes read, 0 EOF, or negative BNET_ERR_*. */
static int stream_read(net_stream_t* s, void* buf, size_t cap, uint64_t deadline,
                       bnet_request_t* req) {
    if (cap == 0) return 0;
    if (bnet_is_canceled(req->is_canceled, req->cancel_user)) return BNET_ERR_ABORTED;
    if (s->is_tls && s->tls) {
        int rem = deadline_remaining(deadline);
        if (rem <= 0) return BNET_ERR_TIMEOUT;
        bnet_tls_set_cancel(s->tls, req->is_canceled, req->cancel_user);
        int rc = bnet_tls_read(s->tls, buf, cap, rem);
        if (rc >= 0) return rc;
        if (rc == BNET_TLS_ERR_TIMEOUT) return BNET_ERR_TIMEOUT;
        if (rc == BNET_TLS_ERR_ABORTED) return BNET_ERR_ABORTED;
        return BNET_ERR_IO;
    }
    int rc = bnet_fd_read_some(s->fd, buf, cap, deadline, req->is_canceled, req->cancel_user);
    if (rc > 0) return rc;
    if (rc == 0) return 0;
    if (rc == -1) return BNET_ERR_TIMEOUT;
    if (rc == -2) return BNET_ERR_ABORTED;
    return BNET_ERR_IO;
}

static int http_connect(const bnet_url_t* u, const bnet_proxy_t* proxy, bnet_request_t* req,
                        uint64_t deadline, net_stream_t* out, char* err, size_t errcap) {
    memset(out, 0, sizeof(*out));
    out->fd = -1;
    int fd = -1;
    if (proxy->type == BNET_PROXY_HTTP && !u->https) {
        fd = bnet_tcp_connect(proxy->host, proxy->port, deadline, req->is_canceled,
                              req->cancel_user, err, errcap);
        if (fd < 0) return fd;
        out->fd = fd;
        out->is_tls = 0;
        return BNET_OK;
    }
    if (proxy->type == BNET_PROXY_HTTP) {
        fd = bnet_proxy_http_tunnel_open(proxy, u->host, u->port, deadline, req->is_canceled,
                                         req->cancel_user, err, errcap);
    } else if (proxy->type == BNET_PROXY_SOCKS5) {
        fd = bnet_proxy_socks5_open(proxy, u->host, u->port, deadline, req->is_canceled,
                                    req->cancel_user, err, errcap);
    } else {
        fd = bnet_tcp_connect(u->host, u->port, deadline, req->is_canceled, req->cancel_user,
                              err, errcap);
    }
    if (fd < 0) return fd;
    if (!u->https) {
        out->fd = fd;
        out->is_tls = 0;
        return BNET_OK;
    }
    int rem = deadline_remaining(deadline);
    if (rem <= 0) {
        pxe_sock_close(fd);
        bnet_copy_error(err, errcap, "TLS handshake timed out");
        return BNET_ERR_TIMEOUT;
    }
    bnet_tls_error_t terr;
    memset(&terr, 0, sizeof(terr));
    unsigned tflags = req->allow_insecure ? BNET_TLS_ALLOW_INVALID_CERT : 0u;
    bnet_tls_t* tls = bnet_tls_wrap(fd, u->host, rem, tflags, &terr);
    if (!tls) {
        if (terr.code == BNET_TLS_ERR_CERT || terr.code == BNET_TLS_ERR_NO_ROOTS) {
            req->cert_warning = 1;
            bnet_copy_error(req->cert_warning_text, sizeof(req->cert_warning_text),
                            terr.message[0] ? terr.message : "certificate verification failed");
            if (err && errcap)
                snprintf(err, errcap, "certificate verification failed: %s", req->cert_warning_text);
            return BNET_ERR_CERT;
        }
        if (terr.code == BNET_TLS_ERR_TIMEOUT) {
            bnet_copy_error(err, errcap, "TLS handshake timed out");
            return BNET_ERR_TIMEOUT;
        }
        if (terr.code == BNET_TLS_ERR_NOMEM) {
            bnet_copy_error(err, errcap, "out of memory during TLS handshake");
            return BNET_ERR_NOMEM;
        }
        if (err && errcap)
            snprintf(err, errcap, "TLS handshake failed: %s",
                     terr.message[0] ? terr.message : "unknown error");
        return BNET_ERR_TLS;
    }
    if (terr.cert_warning) {
        req->cert_warning = 1;
        bnet_copy_error(req->cert_warning_text, sizeof(req->cert_warning_text),
                        terr.message[0] ? terr.message : "certificate not verified");
    }
    out->tls = tls;
    out->fd = bnet_tls_fd(tls);
    out->is_tls = 1;
    return BNET_OK;
}

/* =========================================================================
 * Keep-alive connection pool
 * ========================================================================= */

#define HTTP_POOL_SLOTS 4
#define HTTP_POOL_IDLE_MS 30000

typedef struct {
    char key[420];
    net_stream_t stream;
    uint64_t idle_since;
} http_pool_slot_t;

static http_pool_slot_t g_http_pool[HTTP_POOL_SLOTS];
static pxe_mutex_t g_http_pool_lock = PXE_MUTEX_INIT;

static void http_make_pool_key(const bnet_url_t* u, const bnet_proxy_t* proxy,
                               char* out, size_t cap) {
    snprintf(out, cap, "%s|%u|%d|%d|%s|%u", u->host, (unsigned)u->port,
             u->https ? 1 : 0, proxy->type, proxy->host, (unsigned)proxy->port);
}

static int pool_get(const char* key, net_stream_t* out) {
    memset(out, 0, sizeof(*out));
    out->fd = -1;
    int found = 0;
    pxe_mutex_lock(&g_http_pool_lock);
    uint64_t now = bnet_now_ms();
    for (int i = 0; i < HTTP_POOL_SLOTS; i++) {
        if (g_http_pool[i].key[0] == '\0') continue;
        if (now - g_http_pool[i].idle_since > HTTP_POOL_IDLE_MS) {
            stream_close(&g_http_pool[i].stream);
            g_http_pool[i].key[0] = '\0';
            continue;
        }
        if (strcmp(g_http_pool[i].key, key) == 0) {
            *out = g_http_pool[i].stream;
            g_http_pool[i].key[0] = '\0';
            found = 1;
            break;
        }
    }
    pxe_mutex_unlock(&g_http_pool_lock);
    return found;
}

static void pool_put(const char* key, net_stream_t* stream) {
    pxe_mutex_lock(&g_http_pool_lock);
    int slot = -1;
    for (int i = 0; i < HTTP_POOL_SLOTS; i++) {
        if (g_http_pool[i].key[0] == '\0') {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < HTTP_POOL_SLOTS; i++) {
            if (g_http_pool[i].idle_since < g_http_pool[slot].idle_since) slot = i;
        }
        stream_close(&g_http_pool[slot].stream);
    }
    snprintf(g_http_pool[slot].key, sizeof(g_http_pool[slot].key), "%s", key);
    g_http_pool[slot].stream = *stream;
    g_http_pool[slot].idle_since = bnet_now_ms();
    stream->fd = -1;
    stream->tls = NULL;
    stream->is_tls = 0;
    pxe_mutex_unlock(&g_http_pool_lock);
}

/* =========================================================================
 * HTTP reader + headers
 * ========================================================================= */

typedef struct {
    net_stream_t* s;
    bnet_request_t* req;
    uint64_t deadline;
    size_t pos;
    size_t len;
    int eof;
    uint8_t buf[8192];
} http_reader_t;

/* Returns 1 when data is available, 0 on EOF, negative BNET_ERR_* on error. */
static int reader_more(http_reader_t* r) {
    if (r->pos < r->len) return 1;
    r->pos = 0;
    r->len = 0;
    if (r->eof) return 0;
    int rc = stream_read(r->s, r->buf, sizeof(r->buf), r->deadline, r->req);
    if (rc > 0) {
        r->len = (size_t)rc;
        return 1;
    }
    if (rc == 0) {
        r->eof = 1;
        return 0;
    }
    return rc;
}

static int reader_getc(http_reader_t* r, uint8_t* out) {
    if (r->pos >= r->len) {
        int m = reader_more(r);
        if (m <= 0) return m;
    }
    *out = r->buf[r->pos++];
    return 1;
}

/* Returns bytes read (1..n), 0 on EOF, negative BNET_ERR_*. */
static int reader_read(http_reader_t* r, void* dst, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    size_t got = 0;
    while (got < n) {
        if (r->pos >= r->len) {
            int m = reader_more(r);
            if (m <= 0) return got > 0 ? (int)got : m;
        }
        size_t avail = r->len - r->pos;
        size_t take = n - got < avail ? n - got : avail;
        memcpy(d + got, r->buf + r->pos, take);
        r->pos += take;
        got += take;
    }
    return (int)got;
}

/* Reads a CRLF/LF terminated line (without the terminator) for chunk sizes
 * and trailers. Returns length >= 0, or negative BNET_ERR_* (BNET_ERR_HTTP on
 * EOF / oversized line). */
static int reader_getline(http_reader_t* r, char* line, size_t cap) {
    size_t n = 0;
    for (;;) {
        uint8_t c = 0;
        int rc = reader_getc(r, &c);
        if (rc <= 0) return rc < 0 ? rc : BNET_ERR_HTTP;
        if (c == '\n') break;
        if (n + 1 >= cap) return BNET_ERR_HTTP;
        line[n++] = (char)c;
    }
    if (n > 0 && line[n - 1] == '\r') n--;
    line[n] = '\0';
    return (int)n;
}

static int header_has_token(const char* val, const char* token) {
    size_t tl = strlen(token);
    const char* p = val;
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        const char* s = p;
        while (*p && *p != ',') p++;
        size_t n = (size_t)(p - s);
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
        if (n == tl && strncasecmp(s, token, tl) == 0) return 1;
    }
    return 0;
}

/* 0 = identity, 1 = gzip, 2 = deflate, 3 = br, -1 = unsupported/complex. */
static int parse_content_encoding(const char* val) {
    int kind = 0, count = 0;
    const char* p = val;
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        const char* s = p;
        while (*p && *p != ',') p++;
        size_t n = (size_t)(p - s);
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) n--;
        if (n == 0) continue;
        if (n == 8 && strncasecmp(s, "identity", 8) == 0) continue;
        int k;
        if (n == 4 && strncasecmp(s, "gzip", 4) == 0) k = 1;
        else if (n == 6 && strncasecmp(s, "x-gzip", 6) == 0) k = 1;
        else if (n == 7 && strncasecmp(s, "deflate", 7) == 0) k = 2;
        else if (n == 2 && strncasecmp(s, "br", 2) == 0) k = 3;
        else return -1;
        count++;
        if (count > 1) return -1;
        kind = k;
    }
    return kind;
}

typedef struct {
    int status;
    int http11;
    int64_t content_length; /* -1 = absent for final response bodies */
    int64_t header_content_length; /* Content-Length header value or -1 */
    int chunked;
    int conn_close;
    int conn_keepalive;
    int encoding;           /* 0 identity, 1 gzip, 2 deflate, 3 br, -1 unsupported */
    char location[BNET_MAX_URL];
    int has_location;
    char content_type[128];
    /* v3 response headers used by cache, HSTS, CORS and referrer policy. */
    char cache_control[1024];
    char etag[256];
    char last_modified[128];
    char expires[128];
    char date[128];
    char pragma[64];
    char strict_transport_security[256];
    char acao[256];
    char acac[16];
    char acam[256];
    char acah[512];
    char referrer_policy[64];
} http_headers_t;

static void hdr_append(char* dst, size_t cap, const char* val) {
    size_t used = strlen(dst);
    if (used + 1 >= cap) return;
    int n = snprintf(dst + used, cap - used, "%s%s", used ? ", " : "", val ? val : "");
    (void)n;
}

static int http_parse_header_block(char* buf, size_t len, const char* url,
                                   bnet_cookiejar_t* jar, http_headers_t* h) {
    memset(h, 0, sizeof(*h));
    h->content_length = -1;
    h->header_content_length = -1;
    h->encoding = 0;
    char* p = buf;
    char* end = buf + len;
    char* line = p;
    char* nl = (char*)memchr(p, '\n', (size_t)(end - p));
    if (!nl) return BNET_ERR_HTTP;
    *nl = '\0';
    p = nl + 1;
    size_t ll = strlen(line);
    if (ll > 0 && line[ll - 1] == '\r') line[ll - 1] = '\0';
    if (strncmp(line, "HTTP/", 5) != 0) return BNET_ERR_HTTP;
    char* sp = strchr(line, ' ');
    if (!sp) return BNET_ERR_HTTP;
    int status = atoi(sp + 1);
    if (status < 100 || status > 599) return BNET_ERR_HTTP;
    h->status = status;
    h->http11 = !(line[5] == '1' && line[6] == '.' && line[7] == '0');
    while (p < end) {
        line = p;
        nl = (char*)memchr(p, '\n', (size_t)(end - p));
        if (nl) {
            *nl = '\0';
            p = nl + 1;
        } else {
            p = end;
        }
        ll = strlen(line);
        if (ll > 0 && line[ll - 1] == '\r') line[--ll] = '\0';
        if (ll == 0) break;
        if (line[0] == ' ' || line[0] == '\t') continue; /* obs-fold */
        char* colon = strchr(line, ':');
        if (!colon) continue;
        *colon = '\0';
        char* name = line;
        char* val = colon + 1;
        while (*val == ' ' || *val == '\t') val++;
        size_t vl = strlen(val);
        while (vl > 0 && (val[vl - 1] == ' ' || val[vl - 1] == '\t')) val[--vl] = '\0';
        if (strcasecmp(name, "Content-Length") == 0) {
            char* ep = NULL;
            long long cl = strtoll(val, &ep, 10);
            if (!ep || ep == val || cl < 0) return BNET_ERR_HTTP;
            while (*ep == ' ' || *ep == '\t') ep++;
            if (*ep != '\0') return BNET_ERR_HTTP;
            if (h->content_length >= 0 && h->content_length != (int64_t)cl) return BNET_ERR_HTTP;
            h->content_length = (int64_t)cl;
            h->header_content_length = (int64_t)cl;
        } else if (strcasecmp(name, "Transfer-Encoding") == 0) {
            if (header_has_token(val, "chunked")) h->chunked = 1;
        } else if (strcasecmp(name, "Connection") == 0) {
            if (header_has_token(val, "close")) h->conn_close = 1;
            if (header_has_token(val, "keep-alive")) h->conn_keepalive = 1;
        } else if (strcasecmp(name, "Content-Type") == 0) {
            snprintf(h->content_type, sizeof(h->content_type), "%s", val);
        } else if (strcasecmp(name, "Location") == 0) {
            if (strlen(val) < sizeof(h->location)) {
                snprintf(h->location, sizeof(h->location), "%s", val);
                h->has_location = 1;
            }
        } else if (strcasecmp(name, "Set-Cookie") == 0) {
            if (jar) (void)bnet_cookie_store_header(jar, url, val);
        } else if (strcasecmp(name, "Content-Encoding") == 0) {
            int enc = parse_content_encoding(val);
            h->encoding = enc;
        } else if (strcasecmp(name, "Cache-Control") == 0) {
            hdr_append(h->cache_control, sizeof(h->cache_control), val);
        } else if (strcasecmp(name, "ETag") == 0) {
            snprintf(h->etag, sizeof(h->etag), "%s", val);
        } else if (strcasecmp(name, "Last-Modified") == 0) {
            snprintf(h->last_modified, sizeof(h->last_modified), "%s", val);
        } else if (strcasecmp(name, "Expires") == 0) {
            snprintf(h->expires, sizeof(h->expires), "%s", val);
        } else if (strcasecmp(name, "Date") == 0) {
            snprintf(h->date, sizeof(h->date), "%s", val);
        } else if (strcasecmp(name, "Pragma") == 0) {
            snprintf(h->pragma, sizeof(h->pragma), "%s", val);
        } else if (strcasecmp(name, "Strict-Transport-Security") == 0) {
            snprintf(h->strict_transport_security, sizeof(h->strict_transport_security), "%s", val);
        } else if (strcasecmp(name, "Access-Control-Allow-Origin") == 0) {
            snprintf(h->acao, sizeof(h->acao), "%s", val);
        } else if (strcasecmp(name, "Access-Control-Allow-Credentials") == 0) {
            snprintf(h->acac, sizeof(h->acac), "%s", val);
        } else if (strcasecmp(name, "Access-Control-Allow-Methods") == 0) {
            snprintf(h->acam, sizeof(h->acam), "%s", val);
        } else if (strcasecmp(name, "Access-Control-Allow-Headers") == 0) {
            snprintf(h->acah, sizeof(h->acah), "%s", val);
        } else if (strcasecmp(name, "Referrer-Policy") == 0) {
            snprintf(h->referrer_policy, sizeof(h->referrer_policy), "%s", val);
        }
    }
    return BNET_OK;
}

/* Reads one header block (up to and including the empty line) byte-wise so
 * body bytes stay buffered in the reader. Returns BNET_OK; *empty_eof is set
 * when EOF was seen before any byte of the response. */
static int http_read_header_block(http_reader_t* r, char** pbuf, size_t* pcap,
                                  size_t* out_len, int* empty_eof) {
    *empty_eof = 0;
    *out_len = 0;
    if (!*pbuf) {
        *pbuf = (char*)malloc(2048);
        if (!*pbuf) return BNET_ERR_NOMEM;
        *pcap = 2048;
    }
    size_t len = 0;
    for (;;) {
        if (len + 1 >= *pcap) {
            if (*pcap >= 65536u) return BNET_ERR_HTTP;
            size_t ncap = *pcap * 2;
            char* nb = (char*)realloc(*pbuf, ncap);
            if (!nb) return BNET_ERR_NOMEM;
            *pbuf = nb;
            *pcap = ncap;
        }
        uint8_t c = 0;
        int rc = reader_getc(r, &c);
        if (rc == 0) {
            if (len == 0) {
                *empty_eof = 1;
                return BNET_OK;
            }
            return BNET_ERR_HTTP;
        }
        if (rc < 0) return rc;
        (*pbuf)[len++] = (char)c;
        if (len >= 4 && memcmp(*pbuf + len - 4, "\r\n\r\n", 4) == 0) {
            (*pbuf)[len] = '\0';
            *out_len = len;
            return BNET_OK;
        }
        if (len >= 2 && memcmp(*pbuf + len - 2, "\n\n", 2) == 0) {
            (*pbuf)[len] = '\0';
            *out_len = len;
            return BNET_OK;
        }
    }
}

/* =========================================================================
 * Body streaming + content decoding
 * ========================================================================= */

typedef struct {
    bnet_request_t* req;
    uint8_t* body;
    size_t body_len;
    size_t body_cap;
    int buffering;
    int64_t total;
    int failed;
    int err_code;
    char err_msg[BNET_MAX_ERROR];
    uint64_t received;
} body_ctx_t;

static void body_fail(body_ctx_t* bc, int code, const char* msg) {
    if (!bc || bc->failed) return;
    bc->failed = 1;
    bc->err_code = code;
    bnet_copy_error(bc->err_msg, sizeof(bc->err_msg), msg ? msg : default_err_text(code));
}

static int body_emit(body_ctx_t* bc, const uint8_t* data, size_t len) {
    if (bc->failed) return -1;
    if (len == 0) return 0;
    if (bc->buffering) {
        size_t limit = bc->req->max_body_bytes ? (size_t)bc->req->max_body_bytes
                                               : (size_t)BNET_MAX_BODY_BYTES;
        if (limit > 256u * 1024u * 1024u) limit = 256u * 1024u * 1024u;
        if (bc->body_len + len > limit) {
            body_fail(bc, BNET_ERR_TOO_LARGE, "response body exceeds the buffered body limit");
            return -1;
        }
        if (bc->body_len + len > bc->body_cap) {
            size_t ncap = bc->body_cap ? bc->body_cap * 2 : 8192;
            while (ncap < bc->body_len + len) ncap *= 2;
            if (ncap > limit) ncap = limit;
            uint8_t* nb = (uint8_t*)realloc(bc->body, ncap);
            if (!nb) {
                body_fail(bc, BNET_ERR_NOMEM, "out of memory while buffering response body");
                return -1;
            }
            bc->body = nb;
            bc->body_cap = ncap;
        }
        memcpy(bc->body + bc->body_len, data, len);
        bc->body_len += len;
    }
    bc->received += len;
    if (bc->req->stream && bc->req->stream(bc->req->stream_user, data, len) != 0) {
        body_fail(bc, BNET_ERR_ABORTED, "transfer aborted by stream callback");
        return -1;
    }
    if (bc->req->progress)
        bc->req->progress(bc->req->progress_user, bc->received, bc->total);
    return 0;
}

typedef struct {
    int kind; /* 0 identity, 1 gzip, 2 deflate, 3 brotli */
    tinfl_decompressor tinfl;
    uint32_t tinfl_flags;
    int tinfl_started;
    int tinfl_done;
    uint8_t dict[32768];
    size_t dict_ofs;
    int stage;
    uint8_t hdr[10];
    size_t hdr_have;
    uint8_t extra_len[2];
    size_t extra_len_have;
    size_t extra_left;
    uint8_t gz_flags;
    size_t trailer_have;
    uint8_t trailer[8];
    BrotliDecoderState* br;
    int br_done;
} decoder_t;

static void decoder_start_deflate(decoder_t* d) {
    tinfl_init(&d->tinfl);
    d->tinfl_started = 1;
    d->tinfl_done = 0;
    d->tinfl_flags = 0;
}

static void gzip_next_optional(decoder_t* d) {
    uint8_t* fl = &d->gz_flags;
    if (*fl & 0x04) {
        *fl &= (uint8_t)~0x04;
        d->stage = 1;
        d->extra_len_have = 0;
        return;
    }
    if (*fl & 0x08) {
        *fl &= (uint8_t)~0x08;
        d->stage = 3;
        return;
    }
    if (*fl & 0x10) {
        *fl &= (uint8_t)~0x10;
        d->stage = 4;
        return;
    }
    if (*fl & 0x02) {
        *fl &= (uint8_t)~0x02;
        d->stage = 5;
        d->hdr_have = 0;
        return;
    }
    d->stage = 6;
    decoder_start_deflate(d);
}

static int decoder_init(decoder_t* d, int kind) {
    memset(d, 0, sizeof(*d));
    d->kind = kind;
    if (kind == 1) {
        d->stage = 0;
    } else if (kind == 2) {
        d->stage = 0;
        d->hdr_have = 0;
    } else if (kind == 3) {
        d->br = BrotliDecoderCreateInstance(NULL, NULL, NULL);
        if (!d->br) return -1;
    }
    return 0;
}

static void decoder_free(decoder_t* d) {
    if (!d) return;
    if (d->br) {
        BrotliDecoderDestroyInstance(d->br);
        d->br = NULL;
    }
}

static int tinfl_pump(decoder_t* d, body_ctx_t* bc, const uint8_t* in, size_t len,
                      int more_input, size_t* consumed) {
    size_t off = 0;
    for (;;) {
        size_t in_bytes = len - off;
        size_t start = d->dict_ofs;
        size_t out_bytes = sizeof(d->dict) - start;
        uint32_t flags = d->tinfl_flags;
        if (more_input) flags |= TINFL_FLAG_HAS_MORE_INPUT;
        tinfl_status st = tinfl_decompress(&d->tinfl, in + off, &in_bytes, d->dict,
                                           d->dict + start, &out_bytes, flags);
        off += in_bytes;
        if (out_bytes > 0) {
            d->dict_ofs = (start + out_bytes) & (sizeof(d->dict) - 1);
            if (body_emit(bc, d->dict + start, out_bytes) != 0) {
                *consumed = off;
                return -1;
            }
        }
        if (st == TINFL_STATUS_DONE) {
            d->tinfl_done = 1;
            break;
        }
        if (st < 0) {
            body_fail(bc, BNET_ERR_DECODE, "compressed response stream is corrupted");
            *consumed = off;
            return -1;
        }
        if (st == TINFL_STATUS_HAS_MORE_OUTPUT) continue;
        break; /* NEEDS_MORE_INPUT */
    }
    *consumed = off;
    return 0;
}

static int gzip_pump(decoder_t* d, body_ctx_t* bc, const uint8_t* in, size_t len) {
    size_t off = 0;
    while (off < len) {
        if (d->stage == 0) {
            size_t take = 10 - d->hdr_have;
            if (take > len - off) take = len - off;
            memcpy(d->hdr + d->hdr_have, in + off, take);
            d->hdr_have += take;
            off += take;
            if (d->hdr_have < 10) break;
            if (d->hdr[0] != 0x1f || d->hdr[1] != 0x8b || d->hdr[2] != 8 ||
                (d->hdr[3] & 0xE0) != 0) {
                body_fail(bc, BNET_ERR_DECODE, "invalid gzip header");
                return -1;
            }
            d->gz_flags = d->hdr[3];
            gzip_next_optional(d);
        } else if (d->stage == 1) {
            size_t take = 2 - d->extra_len_have;
            if (take > len - off) take = len - off;
            memcpy(d->extra_len + d->extra_len_have, in + off, take);
            d->extra_len_have += take;
            off += take;
            if (d->extra_len_have < 2) break;
            d->extra_left = (size_t)d->extra_len[0] | ((size_t)d->extra_len[1] << 8);
            d->stage = 2;
        } else if (d->stage == 2) {
            size_t take = len - off;
            if (take > d->extra_left) take = d->extra_left;
            off += take;
            d->extra_left -= take;
            if (d->extra_left == 0) gzip_next_optional(d);
        } else if (d->stage == 3 || d->stage == 4) {
            const uint8_t* nul = (const uint8_t*)memchr(in + off, 0, len - off);
            if (!nul) {
                off = len;
                break;
            }
            off = (size_t)(nul - in) + 1;
            gzip_next_optional(d);
        } else if (d->stage == 5) {
            size_t take = 2 - d->hdr_have;
            if (take > len - off) take = len - off;
            memcpy(d->hdr + d->hdr_have, in + off, take);
            d->hdr_have += take;
            off += take;
            if (d->hdr_have < 2) break;
            gzip_next_optional(d);
        } else if (d->stage == 6) {
            size_t consumed = 0;
            int rc = tinfl_pump(d, bc, in + off, len - off, 1, &consumed);
            off += consumed;
            if (rc != 0) return -1;
            if (d->tinfl_done) {
                d->stage = 7;
                d->trailer_have = 0;
                continue;
            }
            if (consumed == 0) break;
        } else if (d->stage == 7) {
            size_t take = 8 - d->trailer_have;
            if (take > len - off) take = len - off;
            memcpy(d->trailer + d->trailer_have, in + off, take);
            d->trailer_have += take;
            off += take;
            if (d->trailer_have < 8) break;
            d->stage = 8;
        } else {
            off = len;
            break;
        }
    }
    return 0;
}

static int deflate_pump(decoder_t* d, body_ctx_t* bc, const uint8_t* in, size_t len) {
    size_t off = 0;
    if (!d->tinfl_started) {
        size_t take = 2 - d->hdr_have;
        if (take > len) take = len;
        memcpy(d->hdr + d->hdr_have, in, take);
        d->hdr_have += take;
        off += take;
        if (d->hdr_have < 2) return 0;
        int zlib = ((d->hdr[0] & 0x0F) == 8) && ((d->hdr[0] >> 4) <= 7) &&
                   ((((unsigned)d->hdr[0] << 8) | d->hdr[1]) % 31 == 0);
        decoder_start_deflate(d);
        d->tinfl_flags = zlib ? TINFL_FLAG_PARSE_ZLIB_HEADER : 0;
        size_t consumed = 0;
        if (tinfl_pump(d, bc, d->hdr, d->hdr_have, 1, &consumed) != 0) return -1;
        if (d->tinfl_done) return 0;
    }
    if (off < len) {
        size_t consumed = 0;
        if (tinfl_pump(d, bc, in + off, len - off, 1, &consumed) != 0) return -1;
    }
    return 0;
}

static int brotli_pump(decoder_t* d, body_ctx_t* bc, const uint8_t* in, size_t len, int finish) {
    if (!d->br) {
        body_fail(bc, BNET_ERR_DECODE, "brotli decoder unavailable");
        return -1;
    }
    uint8_t out[8192];
    size_t avail_in = len;
    const uint8_t* next_in = in;
    for (;;) {
        uint8_t* next_out = out;
        size_t avail_out = sizeof(out);
        size_t total_out = 0;
        BrotliDecoderResult r = BrotliDecoderDecompressStream(d->br, &avail_in, &next_in,
                                                             &avail_out, &next_out, &total_out);
        size_t produced = sizeof(out) - avail_out;
        if (produced > 0 && body_emit(bc, out, produced) != 0) return -1;
        if (r == BROTLI_DECODER_RESULT_SUCCESS) {
            d->br_done = 1;
            return 0;
        }
        if (r == BROTLI_DECODER_RESULT_ERROR) {
            body_fail(bc, BNET_ERR_DECODE, "invalid brotli response stream");
            return -1;
        }
        if (r == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT) continue;
        /* NEEDS_MORE_INPUT */
        if (finish) {
            body_fail(bc, BNET_ERR_DECODE, "truncated brotli response stream");
            return -1;
        }
        return 0;
    }
}

static int decoder_feed(decoder_t* d, body_ctx_t* bc, const uint8_t* in, size_t len) {
    if (len == 0) return 0;
    if (d->kind == 0) return body_emit(bc, in, len);
    if (d->kind == 1) return gzip_pump(d, bc, in, len);
    if (d->kind == 2) return deflate_pump(d, bc, in, len);
    return brotli_pump(d, bc, in, len, 0);
}

static int decoder_finish(decoder_t* d, body_ctx_t* bc) {
    static const uint8_t empty[1] = { 0 };
    if (d->kind == 0) return 0;
    if (d->kind == 1) {
        if (d->stage < 6) {
            body_fail(bc, BNET_ERR_DECODE, "truncated gzip header");
            return -1;
        }
        if (d->stage == 6 && !d->tinfl_done) {
            size_t consumed = 0;
            if (tinfl_pump(d, bc, empty, 0, 0, &consumed) != 0) return -1;
            if (d->tinfl_done) {
                d->stage = 7;
                d->trailer_have = 0;
            }
        }
        if (d->stage == 7 && d->trailer_have >= 8) d->stage = 8;
        if (d->stage != 8) {
            body_fail(bc, BNET_ERR_DECODE, "truncated gzip response stream");
            return -1;
        }
        return 0;
    }
    if (d->kind == 2) {
        if (!d->tinfl_started) {
            body_fail(bc, BNET_ERR_DECODE, "truncated deflate response stream");
            return -1;
        }
        if (!d->tinfl_done) {
            size_t consumed = 0;
            if (tinfl_pump(d, bc, empty, 0, 0, &consumed) != 0) return -1;
        }
        if (!d->tinfl_done) {
            body_fail(bc, BNET_ERR_DECODE, "truncated deflate response stream");
            return -1;
        }
        return 0;
    }
    if (d->kind == 3) {
        if (d->br_done) return 0;
        return brotli_pump(d, bc, empty, 0, 1);
    }
    return 0;
}

/* =========================================================================
 * Request / response transaction
 * ========================================================================= */

typedef struct {
    net_stream_t stream;
    http_reader_t reader;
    http_headers_t hdr;
    int keep_alive;
    int from_pool;
} http_txn_t;

/* Builds the complete request header block WITHOUT the request line, any
 * Proxy-Authorization (the legacy transport adds that itself) and without the
 * terminating empty line. Shared by the legacy HTTP/1.1 transport and the
 * transport_ops_t backend seam (curl) so both send identical browser-layer
 * headers (Host, UA, Accept*, Cookie, Origin, Referer, conditional headers,
 * Content-Type/Length, extra headers). */
static int http_build_header_lines(const bnet_url_t* u, const char* url,
                                   const bnet_request_t* req, int method, size_t body_len,
                                   bnet_cookiejar_t* jar, sb_t* sb) {
    char hostport[300];
    int default_port = u->https ? 443 : 80;
    if (u->port != default_port)
        snprintf(hostport, sizeof(hostport), "%s:%u", u->host, (unsigned)u->port);
    else
        snprintf(hostport, sizeof(hostport), "%s", u->host);
    sb_printf(sb, "Host: %s\r\n", hostport);
    sb_printf(sb, "User-Agent: %s\r\n", bnet_user_agent());
    sb_printf(sb, "Accept: %s\r\n", bnet_accept_for_resource(req->resource_type));
    sb_append(sb, "Accept-Encoding: gzip, deflate, br\r\n");
    sb_printf(sb, "Accept-Language: %s\r\n", bnet_accept_language());
    sb_append(sb, "Connection: keep-alive\r\n");
    if (jar) {
        bnet_cookie_ctx_t cctx;
        memset(&cctx, 0, sizeof(cctx));
        cctx.top_level_url = req->initiator_url;
        cctx.is_navigation = req->is_navigation;
        cctx.is_http_api = (req->cors_mode == BNET_CORS_MODE_CORS);
        cctx.is_form_post = req->is_navigation && http_method_has_body(method);
        char* ck = NULL;
        if (bnet_cookie_build_header_alloc(jar, url, &cctx, &ck) > 0 && ck)
            sb_printf(sb, "Cookie: %s\r\n", ck);
        free(ck);
    }
    /* Origin header: on body-bearing methods and for CORS fetch/XHR. */
    {
        const char* origin = NULL;
        char origin_buf[300];
        origin_buf[0] = '\0';
        if (req->origin_override && req->origin_override[0]) {
            origin = req->origin_override;
        } else if (req->initiator_url &&
                   (http_method_has_body(method) || req->cors_mode != BNET_CORS_MODE_NO_CORS)) {
            if (bnet_origin_serialize(req->initiator_url, origin_buf, sizeof(origin_buf)) == BNET_OK)
                origin = origin_buf;
        }
        if (origin && origin[0]) sb_printf(sb, "Origin: %s\r\n", origin);
    }
    /* Referer: generated from the initiator document with Referrer-Policy
     * (default strict-origin-when-cross-origin). */
    if (req->initiator_url && req->initiator_url[0]) {
        char ref[BNET_MAX_URL];
        ref[0] = '\0';
        if (bnet_referrer_generate(req->referrer_policy, req->initiator_url, url, ref,
                                   sizeof(ref)) == 0 && ref[0])
            sb_printf(sb, "Referer: %s\r\n", ref);
    }
    if (req->if_none_match && req->if_none_match[0])
        sb_printf(sb, "If-None-Match: %s\r\n", req->if_none_match);
    if (req->if_modified_since && req->if_modified_since[0])
        sb_printf(sb, "If-Modified-Since: %s\r\n", req->if_modified_since);
    if (http_method_has_body(method)) {
        const char* ct = (req->post_content_type && req->post_content_type[0])
                             ? req->post_content_type
                             : "application/x-www-form-urlencoded";
        sb_printf(sb, "Content-Type: %s\r\n", ct);
        sb_printf(sb, "Content-Length: %llu\r\n", (unsigned long long)body_len);
    }
    if (req->extra_headers && req->extra_headers[0]) {
        sb_append(sb, req->extra_headers);
        size_t el = strlen(req->extra_headers);
        if (!(el >= 2 && req->extra_headers[el - 2] == '\r' && req->extra_headers[el - 1] == '\n'))
            sb_append(sb, "\r\n");
    }
    return sb->oom ? -1 : 0;
}

/* Legacy HTTP/1.1 request: request line + shared header block +
 * Proxy-Authorization (for plain-HTTP proxying) + terminating empty line. */
static int http_build_request(const bnet_url_t* u, const char* url, const bnet_request_t* req,
                              int method, size_t body_len, const bnet_proxy_t* proxy,
                              int proxy_http_plain, bnet_cookiejar_t* jar, sb_t* sb) {
    char hostport[300];
    int default_port = u->https ? 443 : 80;
    if (u->port != default_port)
        snprintf(hostport, sizeof(hostport), "%s:%u", u->host, (unsigned)u->port);
    else
        snprintf(hostport, sizeof(hostport), "%s", u->host);
    char target[BNET_MAX_URL + 32];
    if (proxy_http_plain)
        snprintf(target, sizeof(target), "http://%s%s", hostport, u->path);
    else
        snprintf(target, sizeof(target), "%s", u->path);
    sb_printf(sb, "%s %s HTTP/1.1\r\n", http_method_name(method), target);
    if (http_build_header_lines(u, url, req, method, body_len, jar, sb) != 0) return -1;
    if (proxy_http_plain && proxy && proxy->has_auth) {
        char auth[320];
        if (bnet_proxy_basic_auth(proxy->user, proxy->pass, auth, sizeof(auth)) > 0)
            sb_printf(sb, "Proxy-Authorization: %s\r\n", auth);
    }
    sb_append(sb, "\r\n");
    return sb->oom ? -1 : 0;
}

/* Sends headers (+ POST body) and reads the final response header block.
 * Returns BNET_OK on success (txn->hdr.status != 0), or BNET_OK with
 * txn->hdr.status == 0 when a reused connection was closed before sending a
 * response (caller may retry), or negative BNET_ERR_*. */
static int http_send_and_read_headers(http_txn_t* txn, const sb_t* reqsb, const char* url,
                                      bnet_request_t* req, int method, const void* body,
                                      size_t body_len, bnet_cookiejar_t* jar, uint64_t deadline) {
    int wrc = stream_write(&txn->stream, reqsb->p, reqsb->len, deadline, req);
    if (wrc != BNET_OK) {
        bnet_copy_error(req->error, sizeof(req->error), default_err_text(wrc));
        return wrc;
    }
    if (http_method_has_body(method) && body_len > 0) {
        wrc = stream_write(&txn->stream, body, body_len, deadline, req);
        if (wrc != BNET_OK) {
            bnet_copy_error(req->error, sizeof(req->error), default_err_text(wrc));
            return wrc;
        }
    }
    char* hbuf = NULL;
    size_t hcap = 0;
    int result = BNET_ERR_HTTP;
    int got = 0;
    int stale = 0;
    for (int tries = 0; tries < 8; tries++) {
        size_t hlen = 0;
        int empty_eof = 0;
        int hrc = http_read_header_block(&txn->reader, &hbuf, &hcap, &hlen, &empty_eof);
        if (hrc != BNET_OK) {
            bnet_copy_error(req->error, sizeof(req->error),
                            hrc == BNET_ERR_NOMEM ? "out of memory reading headers"
                                                  : "connection error reading HTTP headers");
            result = hrc;
            break;
        }
        if (empty_eof) {
            stale = 1;
            result = BNET_OK;
            break;
        }
        int prc = http_parse_header_block(hbuf, hlen, url, jar, &txn->hdr);
        if (prc != BNET_OK) {
            bnet_copy_error(req->error, sizeof(req->error), "malformed HTTP response headers");
            result = prc;
            break;
        }
        if (txn->hdr.status >= 100 && txn->hdr.status <= 199) {
            if (txn->hdr.status == 101) {
                bnet_copy_error(req->error, sizeof(req->error), "unexpected protocol switch (101)");
                result = BNET_ERR_HTTP;
                break;
            }
            continue; /* 1xx informational: read the next header block */
        }
        got = 1;
        result = BNET_OK;
        break;
    }
    if (!stale) {
        if (!got) {
            if (result == BNET_OK) {
                req->error[0] = '\0';
                bnet_copy_error(req->error, sizeof(req->error), "too many 1xx responses");
                result = BNET_ERR_HTTP;
            }
        }
    } else {
        txn->hdr.status = 0;
    }
    free(hbuf);
    return result;
}

static int http_read_body(http_txn_t* txn, bnet_request_t* req, int method,
                          uint8_t** out_body, size_t* out_len, uint64_t deadline,
                          int* out_reusable) {
    http_headers_t* h = &txn->hdr;
    http_reader_t* r = &txn->reader;
    *out_reusable = 0;
    if (h->status == 204 || h->status == 304) {
        req->content_length = -1;
        req->received = 0;
        if (out_body) *out_body = NULL;
        if (out_len) *out_len = 0;
        *out_reusable = txn->keep_alive;
        return BNET_OK;
    }
    if (method == BNET_METHOD_HEAD) {
        /* HEAD responses never carry a body, even with Content-Length. */
        req->content_length = h->content_length;
        req->received = 0;
        if (req->progress) req->progress(req->progress_user, 0, h->content_length);
        if (out_body) *out_body = NULL;
        if (out_len) *out_len = 0;
        *out_reusable = txn->keep_alive;
        return BNET_OK;
    }
    if (h->encoding < 0) {
        bnet_copy_error(req->error, sizeof(req->error),
                        "unsupported Content-Encoding in response");
        return BNET_ERR_UNSUPPORTED;
    }
    if (h->content_length == 0 && !h->chunked) {
        req->content_length = 0;
        req->received = 0;
        if (req->progress) req->progress(req->progress_user, 0, 0);
        if (out_body) *out_body = NULL;
        if (out_len) *out_len = 0;
        *out_reusable = txn->keep_alive;
        return BNET_OK;
    }
    int framing; /* 1 chunked, 2 content-length, 3 close-delimited */
    if (h->chunked) framing = 1;
    else if (h->content_length >= 0) framing = 2;
    else framing = 3;
    int64_t total = (framing == 2 && h->encoding == 0) ? h->content_length : -1;
    req->content_length = total;

    body_ctx_t bc;
    memset(&bc, 0, sizeof(bc));
    bc.req = req;
    bc.total = total;
    bc.buffering = ((req->stream == NULL || req->buffer_body) && out_body && out_len) ? 1 : 0;

    decoder_t* dec = NULL;
    if (h->encoding != 0) {
        dec = (decoder_t*)calloc(1, sizeof(decoder_t));
        if (!dec) {
            bnet_copy_error(req->error, sizeof(req->error), "out of memory for decoder");
            return BNET_ERR_NOMEM;
        }
        if (decoder_init(dec, h->encoding) != 0) {
            free(dec);
            bnet_copy_error(req->error, sizeof(req->error), "cannot initialise decoder");
            return BNET_ERR_NOMEM;
        }
    }
    if (req->progress) req->progress(req->progress_user, 0, total);
    uint8_t tmp[4096];

    if (framing == 1) {
        char line[256];
        for (;;) {
            int ll = reader_getline(r, line, sizeof(line));
            if (ll < 0) {
                body_fail(&bc, ll, ll == BNET_ERR_HTTP ? "malformed chunked response"
                                                     : default_err_text(ll));
                break;
            }
            char* p = line;
            while (*p == ' ' || *p == '\t') p++;
            uint64_t sz = 0;
            int digits = 0;
            while (isxdigit((unsigned char)*p)) {
                int d = (*p >= '0' && *p <= '9') ? (*p - '0') :
                        (*p >= 'a' && *p <= 'f') ? (*p - 'a' + 10) : (*p - 'A' + 10);
                if (sz > (UINT64_C(0xFFFFFFFFFFFFFFFF) >> 4)) {
                    sz = UINT64_MAX;
                } else {
                    sz = (sz << 4) | (uint64_t)d;
                }
                digits++;
                p++;
            }
            if (digits == 0) {
                body_fail(&bc, BNET_ERR_HTTP, "invalid chunk size in chunked response");
                break;
            }
            if (sz == 0) {
                for (;;) {
                    int tl = reader_getline(r, line, sizeof(line));
                    if (tl < 0) {
                        body_fail(&bc, tl, "truncated chunked response trailers");
                        break;
                    }
                    if (tl == 0) break;
                }
                break;
            }
            uint64_t left = sz;
            while (left > 0) {
                size_t want = left > sizeof(tmp) ? sizeof(tmp) : (size_t)left;
                int got = reader_read(r, tmp, want);
                if (got < 0) {
                    body_fail(&bc, got, default_err_text(got));
                    break;
                }
                if (got == 0) {
                    body_fail(&bc, BNET_ERR_HTTP, "connection closed inside chunked body");
                    break;
                }
                if (dec ? decoder_feed(dec, &bc, tmp, (size_t)got)
                        : body_emit(&bc, tmp, (size_t)got)) {
                    if (!bc.failed) body_fail(&bc, BNET_ERR_DECODE, "body delivery failed");
                    break;
                }
                left -= (uint64_t)got;
            }
            if (bc.failed) break;
            uint8_t c1 = 0, c2 = 0;
            int g = reader_getc(r, &c1);
            if (g < 0) {
                body_fail(&bc, g, default_err_text(g));
                break;
            }
            if (g == 0) {
                body_fail(&bc, BNET_ERR_HTTP, "connection closed after chunk data");
                break;
            }
            if (c1 == '\r') {
                g = reader_getc(r, &c2);
                if (g <= 0) {
                    body_fail(&bc, g < 0 ? g : BNET_ERR_HTTP, "connection closed after chunk data");
                    break;
                }
                if (c2 != '\n') {
                    body_fail(&bc, BNET_ERR_HTTP, "malformed chunk terminator");
                    break;
                }
            } else if (c1 != '\n') {
                body_fail(&bc, BNET_ERR_HTTP, "malformed chunk terminator");
                break;
            }
        }
    } else if (framing == 2) {
        uint64_t left = (uint64_t)h->content_length;
        while (left > 0) {
            size_t want = left > sizeof(tmp) ? sizeof(tmp) : (size_t)left;
            int got = reader_read(r, tmp, want);
            if (got < 0) {
                body_fail(&bc, got, default_err_text(got));
                break;
            }
            if (got == 0) {
                body_fail(&bc, BNET_ERR_HTTP, "connection closed before Content-Length satisfied");
                break;
            }
            if (dec ? decoder_feed(dec, &bc, tmp, (size_t)got)
                    : body_emit(&bc, tmp, (size_t)got)) {
                if (!bc.failed) body_fail(&bc, BNET_ERR_DECODE, "body delivery failed");
                break;
            }
            left -= (uint64_t)got;
        }
    } else {
        for (;;) {
            int got = reader_read(r, tmp, sizeof(tmp));
            if (got < 0) {
                body_fail(&bc, got, default_err_text(got));
                break;
            }
            if (got == 0) break;
            if (dec ? decoder_feed(dec, &bc, tmp, (size_t)got)
                    : body_emit(&bc, tmp, (size_t)got)) {
                if (!bc.failed) body_fail(&bc, BNET_ERR_DECODE, "body delivery failed");
                break;
            }
        }
    }
    if (!bc.failed && dec && decoder_finish(dec, &bc) != 0) {
        if (!bc.failed) body_fail(&bc, BNET_ERR_DECODE, "content decoding failed");
    }
    req->received = bc.received;
    if (bc.failed) {
        int rc = bc.err_code ? bc.err_code : BNET_ERR_DECODE;
        bnet_copy_error(req->error, sizeof(req->error), bc.err_msg);
        free(bc.body);
        decoder_free(dec);
        free(dec);
        return rc;
    }
    *out_reusable = (txn->keep_alive && framing != 3) ? 1 : 0;
    if (out_body && out_len) {
        if (bc.buffering) {
            *out_body = bc.body;
            *out_len = bc.body_len;
        } else {
            *out_body = NULL;
            *out_len = 0;
            free(bc.body);
        }
    } else {
        free(bc.body);
    }
    decoder_free(dec);
    free(dec);
    (void)deadline;
    return BNET_OK;
}

/* Response cache-relevant headers, copied out of the final hop for the HTTP
 * cache (freshness / validators / 304 refresh). */
typedef struct {
    char cache_control[1024];
    char expires[128];
    char date[128];
    char etag[256];
    char last_modified[128];
    int  status;
} http_cache_headers_t;

/* Common response-header processing for both transports (legacy HTTP/1.1 and
 * the bnet_transport_ops_t seam): copies status/content-type/CORS/referrer
 * policy headers to req, fills the cache header snapshot, learns HSTS over
 * HTTPS and enforces CORS on cross-origin fetch/XHR responses (including
 * redirect responses). Returns BNET_OK or BNET_ERR_CORS with req->error set. */
static int http_process_response_headers(const bnet_url_t* u, const char* url,
                                         bnet_request_t* req, http_headers_t* h,
                                         http_cache_headers_t* out_cache_hdrs) {
    req->status = h->status;
    bnet_copy_error(req->content_type, sizeof(req->content_type), h->content_type);
    bnet_copy_error(req->cors_allow_origin, sizeof(req->cors_allow_origin), h->acao);
    bnet_copy_error(req->cors_allow_credentials, sizeof(req->cors_allow_credentials), h->acac);
    bnet_copy_error(req->cors_allow_methods, sizeof(req->cors_allow_methods), h->acam);
    bnet_copy_error(req->cors_allow_headers, sizeof(req->cors_allow_headers), h->acah);
    bnet_copy_error(req->response_referrer_policy, sizeof(req->response_referrer_policy),
                    h->referrer_policy);
    if (out_cache_hdrs) {
        snprintf(out_cache_hdrs->cache_control, sizeof(out_cache_hdrs->cache_control), "%s",
                 h->cache_control);
        snprintf(out_cache_hdrs->expires, sizeof(out_cache_hdrs->expires), "%s", h->expires);
        snprintf(out_cache_hdrs->date, sizeof(out_cache_hdrs->date), "%s", h->date);
        snprintf(out_cache_hdrs->etag, sizeof(out_cache_hdrs->etag), "%s", h->etag);
        snprintf(out_cache_hdrs->last_modified, sizeof(out_cache_hdrs->last_modified), "%s",
                 h->last_modified);
        out_cache_hdrs->status = h->status;
    }
    /* HSTS: learn from Strict-Transport-Security only over verified HTTPS. */
    if (u->https && h->strict_transport_security[0]) {
        (void)bnet_hsts_observe(bnet_hsts_global(), u->host, h->strict_transport_security,
                                bnet_time_sec(), 1);
    }
    /* CORS check for fetch/XHR (cross-origin responses need ACAO, and ACAC
     * when credentials are included). Applied to redirect responses too. */
    if (req->cors_mode == BNET_CORS_MODE_CORS) {
        char origin[300];
        origin[0] = '\0';
        int have_origin = 0;
        if (req->origin_override && req->origin_override[0]) {
            snprintf(origin, sizeof(origin), "%s", req->origin_override);
            have_origin = 1;
        } else if (req->initiator_url &&
                   bnet_origin_serialize(req->initiator_url, origin, sizeof(origin)) == BNET_OK) {
            have_origin = 1;
        }
        int same_origin = 0;
        if (!req->origin_override && req->initiator_url)
            same_origin = bnet_urls_same_origin(req->initiator_url, url);
        if (have_origin && !same_origin) {
            int creds = req->credentials_mode != BNET_CRED_OMIT;
            if (bnet_cors_check_actual(origin, creds, h->acao, h->acac) != BNET_OK) {
                req->cors_blocked = 1;
                return http_fail(req, BNET_ERR_CORS,
                                 "blocked by CORS policy (Access-Control-Allow-Origin)");
            }
        }
    }
    return BNET_OK;
}

/* -------------------------------------------------------------------------
 * Transport-ops backend hop (curl multi / mock): single HTTP hop through
 * bnet_transport_ops_t->fetch with the same browser-layer request/response
 * semantics as the legacy HTTP/1.1 path. Backends deliver decoded body bytes
 * in on_body, so the legacy gzip/deflate/br decoder is deliberately bypassed
 * (no double decoding). Redirects, cookies, Referer/Origin, HSTS, CORS, cache
 * and the limiter all stay in the browser layer (bnet_fetch_core).
 * ------------------------------------------------------------------------- */
typedef struct {
    const char* url;
    bnet_cookiejar_t* jar;
    bnet_request_t* req;
    int method;
    uint8_t** out_body;
    size_t* out_len;
    http_headers_t hdr;
    int got_headers;
    int header_error;
    body_ctx_t bc;
    int bc_init;
} http_backend_ctx_t;

static void http_backend_init_body(http_backend_ctx_t* c) {
    if (c->bc_init) return;
    c->bc_init = 1;
    memset(&c->bc, 0, sizeof(c->bc));
    http_headers_t* h = &c->hdr;
    int64_t total = -1;
    if (h->content_length >= 0 && h->encoding == 0 && !h->chunked)
        total = h->content_length;
    c->bc.req = c->req;
    c->bc.total = total;
    c->bc.buffering = ((c->req->stream == NULL || c->req->buffer_body) &&
                       c->out_body && c->out_len) ? 1 : 0;
    c->req->content_length = total;
    c->req->received = 0;
    if (c->req->progress) c->req->progress(c->req->progress_user, 0, total);
}

static int http_backend_on_headers(void* user, int status, const char* block, size_t len) {
    http_backend_ctx_t* c = (http_backend_ctx_t*)user;
    (void)status;
    if (!c || !block || len == 0) return 0;
    char* copy = (char*)malloc(len + 1);
    if (!copy) {
        c->header_error = BNET_ERR_NOMEM;
        return 1;
    }
    memcpy(copy, block, len);
    copy[len] = '\0';
    http_headers_t h;
    int rc = http_parse_header_block(copy, len, c->url, c->jar, &h);
    free(copy);
    if (rc != BNET_OK) {
        c->header_error = rc;
        return 1;
    }
    if (h.status >= 100 && h.status <= 199) return 0; /* informational block */
    c->hdr = h;
    c->got_headers = 1;
    return 0;
}

static int http_backend_on_body(void* user, const uint8_t* data, size_t len) {
    http_backend_ctx_t* c = (http_backend_ctx_t*)user;
    if (!c) return 0;
    if (!c->got_headers) return 0; /* body before final headers: ignore */
    if (!c->bc_init) http_backend_init_body(c);
    if (body_emit(&c->bc, data, len) != 0) return 1; /* abort transport */
    return 0;
}

static int http_backend_is_canceled(void* user) {
    http_backend_ctx_t* c = (http_backend_ctx_t*)user;
    if (!c || !c->req) return 0;
    return bnet_is_canceled(c->req->is_canceled, c->req->cancel_user);
}

static int http_exchange_backend(const bnet_transport_ops_t* ops, const bnet_url_t* u,
                                 const char* url, bnet_request_t* req, int method,
                                 const void* body, size_t body_len, bnet_cookiejar_t* jar,
                                 uint64_t deadline, int follow, int redirects_left,
                                 uint8_t** out_body, size_t* out_len, int* out_redirect,
                                 char* redirect_url, size_t redirect_cap,
                                 http_cache_headers_t* out_cache_hdrs) {
    *out_redirect = 0;
    if (out_cache_hdrs) memset(out_cache_hdrs, 0, sizeof(*out_cache_hdrs));
    req->error[0] = '\0';
    if (!ops || !ops->fetch)
        return http_fail(req, BNET_ERR_UNSUPPORTED, "transport backend unavailable");

    sb_t hsb;
    memset(&hsb, 0, sizeof(hsb));
    if (http_build_header_lines(u, url, req, method, body_len, jar, &hsb) != 0) {
        free(hsb.p);
        return http_fail(req, BNET_ERR_NOMEM, "out of memory building request headers");
    }

    http_backend_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.url = url;
    ctx.jar = jar;
    ctx.req = req;
    ctx.method = method;
    ctx.out_body = out_body;
    ctx.out_len = out_len;

    bnet_transport_request_t treq;
    memset(&treq, 0, sizeof(treq));
    treq.struct_size = (uint32_t)sizeof(treq);
    treq.method = method;
    treq.method_name = http_method_name(method);
    treq.url = url;
    treq.headers = hsb.p ? hsb.p : "";
    if (http_method_has_body(method)) {
        treq.body = (const uint8_t*)body;
        treq.body_len = body_len;
    } else {
        treq.body = NULL;
        treq.body_len = 0;
    }
    int remain = deadline_remaining(deadline);
    if (remain <= 0) {
        free(hsb.p);
        return http_fail(req, BNET_ERR_TIMEOUT, "request timed out");
    }
    treq.timeout_ms = remain;
    treq.allow_insecure = req->allow_insecure ? 1 : 0;
    treq.priority = req->priority >= 0 ? req->priority
                                       : bnet_priority_for_resource(req->resource_type);
    treq.resource_type = req->resource_type;
    treq.cb.user = &ctx;
    treq.cb.on_headers = http_backend_on_headers;
    treq.cb.on_body = http_backend_on_body;
    treq.cb.on_progress = NULL; /* body_emit() drives req->progress */
    treq.cb.is_canceled = http_backend_is_canceled;

    bnet_transport_response_t tresp;
    memset(&tresp, 0, sizeof(tresp));
    tresp.struct_size = (uint32_t)sizeof(tresp);
    int rc = ops->fetch(ops, &treq, &tresp);
    free(hsb.p);

    /* Certificate warning / error details from the backend. */
    if (tresp.cert_warning) {
        req->cert_warning = 1;
        bnet_copy_error(req->cert_warning_text, sizeof(req->cert_warning_text),
                        tresp.cert_warning_text);
    } else if (tresp.cert_warning_text[0]) {
        bnet_copy_error(req->cert_warning_text, sizeof(req->cert_warning_text),
                        tresp.cert_warning_text);
    }
    if (rc != BNET_OK) {
        if (ctx.bc.failed) {
            req->received = ctx.bc.received;
            bnet_copy_error(req->error, sizeof(req->error), ctx.bc.err_msg);
            int erc = ctx.bc.err_code ? ctx.bc.err_code : rc;
            free(ctx.bc.body);
            return erc;
        }
        if (ctx.header_error != 0) {
            free(ctx.bc.body);
            if (ctx.header_error == BNET_ERR_NOMEM)
                return http_fail(req, BNET_ERR_NOMEM, "out of memory reading headers");
            return http_fail(req, BNET_ERR_HTTP, "malformed HTTP response headers");
        }
        free(ctx.bc.body);
        const char* msg = tresp.error[0] ? tresp.error
                        : (tresp.cert_warning_text[0] ? tresp.cert_warning_text
                                                      : default_err_text(rc));
        bnet_copy_error(req->error, sizeof(req->error), msg);
        return rc;
    }
    if (ctx.header_error != 0) {
        free(ctx.bc.body);
        if (ctx.header_error == BNET_ERR_NOMEM)
            return http_fail(req, BNET_ERR_NOMEM, "out of memory reading headers");
        return http_fail(req, BNET_ERR_HTTP, "malformed HTTP response headers");
    }
    if (!ctx.got_headers) {
        free(ctx.bc.body);
        return http_fail(req, BNET_ERR_HTTP, "connection closed before HTTP response");
    }
    req->reused_connection = tresp.reused_connection;

    http_headers_t* h = &ctx.hdr;
    int hprc = http_process_response_headers(u, url, req, h, out_cache_hdrs);
    if (hprc != BNET_OK) {
        free(ctx.bc.body);
        if (out_body) *out_body = NULL;
        if (out_len) *out_len = 0;
        return hprc;
    }
    int is_redirect = (h->status == 301 || h->status == 302 || h->status == 303 ||
                       h->status == 307 || h->status == 308);
    if (follow && is_redirect && h->has_location) {
        if (redirects_left <= 0) {
            free(ctx.bc.body);
            return http_fail(req, BNET_ERR_HTTP, "too many redirects");
        }
        if (redirect_url && redirect_cap)
            snprintf(redirect_url, redirect_cap, "%s", h->location);
        *out_redirect = 1;
        req->received = 0;
        req->content_length = -1;
        if (out_body) *out_body = NULL;
        if (out_len) *out_len = 0;
        free(ctx.bc.body);
        return BNET_OK;
    }
    if (h->status == 204 || h->status == 304) {
        req->content_length = -1;
        req->received = 0;
        if (out_body) *out_body = NULL;
        if (out_len) *out_len = 0;
        free(ctx.bc.body);
        return BNET_OK;
    }
    if (method == BNET_METHOD_HEAD) {
        req->content_length = h->content_length;
        req->received = 0;
        if (req->progress) req->progress(req->progress_user, 0, h->content_length);
        if (out_body) *out_body = NULL;
        if (out_len) *out_len = 0;
        free(ctx.bc.body);
        return BNET_OK;
    }
    if (!ctx.bc_init) http_backend_init_body(&ctx);
    req->received = ctx.bc.received;
    if (ctx.bc.failed) {
        int erc = ctx.bc.err_code ? ctx.bc.err_code : BNET_ERR_DECODE;
        bnet_copy_error(req->error, sizeof(req->error), ctx.bc.err_msg);
        free(ctx.bc.body);
        return erc;
    }
    if (out_body && out_len) {
        if (ctx.bc.buffering) {
            *out_body = ctx.bc.body;
            *out_len = ctx.bc.body_len;
        } else {
            *out_body = NULL;
            *out_len = 0;
            free(ctx.bc.body);
        }
    } else {
        free(ctx.bc.body);
    }
    return BNET_OK;
}

/* Performs a full hop up to (and including) headers. If the response is a
 * redirect that should be followed, returns BNET_OK with *out_redirect = 1
 * and redirect_url filled, closing the connection without reading the body.
 * Otherwise reads and delivers the body and returns BNET_OK / negative. */
static int http_exchange(const bnet_url_t* u, const char* url, bnet_request_t* req, int method,
                         const void* body, size_t body_len, bnet_cookiejar_t* jar,
                         uint64_t deadline, int follow, int redirects_left,
                         uint8_t** out_body, size_t* out_len,
                         int* out_redirect, char* redirect_url, size_t redirect_cap,
                         http_cache_headers_t* out_cache_hdrs) {
    *out_redirect = 0;
    if (out_cache_hdrs) memset(out_cache_hdrs, 0, sizeof(*out_cache_hdrs));
    req->error[0] = '\0';
    /* Route the hop through the registered transport ops when the active
     * backend is not the built-in legacy HTTP/1.1 client (e.g. curl multi).
     * If no ops are registered for the selected backend, fall back to legacy
     * so bnet_fetch stays usable before bcurl_transport_register(). */
    int active_backend = bnet_transport_backend();
    if (active_backend != BNET_BACKEND_LEGACY) {
        const bnet_transport_ops_t* bops = bnet_transport_ops(active_backend);
        if (bops && bops->fetch) {
            return http_exchange_backend(bops, u, url, req, method, body, body_len, jar,
                                         deadline, follow, redirects_left, out_body, out_len,
                                         out_redirect, redirect_url, redirect_cap, out_cache_hdrs);
        }
    }
    bnet_proxy_t proxy;
    bnet_proxy_resolve(u->host, &proxy);
    char pool_key[420];
    http_make_pool_key(u, &proxy, pool_key, sizeof(pool_key));
    int proxy_http_plain = (proxy.type == BNET_PROXY_HTTP && !u->https);

    sb_t reqsb;
    memset(&reqsb, 0, sizeof(reqsb));
    if (http_build_request(u, url, req, method, body_len, &proxy, proxy_http_plain, jar, &reqsb) != 0) {
        free(reqsb.p);
        return http_fail(req, BNET_ERR_NOMEM, "out of memory building HTTP request");
    }

    http_txn_t txn;
    memset(&txn, 0, sizeof(txn));
    txn.stream.fd = -1;
    int got_headers = 0;
    int last_rc = BNET_ERR_HTTP;
    for (int attempt = 0; attempt < 2; attempt++) {
        memset(&txn, 0, sizeof(txn));
        txn.stream.fd = -1;
        int used_pool = 0;
        if (attempt == 0) used_pool = pool_get(pool_key, &txn.stream);
        if (!used_pool) {
            char errbuf[192];
            errbuf[0] = '\0';
            int crc = http_connect(u, &proxy, req, deadline, &txn.stream, errbuf, sizeof(errbuf));
            if (crc != BNET_OK) {
                if (req->error[0] == '\0')
                    bnet_copy_error(req->error, sizeof(req->error),
                                    errbuf[0] ? errbuf : default_err_text(crc));
                free(reqsb.p);
                return crc;
            }
        }
        txn.from_pool = used_pool;
        txn.keep_alive = 0;
        txn.reader.s = &txn.stream;
        txn.reader.req = req;
        txn.reader.deadline = deadline;
        int hrc = http_send_and_read_headers(&txn, &reqsb, url, req, method, body, body_len,
                                             jar, deadline);
        if (hrc != BNET_OK) {
            int retry = (used_pool && attempt == 0 && method == BNET_METHOD_GET &&
                         hrc == BNET_ERR_IO);
            stream_close(&txn.stream);
            if (retry) {
                last_rc = hrc;
                req->error[0] = '\0';
                continue;
            }
            if (req->error[0] == '\0')
                bnet_copy_error(req->error, sizeof(req->error), default_err_text(hrc));
            free(reqsb.p);
            return hrc;
        }
        if (txn.hdr.status == 0) {
            /* Reused connection closed before any response byte. */
            stream_close(&txn.stream);
            if (used_pool && attempt == 0 && method == BNET_METHOD_GET) continue;
            free(reqsb.p);
            return http_fail(req, BNET_ERR_HTTP, "connection closed before HTTP response");
        }
        got_headers = 1;
        break;
    }
    free(reqsb.p);
    if (!got_headers) return http_fail(req, last_rc, "connection failed");

    http_headers_t* h = &txn.hdr;
    txn.keep_alive = h->http11 ? (!h->conn_close) : (h->conn_keepalive && !h->conn_close);
    int hprc = http_process_response_headers(u, url, req, h, out_cache_hdrs);
    if (hprc != BNET_OK) {
        stream_close(&txn.stream);
        return hprc;
    }
    int is_redirect = (h->status == 301 || h->status == 302 || h->status == 303 ||
                       h->status == 307 || h->status == 308);
    if (follow && is_redirect && h->has_location) {
        if (redirects_left <= 0) {
            stream_close(&txn.stream);
            return http_fail(req, BNET_ERR_HTTP, "too many redirects");
        }
        if (redirect_url && redirect_cap)
            snprintf(redirect_url, redirect_cap, "%s", h->location);
        *out_redirect = 1;
        req->reused_connection = txn.from_pool;
        req->received = 0;
        req->content_length = -1;
        stream_close(&txn.stream);
        return BNET_OK;
    }
    int reusable = 0;
    int brc = http_read_body(&txn, req, method, out_body, out_len, deadline, &reusable);
    req->reused_connection = txn.from_pool;
    if (brc != BNET_OK) {
        stream_close(&txn.stream);
        return brc;
    }
    if (reusable && txn.keep_alive) pool_put(pool_key, &txn.stream);
    else stream_close(&txn.stream);
    return BNET_OK;
}

/*
 * Browser-layer fetch pipeline (B1/B3/B5): URL normalisation, HSTS upgrade,
 * mixed-content policy, CORS same-origin precondition, HTTP cache lookup /
 * conditional validation / 304 reuse, per-hop cookie/SameSite/Referer/Origin
 * headers, redirects (max 20) with cookie+Referer+CORS handling, HSTS
 * learning and cache storage. The transport layer (http_exchange) performs a
 * single hop only.
 */
static int bnet_fetch_core(const char* url, bnet_request_t* req, uint8_t** out_body,
                           size_t* out_len) {
    if (!req || !url || !url[0]) return BNET_ERR_INVALID;
    if (!http_method_valid(req->method))
        return http_fail(req, BNET_ERR_INVALID, "invalid HTTP method");
    if (http_method_has_body(req->method) && !req->body && req->body_len > 0)
        return http_fail(req, BNET_ERR_INVALID, "request body pointer is NULL");
    int timeout = req->timeout_ms > 0 ? req->timeout_ms : BNET_DEFAULT_TIMEOUT_MS;
    uint64_t deadline = bnet_now_ms() + (uint64_t)timeout;
    int follow = req->follow_redirects ? 1 : 0;
    int max_redir = req->max_redirects > 0 ? req->max_redirects
                                           : (follow ? BNET_DEFAULT_MAX_REDIRECTS : 0);
    bnet_cookiejar_t* jar = req->disable_cookies ? NULL
                                                 : (req->jar ? req->jar : bnet_cookie_global());
    int method = req->method;
    const void* body = req->body;
    size_t body_len = req->body_len;
    char current[BNET_MAX_URL];
    char next[BNET_MAX_URL];
    if (strlen(url) >= sizeof(current))
        return http_fail(req, BNET_ERR_INVALID, "URL too long");
    snprintf(current, sizeof(current), "%s", url);
    int redirects = 0;
    int cache_allowed = !req->disable_cache && req->cache_mode != BNET_CACHE_MODE_NO_STORE &&
                        req->cache_mode != BNET_CACHE_MODE_BYPASS;
    bnet_cache_t* cache = cache_allowed ? bnet_cache_global() : NULL;

    for (;;) {
        if (bnet_is_canceled(req->is_canceled, req->cancel_user))
            return http_fail(req, BNET_ERR_ABORTED, "request canceled");
        if (bnet_now_ms() >= deadline)
            return http_fail(req, BNET_ERR_TIMEOUT, "request timed out");
        bnet_url_t u;
        int prc = bnet_url_parse(current, &u);
        if (prc != BNET_OK && strstr(current, "://") == NULL) {
            char tmp[BNET_MAX_URL];
            snprintf(tmp, sizeof(tmp), "http://%s", current);
            prc = bnet_url_parse(tmp, &u);
            if (prc == BNET_OK) snprintf(current, sizeof(current), "%s", tmp);
        }
        if (prc != BNET_OK) {
            return http_fail(req, prc, prc == BNET_ERR_UNSUPPORTED
                                           ? "unsupported URL scheme (only http/https)"
                                           : "invalid URL");
        }
        if (bnet_url_serialize(&u, current, sizeof(current)) != 0)
            return http_fail(req, BNET_ERR_INVALID, "URL too long");

        /* HSTS: upgrade http:// to https:// before any resource policy check. */
        if (!u.https && u.port == 80 &&
            bnet_hsts_should_upgrade(bnet_hsts_global(), u.host)) {
            u.https = 1;
            u.port = 443;
            memcpy(u.scheme, "https", 6);
            if (bnet_url_serialize(&u, current, sizeof(current)) != 0)
                return http_fail(req, BNET_ERR_INVALID, "URL too long");
            req->hsts_upgraded = 1;
        }

        /* Mixed content (subresources of an HTTPS document only; top-level
         * navigations are never blocked): images/media are upgraded, active
         * content (scripts, CSS, XHR/fetch, fonts, frames, workers, beacons)
         * is blocked. */
        if (req->initiator_url && req->initiator_url[0] && !req->is_navigation &&
            req->resource_type != BNET_RT_DOCUMENT) {
            char adjusted[BNET_MAX_URL];
            int act = bnet_mixed_content_action(req->initiator_url, current,
                                                req->resource_type, adjusted,
                                                sizeof(adjusted));
            if (act == BNET_MIXED_BLOCK) {
                req->mixed_content_blocked = 1;
                if (out_body) *out_body = NULL;
                if (out_len) *out_len = 0;
                return http_fail(req, BNET_ERR_BLOCKED,
                                 "blocked insecure mixed-content subresource on HTTPS page");
            }
            if (act == BNET_MIXED_UPGRADE && adjusted[0] && strcmp(adjusted, current) != 0) {
                if (bnet_url_parse(adjusted, &u) != BNET_OK)
                    return http_fail(req, BNET_ERR_INVALID, "invalid upgraded URL");
                snprintf(current, sizeof(current), "%s", adjusted);
            }
        }

        /* CORS mode "same-origin": cross-origin requests never leave. */
        if (req->cors_mode == BNET_CORS_MODE_SAME_ORIGIN) {
            char origin[300];
            origin[0] = '\0';
            if (req->origin_override && req->origin_override[0])
                snprintf(origin, sizeof(origin), "%s", req->origin_override);
            else if (req->initiator_url)
                (void)bnet_origin_serialize(req->initiator_url, origin, sizeof(origin));
            if (origin[0]) {
                int same = (!req->origin_override && req->initiator_url &&
                            bnet_urls_same_origin(req->initiator_url, current));
                if (!same) {
                    req->cors_blocked = 1;
                    if (out_body) *out_body = NULL;
                    if (out_len) *out_len = 0;
                    return http_fail(req, BNET_ERR_CORS,
                                     "cross-origin request blocked (mode: same-origin)");
                }
            }
        }

        /* ---- HTTP cache lookup ---------------------------------------- */
        bnet_cache_entry_t* cent = NULL;
        int cache_usable = 0, cache_swr = 0;
        int cache_ok = cache && method == BNET_METHOD_GET && req->stream == NULL;
        int64_t lookup_now = bnet_time_sec();
        if (cache_ok) {
            if (req->cache_mode == BNET_CACHE_MODE_ONLY_IF_CACHED) {
                cent = bnet_cache_lookup(cache, current, lookup_now, 2);
                if (!cent) {
                    if (out_body) *out_body = NULL;
                    if (out_len) *out_len = 0;
                    return http_fail(req, BNET_ERR_CACHE_MISS,
                                     "resource not available in cache (only-if-cached)");
                }
                cache_usable = 1;
            } else if (req->cache_mode != BNET_CACHE_MODE_RELOAD) {
                cent = bnet_cache_lookup(cache, current, lookup_now, 1);
                if (cent) {
                    if (bnet_cache_entry_is_fresh(cent, lookup_now)) cache_usable = 1;
                    else if (bnet_cache_entry_is_usable_stale(cent, lookup_now)) {
                        cache_usable = 1;
                        cache_swr = 1;
                    }
                    if (!cache_usable) {
                        bnet_cache_entry_release(cent);
                        cent = NULL;
                    }
                }
                if (!cache_usable) {
                    /* Keep any stale entry with validators for a conditional
                     * request; without validators it is refetched normally. */
                    cent = bnet_cache_lookup(cache, current, lookup_now, 2);
                    if (cent && !bnet_cache_meta_has_validator(bnet_cache_entry_meta(cent))) {
                        bnet_cache_entry_release(cent);
                        cent = NULL;
                    }
                }
            } else {
                /* Normal reload: validate with the server even if fresh, except
                 * for fresh immutable responses (Cache-Control: immutable). */
                cent = bnet_cache_lookup(cache, current, lookup_now, 2);
                if (cent) {
                    const bnet_cache_meta_t* rm = bnet_cache_entry_meta(cent);
                    if (rm->immutable && bnet_cache_entry_is_fresh(cent, lookup_now)) {
                        cache_usable = 1;
                    } else if (!bnet_cache_meta_has_validator(rm)) {
                        bnet_cache_entry_release(cent);
                        cent = NULL;
                    }
                }
            }
        }

        if (cache_usable && cent) {
            const bnet_cache_meta_t* m = bnet_cache_entry_meta(cent);
            size_t blen = 0;
            const uint8_t* bdy = bnet_cache_entry_body(cent, &blen);
            uint8_t* copy = NULL;
            if (out_body) {
                if (blen > 0) {
                    copy = (uint8_t*)malloc(blen);
                    if (!copy) {
                        bnet_cache_entry_release(cent);
                        return http_fail(req, BNET_ERR_NOMEM, "out of memory copying cached body");
                    }
                    if (bdy) memcpy(copy, bdy, blen);
                }
                *out_body = copy;
            }
            if (out_len) *out_len = blen;
            req->status = m->status;
            bnet_copy_error(req->content_type, sizeof(req->content_type), m->content_type);
            req->content_length = (int64_t)blen;
            req->received = blen;
            req->from_cache = 1;
            req->cache_status = cache_swr ? BNET_CACHE_STATUS_STALE : BNET_CACHE_STATUS_HIT;
            snprintf(req->final_url, sizeof(req->final_url), "%s", current);
            req->redirect_count = redirects;
            if (req->progress) req->progress(req->progress_user, blen, (int64_t)blen);
            bnet_cache_entry_release(cent);
            return BNET_OK;
        }

        req->if_none_match = NULL;
        req->if_modified_since = NULL;
        if (cent) {
            const bnet_cache_meta_t* m = bnet_cache_entry_meta(cent);
            if (m->etag[0]) req->if_none_match = m->etag;
            if (m->last_modified[0]) req->if_modified_since = m->last_modified;
        }

        int redirect = 0;
        char location[BNET_MAX_URL];
        location[0] = '\0';
        http_cache_headers_t ch;
        int rc = http_exchange(&u, current, req, method, body, body_len, jar, deadline,
                               follow, max_redir - redirects, out_body, out_len,
                               &redirect, location, sizeof(location), &ch);
        req->if_none_match = NULL;
        req->if_modified_since = NULL;
        if (rc != BNET_OK) {
            if (cent) bnet_cache_entry_release(cent);
            if (out_body) *out_body = NULL;
            if (out_len) *out_len = 0;
            return rc;
        }
        if (!cache_ok) req->cache_status = BNET_CACHE_STATUS_BYPASS;

        if (redirect) {
            if (cent) bnet_cache_entry_release(cent);
            if (bnet_resolve_url(current, location, next, sizeof(next)) != BNET_OK) {
                if (out_body) *out_body = NULL;
                if (out_len) *out_len = 0;
                return http_fail(req, BNET_ERR_INVALID, "invalid redirect Location");
            }
            int st = req->status;
            if (st == 303 || ((st == 301 || st == 302) && method != BNET_METHOD_GET &&
                              method != BNET_METHOD_HEAD)) {
                method = BNET_METHOD_GET;
                body = NULL;
                body_len = 0;
            }
            redirects++;
            req->redirect_count = redirects;
            snprintf(current, sizeof(current), "%s", next);
            if (out_body) *out_body = NULL;
            if (out_len) *out_len = 0;
            continue;
        }

        int64_t resp_now = bnet_time_sec();

        /* 304 Not Modified: refresh metadata and serve the cached body. */
        if (req->status == 304 && cent) {
            const bnet_cache_meta_t* oldm = bnet_cache_entry_meta(cent);
            bnet_cache_meta_t nm = *oldm;
            bnet_cache_meta_refresh(&nm, ch.cache_control, ch.expires, ch.date, ch.etag,
                                    ch.last_modified, resp_now);
            (void)bnet_cache_update(cache, current, &nm, resp_now);
            size_t blen = 0;
            const uint8_t* bdy = bnet_cache_entry_body(cent, &blen);
            uint8_t* copy = NULL;
            if (out_body) {
                if (blen > 0) {
                    copy = (uint8_t*)malloc(blen);
                    if (!copy) {
                        bnet_cache_entry_release(cent);
                        return http_fail(req, BNET_ERR_NOMEM, "out of memory copying cached body");
                    }
                    if (bdy) memcpy(copy, bdy, blen);
                }
                *out_body = copy;
            }
            if (out_len) *out_len = blen;
            req->status = oldm->status;
            bnet_copy_error(req->content_type, sizeof(req->content_type), oldm->content_type);
            req->content_length = (int64_t)blen;
            req->received = blen;
            req->from_cache = 1;
            req->cache_status = BNET_CACHE_STATUS_REVALIDATED;
            snprintf(req->final_url, sizeof(req->final_url), "%s", current);
            req->redirect_count = redirects;
            if (req->progress) req->progress(req->progress_user, blen, (int64_t)blen);
            bnet_cache_entry_release(cent);
            return BNET_OK;
        }

        /* Cache the final network response (GET, buffered body, no stream). */
        if (cache_ok && out_body && out_len) {
            req->cache_status = BNET_CACHE_STATUS_MISS;
            bnet_cache_meta_t meta;
            if (bnet_cache_meta_from_response(&meta, req->status, ch.cache_control, ch.expires,
                                              ch.date, ch.etag, ch.last_modified,
                                              req->content_type, resp_now)) {
                (void)bnet_cache_put(cache, current, &meta, *out_body, *out_len);
            }
        }
        if (cent) bnet_cache_entry_release(cent);
        snprintf(req->final_url, sizeof(req->final_url), "%s", current);
        req->redirect_count = redirects;
        return BNET_OK;
    }
}

/* Sends a CORS preflight (OPTIONS) request and validates the response. */
int bnet_cors_preflight_fetch(const char* url, const char* request_origin,
                              const char* method, const char* requested_headers,
                              int credentials, int timeout_ms,
                              char* error, size_t error_cap) {
    if (error && error_cap) error[0] = '\0';
    if (!url || !request_origin || !method) return BNET_ERR_INVALID;
    char headers[2048];
    int n = bnet_cors_build_preflight_headers(request_origin, method, requested_headers,
                                              headers, sizeof(headers));
    if (n < 0) return BNET_ERR_INVALID;
    bnet_request_t req;
    bnet_request_init(&req);
    req.method = BNET_METHOD_OPTIONS;
    req.follow_redirects = 1;
    req.max_redirects = BNET_DEFAULT_MAX_REDIRECTS;
    req.timeout_ms = timeout_ms > 0 ? timeout_ms : BNET_DEFAULT_TIMEOUT_MS;
    req.extra_headers = headers;
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.resource_type = BNET_RT_XHR;
    req.credentials_mode = credentials ? BNET_CRED_INCLUDE : BNET_CRED_OMIT;
    uint8_t* body = NULL;
    size_t len = 0;
    int rc = bnet_fetch(url, &req, &body, &len);
    bnet_free(body);
    if (rc != BNET_OK) {
        if (error && error_cap)
            snprintf(error, error_cap, "%s", req.error[0] ? req.error : bnet_strerror(rc));
        return rc;
    }
    if (req.status < 200 || req.status > 299) {
        if (error && error_cap)
            snprintf(error, error_cap, "CORS preflight failed with HTTP %d", req.status);
        return BNET_ERR_CORS;
    }
    int crc = bnet_cors_check_preflight(request_origin, credentials ? 1 : 0, method,
                                        requested_headers, req.cors_allow_origin,
                                        req.cors_allow_credentials, req.cors_allow_methods,
                                        req.cors_allow_headers);
    if (crc != BNET_OK) {
        if (error && error_cap) snprintf(error, error_cap, "CORS preflight rejected by server");
        return crc;
    }
    return BNET_OK;
}

int bnet_fetch(const char* url, bnet_request_t* req, uint8_t** out_body, size_t* out_len) {
    if (out_body) *out_body = NULL;
    if (out_len) *out_len = 0;
    if (!req || !url || !url[0]) return BNET_ERR_INVALID;
    req->error[0] = '\0';
    req->final_url[0] = '\0';
    req->content_type[0] = '\0';
    req->status = 0;
    req->content_length = -1;
    req->received = 0;
    req->cert_warning = 0;
    req->cert_warning_text[0] = '\0';
    req->redirect_count = 0;
    req->reused_connection = 0;
    req->from_cache = 0;
    req->cache_status = BNET_CACHE_STATUS_NONE;
    req->cors_blocked = 0;
    req->mixed_content_blocked = 0;
    req->hsts_upgraded = 0;
    req->cors_allow_origin[0] = '\0';
    req->cors_allow_credentials[0] = '\0';
    req->cors_allow_methods[0] = '\0';
    req->cors_allow_headers[0] = '\0';
    req->response_referrer_policy[0] = '\0';
    req->if_none_match = NULL;
    req->if_modified_since = NULL;
    if (!http_method_valid(req->method))
        return http_fail(req, BNET_ERR_INVALID, "invalid HTTP method");
    if (http_method_has_body(req->method) && !req->body && req->body_len > 0)
        return http_fail(req, BNET_ERR_INVALID, "request body pointer is NULL");
    if (req->priority < 0) req->priority = bnet_priority_for_resource(req->resource_type);

    bnet_limiter_t* limiter = (bnet_limiter_t*)req->limiter;
    if (limiter) {
        int lrc = bnet_limiter_begin(limiter, req->priority);
        if (lrc != 0) {
            const char* msg = bnet_limiter_message(limiter);
            return http_fail(req, BNET_ERR_LIMIT, msg && msg[0] ? msg : "per-tab network limit exceeded");
        }
    }

    int rc = BNET_OK;
    int dedup = 0;
    char key[BNET_MAX_URL];
    bnet_cache_t* cache = NULL;
    key[0] = '\0';
    if (!req->disable_cache && req->cache_mode != BNET_CACHE_MODE_NO_STORE &&
        req->cache_mode != BNET_CACHE_MODE_BYPASS && req->method == BNET_METHOD_GET &&
        req->stream == NULL) {
        cache = bnet_cache_global();
        if (cache) {
            bnet_url_t u;
            if (bnet_url_parse(url, &u) == BNET_OK &&
                bnet_url_serialize(&u, key, sizeof(key)) == 0)
                dedup = 1;
        }
    }
    if (!dedup) {
        rc = bnet_fetch_core(url, req, out_body, out_len);
    } else {
        /* Coalesce identical in-flight GETs: one owner performs the fetch;
         * waiters re-check the cache after the owner publishes/leaves. */
        uint64_t limit_ms = req->timeout_ms > 0 ? (uint64_t)req->timeout_ms
                                                : (uint64_t)BNET_DEFAULT_TIMEOUT_MS;
        uint64_t waited = 0;
        for (;;) {
            int role = bnet_cache_inflight_enter(cache, key);
            if (role == 1) {
                rc = bnet_fetch_core(url, req, out_body, out_len);
                bnet_cache_inflight_leave(cache, key);
                break;
            }
            if (role < 0) {
                rc = bnet_fetch_core(url, req, out_body, out_len);
                break;
            }
            if (waited >= limit_ms) {
                rc = http_fail(req, BNET_ERR_TIMEOUT, "timed out waiting for in-flight request");
                break;
            }
            uint64_t slice = 100;
            if (slice > limit_ms - waited) slice = limit_ms - waited;
            (void)bnet_cache_inflight_wait(cache, key, slice);
            waited += slice;
        }
    }
    if (limiter) bnet_limiter_end(limiter, rc == BNET_OK ? req->received : 0);
    return rc;
}
