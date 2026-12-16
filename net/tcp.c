/* Full-duplex TCP: multiple sockets, window scaling, out-of-order reassembly,
 * Jacobson/Karels RTT/RTO estimation and basic Reno congestion control. */
#include "socket_internal.h"
#include "string.h"
#include "cpu.h"
#include "random.h"

#define TCP_FIN 0x01u
#define TCP_SYN 0x02u
#define TCP_RST 0x04u
#define TCP_PSH 0x08u
#define TCP_ACK 0x10u
#define TCP_URG 0x20u

struct __attribute__((packed)) tcp_header {
    uint16_t src_port, dst_port;
    uint32_t seq, ack;
    uint8_t offset, flags;
    uint16_t window, checksum, urgent;
};

static inline int seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static inline int seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }
static inline int seq_gt(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }
static inline int seq_ge(uint32_t a, uint32_t b) { return (int32_t)(a - b) >= 0; }

static uint16_t tcp_window_field(const net_socket_t* s) {
    size_t avail = s->rx_cap - s->rx_len;
    size_t scale = 0;
    if (s->wscale_ok && s->state != TCP_SYN_SENT && s->state != TCP_CLOSED &&
        s->state != TCP_SYN_SENT)
        scale = s->rcv_wscale;
    avail >>= scale;
    if (avail > 65535) avail = 65535;
    return (uint16_t)avail;
}

static int tcp_send_raw(net_socket_t* s, uint32_t seq, uint8_t flags,
                        const uint8_t* data, size_t len) {
    netif_t* nif = net_find_iface_by_id(s->iface_id);
    if (!nif) nif = net_get_default_iface();
    if (!nif || !nif->ip || !s->local_ip) return -1;
    if (len > s->peer_mss) len = s->peer_mss;
    if (len > NET_IPV4_MTU - 60) len = NET_IPV4_MTU - 60;
    uint8_t segment[NET_IPV4_MTU - 20];
    size_t header_len = sizeof(struct tcp_header);
    uint8_t options[12];
    size_t opt_len = 0;
    if (flags & TCP_SYN) {
        options[0] = 2; options[1] = 4;
        options[2] = (uint8_t)(s->our_mss >> 8);
        options[3] = (uint8_t)(s->our_mss & 0xff);
        options[4] = 3; options[5] = 3; options[6] = s->rcv_wscale;
        options[7] = 1; options[8] = 1; options[9] = 4; options[10] = 2; options[11] = 0;
        opt_len = sizeof(options);
    }
    if (header_len + opt_len + len > sizeof(segment)) return -1;
    struct tcp_header h;
    memset(&h, 0, sizeof(h));
    h.src_port = net_htons(s->local_port);
    h.dst_port = net_htons(s->remote_port);
    h.seq = net_htonl(seq);
    h.ack = net_htonl((flags & TCP_ACK) ? s->rcv_nxt : 0);
    h.offset = (uint8_t)(((header_len + opt_len) / 4u) << 4);
    h.flags = flags;
    h.window = net_htons(tcp_window_field(s));
    memcpy(segment, &h, sizeof(h));
    if (opt_len) memcpy(segment + sizeof(h), options, opt_len);
    if (len) memcpy(segment + sizeof(h) + opt_len, data, len);
    size_t total = sizeof(h) + opt_len + len;
    uint16_t check = net_transport_checksum(s->local_ip, s->remote_ip, 6, segment, total);
    segment[16] = (uint8_t)(check >> 8);
    segment[17] = (uint8_t)check;

    uint32_t hop = net_route_next_hop(nif, s->remote_ip);
    if (!hop) return -1;
    uint8_t mac[6];
    if (!net_arp_resolve(nif, hop, mac, cpu_monotonic_ns())) return -1;
    return net_ipv4_send_raw(nif, s->local_ip, s->remote_ip, 6, segment, total, mac);
}

static void tcp_send_ack(net_socket_t* s) {
    if (s->state == TCP_CLOSED) return;
    (void)tcp_send_raw(s, s->snd_nxt, TCP_ACK, NULL, 0);
    s->last_ack_sent = cpu_monotonic_ns();
}

