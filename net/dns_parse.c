/* Pure DNS wire-format parsing (no kernel dependencies; host-testable). */
#include "dns_parse.h"
#include <string.h>

#define DNS_MAX_NAME 253
#define DNS_MAX_IPS  8

static char dns_lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static int label_char(char c) {
    c = dns_lower(c);
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
}

int dns_hostname_valid(const char* name, size_t len) {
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

void dns_name_normalize(const char* in, char* out, size_t cap) {
    if (!in || !out || cap == 0) return;
    size_t n = strlen(in);
    if (n && in[n - 1] == '.') n--;
    if (n >= cap) n = cap - 1;
    for (size_t i = 0; i < n; ++i) out[i] = dns_lower(in[i]);
    out[n] = 0;
}

int dns_ipv4_literal(const char* s, uint32_t* out) {
    if (!s) return 0;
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
    if (out) *out = ip;
    return 1;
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

static int dns_addr_usable(uint32_t ip) {
    /* Same predicate as net_is_unicast(): reject 0/8, loopback and >= 224/4. */
    return ip >= 0x01000000u && (ip >> 24) != 127 && ip < 0xe0000000u;
}

int dns_parse_a_records(const uint8_t* p, size_t len, const char* want,
                        uint32_t* out_ips, int max_ips, int* out_count,
                        uint32_t* out_ttl, int* out_negative) {
    if (out_count) *out_count = 0;
    if (out_negative) *out_negative = 0;
    if (!p || !want || !out_ips || len < 12) return -1;
    if (max_ips > DNS_MAX_IPS) max_ips = DNS_MAX_IPS;
    uint16_t flags = read16(p + 2), answers = read16(p + 6);
    if ((flags & 0x8000u) == 0) return -1;
    uint16_t rcode = flags & 15u;
    if (rcode != 0) {
        if (out_negative) *out_negative = (rcode == 3) ? 1 : 2;
        return 0;
    }
    if (answers > 64) return -1;
    char wanted[DNS_MAX_NAME + 1], name[DNS_MAX_NAME + 1], alias[DNS_MAX_NAME + 1];
    strncpy(wanted, want, DNS_MAX_NAME);
    wanted[DNS_MAX_NAME] = 0;
    size_t start = 12;
    if (read_name(p, len, &start, name) || strcmp(wanted, name) ||
        len - start < 4) return -1;
    if (read16(p + start) != 1 || read16(p + start + 2) != 1) return -1;
    start += 4;

    for (unsigned hop = 0; hop < 8; ++hop) {
        size_t off = start;
        alias[0] = 0;
        int count = 0;
        uint32_t ttl_min = 0;
        for (unsigned i = 0; i < answers; ++i) {
            if (read_name(p, len, &off, name) || len - off < 10) return -1;
            uint16_t type = read16(p + off), cls = read16(p + off + 2);
            uint32_t ttl = ((uint32_t)read16(p + off + 4) << 16) | read16(p + off + 6);
            uint16_t size = read16(p + off + 8);
            off += 10;
            if (size > len - off) return -1;
            if (cls == 1 && strcmp(name, wanted) == 0) {
                if (type == 1 && size == 4) {
                    uint32_t address = ((uint32_t)read16(p + off) << 16) | read16(p + off + 2);
                    if (dns_addr_usable(address)) {
                        int dup = 0;
                        for (int k = 0; k < count; ++k) {
                            if (out_ips[k] == address) { dup = 1; break; }
                        }
                        if (!dup && count < max_ips) {
                            out_ips[count++] = address;
                            if (ttl_min == 0 || ttl < ttl_min) ttl_min = ttl;
                        }
                    }
                } else if (type == 5 && size && !alias[0]) {
                    size_t end = off;
                    if (read_name(p, len, &end, alias) || end != off + size) return -1;
                }
            }
            off += size;
        }
        if (count > 0) {
            if (out_count) *out_count = count;
            if (out_ttl) *out_ttl = ttl_min ? ttl_min : 60u;
            return 1;
        }
        if (!alias[0] || strcmp(alias, wanted) == 0) break;
        strncpy(wanted, alias, DNS_MAX_NAME);
        wanted[DNS_MAX_NAME] = 0;
    }
    if (out_negative) *out_negative = 1; /* NODATA / CNAME chain without A */
    return 0;
}
