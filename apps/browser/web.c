/* Bounded HTTP and URL handling for the Ring 3 static browser. */
#include "web.h"
#include <pxe/str.h>

static int digit(char c) { return c >= '0' && c <= '9'; }
static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static int space(char c) { return c == ' ' || c == '\t'; }
static int eq(const char* s, size_t n, const char* lit) {
    for (size_t i = 0; i < n; ++i) if (!lit[i] || lower(s[i]) != lit[i]) return 0;
    return lit[n] == 0;
}

static int ipv4(const char* host, uint32_t* out) {
    uint32_t ip = 0;
    for (unsigned part = 0; part < 4; ++part) {
        unsigned octet = 0, n = 0;
        while (digit(*host)) {
            octet = octet * 10 + (unsigned)(*host++ - '0');
            if (++n > 3 || octet > 255) return 0;
        }
        if (!n || *host != (part == 3 ? 0 : '.')) return 0;
        ip = (ip << 8) | octet;
        if (part != 3) ++host;
    }
    if (!ip) return 0;
    *out = ip;
    return 1;
}

int web_url_parse(const char* address, web_url_t* out) {
    size_t len = strlen(address);
    if (!len || len >= WEB_URL_CAP) return WEB_INVALID;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)address[i];
        if (c <= 32 || c >= 127 || c == '\\') return WEB_INVALID;
    }
    const char* p = address;
    if (len >= 7 && eq(p, 7, "http://")) p += 7;
    else {
        const char* colon = strchr(p, ':');
        const char* slash = strchr(p, '/');
        if ((colon && (!slash || colon < slash) && !strncmp(colon, "://", 3)) ||
            !strncmp(p, "//", 2)) return WEB_UNSUPPORTED;
    }
    memset(out, 0, sizeof(*out));
    out->port = 80;
    size_t host_len = 0, label = 0;
    while (*p && *p != '/' && *p != ':' && *p != '?' && *p != '#') {
        char c = lower(*p++);
        if (host_len + 1 >= sizeof(out->host)) return WEB_INVALID;
        if (c == '.') {
            if (!label || out->host[host_len - 1] == '-') return WEB_INVALID;
            label = 0;
        } else {
            if (!(digit(c) || (c >= 'a' && c <= 'z') || (label && c == '-')) || ++label > 63)
                return WEB_INVALID;
        }
        out->host[host_len++] = c;
    }
    if (!label || out->host[host_len - 1] == '-') return WEB_INVALID;
    if (*p == ':') {
        ++p;
        unsigned port = 0;
        if (!digit(*p)) return WEB_INVALID;
        while (digit(*p)) {
            port = port * 10 + (unsigned)(*p++ - '0');
            if (port > 65535) return WEB_INVALID;
        }
        if (!port || (*p && *p != '/' && *p != '?' && *p != '#')) return WEB_INVALID;
        out->port = (uint16_t)port;
    }
    (void)ipv4(out->host, &out->ip);
    size_t n = 0;
    if (*p != '/') out->target[n++] = '/';
    while (*p && *p != '#') {
        if (n + 1 >= sizeof(out->target)) return WEB_INVALID;
        out->target[n++] = *p++;
    }
    out->target[n] = 0;
    return WEB_OK;
}

struct builder { char* p; size_t len; };
static int append(struct builder* b, const char* s, size_t n) {
    if (n >= WEB_URL_CAP - b->len) return -1;
    memcpy(b->p + b->len, s, n);
    b->len += n; b->p[b->len] = 0;
    return 0;
}

static size_t path_len(const char* path) {
    size_t i = 0;
    while (path[i] && path[i] != '?' && path[i] != '#') ++i;
    return i;
}