static void tcp_ring_write(net_socket_t* s, const uint8_t* data, size_t len) {
    if (!len) return;
    size_t tail = (s->rx_head + s->rx_len) % s->rx_cap;
    size_t first = s->rx_cap - tail;
    if (first > len) first = len;
    memcpy(s->rx_buf + tail, data, first);
    if (len > first) memcpy(s->rx_buf, data + first, len - first);
    s->rx_len += len;
}

static void tcp_ring_tx_append(net_socket_t* s, const uint8_t* data, size_t len) {
    if (!len) return;
    size_t tail = (s->tx_head + s->tx_len) % s->tx_cap;
    size_t first = s->tx_cap - tail;
    if (first > len) first = len;
    memcpy(s->tx_buf + tail, data, first);
    if (len > first) memcpy(s->tx_buf, data + first, len - first);
    s->tx_len += len;
}

static void tcp_ring_tx_consume(net_socket_t* s, size_t len) {
    if (len > s->tx_len) len = s->tx_len;
    s->tx_head = (s->tx_head + len) % s->tx_cap;
    s->tx_len -= len;
}

static void tcp_free_ooo(net_socket_t* s) {
    for (int i = 0; i < TCP_OOO_MAX; ++i) {
        if (s->ooo[i].used && s->ooo[i].data) kfree(s->ooo[i].data);
        memset(&s->ooo[i], 0, sizeof(s->ooo[i]));
    }
    s->ooo_count = 0;
}

void net_tcp_socket_init(net_socket_t* s) {
    tcp_free_ooo(s);
    s->state = TCP_CLOSED;
    s->rx_head = s->rx_len = 0;
    s->tx_head = s->tx_len = 0;
    s->snd_wnd = 0;
    s->cwnd = 10u * s->our_mss;
    s->ssthresh = 65535;
    s->rto = 1000;
    s->dupacks = 0;
    s->rtt_active = 0;
    s->rtx_count = 0;
    s->rtx_at = 0;
    s->fin_pending = s->fin_sent = s->fin_acked = 0;
    s->peer_fin_pending = 0;
    s->rx_eof = 0;
    s->close_requested = 0;
    s->timewait_until = 0;
    s->error = 0;
    s->in_recovery = 0;
    s->keepalive_probes = 0;
    s->recover_seq = 0;
    s->rtx_flag = 0;
}

void net_tcp_socket_release(net_socket_t* s) {
    if (!s) return;
    tcp_free_ooo(s);
    s->rx_len = 0;
    s->tx_len = 0;
}

int net_tcp_connect_socket(net_socket_t* s) {
    if (!s || s->type != NEKO_SOCK_STREAM) return -NEKO_EINVAL;
    net_tcp_socket_init(s);
    s->iss = random_u32();
    s->snd_una = s->iss;
    s->snd_nxt = s->iss + 1;
    s->rcv_nxt = 0;
    s->peer_mss = 1460;
    s->our_mss = 1460;
    s->snd_wscale = 0;
    s->wscale_ok = 0;
    s->rcv_wscale = 7;
    s->state = TCP_SYN_SENT;
    uint64_t now = cpu_monotonic_ns();
    s->rtx_at = now + (uint64_t)s->rto * NET_MS;
    s->rtx_count = 0;
    s->connect_started_ns = now;
    if (!s->connect_timeout_ms) s->connect_timeout_ms = NEKO_SO_CONNECT_TIMEOUT_DEF;
    s->connect_deadline_ns = now + (uint64_t)s->connect_timeout_ms * NET_MS;
    s->last_keepalive_ns = now;
    s->keepalive_probes = 0;
    s->in_recovery = 0;
    (void)tcp_send_raw(s, s->iss, TCP_SYN, NULL, 0);
    return 0;
}

static void tcp_update_rtt(net_socket_t* s, uint64_t now) {
    if (!s->rtt_active || s->rtx_count) return;
    uint64_t elapsed_ns = now - s->rtt_ts;
    uint32_t sample = (uint32_t)(elapsed_ns / NET_MS);
    if (sample == 0) sample = 1;
    if (s->srtt == 0) {
        s->srtt = sample;
        s->rttvar = sample / 2;
    } else {
        uint32_t diff = s->srtt > sample ? s->srtt - sample : sample - s->srtt;
        s->rttvar = (3 * s->rttvar + diff) / 4;
        s->srtt = (7 * s->srtt + sample) / 8;
    }
    uint32_t rto = s->srtt + 4 * s->rttvar;
    if (rto < 200) rto = 200;
    if (rto > 60000) rto = 60000;
    s->rto = rto;
    s->rtt_active = 0;
}

