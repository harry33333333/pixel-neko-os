/*
 * Pixel Neko OS Ring 3 BSD socket compatibility layer.
 *
 * POSIX socket API implemented over the PXE kernel socket syscalls
 * (<pxe/sys.h>):
 *   socket/connect/send/recv/shutdown/close
 *   poll/select (multi-fd PXE poll incl. waker handles)
 *   fcntl/ioctl live in picolibc glue (sdk/libc/pxe/pxe_posix.c)
 *   getsockopt/setsockopt (SO_ERROR, SO_RCVBUF, TCP_NODELAY, SO_KEEPALIVE, ...)
 *   getaddrinfo/freeaddrinfo (multiple A records via pxe_net_resolve_all)
 *   inet_pton/inet_ntop/inet_aton/inet_addr/inet_ntoa, htons/ntohs/htonl/ntohl
 *
 * IPv4 only.  There is no bind/listen/accept yet (the kernel is a client
 * stack); getsockname/getpeername return EOPNOTSUPP.
 */
#include "pxe_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <pxe/sys.h>

#ifndef MSG_WAITALL
#define MSG_WAITALL 0x0100
#endif

/* =========================================================================
 * Byte order and address conversion
 * ========================================================================= */

uint16_t htons(uint16_t v) { return (uint16_t)__builtin_bswap16(v); }
uint16_t ntohs(uint16_t v) { return (uint16_t)__builtin_bswap16(v); }
uint32_t htonl(uint32_t v) { return __builtin_bswap32(v); }
uint32_t ntohl(uint32_t v) { return __builtin_bswap32(v); }

static int inet_parse_v4(const char* src, uint8_t out[4]) {
    if (!src) return 0;
    unsigned part[4] = { 0, 0, 0, 0 };
    int idx = 0, digits = 0;
    for (const char* p = src; ; ++p) {
        if (*p >= '0' && *p <= '9') {
            if (digits >= 3) return 0;
            part[idx] = part[idx] * 10u + (unsigned)(*p - '0');
            if (part[idx] > 255u) return 0;
            digits++;
        } else if (*p == '.' || *p == '\0') {
            if (digits == 0) return 0;
            if (*p == '.') {
                if (idx >= 3) return 0;
                idx++;
                digits = 0;
            } else {
                break;
            }
        } else {
            return 0;
        }
    }
    if (idx != 3) return 0;
    for (int i = 0; i < 4; ++i) out[i] = (uint8_t)part[i];
    return 1;
}

int inet_pton(int af, const char* restrict src, void* restrict dst) {
    if (!src || !dst) { errno = EFAULT; return -1; }
    if (af == AF_INET) {
        uint8_t tmp[4];
        if (!inet_parse_v4(src, tmp)) return 0;
        memcpy(dst, tmp, 4);
        return 1;
    }
    if (af == AF_INET6) return 0; /* IPv6 not supported: syntactically invalid */
    errno = EAFNOSUPPORT;
    return -1;
}

