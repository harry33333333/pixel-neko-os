/* Full-duplex socket table, buffer management and UDP datagram queue. */
#include "socket_internal.h"
#include "string.h"
#include "cpu.h"
#include "random.h"
#include "log.h"

net_socket_t g_sockets[NET_SOCK_MAX];
static uint16_t g_ephemeral_port = 32768;

void net_socket_init(void) {
    memset(g_sockets, 0, sizeof(g_sockets));
    g_ephemeral_port = 32768;
}

static net_socket_t* get_socket(uint32_t owner, int fd) {
    int slot = fd - 1;
    if (slot < 0 || slot >= NET_SOCK_MAX) return NULL;
    net_socket_t* s = &g_sockets[slot];
    if (!s->used) return NULL;
    if (owner != 0 && s->owner != owner) return NULL;
    if (owner == 0 && s->owner != 0) return NULL;
    return s;
}

static uint16_t alloc_ephemeral_port_locked(int type) {
    for (int tries = 0; tries < 16384; ++tries) {
        uint16_t port = g_ephemeral_port++;
        if (g_ephemeral_port >= 49152) g_ephemeral_port = 32768;
        int used = 0;
        for (int i = 0; i < NET_SOCK_MAX; ++i) {
            net_socket_t* s = &g_sockets[i];
            if (!s->used || s->type != type) continue;
            if (s->local_port == port) { used = 1; break; }
        }
        if (!used) return port;
    }
    return (uint16_t)(32768 + (g_ephemeral_port++ & 0x3fff));
}

static void free_socket_locked(net_socket_t* s) {
    if (!s || !s->used) return;
    net_tcp_socket_release(s);
    if (s->rx_buf) kfree(s->rx_buf);
    if (s->tx_buf) kfree(s->tx_buf);
    memset(s, 0, sizeof(*s));
    g_net_generation++;
}

int net_socket_open(uint32_t owner, int type) {
    type &= NEKO_SOCK_TYPE_MASK;
    if (type != NEKO_SOCK_STREAM && type != NEKO_SOCK_DGRAM) return -NEKO_EAFNOSUPPORT;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    int slot = -1;
    for (int i = 0; i < NET_SOCK_MAX; ++i) {
        if (!g_sockets[i].used) { slot = i; break; }
    }
    if (slot < 0) {
        spin_unlock_irqrestore(&g_net_lock, flags);
        return -NEKO_ENOMEM;
    }
    net_socket_t* s = &g_sockets[slot];
    memset(s, 0, sizeof(*s));
    s->used = 1;
    s->type = type;
    s->owner = owner;
    s->iface_id = 0xff;
    s->local_port = alloc_ephemeral_port_locked(type);
    s->rto = 1000;
    s->our_mss = 1460;
    s->rcv_wscale = 7;
    s->state = TCP_CLOSED;
    if (type == NEKO_SOCK_STREAM) {
        s->rx_cap = TCP_RX_BUF_SIZE;
        s->tx_cap = TCP_TX_BUF_SIZE;
        s->rx_buf = (uint8_t*)kmalloc(s->rx_cap);
        s->tx_buf = (uint8_t*)kmalloc(s->tx_cap);
        if (!s->rx_buf || !s->tx_buf) {
            free_socket_locked(s);
            spin_unlock_irqrestore(&g_net_lock, flags);
            return -NEKO_ENOMEM;
        }
        s->cwnd = 2 * s->our_mss;
        s->ssthresh = 65535;
    } else {
        s->rx_cap = UDP_RX_BUF_SIZE;
        s->rx_buf = (uint8_t*)kmalloc(s->rx_cap);
        if (!s->rx_buf) {
            free_socket_locked(s);
            spin_unlock_irqrestore(&g_net_lock, flags);
            return -NEKO_ENOMEM;
        }
    }
    g_net_generation++;
    spin_unlock_irqrestore(&g_net_lock, flags);
    return slot + 1;
}

static netif_t* select_iface_for_locked(uint32_t ip, uint8_t* out_iface_id) {
    netif_t* nif = net_get_default_iface();
    if (nif && nif->link_up && nif->ip) {
        if (out_iface_id) *out_iface_id = nif->id;
        return nif;
    }
    for (int i = 0; i < NET_MAX_IFACES; ++i) {
        netif_t* n = net_find_iface_by_id(i);
        if (!n || !n->link_up || !n->ip) continue;
        if (out_iface_id) *out_iface_id = n->id;
        return n;
    }
    (void)ip;
    return NULL;
}