static void tcp_retransmit(net_socket_t* s, uint64_t now) {
    if (s->tx_len > 0) {
        uint8_t tmp[1460];
        size_t n = s->tx_len < s->peer_mss ? s->tx_len : s->peer_mss;
        if (n > sizeof(tmp)) n = sizeof(tmp);
        for (size_t i = 0; i < n; ++i)
            tmp[i] = s->tx_buf[(s->tx_head + i) % s->tx_cap];
        (void)tcp_send_raw(s, s->snd_una, TCP_ACK | TCP_PSH, tmp, n);
    } else if (s->fin_sent) {
        (void)tcp_send_raw(s, s->fin_seq, TCP_ACK | TCP_FIN, NULL, 0);
    }
    if ((s->state == TCP_ESTABLISHED || s->state == TCP_CLOSE_WAIT ||
         s->state == TCP_FIN_WAIT_1 || s->state == TCP_LAST_ACK) &&
        (s->snd_una != s->snd_nxt || s->fin_sent)) {
        s->rtx_at = now + (uint64_t)s->rto * NET_MS;
    }
}

void net_tcp_output(net_socket_t* s) {
    if (!s || s->type != NEKO_SOCK_STREAM) return;
    if (s->state != TCP_ESTABLISHED && s->state != TCP_CLOSE_WAIT &&
        s->state != TCP_FIN_WAIT_1) return;
    uint64_t now = cpu_monotonic_ns();
    for (int guard = 0; guard < 32; ++guard) {
        uint32_t in_flight = s->snd_nxt - s->snd_una;
        uint32_t eff_wnd = s->snd_wnd;
        if (s->cwnd < eff_wnd) eff_wnd = s->cwnd;
        uint32_t sent_off = in_flight;
        if (s->fin_sent) sent_off -= 1;
        if (sent_off < s->tx_len && in_flight < eff_wnd) {
            uint32_t avail_wnd = eff_wnd - in_flight;
            size_t len = s->tx_len - sent_off;
            if (len > s->peer_mss) len = s->peer_mss;
            if (len > avail_wnd) len = avail_wnd;
            if (len == 0) break;
            uint8_t tmp[1460];
            if (len > sizeof(tmp)) len = sizeof(tmp);
            for (size_t i = 0; i < len; ++i)
                tmp[i] = s->tx_buf[(s->tx_head + sent_off + i) % s->tx_cap];
            if (in_flight == 0 && !s->rtt_active) {
                s->rtt_active = 1;
                s->rtt_ts = now;
            }
            int rc = tcp_send_raw(s, s->snd_nxt, TCP_ACK | TCP_PSH, tmp, len);
            if (rc != 0) {
                if (s->rtx_at == 0) s->rtx_at = now + (uint64_t)s->rto * NET_MS;
                break;
            }
            s->snd_nxt += (uint32_t)len;
            if (s->rtx_at == 0) s->rtx_at = now + (uint64_t)s->rto * NET_MS;
            continue;
        }
        if (s->fin_pending && !s->fin_sent &&
            (uint32_t)(s->snd_nxt - s->snd_una) == s->tx_len) {
            int rc = tcp_send_raw(s, s->snd_nxt, TCP_ACK | TCP_FIN, NULL, 0);
            if (rc != 0) {
                if (s->rtx_at == 0) s->rtx_at = now + (uint64_t)s->rto * NET_MS;
                break;
            }
            s->fin_seq = s->snd_nxt;
            s->fin_sent = 1;
            s->snd_nxt += 1;
            if (s->rtx_at == 0) s->rtx_at = now + (uint64_t)s->rto * NET_MS;
            if (s->state == TCP_ESTABLISHED) s->state = TCP_FIN_WAIT_1;
            else if (s->state == TCP_CLOSE_WAIT) s->state = TCP_LAST_ACK;
            break;
        }
        break;
    }
}

