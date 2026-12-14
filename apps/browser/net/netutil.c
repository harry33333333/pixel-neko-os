#include "netutil.h"

#include <stdio.h>
#include <string.h>

#include <pxe/sys.h>

#include "browser_net.h"
#include "proxy.h"

uint64_t bnet_now_ms(void) {
    return pxe_get_time_ns() / 1000000ULL;
}

uint64_t bnet_deadline_after(int timeout_ms) {
    if (timeout_ms <= 0) timeout_ms = BNET_DEFAULT_TIMEOUT_MS;
    return bnet_now_ms() + (uint64_t)timeout_ms;
}

int bnet_is_canceled(int (*canceled)(void*), void* cancel_user) {
    return canceled && canceled(cancel_user);
}

void bnet_copy_error(char* dst, size_t cap, const char* text) {
    if (!dst || cap == 0) return;
    if (!text) text = "";
    size_t n = strlen(text);
    if (n >= cap) n = cap - 1;
    memcpy(dst, text, n);
    dst[n] = '\0';
}

int bnet_poll_wait(int fd, int events, uint64_t deadline_ms,
                   int (*canceled)(void*), void* cancel_user) {
    for (;;) {
        if (bnet_is_canceled(canceled, cancel_user)) return -1;
        uint64_t now = bnet_now_ms();
        if (now >= deadline_ms) return 0;
        uint64_t rem = deadline_ms - now;
        int slice = rem > 50 ? 50 : (int)rem;
        if (slice < 1) slice = 1;
        int rev = pxe_sock_poll(fd, events, slice);
        if (rev < 0) return -2;
        if (rev & (events | PXE_POLLERR | PXE_POLLHUP | PXE_POLLNVAL)) return 1;
        if (rem <= (uint64_t)slice) return 0;
    }
}

int bnet_fd_write_all(int fd, const void* data, size_t len, uint64_t deadline_ms,
                      int (*canceled)(void*), void* cancel_user) {
    const uint8_t* p = (const uint8_t*)data;
    size_t off = 0;
    while (off < len) {
        if (bnet_is_canceled(canceled, cancel_user)) return -2;
        size_t chunk = len - off;
        if (chunk > 60000u) chunk = 60000u;
        int rc = pxe_sock_send(fd, p + off, chunk);
        if (rc > 0) {
            off += (size_t)rc;
            continue;
        }
        if (rc == 0 || rc == -11 /* NEKO_EAGAIN */) {
            int w = bnet_poll_wait(fd, PXE_POLLOUT, deadline_ms, canceled, cancel_user);
            if (w == 1) continue;
            if (w == 0) return -1;
            if (w == -1) return -2;
            return -3;
        }
        return -3;
    }
    return 0;
}

int bnet_fd_read_some(int fd, void* buf, size_t cap, uint64_t deadline_ms,
                      int (*canceled)(void*), void* cancel_user) {
    for (;;) {
        if (bnet_is_canceled(canceled, cancel_user)) return -2;
        int rc = pxe_sock_recv(fd, buf, cap);
        if (rc > 0) return rc;
        if (rc == 0) return 0;
        if (rc == -11 /* NEKO_EAGAIN */) {
            int w = bnet_poll_wait(fd, PXE_POLLIN, deadline_ms, canceled, cancel_user);
            if (w == 1) continue;
            if (w == 0) return -1;
            if (w == -1) return -2;
            return -3;
        }
        return -3;
    }
}

int bnet_fd_read_exact(int fd, void* buf, size_t len, uint64_t deadline_ms,
                       int (*canceled)(void*), void* cancel_user) {
    uint8_t* p = (uint8_t*)buf;
    size_t off = 0;
    while (off < len) {
        int rc = bnet_fd_read_some(fd, p + off, len - off, deadline_ms, canceled, cancel_user);
        if (rc > 0) {
            off += (size_t)rc;
            continue;
        }
        if (rc == 0) return -3; /* premature EOF */
        return rc;
    }
    return 0;
}

int bnet_tcp_connect(const char* host, uint16_t port, uint64_t deadline_ms,
                     int (*canceled)(void*), void* cancel_user,
                     char* err, size_t err_cap) {
    if (!host || !host[0] || port == 0) {
        bnet_copy_error(err, err_cap, "invalid host or port");
        return BNET_ERR_INVALID;
    }
    uint32_t ip = 0;
    if (!bnet_parse_ipv4(host, &ip)) {
        int rc = pxe_net_resolve(host, &ip);
        if (rc != 0 || ip == 0) {
            if (err && err_cap) snprintf(err, err_cap, "DNS lookup failed for %s", host);
            return BNET_ERR_DNS;
        }
    }
    int fd = pxe_sock_open(1 /* NEKO_SOCK_STREAM */);
    if (fd < 0) {
        bnet_copy_error(err, err_cap, "socket allocation failed");
        return BNET_ERR_CONNECT;
    }
    int rc = pxe_sock_connect(fd, ip, port);
    if (rc < 0) {
        pxe_sock_close(fd);
        if (err && err_cap) snprintf(err, err_cap, "connect to %s:%u failed", host, (unsigned)port);
        return BNET_ERR_CONNECT;
    }
    for (;;) {
        if (bnet_is_canceled(canceled, cancel_user)) {
            pxe_sock_close(fd);
            bnet_copy_error(err, err_cap, "connection canceled");
            return BNET_ERR_ABORTED;
        }
        uint64_t now = bnet_now_ms();
        if (now >= deadline_ms) {
            pxe_sock_close(fd);
            bnet_copy_error(err, err_cap, "connection timed out");
            return BNET_ERR_TIMEOUT;
        }
        uint64_t rem = deadline_ms - now;
        int slice = rem > 50 ? 50 : (int)rem;
        if (slice < 1) slice = 1;
        int rev = pxe_sock_poll(fd, PXE_POLLOUT, slice);
        if (rev < 0) {
            pxe_sock_close(fd);
            bnet_copy_error(err, err_cap, "socket poll failed");
            return BNET_ERR_CONNECT;
        }
        if (rev & (PXE_POLLERR | PXE_POLLHUP | PXE_POLLNVAL)) {
            pxe_sock_close(fd);
            if (err && err_cap) snprintf(err, err_cap, "connection refused by %s:%u", host, (unsigned)port);
            return BNET_ERR_CONNECT;
        }
        if (rev & PXE_POLLOUT) {
            /* Kernel reports POLLOUT once ESTABLISHED (SYN_SENT hides it). */
            return fd;
        }
    }
}
