/* DNS over UDP: one question, A records and bounded CNAME chains. */
#include "net_internal.h"
#include "string.h"

#define DNS_MAX_NAME 253
static uint16_t query_id, query_port;

static uint16_t read16(const uint8_t* p) { return ((uint16_t)p[0] << 8) | p[1]; }

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c; }
static int label_char(char c) {
    c = lower(c);
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
}

int net_dns_valid_name(const char* name, size_t len) {
    if (!len || len > DNS_MAX_NAME + 1) return 0;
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

void net_dns_start(uint64_t now) {
    uint32_t seed = (uint32_t)(now ^ (now >> 32)) ^ (net_job.handle * 0x9e3779b9u);
    query_id = (uint16_t)(seed >> 16);
    query_port = (uint16_t)(49152 + (seed & 0x3fffu));
    net_dns_tick(now);
}

void net_dns_tick(uint64_t now) {
    if (now < net_job.retry_at) return;
    uint8_t packet[272] = { (uint8_t)(query_id >> 8), (uint8_t)query_id, 1, 0, 0, 1 };
    const char* name = net_job.request.data;
    size_t len = net_job.request.length, pos = 12;
    for (size_t i = 0; i < len;) {
        size_t start = i;
        while (i < len && name[i] != '.') ++i;
        packet[pos++] = (uint8_t)(i - start);
        memcpy(packet + pos, name + start, i - start);
        pos += i - start;
        ++i;
    }
    packet[pos++] = 0;
    packet[pos++] = 0; packet[pos++] = 1;
    packet[pos++] = 0; packet[pos++] = 1;
    if (net_udp_send(g_ip, g_dns, query_port, 53, packet, pos, net_job.mac) == 0)
        ++net_job.attempts;
    net_job.retry_at = now + 1000 * NET_MS;
}

static int read_name(const uint8_t* p, size_t len, size_t* off, char out[DNS_MAX_NAME + 1]) {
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
                out[count++] = lower(c);
            }
        }
    }
    return -1;
}

void net_dns_input(uint32_t src, uint32_t dst, uint16_t port, const void* packet, size_t len) {
    if (src != g_dns || dst != g_ip || port != query_port || !net_job.handle || net_job.status ||
        !net_job.attempts || net_job.request.operation != NEKO_NET_RESOLVE || len < 12) return;
    const uint8_t* p = packet;
    uint16_t flags = read16(p + 2), answers = read16(p + 6);
    if (read16(p) != query_id || (flags & 0xfa00) != 0x8000 || read16(p + 4) != 1 || answers > 48) return;
    char wanted[DNS_MAX_NAME + 1], name[DNS_MAX_NAME + 1], alias[DNS_MAX_NAME + 1];
    size_t n = net_job.request.length;
    if (net_job.request.data[n - 1] == '.') --n;
    for (size_t i = 0; i < n; ++i) wanted[i] = lower(net_job.request.data[i]);
    wanted[n] = 0;
    size_t start = 12;
    if (read_name(p, len, &start, name) || strcmp(wanted, name) || len - start < 4 ||
        read16(p + start) != 1 || read16(p + start + 2) != 1) return;
    if (flags & 15) { net_job.status = -NEKO_ENOENT; return; }
    start += 4;
    for (unsigned hop = 0; hop < 8; ++hop) {
        size_t off = start;
        uint32_t ip = 0;
        alias[0] = 0;
        for (unsigned i = 0; i < answers; ++i) {
            if (read_name(p, len, &off, name) || len - off < 10) return;
            uint16_t type = read16(p + off), cls = read16(p + off + 2), size = read16(p + off + 8);
            off += 10;
            if (size > len - off) return;
            if (cls == 1 && !strcmp(name, wanted)) {
                if (!ip && type == 1 && size == 4) {
                    uint32_t address = ((uint32_t)read16(p + off) << 16) | read16(p + off + 2);
                    if (net_is_unicast(address)) ip = address;
                } else if (!alias[0] && type == 5 && size) {
                    size_t end = off;
                    if (read_name(p, len, &end, alias) || end != off + size) return;
                }
            }
            off += size;
        }
        if (ip && !alias[0]) { net_job.value = ip; net_job.status = 1; return; }
        if (ip || !alias[0] || !strcmp(alias, wanted)) break;
        strcpy(wanted, alias);
    }
    net_job.status = -NEKO_ENOENT;
}