int net_tcp_write_socket(net_socket_t* s, const void* data, size_t len) {
    if (!s || s->type != NEKO_SOCK_STREAM) return -NEKO_EINVAL;
    if (s->state == TCP_SYN_SENT) return -NEKO_EAGAIN;
    if (s->state != TCP_ESTABLISHED && s->state != TCP_CLOSE_WAIT) {
        return s->error ? s->error : -NEKO_ENOTCONN;
    }
    if (s->fin_pending) return -NEKO_EPIPE;
    if (!s->tx_buf || !s->tx_cap) return -NEKO_ENOMEM;
    size_t space = s->tx_cap - s->tx_len;
    if (!space) return -NEKO_EAGAIN;
    size_t n = len < space ? len : space;
    tcp_ring_tx_append(s, (const uint8_t*)data, n);
    net_tcp_output(s);
    return (int)n;
}

void net_tcp_window_update(net_socket_t* s) {
    if (!s) return;
    if (s->state == TCP_ESTABLISHED || s->state == TCP_FIN_WAIT_1 ||
        s->state == TCP_FIN_WAIT_2 || s->state == TCP_CLOSE_WAIT) {
        tcp_send_ack(s);
    }
}

void net_tcp_shutdown_write(net_socket_t* s) {
    if (!s || s->type != NEKO_SOCK_STREAM) return;
    if (s->fin_pending || s->fin_sent) return;
    if (s->state == TCP_SYN_SENT || s->state == TCP_CLOSED) {
        s->close_requested = 1;
        return;
    }
    s->fin_pending = 1;
    net_tcp_output(s);
}

void net_tcp_close_socket(net_socket_t* s, int rst) {
    if (!s || s->type != NEKO_SOCK_STREAM) return;
    if (s->state == TCP_CLOSED) return;
    if (rst || s->state == TCP_SYN_SENT) {
        if (s->state != TCP_SYN_SENT) {
            (void)tcp_send_raw(s, s->snd_nxt, TCP_RST | TCP_ACK, NULL, 0);
        }
        s->state = TCP_CLOSED;
        s->rx_eof = 1;
        s->rtx_at = 0;
        return;
    }
    s->close_requested = 1;
    if (s->state == TCP_ESTABLISHED || s->state == TCP_CLOSE_WAIT) {
        s->fin_pending = 1;
        net_tcp_output(s);
    }
}

int net_tcp_can_write(const net_socket_t* s) {
    return s && (s->state == TCP_ESTABLISHED || s->state == TCP_CLOSE_WAIT) &&
           s->tx_len < s->tx_cap;
}

int net_tcp_can_read(const net_socket_t* s) {
    return s && (s->rx_len > 0 || s->rx_eof);
}

static int tcp_parse_options(net_socket_t* s, const uint8_t* opt, size_t len) {
    for (size_t i = 0; i < len;) {
        uint8_t kind = opt[i++];
        if (kind == 0) break;
        if (kind == 1) continue;
        if (i >= len) return -1;
        uint8_t size = opt[i++];
        if (size < 2 || (size_t)(size - 2) > len - i) return -1;
        if (kind == 2 && size == 4) {
            uint16_t mss = (uint16_t)((opt[i] << 8) | opt[i + 1]);
            if (mss < 536) mss = 536;
            if (mss > 1460) mss = 1460;
            s->peer_mss = mss;
        } else if (kind == 3 && size == 3) {
            uint8_t shift = opt[i];
            if (shift > 14) shift = 14;
            s->snd_wscale = shift;
            s->wscale_ok = 1;
        }
        i += (size_t)(size - 2);
    }
    return 0;
}

static void tcp_merge_ooo(net_socket_t* s) {
    int progress = 1;
    while (progress) {
        progress = 0;
        for (int i = 0; i < TCP_OOO_MAX; ++i) {
            tcp_ooo_seg_t* seg = &s->ooo[i];
            if (!seg->used) continue;
            if (seq_gt(seg->seq, s->rcv_nxt)) continue;
            uint32_t skip = s->rcv_nxt - seg->seq;
            if (skip >= seg->len) {
                kfree(seg->data);
                memset(seg, 0, sizeof(*seg));
                s->ooo_count--;
                progress = 1;
                continue;
            }
            size_t avail = seg->len - skip;
            size_t room = s->rx_cap - s->rx_len;
            if (room < avail) avail = room;
            if (avail > 0) tcp_ring_write(s, seg->data + skip, avail);
            s->rcv_nxt += (uint32_t)avail;
            if (skip + avail == seg->len) {
                kfree(seg->data);
                memset(seg, 0, sizeof(*seg));
                s->ooo_count--;
                progress = 1;
            } else {
                seg->seq += (uint32_t)(skip + avail);
                seg->len = (uint16_t)(seg->len - skip - avail);
                memmove(seg->data, seg->data + skip + avail, seg->len);
            }
        }
    }
}

