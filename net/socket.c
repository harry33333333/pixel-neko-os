/* Full-duplex socket table, buffer management and UDP datagram queue. */
#include "socket_internal.h"
#include "string.h"
#include "cpu.h"
#include "random.h"
#include "log.h"

net_socket_t g_sockets[NET_SOCK_MAX];
static uint16_t g_ephemeral_port = 32768;

typedef struct {
    int      used;
    uint32_t owner;
    uint32_t flags;
    uint64_t counter;
} net_waker_t;
static net_waker_t g_wakers[NEKO_WAKER_MAX];

void net_socket_init(void) {
    memset(g_sockets, 0, sizeof(g_sockets));
    memset(g_wakers, 0, sizeof(g_wakers));
    g_ephemeral_port = 32768;
}

static int waker_slot_for_handle(int handle) {
    if (handle < NEKO_WAKER_HANDLE_BASE ||
        handle >= NEKO_WAKER_HANDLE_BASE + NEKO_WAKER_MAX)
        return -1;
    int slot = handle - NEKO_WAKER_HANDLE_BASE;
    return g_wakers[slot].used ? slot : -1;
}

int net_waker_open(uint32_t owner, uint32_t flags) {
    if (flags & ~NEKO_WAKER_FLAG_NONBLOCK) return -NEKO_EINVAL;
    uint64_t lflags = spin_lock_irqsave(&g_net_lock);
    int slot = -1;
    for (int i = 0; i < NEKO_WAKER_MAX; ++i) {
        if (!g_wakers[i].used) { slot = i; break; }
    }
    if (slot < 0) {
        spin_unlock_irqrestore(&g_net_lock, lflags);
        return -NEKO_ENOMEM;
    }
    g_wakers[slot].used = 1;
    g_wakers[slot].owner = owner;
    g_wakers[slot].flags = flags;
    g_wakers[slot].counter = 0;
    g_net_generation++;
    spin_unlock_irqrestore(&g_net_lock, lflags);
    return NEKO_WAKER_HANDLE_BASE + slot;
}

int net_waker_write(uint32_t owner, int handle, uint64_t value) {
    if (value == 0) value = 1;
    uint64_t lflags = spin_lock_irqsave(&g_net_lock);
    int slot = waker_slot_for_handle(handle);
    if (slot < 0 || (owner != 0 && g_wakers[slot].owner != owner)) {
        spin_unlock_irqrestore(&g_net_lock, lflags);
        return -NEKO_ENOENT;
    }
    uint64_t next = g_wakers[slot].counter + value;
    if (next < g_wakers[slot].counter) next = UINT64_MAX;
    g_wakers[slot].counter = next;
    g_net_generation++;
    spin_unlock_irqrestore(&g_net_lock, lflags);
    return 0;
}

int net_waker_read(uint32_t owner, int handle, uint64_t* out_value) {
    uint64_t lflags = spin_lock_irqsave(&g_net_lock);
    int slot = waker_slot_for_handle(handle);
    if (slot < 0 || (owner != 0 && g_wakers[slot].owner != owner)) {
        spin_unlock_irqrestore(&g_net_lock, lflags);
        return -NEKO_ENOENT;
    }
    uint64_t v = g_wakers[slot].counter;
    if (v == 0) {
        spin_unlock_irqrestore(&g_net_lock, lflags);
        return -NEKO_EAGAIN;
    }
    g_wakers[slot].counter = 0;
    if (out_value) *out_value = v;
    g_net_generation++;
    spin_unlock_irqrestore(&g_net_lock, lflags);
    return 0;
}

int net_waker_close(uint32_t owner, int handle) {
    uint64_t lflags = spin_lock_irqsave(&g_net_lock);
    int slot = waker_slot_for_handle(handle);
    if (slot < 0 || (owner != 0 && g_wakers[slot].owner != owner)) {
        spin_unlock_irqrestore(&g_net_lock, lflags);
        return -NEKO_ENOENT;
    }
    memset(&g_wakers[slot], 0, sizeof(g_wakers[slot]));
    g_net_generation++;
    spin_unlock_irqrestore(&g_net_lock, lflags);
    return 0;
}