int net_socket_connect(uint32_t owner, int fd, uint32_t ip, uint16_t port) {
    if (!net_is_unicast(ip) || !port) return -NEKO_EINVAL;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    net_socket_t* s = get_socket(owner, fd);
    if (!s) { spin_unlock_irqrestore(&g_net_lock, flags); return -NEKO_ENOENT; }
    if (s->user_closed) { spin_unlock_irqrestore(&g_net_lock, flags); return -NEKO_ENOENT; }
    uint8_t ifid = 0xff;
    netif_t* nif = select_iface_for_locked(ip, &ifid);
    if (!nif) { spin_unlock_irqrestore(&g_net_lock, flags); return -NEKO_ENETUNREACH; }
    if (s->type == NEKO_SOCK_DGRAM) {
        s->remote_ip = ip;
        s->remote_port = port;
        s->local_ip = nif->ip;
        s->iface_id = ifid;
        s->error = 0;
        spin_unlock_irqrestore(&g_net_lock, flags);
        return 0;
    }
    if (s->state != TCP_CLOSED) {
        spin_unlock_irqrestore(&g_net_lock, flags);
        return -NEKO_EINVAL;
    }
    s->remote_ip = ip;
    s->remote_port = port;
    s->local_ip = nif->ip;
    s->iface_id = ifid;
    s->error = 0;
    s->user_closed = 0;
    int rc = net_tcp_connect_socket(s);
    spin_unlock_irqrestore(&g_net_lock, flags);
    return rc;
}