static void normalize(char* path) {
    size_t read = 1, written = 1;
    while (path[read] && path[read] != '?') {
        size_t start = read;
        while (path[read] && path[read] != '?' && path[read] != '/') ++read;
        size_t len = read - start;
        int slash = path[read] == '/';
        if (len == 2 && path[start] == '.' && path[start + 1] == '.') {
            if (written > 1) {
                --written;
                while (written > 1 && path[written - 1] != '/') --written;
            }
        } else if (len != 1 || path[start] != '.') {
            memmove(path + written, path + start, len);
            written += len;
            if (slash) path[written++] = '/';
        }
        if (slash) ++read;
    }
    memmove(path + written, path + read, strlen(path + read) + 1);
}

int web_follow(const web_url_t* current, const char* ref, char out[WEB_URL_CAP]) {
    size_t len = strlen(ref);
    if (!len || len >= WEB_URL_CAP || *ref == '#') return WEB_UNSUPPORTED;
    struct builder b = { out, 0 };
    if (len >= 7 && eq(ref, 7, "http://")) {
        if (append(&b, ref, len)) return WEB_INVALID;
    } else if (ref[0] == '/' && ref[1] == '/') {
        if (append(&b, "http:", 5) || append(&b, ref, len)) return WEB_INVALID;
    } else {
        size_t first = path_len(ref);
        for (size_t i = 0; i < first && ref[i] != '/'; ++i) if (ref[i] == ':') return WEB_UNSUPPORTED;
        if (append(&b, "http://", 7) || append(&b, current->host, strlen(current->host))) return WEB_INVALID;
        if (current->port != 80) {
            char digits[6]; size_t at = sizeof(digits);
            unsigned p = current->port;
            do { digits[--at] = (char)('0' + p % 10); p /= 10; } while (p);
            digits[--at] = ':';
            if (append(&b, digits + at, sizeof(digits) - at)) return WEB_INVALID;
        }
        size_t origin = b.len;
        if (*ref != '/') {
            size_t dir = path_len(current->target);
            if (*ref != '?') while (dir && current->target[dir - 1] != '/') --dir;
            if (append(&b, current->target, dir)) return WEB_INVALID;
        }
        if (append(&b, ref, len)) return WEB_INVALID;
        normalize(out + origin);
    }
    web_url_t target;
    return web_url_parse(out, &target);
}

static char* line_end(char* p, char* end) {
    while (end - p >= 2) {
        if (p[0] == '\r' && p[1] == '\n') return p;
        ++p;
    }
    return NULL;
}

static int decimal(const char* p, const char* end, size_t max, size_t* n) {
    if (p == end) return -1;
    size_t v = 0;
    for (; p != end; ++p) {
        if (!digit(*p)) return -1;
        size_t d = (size_t)(*p - '0');
        if (d > max || v > (max - d) / 10) return -1;
        v = 10 * v + d;
    }
    *n = v;
    return 0;
}

/* A validation pass must not change the receive buffer. Compact the chunks
 * only after the terminating empty chunk and all trailers have arrived. */
