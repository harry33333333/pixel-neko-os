/* Outbound TCP: one connection, one in-flight request segment. No listeners,
 * persistent sockets, receive reordering, window scaling or TLS. */
#include "net_internal.h"
#include "string.h"
#include "cpu.h"

#define TCP_FIN 0x01u
#define TCP_SYN 0x02u
#define TCP_RST 0x04u
#define TCP_PSH 0x08u
#define TCP_ACK 0x10u
#define TCP_RETRY (650 * NET_MS)

struct __attribute__((packed)) tcp_header {
    uint16_t src_port, dst_port;
    uint32_t seq, ack;
    uint8_t offset, flags;
    uint16_t window, checksum, urgent;
};

static struct tcp_connection {
    enum { TCP_IDLE, TCP_SYN_SENT, TCP_OPEN, TCP_LAST_ACK } state;
    uint32_t snd_next, rcv_next;
    uint16_t local_port, peer_window, peer_mss;
    size_t written, in_flight, received;
} tcp;
static uint8_t response[NEKO_NET_REPLY_MAX];

static int tcp_send(uint32_t seq, uint8_t flags, size_t len) {
    uint8_t segment[sizeof(struct tcp_header) + NEKO_NET_REQUEST_MAX];
    size_t avail = sizeof(response) - tcp.received;
    /* Allow a final FIN even when the response was exactly the size limit. */
    uint16_t window = avail > 4096 ? 4096 : (avail ? (uint16_t)avail : 1);
    struct tcp_header h = {
        .src_port = net_htons(tcp.local_port), .dst_port = net_htons((uint16_t)net_job.request.port),
        .seq = net_htonl(seq), .ack = net_htonl(tcp.rcv_next), .offset = 5u << 4,
        .flags = flags, .window = net_htons(window)
    };
    if (flags == TCP_SYN) {
        h.offset = 6u << 4;
        segment[20] = 2;
        segment[21] = 4;
        segment[22] = (uint8_t)(1460 >> 8);
        segment[23] = (uint8_t)1460;
        len = 4;
    } else if (len) {
        memcpy(segment + sizeof(h), net_job.request.data + tcp.written, len);
    }
    memcpy(segment, &h, sizeof(h));
    size_t total = sizeof(h) + len;
    uint16_t check = net_transport_checksum(g_ip, net_job.request.ip, 6, segment, total);
    segment[16] = (uint8_t)(check >> 8);
    segment[17] = (uint8_t)check;
    return net_ipv4_send_raw(g_ip, net_job.request.ip, 6, segment, total, net_job.mac);
}

void net_tcp_start(uint64_t now) {
    uint32_t seed = (uint32_t)(now ^ (now >> 32)) ^ (net_job.handle * 0x9e3779b9u);
    memset(&tcp, 0, sizeof(tcp));
    tcp.state = TCP_SYN_SENT;
    tcp.local_port = (uint16_t)(49152u + (seed & 0x3fffu));
    tcp.snd_next = seed;
    tcp.peer_mss = 536;
    net_tcp_tick(now);
}

void net_tcp_tick(uint64_t now) {
    if (now < net_job.retry_at) return;
    int rc;
    if (tcp.state == TCP_SYN_SENT) {
        rc = tcp_send(tcp.snd_next, TCP_SYN, 0);
    } else if (tcp.state == TCP_OPEN && tcp.written < net_job.request.length) {
        if (!tcp.in_flight) {
            size_t len = net_job.request.length - tcp.written;
            if (len > tcp.peer_mss) len = tcp.peer_mss;
            if (len > tcp.peer_window) len = tcp.peer_window;
            if (!len) return;
            tcp.in_flight = len;
        }
        rc = tcp_send(tcp.snd_next, TCP_ACK | TCP_PSH, tcp.in_flight);
    } else if (tcp.state == TCP_LAST_ACK) {
        rc = tcp_send(tcp.snd_next, TCP_ACK | TCP_FIN, 0);
    } else {
        return;
    }
    net_job.retry_at = now + (rc ? 10 * NET_MS : TCP_RETRY);
}

static int tcp_options(const uint8_t* options, size_t len) {
    for (size_t i = 0; i < len;) {
        uint8_t kind = options[i++];
        if (!kind) break;
        if (kind == 1) continue;
        if (i == len) return -1;
        uint8_t size = options[i++];
        if (size < 2 || (size_t)(size - 2) > len - i) return -1;
        if (kind == 2 && size == 4) {
            unsigned val = ((unsigned)options[i] << 8) | options[i + 1];
            if (!val) return -1;
            tcp.peer_mss = (uint16_t)val;
        }
        i += size - 2;
    }
    return 0;
}