static void net_waker_release_owner_locked(uint32_t owner) {
    if (!owner) return;
    for (int i = 0; i < NEKO_WAKER_MAX; ++i) {
        if (g_wakers[i].used && g_wakers[i].owner == owner) {
            memset(&g_wakers[i], 0, sizeof(g_wakers[i]));
        }
    }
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
            /* TIME_WAIT sockets do not block reuse of the ephemeral port
             * (Phase A3 TIME_WAIT port reuse, SO_REUSEADDR defaults on). */
            if (s->local_port == port &&
                !(type == NEKO_SOCK_STREAM && s->state == TCP_TIME_WAIT)) {
                used = 1;
                break;
            }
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
    if (owner != 0) {
        int owned = 0;
        for (int i = 0; i < NET_SOCK_MAX; ++i) {
            if (g_sockets[i].used && g_sockets[i].owner == owner) owned++;
        }
        if (owned >= NEKO_NET_SOCK_QUOTA) {
            spin_unlock_irqrestore(&g_net_lock, flags);
            return -NEKO_EMFILE;
        }
    }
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
    s->tcp_nodelay = 0;
    s->keepalive = 0;
    s->reuseaddr = 1;
    s->keepalive_idle_sec = NEKO_SO_KEEPALIVE_IDLE_DEF;
    s->keepalive_intvl_sec = NEKO_SO_KEEPALIVE_INTVL_DEF;
    s->connect_timeout_ms = NEKO_SO_CONNECT_TIMEOUT_DEF;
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
            size_t first = s->rx_cap - s->rx_head;
            if (first > copy) first = copy;
            memcpy((uint8_t*)data, s->rx_buf + s->rx_head, first);
            if (copy > first) memcpy((uint8_t*)data + first, s->rx_buf, copy - first);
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
    net_waker_release_owner_locked(owner);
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
        if (p->fd >= NEKO_WAKER_HANDLE_BASE &&
            p->fd < NEKO_WAKER_HANDLE_BASE + NEKO_WAKER_MAX) {
            int wslot = waker_slot_for_handle(p->fd);
            if (wslot < 0 || (owner != 0 && g_wakers[wslot].owner != owner)) {
                p->revents = NEKO_POLLNVAL;
                ready++;
                continue;
            }
            int wrev = NEKO_POLLOUT;
            if (g_wakers[wslot].counter > 0) wrev |= NEKO_POLLIN;
            int wmasked = wrev & ((int)p->events | NEKO_POLLERR | NEKO_POLLHUP | NEKO_POLLNVAL);
            p->revents = (int16_t)wmasked;
            if (wmasked) ready++;
            continue;
        }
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

static int socket_resize_rx_locked(net_socket_t* s, size_t new_cap) {
    if (new_cap < NEKO_SO_RCVBUF_MIN || new_cap > NEKO_SO_RCVBUF_MAX) return -NEKO_EINVAL;
    if (s->rx_cap == new_cap) return 0;
    if (s->rx_len > new_cap) return -NEKO_EINVAL;
    uint8_t* nb = (uint8_t*)kmalloc(new_cap);
    if (!nb) return -NEKO_ENOMEM;
    for (size_t i = 0; i < s->rx_len; ++i) {
        nb[i] = s->rx_buf[(s->rx_head + i) % s->rx_cap];
    }
    if (s->rx_buf) kfree(s->rx_buf);
    s->rx_buf = nb;
    s->rx_cap = new_cap;
    s->rx_head = 0;
    return 0;
}

int net_socket_setopt(uint32_t owner, int fd, int opt, int value) {
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    net_socket_t* s = get_socket(owner, fd);
    if (!s || s->user_closed) {
        spin_unlock_irqrestore(&g_net_lock, flags);
        return -NEKO_ENOENT;
    }
    int rc = 0;
    switch (opt) {
        case NEKO_SO_RCVBUF: {
            if (value < (int)NEKO_SO_RCVBUF_MIN || value > (int)NEKO_SO_RCVBUF_MAX) {
                rc = -NEKO_EINVAL;
                break;
            }
            size_t cap = ((size_t)value + 1023u) & ~(size_t)1023u;
            if (cap > NEKO_SO_RCVBUF_MAX) cap = NEKO_SO_RCVBUF_MAX;
            rc = socket_resize_rx_locked(s, cap);
            if (rc == 0 && s->type == NEKO_SOCK_STREAM) net_tcp_window_update(s);
            break;
        }
        case NEKO_SO_TCP_NODELAY:
            if (s->type != NEKO_SOCK_STREAM) { rc = -NEKO_EINVAL; break; }
            s->tcp_nodelay = value ? 1 : 0;
            break;
        case NEKO_SO_KEEPALIVE:
            if (s->type != NEKO_SOCK_STREAM) { rc = -NEKO_EINVAL; break; }
            s->keepalive = value ? 1 : 0;
            s->keepalive_probes = 0;
            s->last_keepalive_ns = cpu_monotonic_ns();
            break;
        case NEKO_SO_KEEPALIVE_IDLE:
            if (s->type != NEKO_SOCK_STREAM) { rc = -NEKO_EINVAL; break; }
            if (value < 5) value = 5;
            if (value > 7200) value = 7200;
            s->keepalive_idle_sec = (uint32_t)value;
            break;
        case NEKO_SO_KEEPALIVE_INTVL:
            if (s->type != NEKO_SOCK_STREAM) { rc = -NEKO_EINVAL; break; }
            if (value < 1) value = 1;
            if (value > 600) value = 600;
            s->keepalive_intvl_sec = (uint32_t)value;
            break;
        case NEKO_SO_CONNECT_TIMEOUT:
            if (s->type != NEKO_SOCK_STREAM) { rc = -NEKO_EINVAL; break; }
            if (value < 500) value = 500;
            if (value > 120000) value = 120000;
            s->connect_timeout_ms = (uint32_t)value;
            if (s->state == TCP_SYN_SENT && s->connect_started_ns) {
                s->connect_deadline_ns = s->connect_started_ns +
                    (uint64_t)s->connect_timeout_ms * NET_MS;
            }
            break;
        case NEKO_SO_REUSEADDR:
            s->reuseaddr = value ? 1 : 0;
            break;
        default:
            rc = -NEKO_EINVAL;
            break;
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    return rc;
}

int net_socket_getopt(uint32_t owner, int fd, int opt) {
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    net_socket_t* s = get_socket(owner, fd);
    if (!s || s->user_closed) {
        spin_unlock_irqrestore(&g_net_lock, flags);
        return -NEKO_ENOENT;
    }
    int value;
    switch (opt) {
        case NEKO_SO_RCVBUF: value = (int)s->rx_cap; break;
        case NEKO_SO_TCP_NODELAY: value = s->tcp_nodelay; break;
        case NEKO_SO_KEEPALIVE: value = s->keepalive; break;
        case NEKO_SO_KEEPALIVE_IDLE: value = (int)s->keepalive_idle_sec; break;
        case NEKO_SO_KEEPALIVE_INTVL: value = (int)s->keepalive_intvl_sec; break;
        case NEKO_SO_CONNECT_TIMEOUT: value = (int)s->connect_timeout_ms; break;
        case NEKO_SO_REUSEADDR: value = s->reuseaddr; break;
        case NEKO_SO_ERROR: value = s->error; break;
        case NEKO_SO_STATE: value = s->state; break;
        default: value = -NEKO_EINVAL; break;
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    return value;
}
