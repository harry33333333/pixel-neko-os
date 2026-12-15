/*
 * URL helpers shared by the HTTP transport and the host-testable browser
 * services (same-origin checks, storage origins, referrers, cache keys).
 * Extracted verbatim from http.c (v2 behaviour preserved).
 */
#include "browser_net.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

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

int bnet_url_serialize(const bnet_url_t* u, char* out, size_t cap) {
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
    if (bnet_url_serialize(&u, out, out_cap) != 0) return BNET_ERR_INVALID;
    return BNET_OK;
}