const char* inet_ntop(int af, const void* restrict src, char* restrict dst,
                      socklen_t size) {
    if (!src || !dst) { errno = EFAULT; return NULL; }
    if (af != AF_INET) { errno = EAFNOSUPPORT; return NULL; }
    const uint8_t* b = (const uint8_t*)src;
    int n = snprintf(dst, size, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    if (n < 0 || (socklen_t)n >= size) { errno = ENOSPC; return NULL; }
    return dst;
}

int inet_aton(const char* cp, struct in_addr* inp) {
    uint8_t b[4];
    if (!cp || !inp || !inet_parse_v4(cp, b)) {
        if (cp && inp) {
            /* Single 32-bit number shorthand used by legacy code. */
            char* end = NULL;
            unsigned long v = strtoul(cp, &end, 0);
            if (end && *end == '\0' && v <= 0xffffffffUL) {
                inp->s_addr = htonl((uint32_t)v);
                return 1;
            }
        }
        return 0;
    }
    memcpy(&inp->s_addr, b, 4);
    return 1;
}

in_addr_t inet_addr(const char* cp) {
    struct in_addr a;
    if (!inet_aton(cp, &a)) return INADDR_NONE;
    return a.s_addr;
}

in_addr_t inet_network(const char* cp) {
    struct in_addr a;
    if (!inet_aton(cp, &a)) return INADDR_NONE;
    return ntohl(a.s_addr);
}

char* inet_ntoa(struct in_addr in) {
    static char buf[INET_ADDRSTRLEN];
    const uint8_t* b = (const uint8_t*)&in.s_addr;
    snprintf(buf, sizeof(buf), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    return buf;
}

/* =========================================================================
 * Socket fd helpers
 * ========================================================================= */

static int sock_lookup(int fd, int* handle, int* flags) {
    int kind = 0;
    if (__pxe_fd_lookup(fd, &kind, handle, flags) != 0 ||
        kind != PXE_FD_KIND_SOCKET) {
        errno = ENOTSOCK;
        return -1;
    }
    return 0;
}

static int sock_is_dgram(int flags) { return (flags & PXE_FD_FLAG_DGRAM) != 0; }
static int sock_is_nonblock(int flags) { return (flags & PXE_FD_FLAG_NONBLOCK) != 0; }

static int sock_wait(int handle, int events) {
    for (;;) {
        pxe_pollfd_t p;
        p.fd = handle;
        p.events = (int16_t)(events | PXE_POLLERR | PXE_POLLHUP);
        p.revents = 0;
        int rc = pxe_sock_poll_multi(&p, 1, -1);
        if (rc < 0) return rc;
        if (p.revents) return p.revents;
    }
}

static int sock_connect_error(int handle) {
    int err = 0;
    if (pxe_sock_get_error(handle, &err) == 0 && err < 0) return err;
    return 0;
}

/* Complete an in-progress TCP connect.  Returns 0 or negative errno. */
static int sock_wait_connected(int handle) {
    for (;;) {
        pxe_pollfd_t p;
        p.fd = handle;
        p.events = (int16_t)(PXE_POLLOUT | PXE_POLLERR | PXE_POLLHUP);
        p.revents = 0;
        int rc = pxe_sock_poll_multi(&p, 1, -1);
        if (rc < 0) return rc;
        if (!p.revents) continue;
        int st = pxe_sock_getopt(handle, PXE_SO_STATE);
        int err = sock_connect_error(handle);
        if (err < 0) return err;
        if (st == PXE_TCP_ESTABLISHED || st == PXE_TCP_CLOSE_WAIT) return 0;
        if (st == PXE_TCP_CLOSED) {
            if (p.revents & (PXE_POLLERR | PXE_POLLHUP)) return -111; /* ECONNREFUSED */
            return 0;
        }
        /* still SYN_SENT / FIN_WAIT: keep waiting */
    }
}

/* =========================================================================
 * Socket creation / connection management
 * ========================================================================= */

int socket(int domain, int type, int protocol) {
    if (domain != AF_INET) { errno = EAFNOSUPPORT; return -1; }
    int base = type & 0xF;
    if (base != SOCK_STREAM && base != SOCK_DGRAM) {
        errno = (base == SOCK_RAW) ? EOPNOTSUPP : EINVAL;
        return -1;
    }
    if (protocol == 0) protocol = (base == SOCK_STREAM) ? IPPROTO_TCP : IPPROTO_UDP;
    if (base == SOCK_STREAM && protocol != IPPROTO_TCP) { errno = EPROTONOSUPPORT; return -1; }
    if (base == SOCK_DGRAM && protocol != IPPROTO_UDP) { errno = EPROTONOSUPPORT; return -1; }

    int ktype = (base == SOCK_STREAM) ? 1 : 2; /* NEKO_SOCK_STREAM / DGRAM */
    int kfd = pxe_sock_open(ktype);
    if (kfd < 0) { __pxe_fail_neko(kfd, EIO); return -1; }

    int flags = PXE_FD_FLAG_READ | PXE_FD_FLAG_WRITE;
    if (base == SOCK_DGRAM) flags |= PXE_FD_FLAG_DGRAM;
    if (type & SOCK_NONBLOCK) flags |= PXE_FD_FLAG_NONBLOCK;
    int fd = __pxe_fd_alloc(PXE_FD_KIND_SOCKET, kfd, flags, NULL);
    if (fd < 0) {
        pxe_sock_close(kfd);
        errno = EMFILE;
        return -1;
    }
    return fd;
}

int socketpair(int domain, int type, int protocol, int sv[2]) {
    (void)domain; (void)type; (void)protocol; (void)sv;
    errno = EOPNOTSUPP;
    return -1;
}

int connect(int sockfd, const struct sockaddr* addr, socklen_t addrlen) {
    int handle, flags;
    if (sock_lookup(sockfd, &handle, &flags) != 0) return -1;
    if (!addr || addrlen < sizeof(struct sockaddr_in)) { errno = EINVAL; return -1; }
    if (addr->sa_family != AF_INET) { errno = EAFNOSUPPORT; return -1; }
    const struct sockaddr_in* sin = (const struct sockaddr_in*)addr;
    uint32_t ip = ntohl(sin->sin_addr.s_addr);
    uint16_t port = ntohs(sin->sin_port);
    if (!ip || !port) { errno = EINVAL; return -1; }

    int rc = pxe_sock_connect(handle, ip, port);
    if (rc < 0) { __pxe_fail_neko(rc, EIO); return -1; }
    if (sock_is_dgram(flags)) return 0;
    if (sock_is_nonblock(flags)) { errno = EINPROGRESS; return -1; }

    rc = sock_wait_connected(handle);
    if (rc < 0) { __pxe_fail_neko(rc, ECONNREFUSED); return -1; }
    return 0;
}

int bind(int sockfd, const struct sockaddr* addr, socklen_t addrlen) {
    int handle, flags;
    if (sock_lookup(sockfd, &handle, &flags) != 0) return -1;
    (void)addr; (void)addrlen;
    errno = EOPNOTSUPP;
    return -1;
}

int listen(int sockfd, int backlog) {
    (void)sockfd; (void)backlog;
    errno = EOPNOTSUPP;
    return -1;
}

int accept(int sockfd, struct sockaddr* addr, socklen_t* addrlen) {
    (void)sockfd; (void)addr; (void)addrlen;
    errno = EOPNOTSUPP;
    return -1;
}

int shutdown(int sockfd, int how) {
    int handle, flags;
    if (sock_lookup(sockfd, &handle, &flags) != 0) return -1;
    if (how != SHUT_RD && how != SHUT_WR && how != SHUT_RDWR) { errno = EINVAL; return -1; }
    int rc = pxe_sock_shutdown(handle, how);
    if (rc < 0) { __pxe_fail_neko(rc, EIO); return -1; }
    return 0;
}

/* =========================================================================
 * Data transfer
 * ========================================================================= */

static int check_send_flags(int flags) {
    if (flags & MSG_PEEK) { errno = EOPNOTSUPP; return -1; }
    if (flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL | MSG_DONTROUTE | MSG_OOB | MSG_WAITALL)) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

ssize_t send(int sockfd, const void* buf, size_t len, int flags) {
    int handle, f;
    if (sock_lookup(sockfd, &handle, &f) != 0) return -1;
    if (!buf && len) { errno = EFAULT; return -1; }
    if (check_send_flags(flags) != 0) return -1;
    if (flags & MSG_OOB) { errno = EOPNOTSUPP; return -1; }
    int nonblock = sock_is_nonblock(f) || (flags & MSG_DONTWAIT);
    size_t done = 0;
    while (done < len) {
        size_t chunk = len - done;
        if (chunk > 65536u) chunk = 65536u;
        int rc = pxe_sock_send(handle, (const uint8_t*)buf + done, chunk);
        if (rc >= 0) {
            if (rc == 0) break;
            done += (size_t)rc;
            if (done < len && nonblock) break;
            continue;
        }
        if (rc == -11) { /* EAGAIN */
            if (nonblock) {
                if (done > 0) return (ssize_t)done;
                errno = EAGAIN;
                return -1;
            }
            int ev = sock_wait(handle, PXE_POLLOUT);
            if (ev < 0) { __pxe_fail_neko(ev, EIO); return -1; }
            if (ev & (PXE_POLLERR | PXE_POLLHUP)) {
                if (done > 0) return (ssize_t)done;
                int err = sock_connect_error(handle);
                errno = __pxe_errno_from_neko(err ? err : -32, EPIPE);
                return -1;
            }
            continue;
        }
        if (done > 0) return (ssize_t)done;
        __pxe_fail_neko(rc, EIO);
        return -1;
    }
    return (ssize_t)done;
}

ssize_t recv(int sockfd, void* buf, size_t len, int flags) {
    int handle, f;
    if (sock_lookup(sockfd, &handle, &f) != 0) return -1;
    if (!buf && len) { errno = EFAULT; return -1; }
    if (check_send_flags(flags) != 0) return -1;
    if (flags & MSG_OOB) { errno = EOPNOTSUPP; return -1; }
    if (len == 0) return 0;
    int nonblock = sock_is_nonblock(f) || (flags & MSG_DONTWAIT);
    for (;;) {
        size_t chunk = len > 65536u ? 65536u : len;
        int rc = pxe_sock_recv(handle, buf, chunk);
        if (rc >= 0) return (ssize_t)rc;
        if (rc == -11) { /* EAGAIN */
            if (nonblock) { errno = EAGAIN; return -1; }
            int ev = sock_wait(handle, PXE_POLLIN);
            if (ev < 0) { __pxe_fail_neko(ev, EIO); return -1; }
            if (ev & PXE_POLLERR) {
                int err = sock_connect_error(handle);
                errno = __pxe_errno_from_neko(err ? err : -104, ECONNRESET);
                return -1;
            }
            if ((ev & PXE_POLLHUP) && !(ev & PXE_POLLIN)) return 0;
            continue;
        }
        __pxe_fail_neko(rc, EIO);
        return -1;
    }
}

ssize_t sendto(int sockfd, const void* buf, size_t len, int flags,
               const struct sockaddr* dest_addr, socklen_t addrlen) {
    int handle, f;
    if (sock_lookup(sockfd, &handle, &f) != 0) return -1;
    if (dest_addr && sock_is_dgram(f)) {
        if (addrlen < sizeof(struct sockaddr_in) || dest_addr->sa_family != AF_INET) {
            errno = EINVAL;
            return -1;
        }
        const struct sockaddr_in* sin = (const struct sockaddr_in*)dest_addr;
        uint32_t ip = ntohl(sin->sin_addr.s_addr);
        uint16_t port = ntohs(sin->sin_port);
        int rc = pxe_sock_connect(handle, ip, port);
        if (rc < 0) { __pxe_fail_neko(rc, EIO); return -1; }
    }
    return send(sockfd, buf, len, flags);
}

ssize_t recvfrom(int sockfd, void* buf, size_t len, int flags,
                 struct sockaddr* src_addr, socklen_t* addrlen) {
    ssize_t n = recv(sockfd, buf, len, flags);
    if (n >= 0 && src_addr) {
        if (!addrlen || *addrlen < (socklen_t)sizeof(struct sockaddr_in)) {
            errno = EINVAL;
            return n;
        }
        struct sockaddr_in* sin = (struct sockaddr_in*)src_addr;
        memset(sin, 0, sizeof(*sin));
        sin->sin_family = AF_INET;
        *addrlen = (socklen_t)sizeof(struct sockaddr_in);
    }
    return n;
}

/* =========================================================================
 * Socket options
 * ========================================================================= */

static int get_int_opt(const void* optval, socklen_t optlen, int* out) {
    if (!optval || optlen < (socklen_t)sizeof(int)) { errno = EINVAL; return -1; }
    memcpy(out, optval, sizeof(int));
    return 0;
}

int setsockopt(int sockfd, int level, int optname, const void* optval,
               socklen_t optlen) {
    int handle, f;
    if (sock_lookup(sockfd, &handle, &f) != 0) return -1;
    if (!optval) { errno = EFAULT; return -1; }
    int value = 0;
    if (get_int_opt(optval, optlen, &value) != 0) return -1;
    int rc;

    if (level == SOL_SOCKET) {
        switch (optname) {
        case SO_RCVBUF:
            if (value < (int)PXE_SO_RCVBUF_MIN) value = (int)PXE_SO_RCVBUF_MIN;
            if (value > (int)PXE_SO_RCVBUF_MAX) value = (int)PXE_SO_RCVBUF_MAX;
            rc = pxe_sock_setopt(handle, PXE_SO_RCVBUF, value);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            return 0;
        case SO_KEEPALIVE:
            rc = pxe_sock_setopt(handle, PXE_SO_KEEPALIVE, value ? 1 : 0);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            return 0;
        case SO_REUSEADDR:
            rc = pxe_sock_setopt(handle, PXE_SO_REUSEADDR, value ? 1 : 0);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            return 0;
        case SO_REUSEPORT:
        case SO_BROADCAST:
        case SO_DONTROUTE:
        case SO_OOBINLINE:
            return 0; /* accepted, not enforced by the PXE TCP/IP stack */
        case SO_RCVTIMEO:
        case SO_SNDTIMEO:
        case SO_LINGER:
            if (optlen < sizeof(struct timeval) && optname != SO_LINGER) {
                errno = EINVAL;
                return -1;
            }
            return 0; /* accepted, timeouts are driven by the caller's poll */
        case SO_SNDBUF:
            return 0;
        case SO_ERROR:
            errno = ENOPROTOOPT;
            return -1;
        default:
            errno = ENOPROTOOPT;
            return -1;
        }
    }
    if (level == IPPROTO_TCP) {
        switch (optname) {
        case TCP_NODELAY:
            rc = pxe_sock_setopt(handle, PXE_SO_TCP_NODELAY, value ? 1 : 0);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            return 0;
        case 4: /* TCP_KEEPIDLE */
            rc = pxe_sock_setopt(handle, PXE_SO_KEEPALIVE_IDLE, value);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            return 0;
        case 5: /* TCP_KEEPINTVL */
            rc = pxe_sock_setopt(handle, PXE_SO_KEEPALIVE_INTVL, value);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            return 0;
        case 6: /* TCP_KEEPCNT: accepted, stack uses a fixed probe count */
            return 0;
        case 18: /* TCP_USER_TIMEOUT (ms): map onto the connect timeout */
            rc = pxe_sock_setopt(handle, PXE_SO_CONNECT_TIMEOUT, value);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            return 0;
        default:
            errno = ENOPROTOOPT;
            return -1;
        }
    }
    errno = ENOPROTOOPT;
    return -1;
}

int getsockopt(int sockfd, int level, int optname, void* optval, socklen_t* optlen) {
    int handle, f;
    if (sock_lookup(sockfd, &handle, &f) != 0) return -1;
    if (!optval || !optlen || *optlen < (socklen_t)sizeof(int)) {
        errno = EINVAL;
        return -1;
    }
    int value = 0;
    int rc;

    if (level == SOL_SOCKET) {
        switch (optname) {
        case SO_ERROR: {
            int err = 0;
            if (pxe_sock_get_error(handle, &err) != 0) {
                errno = EBADF;
                return -1;
            }
            value = (err < 0) ? __pxe_errno_from_neko(err, ECONNRESET) : 0;
            break;
        }
        case SO_TYPE:
            value = sock_is_dgram(f) ? SOCK_DGRAM : SOCK_STREAM;
            break;
        case SO_RCVBUF:
            rc = pxe_sock_getopt(handle, PXE_SO_RCVBUF);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            value = rc;
            break;
        case SO_KEEPALIVE:
            rc = pxe_sock_getopt(handle, PXE_SO_KEEPALIVE);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            value = rc;
            break;
        case SO_REUSEADDR:
            rc = pxe_sock_getopt(handle, PXE_SO_REUSEADDR);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            value = rc;
            break;
        case SO_SNDBUF:
        case SO_BROADCAST:
        case SO_DONTROUTE:
        case SO_OOBINLINE:
        case SO_REUSEPORT:
            value = 0;
            break;
        case SO_DOMAIN:
            value = AF_INET;
            break;
        case SO_PROTOCOL:
            value = sock_is_dgram(f) ? IPPROTO_UDP : IPPROTO_TCP;
            break;
        case SO_ACCEPTCONN:
            value = 0;
            break;
        case SO_RCVTIMEO:
        case SO_SNDTIMEO: {
            struct timeval tv = { 0, 0 };
            if (*optlen < (socklen_t)sizeof(tv)) { errno = EINVAL; return -1; }
            memcpy(optval, &tv, sizeof(tv));
            *optlen = (socklen_t)sizeof(tv);
            return 0;
        }
        default:
            errno = ENOPROTOOPT;
            return -1;
        }
    } else if (level == IPPROTO_TCP) {
        switch (optname) {
        case TCP_NODELAY:
            rc = pxe_sock_getopt(handle, PXE_SO_TCP_NODELAY);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            value = rc;
            break;
        case 4: /* TCP_KEEPIDLE */
            rc = pxe_sock_getopt(handle, PXE_SO_KEEPALIVE_IDLE);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            value = rc;
            break;
        case 5: /* TCP_KEEPINTVL */
            rc = pxe_sock_getopt(handle, PXE_SO_KEEPALIVE_INTVL);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            value = rc;
            break;
        case 18: /* TCP_USER_TIMEOUT */
            rc = pxe_sock_getopt(handle, PXE_SO_CONNECT_TIMEOUT);
            if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
            value = rc;
            break;
        default:
            errno = ENOPROTOOPT;
            return -1;
        }
    } else {
        errno = ENOPROTOOPT;
        return -1;
    }
    memcpy(optval, &value, sizeof(value));
    *optlen = (socklen_t)sizeof(value);
    return 0;
}

int getsockname(int sockfd, struct sockaddr* addr, socklen_t* addrlen) {
    (void)sockfd; (void)addr; (void)addrlen;
    errno = EOPNOTSUPP;
    return -1;
}

int getpeername(int sockfd, struct sockaddr* addr, socklen_t* addrlen) {
    (void)sockfd; (void)addr; (void)addrlen;
    errno = EOPNOTSUPP;
    return -1;
}

/* =========================================================================
 * poll / select
 * ========================================================================= */

#define PXE_POLL_MAX_FDS 256

int poll(struct pollfd* fds, nfds_t nfds, int timeout) {
    if (nfds > PXE_POLL_MAX_FDS) { errno = EINVAL; return -1; }
    if (nfds > 0 && !fds) { errno = EFAULT; return -1; }

    pxe_pollfd_t pfd[PXE_POLL_MAX_FDS];
    int map[PXE_POLL_MAX_FDS];
    int kcount = 0;
    int ready = 0;

    for (nfds_t i = 0; i < nfds; ++i) {
        fds[i].revents = 0;
        int fd = fds[i].fd;
        if (fd < 0) continue;
        int k_handle = -1;
        if (fd >= 1024) {
            /* Raw PXE waker handle: accepted directly by the kernel poll. */
            k_handle = fd;
        } else {
            int kind, handle;
            if (__pxe_fd_lookup(fd, &kind, &handle, NULL) != 0) {
                fds[i].revents = POLLNVAL;
                ready++;
                continue;
            }
            if (kind == PXE_FD_KIND_SOCKET || kind == PXE_FD_KIND_WAKER) {
                k_handle = handle;
            } else {
                /* Regular files and consoles are always ready. */
                int rev = 0;
                if (fds[i].events & POLLIN) rev |= POLLIN;
                if (fds[i].events & POLLOUT) rev |= POLLOUT;
                if (kind == PXE_FD_KIND_CONSOLE && fd == 0)
                    rev = (fds[i].events & POLLIN) ? POLLIN : 0;
                fds[i].revents = (short)rev;
                if (rev) ready++;
                continue;
            }
        }
        pfd[kcount].fd = k_handle;
        pfd[kcount].events = (int16_t)(fds[i].events & (POLLIN | POLLOUT | POLLERR | POLLHUP));
        pfd[kcount].revents = 0;
        map[kcount] = (int)i;
        kcount++;
    }

    if (ready > 0) return ready;
    if (kcount == 0) {
        if (timeout > 0) __pxe_sleep_ns((uint64_t)timeout * 1000000ULL);
        else if (timeout < 0) {
            for (;;) pxe_sleep_ms(1000);
        }
        return 0;
    }

    int rc = pxe_sock_poll_multi(pfd, kcount, timeout);
    if (rc < 0) {
        __pxe_fail_neko(rc, EIO);
        return -1;
    }
    if (rc == 0) return 0;
    for (int i = 0; i < kcount; ++i) {
        if (pfd[i].revents) {
            fds[map[i]].revents = pfd[i].revents;
            ready++;
        }
    }
    return ready;
}

int select(int nfds, fd_set* readfds, fd_set* writefds, fd_set* exceptfds,
           struct timeval* timeout) {
    if (nfds < 0 || nfds > FD_SETSIZE) { errno = EINVAL; return -1; }
    if (nfds == 0) {
        /* Common curlx_wait_ms() path: pure sleep. */
        if (!timeout) {
            for (;;) pxe_sleep_ms(1000);
        }
        if (timeout->tv_sec == 0 && timeout->tv_usec == 0) return 0;
        int64_t ns = (int64_t)timeout->tv_sec * 1000000000LL +
                     (int64_t)timeout->tv_usec * 1000LL;
        if (ns < 0) ns = 0;
        if (ns > 0) __pxe_sleep_ns((uint64_t)ns);
        return 0;
    }

    struct pollfd pfds[FD_SETSIZE];
    int n = 0;
    for (int fd = 0; fd < nfds; ++fd) {
        short ev = 0;
        if (readfds && FD_ISSET(fd, readfds)) ev |= POLLIN;
        if (writefds && FD_ISSET(fd, writefds)) ev |= POLLOUT;
        if (exceptfds && FD_ISSET(fd, exceptfds)) ev |= POLLERR;
        if (!ev) continue;
        pfds[n].fd = fd;
        pfds[n].events = ev;
        pfds[n].revents = 0;
        n++;
    }
    int timeout_ms = -1;
    if (timeout) {
        int64_t ms = (int64_t)timeout->tv_sec * 1000 +
                     ((int64_t)timeout->tv_usec + 999) / 1000;
        if (ms < 0) ms = 0;
        if (ms > INT_MAX) ms = INT_MAX;
        timeout_ms = (int)ms;
    }
    int rc = poll(pfds, (nfds_t)n, timeout_ms);
    if (rc < 0) return -1;
    fd_set rout, wout, eout;
    FD_ZERO(&rout); FD_ZERO(&wout); FD_ZERO(&eout);
    int total = 0;
    for (int i = 0; i < n; ++i) {
        int fd = pfds[i].fd;
        if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (readfds && FD_ISSET(fd, readfds)) { FD_SET(fd, &rout); total++; }
        }
        if (pfds[i].revents & POLLOUT) {
            if (writefds && FD_ISSET(fd, writefds)) { FD_SET(fd, &wout); total++; }
        }
        if (pfds[i].revents & (POLLERR | POLLNVAL)) {
            if (exceptfds && FD_ISSET(fd, exceptfds)) { FD_SET(fd, &eout); total++; }
        }
    }
    if (readfds) *readfds = rout;
    if (writefds) *writefds = wout;
    if (exceptfds) *exceptfds = eout;
    return total;
}

/* =========================================================================
 * Address resolution
 * ========================================================================= */

static int service_to_port(const char* service, int flags) {
    if (!service || !service[0]) return 0;
    char* end = NULL;
    long v = strtol(service, &end, 10);
    if (end && *end == '\0' && v >= 0 && v <= 65535) return (int)v;
    if (flags & AI_NUMERICSERV) return -1;
    if (strcmp(service, "http") == 0 || strcmp(service, "www") == 0) return 80;
    if (strcmp(service, "https") == 0) return 443;
    if (strcmp(service, "ftp") == 0) return 21;
    if (strcmp(service, "smtp") == 0) return 25;
    if (strcmp(service, "domain") == 0) return 53;
    if (strcmp(service, "ntp") == 0) return 123;
    return -1;
}

void freeaddrinfo(struct addrinfo* res) {
    while (res) {
        struct addrinfo* next = res->ai_next;
        if (res->ai_addr) free(res->ai_addr);
        if (res->ai_canonname) free(res->ai_canonname);
        free(res);
        res = next;
    }
}

const char* gai_strerror(int errcode) {
    switch (errcode) {
    case 0: return "Success";
    case EAI_BADFLAGS: return "Bad value for ai_flags";
    case EAI_NONAME: return "Name or service not known";
    case EAI_AGAIN: return "Temporary failure in name resolution";
    case EAI_FAIL: return "Non-recoverable failure in name resolution";
    case EAI_FAMILY: return "ai_family not supported";
    case EAI_SOCKTYPE: return "ai_socktype not supported";
    case EAI_SERVICE: return "Servname not supported for ai_socktype";
    case EAI_ADDRFAMILY: return "Address family for hostname not supported";
    case EAI_MEMORY: return "Memory allocation failure";
    case EAI_SYSTEM: return "System error";
    case EAI_OVERFLOW: return "Argument buffer overflow";
    default: return "Unknown error";
    }
}

int getaddrinfo(const char* node, const char* service,
                const struct addrinfo* hints, struct addrinfo** res) {
    if (!res) return EAI_FAIL;
    *res = NULL;
    int flags = 0, family = AF_UNSPEC, socktype = 0, protocol = 0;
    if (hints) {
        flags = hints->ai_flags;
        family = hints->ai_family;
        socktype = hints->ai_socktype;
        protocol = hints->ai_protocol;
    }
    if (family != AF_UNSPEC && family != AF_INET) return EAI_FAMILY;
    if (socktype != 0 && socktype != SOCK_STREAM && socktype != SOCK_DGRAM)
        return EAI_SOCKTYPE;
    if (flags & ~(AI_PASSIVE | AI_CANONNAME | AI_NUMERICHOST | AI_NUMERICSERV |
                  AI_ADDRCONFIG)) return EAI_BADFLAGS;

    int port = service_to_port(service, flags);
    if (port < 0) return EAI_SERVICE;

    uint32_t ips[PXE_NET_RESOLVE_MAX];
    int count = 0;
    if (!node) {
        ips[0] = (flags & AI_PASSIVE) ? 0u : 0x7f000001u;
        count = 1;
    } else if (inet_pton(AF_INET, node, &ips[0]) == 1) {
        ips[0] = ntohl(ips[0]);
        count = 1;
    } else {
        if (flags & AI_NUMERICHOST) return EAI_NONAME;
        int rc = pxe_net_resolve_all(node, ips, PXE_NET_RESOLVE_MAX, 10000);
        if (rc < 0) {
            int e = -rc;
            if (e == 2 || e == 3) return EAI_NONAME;
            if (e == 110 || e == 115) return EAI_AGAIN;
            if (e == 12) return EAI_MEMORY;
            return EAI_FAIL;
        }
        count = rc;
        if (count > PXE_NET_RESOLVE_MAX) count = PXE_NET_RESOLVE_MAX;
    }
    if (count <= 0) return EAI_NONAME;

    struct addrinfo* head = NULL;
    struct addrinfo** tail = &head;
    for (int i = 0; i < count; ++i) {
        if (ips[i] == 0 && !(flags & AI_PASSIVE) && node != NULL && flags & AI_NUMERICHOST) {
            /* 0.0.0.0 literal is allowed */
        }
        struct addrinfo* ai = (struct addrinfo*)calloc(1, sizeof(*ai));
        struct sockaddr_in* sin = (struct sockaddr_in*)calloc(1, sizeof(*sin));
        if (!ai || !sin) {
            free(ai); free(sin);
            freeaddrinfo(head);
            return EAI_MEMORY;
        }
        sin->sin_family = AF_INET;
        sin->sin_port = htons((uint16_t)port);
        sin->sin_addr.s_addr = htonl(ips[i]);
        ai->ai_family = AF_INET;
        ai->ai_socktype = socktype ? socktype : SOCK_STREAM;
        if (protocol) ai->ai_protocol = protocol;
        else ai->ai_protocol = (ai->ai_socktype == SOCK_DGRAM) ? IPPROTO_UDP : IPPROTO_TCP;
        ai->ai_addrlen = (socklen_t)sizeof(*sin);
        ai->ai_addr = (struct sockaddr*)sin;
        if ((flags & AI_CANONNAME) && node && i == 0) {
            ai->ai_canonname = strdup(node);
            if (!ai->ai_canonname) {
                free(ai->ai_addr); free(ai);
                freeaddrinfo(head);
                return EAI_MEMORY;
            }
        }
        ai->ai_next = NULL;
        *tail = ai;
        tail = &ai->ai_next;
    }
    *res = head;
    return 0;
}

int getnameinfo(const struct sockaddr* sa, socklen_t salen,
                char* host, socklen_t hostlen, char* serv, socklen_t servlen,
                int flags) {
    (void)flags;
    if (!sa || salen < (socklen_t)sizeof(struct sockaddr)) return EAI_FAMILY;
    if (sa->sa_family != AF_INET) return EAI_FAMILY;
    if (salen < (socklen_t)sizeof(struct sockaddr_in)) return EAI_FAMILY;
    const struct sockaddr_in* sin = (const struct sockaddr_in*)sa;
    if (host && hostlen > 0) {
        if (!inet_ntop(AF_INET, &sin->sin_addr, host, hostlen)) return EAI_OVERFLOW;
    }
    if (serv && servlen > 0) {
        int n = snprintf(serv, servlen, "%u", (unsigned)ntohs(sin->sin_port));
        if (n < 0 || (socklen_t)n >= servlen) return EAI_OVERFLOW;
    }
    return 0;
}