int net_socket_send(uint32_t owner, int fd, const void* data, size_t len) {
    if (!data && len) return -NEKO_EINVAL;
    if (!len) return 0;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    net_socket_t* s = get_socket(owner, fd);
    if (!s || s->user_closed) { spin_unlock_irqrestore(&g_net_lock, flags); return -NEKO_ENOENT; }
    int rc;
    if (s->type == NEKO_SOCK_DGRAM) {
        if (!s->remote_ip || !s->remote_port) {
            spin_unlock_irqrestore(&g_net_lock, flags);
            return -NEKO_ENOTCONN;
        }
        if (len > 65507) { spin_unlock_irqrestore(&g_net_lock, flags); return -NEKO_EINVAL; }
        netif_t* nif = net_find_iface_by_id(s->iface_id);
        if (!nif) nif = net_get_default_iface();
        rc = net_udp_send_on(nif, s->local_ip, s->remote_ip, s->local_port,
                             s->remote_port, data, len);
        if (rc == 0) rc = (int)len;
        else if (rc > 0) rc = -rc;
    } else {
        rc = net_tcp_write_socket(s, data, len);
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    return rc;
}

int net_socket_recv(uint32_t owner, int fd, void* data, size_t len) {
    if (!data && len) return -NEKO_EINVAL;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    net_socket_t* s = get_socket(owner, fd);
    if (!s || s->user_closed) { spin_unlock_irqrestore(&g_net_lock, flags); return -NEKO_ENOENT; }
    int rc;
    if (!len) { rc = 0; spin_unlock_irqrestore(&g_net_lock, flags); return rc; }
    if (s->type == NEKO_SOCK_DGRAM) {
        if (s->rx_len < 2) {
            rc = -NEKO_EAGAIN;
        } else {
            size_t h1 = s->rx_head;
            size_t h2 = (h1 + 1) % s->rx_cap;
            uint16_t dlen = (uint16_t)(s->rx_buf[h1] | (s->rx_buf[h2] << 8));
            if (s->rx_len < 2u + dlen) {
                rc = -NEKO_EAGAIN;
            } else {
                size_t copy = dlen < len ? dlen : len;
                size_t pos = (s->rx_head + 2) % s->rx_cap;
                for (size_t i = 0; i < copy; ++i) {
                    ((uint8_t*)data)[i] = s->rx_buf[pos];
                    pos = (pos + 1) % s->rx_cap;
                }
                s->rx_head = (s->rx_head + 2 + dlen) % s->rx_cap;
                s->rx_len -= 2u + dlen;
                rc = (int)copy;
            }
        }
    } else {
        if (s->rx_len > 0) {
            size_t copy = s->rx_len < len ? s->rx_len : len;
            for (size_t i = 0; i < copy; ++i) {
                ((uint8_t*)data)[i] = s->rx_buf[(s->rx_head + i) % s->rx_cap];
            }
            s->rx_head = (s->rx_head + copy) % s->rx_cap;
            s->rx_len -= copy;
            net_tcp_window_update(s);
            rc = (int)copy;
        } else if (s->rx_eof) {
            rc = 0;
        } else if (s->error) {
            rc = s->error;
        } else {
            rc = -NEKO_EAGAIN;
        }
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    return rc;
}

int net_socket_shutdown(uint32_t owner, int fd, int how) {
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    net_socket_t* s = get_socket(owner, fd);
    if (!s || s->user_closed) {
        spin_unlock_irqrestore(&g_net_lock, flags);
        return -NEKO_ENOENT;
    }
    int rc = 0;
    if (s->type == NEKO_SOCK_STREAM) {
        if (how == NEKO_SHUT_WR || how == NEKO_SHUT_RDWR) net_tcp_shutdown_write(s);
        if (how != NEKO_SHUT_RD && how != NEKO_SHUT_WR && how != NEKO_SHUT_RDWR) rc = -NEKO_EINVAL;
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    return rc;
}

int net_socket_close(uint32_t owner, int fd) {
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    net_socket_t* s = get_socket(owner, fd);
    if (!s || s->user_closed) {
        spin_unlock_irqrestore(&g_net_lock, flags);
        return -NEKO_ENOENT;
    }
    s->user_closed = 1;
    if (s->type == NEKO_SOCK_STREAM) {
        net_tcp_close_socket(s, 0);
        if (s->state == TCP_CLOSED) free_socket_locked(s);
    } else {
        free_socket_locked(s);
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    return 0;
}

void net_socket_release_owner(uint32_t owner) {
    if (!owner) return;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    for (int i = 0; i < NET_SOCK_MAX; ++i) {
        net_socket_t* s = &g_sockets[i];
        if (!s->used || s->owner != owner) continue;
        if (s->type == NEKO_SOCK_STREAM) net_tcp_close_socket(s, 1);
        free_socket_locked(s);
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
}

void net_socket_on_iface_removed(netif_t* nif) {
    if (!nif) return;
    for (int i = 0; i < NET_SOCK_MAX; ++i) {
        net_socket_t* s = &g_sockets[i];
        if (!s->used || s->iface_id != nif->id) continue;
        s->error = -NEKO_ENETUNREACH;
        if (s->type == NEKO_SOCK_STREAM) {
            if (s->state != TCP_CLOSED) {
                s->state = TCP_CLOSED;
                s->rx_eof = 1;
            }
        }
        g_net_generation++;
    }
}

void net_socket_tick(uint64_t now) {
    for (int i = 0; i < NET_SOCK_MAX; ++i) {
        net_socket_t* s = &g_sockets[i];
        if (!s->used) continue;
        if (s->type == NEKO_SOCK_STREAM) {
            net_tcp_tick_socket(s, now);
            if (s->user_closed && s->state == TCP_CLOSED) {
                free_socket_locked(s);
            } else if (s->user_closed && s->state == TCP_TIME_WAIT &&
                       now >= s->timewait_until) {
                s->state = TCP_CLOSED;
                free_socket_locked(s);
            }
        } else if (s->user_closed) {
            free_socket_locked(s);
        }
    }
}

int net_socket_state(uint32_t owner, int fd, int* error_out) {
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    net_socket_t* s = get_socket(owner, fd);
    int st = -1;
    if (s) {
        st = s->state;
        if (error_out) *error_out = s->error;
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    return st;
}

int net_socket_poll(uint32_t owner, neko_pollfd_t* fds, int nfds) {
    if (!fds || nfds < 0) return -NEKO_EINVAL;
    int ready = 0;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    for (int i = 0; i < nfds; ++i) {
        neko_pollfd_t* p = &fds[i];
        p->revents = 0;
        net_socket_t* s = get_socket(owner, p->fd);
        if (!s || s->user_closed) {
            p->revents = NEKO_POLLNVAL;
            ready++;
            continue;
        }
        int rev = 0;
        if (s->type == NEKO_SOCK_STREAM) {
            if (s->state == TCP_ESTABLISHED || s->state == TCP_CLOSE_WAIT) {
                if (s->tx_len < s->tx_cap) rev |= NEKO_POLLOUT;
            }
            if (s->rx_len > 0 || s->rx_eof) rev |= NEKO_POLLIN;
            if (s->error) rev |= NEKO_POLLERR | NEKO_POLLHUP |
                                 (s->state == TCP_CLOSED ? NEKO_POLLOUT : 0);
            if (s->state == TCP_CLOSED) {
                if (s->rx_eof || s->error) rev |= NEKO_POLLIN | NEKO_POLLHUP;
            }
        } else {
            rev |= NEKO_POLLOUT;
            if (s->rx_len >= 2) rev |= NEKO_POLLIN;
            if (s->error) rev |= NEKO_POLLERR;
        }
        int masked = rev & ((int)p->events | NEKO_POLLERR | NEKO_POLLHUP | NEKO_POLLNVAL);
        p->revents = (int16_t)masked;
        if (masked) ready++;
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    return ready;
}

int net_socket_udp_deliver(netif_t* nif, uint32_t src_ip, uint16_t src_port,
                           uint16_t dst_port, const void* data, size_t len) {
    if (!data || len > 65507) return 0;
    for (int i = 0; i < NET_SOCK_MAX; ++i) {
        net_socket_t* s = &g_sockets[i];
        if (!s->used || s->type != NEKO_SOCK_DGRAM) continue;
        if (s->local_port != dst_port) continue;
        if (s->iface_id != 0xff && nif && s->iface_id != nif->id) continue;
        if (s->remote_ip && s->remote_ip != src_ip) continue;
        if (s->remote_port && s->remote_port != src_port) continue;
        if (s->rx_cap - s->rx_len < len + 2u) continue;
        size_t tail = (s->rx_head + s->rx_len) % s->rx_cap;
        s->rx_buf[tail] = (uint8_t)(len & 0xff);
        s->rx_buf[(tail + 1) % s->rx_cap] = (uint8_t)((len >> 8) & 0xff);
        size_t pos = (tail + 2) % s->rx_cap;
        const uint8_t* p = (const uint8_t*)data;
        for (size_t k = 0; k < len; ++k) {
            s->rx_buf[pos] = p[k];
            pos = (pos + 1) % s->rx_cap;
        }
        s->rx_len += len + 2u;
        s->last_rx_ns = cpu_monotonic_ns();
        g_net_generation++;
        return 1;
    }
    return 0;
}