static void tcp_queue_ooo(net_socket_t* s, uint32_t seq, const uint8_t* data, size_t len) {
    if (!len || len > 1460) return;
    if (seq_lt(seq, s->rcv_nxt)) return;
    if (seq - s->rcv_nxt >= s->rx_cap) return;
    int slot = -1;
    for (int i = 0; i < TCP_OOO_MAX; ++i) {
        if (!s->ooo[i].used) { slot = i; break; }
        if (s->ooo[i].seq == seq && s->ooo[i].len == len) return;
    }
    if (slot < 0) return;
    uint8_t* copy = (uint8_t*)kmalloc(len);
    if (!copy) return;
    memcpy(copy, data, len);
    s->ooo[slot].used = 1;
    s->ooo[slot].seq = seq;
    s->ooo[slot].len = (uint16_t)len;
    s->ooo[slot].data = copy;
    s->ooo_count++;
}

static void tcp_process_fin(net_socket_t* s, uint32_t seq, uint64_t now) {
    if (seq_gt(seq, s->rcv_nxt)) {
        s->peer_fin_pending = 1;
        s->peer_fin_seq = seq;
        return;
    }
    if (seq_lt(seq, s->rcv_nxt)) return;
    s->rcv_nxt++;
    s->rx_eof = 1;
    if (s->state == TCP_ESTABLISHED) {
        s->state = TCP_CLOSE_WAIT;
    } else if (s->state == TCP_FIN_WAIT_1) {
        s->state = s->fin_acked ? TCP_TIME_WAIT : TCP_LAST_ACK;
        if (s->state == TCP_TIME_WAIT) s->timewait_until = now + 6 * NET_S;
    } else if (s->state == TCP_FIN_WAIT_2) {
        s->state = TCP_TIME_WAIT;
        s->timewait_until = now + 6 * NET_S;
    } else if (s->state == TCP_TIME_WAIT) {
        s->timewait_until = now + 6 * NET_S;
    }
}