static int unchunk(char* start, char* end, size_t* out, int compact) {
    char* p = start;
    char* write = start;
    while (p < end) {
        char* stop = line_end(p, end);
        if (!stop) return end - p <= 128 ? WEB_INCOMPLETE : WEB_INVALID;
        if (stop == p || stop - p > 128) return WEB_INVALID;
        size_t n = 0;
        unsigned digits = 0;
        while (p < stop && *p != ';') {
            char c = lower(*p++);
            unsigned d;
            if (digit(c)) d = (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
            else return WEB_INVALID;
            if (n > (65536u - d) / 16u) return WEB_INVALID;
            n = n * 16 + d;
            ++digits;
        }
        if (!digits) return WEB_INVALID;
        p = stop + 2;
        if (!n) {
            for (unsigned i = 0; i < 64; ++i) {
                stop = line_end(p, end);
                if (!stop) return WEB_INCOMPLETE;
                if (stop == p) {
                    if (stop + 2 != end) return WEB_INVALID;
                    *out = (size_t)(write - start);
                    return WEB_OK;
                }
                p = stop + 2;
            }
            return WEB_INVALID;
        }
        if ((size_t)(end - p) < n + 2) return WEB_INCOMPLETE;
        if (p[n] != '\r' || p[n + 1] != '\n') return WEB_INVALID;
        if (compact) memmove(write, p, n);
        write += n; p += n + 2;
    }
    return WEB_INCOMPLETE;
}

int web_http_parse(char* buffer, size_t size, int closed, web_response_t* out) {
    memset(out, 0, sizeof(*out));
    if (!buffer || size > 65536) return WEB_INVALID;
    int incomplete = closed || size == 65536 ? WEB_INVALID : WEB_INCOMPLETE;
    if (size < 16) return incomplete;
    char* end = buffer + size;
    char* p = line_end(buffer, end);
    size_t code;
    if (!p) return size <= 8192 ? incomplete : WEB_INVALID;
    if (p - buffer < 12 || (memcmp(buffer, "HTTP/1.0 ", 9) && memcmp(buffer, "HTTP/1.1 ", 9)) ||
        decimal(buffer + 9, buffer + 12, 599, &code) || code < 100 ||
        (p != buffer + 12 && buffer[12] != ' ')) return WEB_INVALID;
    out->status = (int)code;
    size_t content_length = 0;
    int has_length = 0, chunked = 0, type = -1, unsupported_encoding = 0;
    p += 2;
    for (;;) {
        char* stop = line_end(p, end);
        if (!stop) return size <= 8192 ? incomplete : WEB_INVALID;
        if (stop - buffer > 8192) return WEB_INVALID;
        if (stop == p) { p += 2; break; }
        char* colon = p;
        while (colon < stop && *colon != ':') {
            unsigned char c = (unsigned char)*colon;
            if (c <= 32 || c >= 127) return WEB_INVALID;
            ++colon;
        }
        if (colon == stop || colon == p) return WEB_INVALID;
        char* value = colon + 1;
        while (value < stop && space(*value)) ++value;
        char* last = stop;
        while (last > value && space(last[-1])) --last;
        for (char* s = value; s < last; ++s)
            if (((unsigned char)*s < 32 && *s != '\t') || *s == 127) return WEB_INVALID;
        size_t key_len = (size_t)(colon - p), n = (size_t)(last - value);
        if (eq(p, key_len, "content-length")) {
            if (has_length || decimal(value, last, 65536, &content_length)) return WEB_INVALID;
            has_length = 1;
        } else if (eq(p, key_len, "transfer-encoding")) {
            if (chunked || !eq(value, n, "chunked")) return WEB_UNSUPPORTED;
            chunked = 1;
        } else if (eq(p, key_len, "content-encoding")) {
            if (!eq(value, n, "identity")) unsupported_encoding = 1;
        } else if (eq(p, key_len, "location")) {
            if (out->location[0] || n >= sizeof(out->location)) return WEB_INVALID;
            memcpy(out->location, value, n);
        } else if (eq(p, key_len, "content-type")) {
            char* semi = value;
            while (semi < last && *semi != ';' && !space(*semi)) ++semi;
            size_t media = (size_t)(semi - value);
            if (eq(value, media, "text/html")) type = 1;
            else if (eq(value, media, "text/plain")) type = 0;
            else type = 2;
        }
        p = stop + 2;
    }
    if ((code == 301 || code == 302 || code == 303 || code == 307 || code == 308) && out->location[0])
        return WEB_REDIRECT;
    if (chunked && has_length) return WEB_INVALID;
    if (code < 200 || code == 304 || type == 2 || unsupported_encoding) return WEB_UNSUPPORTED;
    size_t length = (size_t)(end - p);
    if (has_length && length < content_length) return incomplete;
    if (has_length && length > content_length) return WEB_INVALID;
    if (chunked) {
        int rc = unchunk(p, end, &length, 0);
        if (rc == WEB_INCOMPLETE) return incomplete;
        if (rc != WEB_OK || unchunk(p, end, &length, 1) != WEB_OK) return WEB_INVALID;
    } else if (!has_length && !closed && code != 204) {
        return incomplete;
    }
    out->body = p;
    out->length = length;
    out->html = type == 1;
    return WEB_OK;
}