void net_tcp_input(uint32_t src, uint32_t dst, const void* data, size_t len) {
    if (!net_job.handle || net_job.status || tcp.state == TCP_IDLE ||
        src != net_job.request.ip || len < sizeof(struct tcp_header)) return;
    const struct tcp_header* h = data;
    size_t header_len = (h->offset >> 4) * 4u;
    if (header_len < sizeof(*h) || header_len > len ||
        h->src_port != net_htons((uint16_t)net_job.request.port) || h->dst_port != net_htons(tcp.local_port) ||
        net_transport_checksum(src, dst, 6, data, len)) return;
    size_t size = len - header_len;
    uint32_t ack = net_ntohl(h->ack), seq = net_ntohl(h->seq);
    uint64_t now = cpu_monotonic_ns();
    if (tcp.state == TCP_SYN_SENT) {
        if (!(h->flags & TCP_ACK) || ack != tcp.snd_next + 1) return;
        if (h->flags & TCP_RST) { net_job.status = -NEKO_ENOENT; return; }
        if (!(h->flags & TCP_SYN) || (h->flags & TCP_FIN) || size ||
            tcp_options((const uint8_t*)data + sizeof(*h), header_len - sizeof(*h))) return;
        tcp.snd_next = ack;
        tcp.rcv_next = seq + 1;
        tcp.peer_window = net_ntohs(h->window);
        tcp.state = TCP_OPEN;
        net_job.retry_at = 0;
        if (net_job.request.operation == NEKO_NET_TCP_PROBE) {
            net_job.status = tcp_send(tcp.snd_next, TCP_ACK, 0) ? -NEKO_EAGAIN : 1;
            tcp_send(tcp.snd_next, TCP_RST | TCP_ACK, 0);
            tcp.state = TCP_IDLE;
        } else if (tcp.peer_window) {
            net_tcp_tick(now); /* ACK is piggybacked on the first request segment. */
        } else {
            tcp_send(tcp.snd_next, TCP_ACK, 0);
        }
        return;
    }
    if (h->flags & TCP_RST) {
        if (seq == tcp.rcv_next) { net_job.status = -NEKO_ENOENT; tcp.state = TCP_IDLE; }
        return;
    }
    if (h->flags & TCP_SYN) {
        tcp_send(tcp.snd_next + (uint32_t)tcp.in_flight, TCP_ACK, 0);
        return;
    }
    if (!(h->flags & TCP_ACK)) return;
    if (tcp.state == TCP_LAST_ACK) {
        if (seq == tcp.rcv_next && ack == tcp.snd_next + 1) {
            net_job.value = (uint32_t)tcp.received;
            net_job.status = 1;
            tcp.state = TCP_IDLE;
        } else if (h->flags & TCP_FIN) {
            tcp_send(tcp.snd_next, TCP_ACK | TCP_FIN, 0);
        }
        return;
    }
    uint32_t end = tcp.snd_next + (uint32_t)tcp.in_flight;
    if ((int32_t)(ack - end) > 0 || (int32_t)(ack - tcp.snd_next) < 0) return;
    if (seq == tcp.rcv_next) tcp.peer_window = net_ntohs(h->window);
    if (tcp.in_flight && ack == end) {
        tcp.snd_next = ack;
        tcp.written += tcp.in_flight;
        tcp.in_flight = 0;
        net_job.retry_at = 0;
    }
    if (size || (h->flags & TCP_FIN)) {
        if (seq == tcp.rcv_next) {
            if (size > sizeof(response) - tcp.received) {
                net_job.status = -NEKO_ENOSPC;
                return;
            }
            memcpy(response + tcp.received, (const uint8_t*)data + header_len, size);
            tcp.received += size;
            tcp.rcv_next += (uint32_t)size;
            if (h->flags & TCP_FIN) {
                if (tcp.written != net_job.request.length) { net_job.status = -NEKO_ENOENT; return; }
                ++tcp.rcv_next;
                tcp.state = TCP_LAST_ACK;
                net_job.retry_at = 0;
                net_tcp_tick(now);
                return;
            }
        }
        /* Drop out-of-order data, then ask the sender for the next byte. */
        tcp_send(tcp.snd_next + (uint32_t)tcp.in_flight, TCP_ACK, 0);
    }
    net_tcp_tick(now);
}

void net_tcp_reset(void) {
    if (tcp.state == TCP_OPEN || tcp.state == TCP_LAST_ACK)
        tcp_send(tcp.snd_next + (uint32_t)tcp.in_flight, TCP_RST | TCP_ACK, 0);
    tcp.state = TCP_IDLE;
    tcp.received = 0;
}

size_t net_tcp_received(void) { return tcp.received; }

size_t net_tcp_read(size_t offset, void* dst, size_t cap) {
    if (offset >= tcp.received) return 0;
    if (cap > tcp.received - offset) cap = tcp.received - offset;
    memcpy(dst, response + offset, cap);
    return cap;
}