void net_tcp_input(netif_t* nif, uint32_t src, uint32_t dst,
                   const void* packet, size_t len) {
    if (!nif || len < sizeof(struct tcp_header)) return;
    uint16_t sport = ((const uint8_t*)packet)[0] << 8 | ((const uint8_t*)packet)[1];
    uint16_t dport = ((const uint8_t*)packet)[2] << 8 | ((const uint8_t*)packet)[3];
    const struct tcp_header* h = (const struct tcp_header*)packet;
    size_t header_len = (h->offset >> 4) * 4u;
    if (header_len < sizeof(*h) || header_len > len) return;
    if (net_transport_checksum(src, dst, 6, packet, len)) return;
    sport = net_ntohs(h->src_port);
    dport = net_ntohs(h->dst_port);

    net_socket_t* s = NULL;
    for (int i = 0; i < NET_SOCK_MAX; ++i) {
        net_socket_t* c = &g_sockets[i];
        if (!c->used || c->type != NEKO_SOCK_STREAM || c->state == TCP_CLOSED) continue;
        if (c->local_port != dport || c->remote_port != sport ||
            c->remote_ip != src) continue;
        if (c->iface_id != 0xff && c->iface_id != nif->id) continue;
        s = c;
        break;
    }
    if (!s) {
        if (!(h->flags & TCP_RST)) {
            /* Send a reset so clients fail fast on closed ports. */
            uint8_t rst[sizeof(struct tcp_header) + 4];
            memset(rst, 0, sizeof(rst));
            struct tcp_header* rh = (struct tcp_header*)rst;
            rh->src_port = h->dst_port;
            rh->dst_port = h->src_port;
            rh->seq = net_htonl(net_ntohl(h->ack));
            uint32_t seglen = (uint32_t)(len - header_len) +
                              ((h->flags & TCP_SYN) ? 1u : 0u) +
                              ((h->flags & TCP_FIN) ? 1u : 0u);
            rh->ack = net_htonl(net_ntohl(h->seq) + seglen);
            rh->offset = (uint8_t)(5u << 4);
            rh->flags = TCP_RST | TCP_ACK;
            rh->window = 0;
            uint16_t check = net_transport_checksum(dst, src, 6, rst, sizeof(rst) - 4);
            rst[16] = (uint8_t)(check >> 8);
            rst[17] = (uint8_t)check;
            uint32_t hop = net_route_next_hop(nif, src);
            uint8_t mac[6];
            if (hop && net_arp_resolve(nif, hop, mac, cpu_monotonic_ns())) {
                (void)net_ipv4_send_raw(nif, dst, src, 6, rst, sizeof(rst) - 4, mac);
            }
        }
        return;
    }

    uint64_t now = cpu_monotonic_ns();
    uint32_t seq = net_ntohl(h->seq);
    uint32_t ack = net_ntohl(h->ack);
    uint8_t flags = h->flags;
    const uint8_t* payload = (const uint8_t*)packet + header_len;
    size_t plen = len - header_len;
    uint16_t win_field = net_ntohs(h->window);

    if (flags & TCP_RST) {
        s->error = (s->state == TCP_SYN_SENT) ? -NEKO_ECONNREFUSED : -NEKO_ECONNRESET;
        s->state = TCP_CLOSED;
        s->rx_eof = 1;
        s->rtx_at = 0;
        s->last_rx_ns = now;
        g_net_generation++;
        return;
    }

    if (s->state == TCP_SYN_SENT) {
        if ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK) &&
            ack == s->iss + 1) {
            s->rcv_nxt = seq + 1;
            s->snd_una = ack;
            s->snd_nxt = ack;
            s->snd_wnd = win_field; /* SYN/SYN-ACK window is unscaled */
            s->peer_mss = 536;
            (void)tcp_parse_options(s, (const uint8_t*)packet + sizeof(*h),
                                    header_len - sizeof(*h));
            s->state = TCP_ESTABLISHED;
            s->rtx_at = 0;
            s->rtx_count = 0;
            s->connect_deadline_ns = 0;
            s->last_keepalive_ns = now;
            s->keepalive_probes = 0;
            s->dupacks = 0;
            s->cwnd = (uint32_t)s->peer_mss * 10u;
            if (s->cwnd > 65535u) s->cwnd = 65535u;
            s->ssthresh = 65535;
            s->last_rx_ns = now;
            tcp_send_ack(s);
            net_tcp_output(s);
            g_net_generation++;
        }
        return;
    }

    if (flags & TCP_SYN) {
        tcp_send_ack(s);
        return;
    }

    s->last_rx_ns = now;
    s->last_keepalive_ns = now;
    s->keepalive_probes = 0;
    if (!(flags & TCP_ACK)) return;
    if (seq_gt(ack, s->snd_nxt)) {
        tcp_send_ack(s);
        return;
    }

    if (seq_gt(ack, s->snd_una)) {
        uint32_t acked = ack - s->snd_una;
        tcp_update_rtt(s, now);
        size_t data_acked = acked;
        if (data_acked > s->tx_len) data_acked = s->tx_len;
        tcp_ring_tx_consume(s, data_acked);
        if (s->fin_sent && seq_le(s->fin_seq + 1, ack)) s->fin_acked = 1;
        s->snd_una = ack;
        s->dupacks = 0;
        s->rtx_count = 0;
        s->rtx_at = 0;
        int partial_ack = 0;
        if (s->in_recovery) {
            if (seq_ge(ack, s->recover_seq)) {
                /* NewReno: full ACK of the recovery window ends fast recovery. */
                s->in_recovery = 0;
                s->cwnd = s->ssthresh;
            } else {
                partial_ack = 1;
            }
        }
        if (data_acked > 0 && !partial_ack) {
            if (s->cwnd < s->ssthresh) s->cwnd += s->peer_mss;
            else s->cwnd += (uint32_t)s->peer_mss * s->peer_mss / (s->cwnd ? s->cwnd : 1);
            if (s->cwnd > 65535u * 4u) s->cwnd = 65535u * 4u;
        } else if (data_acked > 0 && partial_ack) {
            /* NewReno partial ACK: stay in fast recovery and retransmit the
             * next unacknowledged segment without waiting for the RTO. */
            s->cwnd = s->ssthresh + 3u * s->peer_mss;
            s->rtx_count = 0;
            tcp_retransmit(s, now);
        }
        if (s->fin_acked) {
            if (s->state == TCP_FIN_WAIT_1) s->state = TCP_FIN_WAIT_2;
            else if (s->state == TCP_LAST_ACK) {
                s->state = TCP_CLOSED;
                s->rx_eof = 1;
            }
        }
        if (s->snd_una == s->snd_nxt && !s->fin_sent) {
            s->rtx_at = 0;
            s->rtt_active = 0;
        }
        if (s->fin_pending && !s->fin_sent) net_tcp_output(s);
    } else if (ack == s->snd_una && plen == 0 && !(flags & (TCP_SYN | TCP_FIN))) {
        if (s->snd_nxt != s->snd_una) {
            s->dupacks++;
            if (!s->in_recovery) {
                if (s->dupacks == 3) {
                    /* NewReno fast retransmit: remember recover_seq, cut
                     * ssthresh, inflate cwnd and retransmit snd_una. */
                    s->recover_seq = s->snd_nxt;
                    s->ssthresh = s->cwnd / 2;
                    if (s->ssthresh < (uint32_t)s->peer_mss * 2)
                        s->ssthresh = (uint32_t)s->peer_mss * 2;
                    s->cwnd = s->ssthresh + 3u * s->peer_mss;
                    s->in_recovery = 1;
                    s->rtx_count = 0;
                    tcp_retransmit(s, now);
                }
            } else {
                s->cwnd += s->peer_mss;
            }
        }
    }

    /* Update peer window using RFC 793 window tracking. */
    if (seq_lt(s->snd_wl1, seq) || (s->snd_wl1 == seq && seq_lt(s->snd_wl2, ack))) {
        uint32_t scaled = (uint32_t)win_field << (s->wscale_ok ? s->snd_wscale : 0);
        s->snd_wnd = scaled;
        s->snd_wl1 = seq;
        s->snd_wl2 = ack;
    }

    int need_ack = 0;
    if (plen > 0 || (flags & TCP_FIN)) {
        if (s->state == TCP_CLOSE_WAIT || s->state == TCP_CLOSED ||
            s->state == TCP_LAST_ACK || s->state == TCP_TIME_WAIT) {
            /* Duplicate data after FIN; still acknowledge. */
            need_ack = 1;
        } else if (seq_lt(seq, s->rcv_nxt)) {
            uint32_t skip = s->rcv_nxt - seq;
            if (skip < plen) {
                payload += skip;
                plen -= skip;
                seq = s->rcv_nxt;
                goto in_order;
            }
            need_ack = 1;
        } else if (seq == s->rcv_nxt) {
in_order:
            {
            size_t avail = s->rx_cap - s->rx_len;
            size_t copy = plen < avail ? plen : avail;
            if (copy > 0) {
                tcp_ring_write(s, payload, copy);
                s->rcv_nxt += (uint32_t)copy;
            }
            if (copy < plen) {
                /* Receiver buffer full: drop the rest, peer will retransmit. */
            }
            tcp_merge_ooo(s);
            if (flags & TCP_FIN) {
                uint32_t fin_pos = seq + (uint32_t)plen;
                if (copy == plen) tcp_process_fin(s, fin_pos, now);
                else s->peer_fin_pending = 1, s->peer_fin_seq = fin_pos;
            }
            if (s->peer_fin_pending && seq_gt(s->rcv_nxt, s->peer_fin_seq)) {
                s->peer_fin_pending = 0;
                tcp_process_fin(s, s->peer_fin_seq, now);
            }
            need_ack = 1;
            }
        } else {
            /* Out of order segment. */
            if (plen > 0) tcp_queue_ooo(s, seq, payload, plen);
            if (flags & TCP_FIN) {
                s->peer_fin_pending = 1;
                s->peer_fin_seq = seq + (uint32_t)plen;
            }
            need_ack = 1;
        }
    }
    if (need_ack) {
        tcp_send_ack(s);
        g_net_generation++;
    }
    /* Try to drain any newly writable data. */
    net_tcp_output(s);
}

void net_tcp_tick_socket(net_socket_t* s, uint64_t now) {
    if (!s || s->type != NEKO_SOCK_STREAM || s->state == TCP_CLOSED) return;
    if (s->state == TCP_SYN_SENT) {
        if (s->connect_deadline_ns && now >= s->connect_deadline_ns) {
            s->error = -NEKO_ETIMEDOUT;
            s->state = TCP_CLOSED;
            s->rx_eof = 1;
            s->rtx_at = 0;
            g_net_generation++;
            return;
        }
        if (s->rtx_at && now >= s->rtx_at) {
            if (++s->rtx_count > 5) {
                s->error = -NEKO_ETIMEDOUT;
                s->state = TCP_CLOSED;
                s->rx_eof = 1;
                s->rtx_at = 0;
                g_net_generation++;
                return;
            }
            (void)tcp_send_raw(s, s->iss, TCP_SYN, NULL, 0);
            s->rto *= 2;
            if (s->rto > 30000) s->rto = 30000;
            s->rtx_at = now + (uint64_t)s->rto * NET_MS;
        }
        return;
    }
    if (s->state == TCP_TIME_WAIT) {
        if (now >= s->timewait_until) {
            s->state = TCP_CLOSED;
            s->rx_eof = 1;
            s->rtx_at = 0;
            g_net_generation++;
        }
        return;
    }
    /* Phase A3: TCP keepalive probes on idle established connections. */
    if (s->keepalive &&
        (s->state == TCP_ESTABLISHED || s->state == TCP_CLOSE_WAIT ||
         s->state == TCP_FIN_WAIT_2)) {
        uint64_t window_sec = s->keepalive_probes == 0
            ? (uint64_t)(s->keepalive_idle_sec ? s->keepalive_idle_sec : NEKO_SO_KEEPALIVE_IDLE_DEF)
            : (uint64_t)(s->keepalive_intvl_sec ? s->keepalive_intvl_sec : NEKO_SO_KEEPALIVE_INTVL_DEF);
        if (s->last_keepalive_ns &&
            now - s->last_keepalive_ns >= window_sec * NET_S) {
            if (s->keepalive_probes >= 9) {
                s->error = -NEKO_ETIMEDOUT;
                s->state = TCP_CLOSED;
                s->rx_eof = 1;
                s->rtx_at = 0;
                g_net_generation++;
                return;
            }
            /* Send an empty ACK one sequence number behind snd_una (probe). */
            (void)tcp_send_raw(s, s->snd_una - 1u, TCP_ACK, NULL, 0);
            s->keepalive_probes++;
            s->last_keepalive_ns = now;
        }
    }
    if (s->fin_pending && !s->fin_sent) net_tcp_output(s);
    if (s->rtx_at && now >= s->rtx_at && s->snd_una != s->snd_nxt) {
        if (++s->rtx_count > 8) {
            s->error = -NEKO_ETIMEDOUT;
            s->state = TCP_CLOSED;
            s->rx_eof = 1;
            s->rtx_at = 0;
            g_net_generation++;
            return;
        }
        s->ssthresh = s->cwnd / 2;
        if (s->ssthresh < (uint32_t)s->peer_mss * 2)
            s->ssthresh = (uint32_t)s->peer_mss * 2;
        s->cwnd = s->peer_mss;
        s->dupacks = 0;
        s->rto *= 2;
        if (s->rto > 60000) s->rto = 60000;
        s->rtt_active = 0;
        tcp_retransmit(s, now);
        if (s->rtx_at == 0) s->rtx_at = now + (uint64_t)s->rto * NET_MS;
    }
}

void net_tcp_tick_all(uint64_t now) {
    for (int i = 0; i < NET_SOCK_MAX; ++i) {
        net_socket_t* s = &g_sockets[i];
        if (!s->used || s->type != NEKO_SOCK_STREAM) continue;
        net_tcp_tick_socket(s, now);
    }
}
