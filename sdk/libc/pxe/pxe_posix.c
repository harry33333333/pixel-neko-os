/*
 * Pixel Neko OS Ring 3 POSIX runtime glue for picolibc 1.8.10.
 *
 * Implements the platform side of picolibc (read/write/open/close/lseek/fstat/
 * stat/unlink/sbrk/_exit/gettimeofday/...), plus the POSIX bits that picolibc
 * does not ship (clock_gettime, fcntl, ioctl, mmap/munmap/mprotect) on top of
 * the PXE ABI (<pxe/sys.h>, <pxe/fs.h>, <pxe/mem.h>, <pxe/thread.h>).
 *
 * POSIX file descriptors live in a private table so that picolibc stdio and
 * libc++ never see raw PXE kernel handles (PXE file streams and sockets share
 * the small integer namespace 0..N).
 */
#include "pxe_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <pxe/fs.h>
#include <pxe/mem.h>
#include <pxe/sys.h>
#include <pxe/thread.h>

/* picolibc's POSIX console objects define stdin/stdout/stderr as weak aliases
 * of __posix_{stdin,stdout,stderr}.  If nothing strongly references them the
 * archive member is not pulled and the ELF keeps a weak undefined symbol,
 * which mkpxe rejects.  Referencing the strong names here guarantees all three
 * tinystdio FILE objects are always linked into PXE ELFs. */
extern FILE* const __posix_stdin;
extern FILE* const __posix_stdout;
extern FILE* const __posix_stderr;
static const void* const __pxe_stdio_anchors[] __attribute__((used)) = {
    (const void*)&__posix_stdin,
    (const void*)&__posix_stdout,
    (const void*)&__posix_stderr
};

#ifndef FIONREAD
#define FIONREAD 0x541B
#endif
#ifndef FIONBIO
#define FIONBIO 0x5421
#endif
#ifndef CLOCK_BOOTTIME
#define CLOCK_BOOTTIME 7
#endif
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 4
#endif
#ifndef CLOCK_REALTIME_COARSE
#define CLOCK_REALTIME_COARSE 0
#endif
#ifndef CLOCK_REALTIME_ALARM
#define CLOCK_REALTIME_ALARM 8
#endif
#ifndef CLOCK_MONOTONIC_COARSE
#define CLOCK_MONOTONIC_COARSE 6
#endif

/* =========================================================================
 * Error translation (kernel NEKO_E* / Linux numbers -> picolibc errno)
 * ========================================================================= */

int __pxe_errno_from_neko(int rc, int fallback) {
    if (rc >= 0) return rc;
    int e = -rc;
    if (e == 1) return fallback ? fallback : EPERM;
    switch (e) {
    case 2:   return ENOENT;
    case 3:   return ESRCH;
    case 10:  return ECHILD;
    case 11:  return EAGAIN;
    case 12:  return ENOMEM;
    case 14:  return EFAULT;
    case 22:  return EINVAL;
    case 28:  return ENOSPC;
    case 32:  return EPIPE;
    case 71:  return EPROTO;
    case 88:  return ENOTSOCK;
    case 89:  return EDESTADDRREQ;
    case 90:  return EMSGSIZE;
    case 92:  return EPROTONOSUPPORT;
    case 95:  return EOPNOTSUPP;
    case 97:  return EAFNOSUPPORT;
    case 98:  return EADDRINUSE;
    case 99:  return EADDRNOTAVAIL;
    case 100: return ENETDOWN;
    case 101: return ENETUNREACH;
    case 104: return ECONNRESET;
    case 105: return ENOBUFS;
    case 107: return ENOTCONN;
    case 110: return ETIMEDOUT;
    case 111: return ECONNREFUSED;
    case 112: return EHOSTDOWN;
    case 113: return EHOSTUNREACH;
    case 114: return EALREADY;
    case 115: return EINPROGRESS;
    default:  return fallback ? fallback : EIO;
    }
}

int __pxe_fail_neko(int rc, int fallback) {
    errno = __pxe_errno_from_neko(rc, fallback);
    return -1;
}

/* =========================================================================
 * POSIX file descriptor table
 * ========================================================================= */

typedef struct {
    int16_t  kind;
    int16_t  flags;
    int32_t  handle;
    uint64_t pos;
    char*    path;   /* only for PXE_FD_KIND_FILE, used by fstat() */
} pxe_fd_slot_t;

static pxe_fd_slot_t g_fd_table[PXE_POSIX_MAX_FDS] = {
    [0] = { PXE_FD_KIND_CONSOLE, PXE_FD_FLAG_READ, 0, 0, NULL },
    [1] = { PXE_FD_KIND_CONSOLE, PXE_FD_FLAG_READ | PXE_FD_FLAG_WRITE, 1, 0, NULL },
    [2] = { PXE_FD_KIND_CONSOLE, PXE_FD_FLAG_READ | PXE_FD_FLAG_WRITE, 2, 0, NULL },
};

static volatile int g_fd_lock = 0;

static void fd_lock(void) {
    while (__atomic_exchange_n(&g_fd_lock, 1, __ATOMIC_ACQUIRE) != 0) {
        __asm__ volatile("pause" ::: "memory");
    }
}

static void fd_unlock(void) {
    __atomic_store_n(&g_fd_lock, 0, __ATOMIC_RELEASE);
}

int __pxe_fd_alloc(int kind, int handle, int flags, const char* path) {
    char* copy = NULL;
    if (path) {
        copy = strdup(path);
        if (!copy) {
            errno = ENOMEM;
            return -1;
        }
    }
    fd_lock();
    for (int i = 3; i < PXE_POSIX_MAX_FDS; ++i) {
        if (g_fd_table[i].kind == PXE_FD_KIND_FREE) {
            g_fd_table[i].kind = (int16_t)kind;
            g_fd_table[i].flags = (int16_t)flags;
            g_fd_table[i].handle = handle;
            g_fd_table[i].pos = 0;
            g_fd_table[i].path = copy;
            fd_unlock();
            return i;
        }
    }
    fd_unlock();
    free(copy);
    errno = EMFILE;
    return -1;
}

int __pxe_fd_free(int fd) {
    if (fd < 3 || fd >= PXE_POSIX_MAX_FDS) return -1;
    fd_lock();
    char* path = g_fd_table[fd].path;
    g_fd_table[fd].kind = PXE_FD_KIND_FREE;
    g_fd_table[fd].flags = 0;
    g_fd_table[fd].handle = -1;
    g_fd_table[fd].path = NULL;
    fd_unlock();
    free(path);
    return 0;
}

int __pxe_fd_lookup(int fd, int* kind, int* handle, int* flags) {
    if (fd < 0 || fd >= PXE_POSIX_MAX_FDS) return -1;
    fd_lock();
    int k = g_fd_table[fd].kind;
    int h = g_fd_table[fd].handle;
    int f = g_fd_table[fd].flags;
    fd_unlock();
    if (k == PXE_FD_KIND_FREE) return -1;
    if (kind) *kind = k;
    if (handle) *handle = h;
    if (flags) *flags = f;
    return 0;
}

int __pxe_fd_handle(int fd) {
    int kind, handle;
    if (__pxe_fd_lookup(fd, &kind, &handle, NULL) != 0) {
        if (fd >= 1024) return fd; /* raw waker handle: pass through */
        errno = EBADF;
        return -1;
    }
    return handle;
}

int __pxe_fd_kind(int fd) {
    int kind;
    if (__pxe_fd_lookup(fd, &kind, NULL, NULL) != 0) return -1;
    return kind;
}

int __pxe_fd_flags(int fd) {
    int flags = 0;
    __pxe_fd_lookup(fd, NULL, NULL, &flags);
    return flags;
}

void __pxe_fd_set_flags(int fd, int flags) {
    if (fd < 0 || fd >= PXE_POSIX_MAX_FDS) return;
    fd_lock();
    if (g_fd_table[fd].kind != PXE_FD_KIND_FREE) {
        g_fd_table[fd].flags = (int16_t)(flags & 0xFFFF);
    }
    fd_unlock();
}

static int fd_is_nonblock(int fd) {
    return (__pxe_fd_flags(fd) & PXE_FD_FLAG_NONBLOCK) != 0;
}

/* =========================================================================
 * Console and low-level helpers
 * ========================================================================= */

int __pxe_console_write(const char* data, size_t len) {
    char chunk[192];
    size_t off = 0;
    while (off < len) {
        size_t n = len - off;
        if (n > sizeof(chunk) - 1) n = sizeof(chunk) - 1;
        memcpy(chunk, data + off, n);
        chunk[n] = '\0';
        pxe_debug_log(chunk);
        off += n;
    }
    return (int)len;
}

int __pxe_sleep_ns(uint64_t ns) {
    if (ns == 0) return 0;
    uint64_t us = (ns + 999ULL) / 1000ULL;
    if (us == 0) us = 1;
    pxe_sleep_us(us);
    return 0;
}

int __pxe_time_monotonic(struct timespec* ts) {
    if (!ts) { errno = EFAULT; return -1; }
    uint64_t ns = pxe_get_time_ns();
    ts->tv_sec = (time_t)(ns / 1000000000ULL);
    ts->tv_nsec = (long)(ns % 1000000000ULL);
    return 0;
}

int __pxe_time_realtime(struct timespec* ts) {
    if (!ts) { errno = EFAULT; return -1; }
    int64_t ms = pxe_get_unix_time_ms();
    if (ms < 0) ms = 0;
    ts->tv_sec = (time_t)(ms / 1000);
    ts->tv_nsec = (long)((ms % 1000) * 1000000);
    return 0;
}

/* =========================================================================
 * Process heap
 * ========================================================================= */

void* sbrk(intptr_t incr) {
    void* old;
    if (incr == 0) {
        old = pxe_sbrk(0);
        if (old == (void*)(intptr_t)-1) {
            errno = ENOMEM;
            return (void*)(intptr_t)-1;
        }
        return old;
    }
    old = pxe_sbrk(incr);
    if (old == (void*)(intptr_t)-1) {
        errno = ENOMEM;
        return (void*)(intptr_t)-1;
    }
    return old;
}

/* =========================================================================
 * Process / process environment / stubs
 * ========================================================================= */

void _exit(int status) {
    pxe_exit(status);
    for (;;) __asm__ volatile("pause");
}

/* picolibc's __libc_init_array/__libc_fini_array call these weak hooks;
 * provide strong no-ops so the PXE ELF has no unresolved dynamic symbols
 * (mkpxe rejects even weak undefined references). */
void _init(void) {}
void _fini(void) {}

int getpid(void) {
    return pxe_getpid();
}

unsigned int sleep(unsigned int seconds) {
    while (seconds > 0) {
        uint64_t ns = 1000000000ULL * (seconds > 3600u ? 3600u : seconds);
        pxe_sleep_us(ns / 1000ULL);
        if (seconds > 3600u) seconds -= 3600u;
        else seconds = 0;
    }
    return 0;
}

int usleep(useconds_t usec) {
    if (usec == 0) return 0;
    pxe_sleep_us((uint64_t)usec);
    return 0;
}

int nanosleep(const struct timespec* req, struct timespec* rem) {
    if (!req) { errno = EFAULT; return -1; }
    if (req->tv_sec < 0 || req->tv_nsec < 0 || req->tv_nsec >= 1000000000L) {
        errno = EINVAL;
        return -1;
    }
    uint64_t ns = (uint64_t)req->tv_sec * 1000000000ULL + (uint64_t)req->tv_nsec;
    if (ns > 0) {
        uint64_t us = (ns + 999ULL) / 1000ULL;
        pxe_sleep_us(us);
    }
    if (rem) { rem->tv_sec = 0; rem->tv_nsec = 0; }
    return 0;
}

int clock_nanosleep(clockid_t clock_id, int flags, const struct timespec* req,
                    struct timespec* rem) {
    if (!req) return EFAULT;
    if (req->tv_sec < 0 || req->tv_nsec < 0 || req->tv_nsec >= 1000000000L) return EINVAL;
    if (flags & TIMER_ABSTIME) {
        struct timespec now;
        if (clock_id == CLOCK_REALTIME || clock_id == CLOCK_REALTIME_COARSE ||
            clock_id == CLOCK_REALTIME_ALARM) {
            __pxe_time_realtime(&now);
        } else {
            __pxe_time_monotonic(&now);
        }
        int64_t diff = (int64_t)(req->tv_sec - now.tv_sec) * 1000000000LL +
                       (int64_t)(req->tv_nsec - now.tv_nsec);
        if (diff <= 0) return 0;
        pxe_sleep_us(((uint64_t)diff + 999ULL) / 1000ULL);
        return 0;
    }
    if (clock_id != CLOCK_REALTIME && clock_id != CLOCK_MONOTONIC &&
        clock_id != CLOCK_MONOTONIC_RAW && clock_id != CLOCK_REALTIME_COARSE &&
        clock_id != CLOCK_MONOTONIC_COARSE && clock_id != CLOCK_REALTIME_ALARM &&
        clock_id != CLOCK_BOOTTIME) {
        return EINVAL;
    }
    struct timespec tmp = *req;
    return nanosleep(&tmp, rem) == 0 ? 0 : errno;
}

int clock_gettime(clockid_t clock_id, struct timespec* tp) {
    switch (clock_id) {
    case CLOCK_REALTIME:
    case CLOCK_REALTIME_COARSE:
    case CLOCK_REALTIME_ALARM:
        return __pxe_time_realtime(tp);
    case CLOCK_MONOTONIC:
    case CLOCK_MONOTONIC_RAW:
    case CLOCK_MONOTONIC_COARSE:
    case CLOCK_BOOTTIME:
        return __pxe_time_monotonic(tp);
    default:
        errno = EINVAL;
        return -1;
    }
}

int clock_getres(clockid_t clock_id, struct timespec* res) {
    if (clock_id != CLOCK_REALTIME && clock_id != CLOCK_MONOTONIC &&
        clock_id != CLOCK_MONOTONIC_RAW && clock_id != CLOCK_REALTIME_COARSE &&
        clock_id != CLOCK_MONOTONIC_COARSE && clock_id != CLOCK_REALTIME_ALARM) {
        errno = EINVAL;
        return -1;
    }
    if (res) {
        if (clock_id == CLOCK_REALTIME || clock_id == CLOCK_REALTIME_COARSE ||
            clock_id == CLOCK_REALTIME_ALARM) {
            res->tv_sec = 0;
            res->tv_nsec = 1000000;
        } else {
            res->tv_sec = 0;
            res->tv_nsec = 1;
        }
    }
    return 0;
}

int clock_settime(clockid_t clock_id, const struct timespec* tp) {
    if (clock_id != CLOCK_REALTIME) { errno = EINVAL; return -1; }
    if (!tp) { errno = EFAULT; return -1; }
    int64_t ms = (int64_t)tp->tv_sec * 1000 + (int64_t)(tp->tv_nsec / 1000000);
    int rc = pxe_time_set_unix_ms(ms);
    if (rc < 0) return __pxe_fail_neko(rc, EINVAL), -1;
    return 0;
}

int gettimeofday(struct timeval* tv, void* tz) {
    if (tv) {
        int64_t ms = pxe_get_unix_time_ms();
        if (ms < 0) ms = 0;
        tv->tv_sec = (time_t)(ms / 1000);
        tv->tv_usec = (suseconds_t)((ms % 1000) * 1000);
    }
    if (tz) {
        /* struct timezone: minutes west of UTC plus DST flag */
        int32_t* tzp = (int32_t*)tz;
        int off = pxe_time_get_tz_offset_min();
        tzp[0] = -off;
        tzp[1] = 0;
    }
    return 0;
}

int settimeofday(const struct timeval* tv, const struct timezone* tz) {
    (void)tz;
    if (!tv) { errno = EFAULT; return -1; }
    int64_t ms = (int64_t)tv->tv_sec * 1000 + (int64_t)(tv->tv_usec / 1000);
    int rc = pxe_time_set_unix_ms(ms);
    if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
    return 0;
}

clock_t times(struct tms* buf) {
    uint64_t ticks = pxe_get_ticks();
    if (buf) {
        buf->tms_utime = (clock_t)ticks;
        buf->tms_stime = 0;
        buf->tms_cutime = 0;
        buf->tms_cstime = 0;
    }
    return (clock_t)ticks;
}

int sigprocmask(int how, const sigset_t* set, sigset_t* oldset) {
    (void)how; (void)set;
    if (oldset) memset(oldset, 0, sizeof(*oldset));
    return 0;
}

int getentropy(void* buf, size_t len) {
    if (len > 256 || (!buf && len)) { errno = (len > 256) ? EIO : EFAULT; return -1; }
    if (len == 0) return 0;
    int rc = pxe_getrandom(buf, len);
    if (rc < 0) { __pxe_fail_neko(rc, EIO); return -1; }
    return 0;
}

/* Picolibc's strtold() needs compiler-rt/x87 long-double helpers that are not
 * part of this runtime; libc++ references it from std::stold in string.cpp.
 * A double-precision conversion keeps std::string linkable (64-bit mantissa
 * precision limit is acceptable until compiler-rt builtins are added). */
long double strtold(const char* nptr, char** endptr) {
    return (long double)strtod(nptr, endptr);
}

/* =========================================================================
 * File I/O
 * ========================================================================= */

static int fd_table_pos(int fd, uint64_t* pos) {
    if (fd < 0 || fd >= PXE_POSIX_MAX_FDS) return -1;
    if (g_fd_table[fd].kind == PXE_FD_KIND_FREE) return -1;
    *pos = g_fd_table[fd].pos;
    return 0;
}

static void fd_table_set_pos(int fd, uint64_t pos) {
    if (fd < 0 || fd >= PXE_POSIX_MAX_FDS) return;
    fd_lock();
    if (g_fd_table[fd].kind != PXE_FD_KIND_FREE) g_fd_table[fd].pos = pos;
    fd_unlock();
}

/* Wait for `events` on a raw PXE socket handle (blocking, ignoring POSIX
 * interruptibility because PXE has no signals).  Returns revents or -errno. */
static int sock_wait_events(int handle, int events) {
    for (;;) {
        pxe_pollfd_t pfd;
        pfd.fd = handle;
        pfd.events = (int16_t)(events | PXE_POLLERR | PXE_POLLHUP);
        pfd.revents = 0;
        int rc = pxe_sock_poll_multi(&pfd, 1, -1);
        if (rc < 0) return rc;
        if (pfd.revents) return pfd.revents;
    }
}

int open(const char* path, int flags, ...) {
    if (!path) { errno = EFAULT; return -1; }
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    (void)mode;

    int acc = flags & O_ACCMODE;
    int exists = 0;
    pxe_dirent_t de;
    if (pxe_stat(path, &de) == 0) exists = 1;

    if ((flags & O_CREAT) && (flags & O_EXCL) && exists) {
        errno = EEXIST;
        return -1;
    }

    int kfd = -1;
    if (flags & O_CREAT) {
        if (exists && !(flags & O_TRUNC)) {
            kfd = pxe_open(path);
        } else {
            kfd = pxe_create(path);
        }
    } else if ((flags & O_TRUNC) && exists) {
        kfd = pxe_create(path);
    } else {
        kfd = pxe_open(path);
    }
    if (kfd < 0) {
        __pxe_fail_neko(kfd, ENOENT);
        return -1;
    }

    int tflags = 0;
    if (acc == O_RDONLY) tflags |= PXE_FD_FLAG_READ;
    else if (acc == O_WRONLY) tflags |= PXE_FD_FLAG_WRITE;
    else tflags |= PXE_FD_FLAG_READ | PXE_FD_FLAG_WRITE;
    if (flags & O_NONBLOCK) tflags |= PXE_FD_FLAG_NONBLOCK;
    if (flags & O_APPEND) tflags |= PXE_FD_FLAG_APPEND;

    int fd = __pxe_fd_alloc(PXE_FD_KIND_FILE, kfd, tflags, path);
    if (fd < 0) {
        pxe_close(kfd);
        errno = EMFILE;
        return -1;
    }
    if (flags & O_APPEND) {
        if (pxe_stat(path, &de) == 0) fd_table_set_pos(fd, de.size);
    } else if (flags & O_TRUNC) {
        fd_table_set_pos(fd, 0);
    }
    return fd;
}

int close(int fd) {
    int kind, handle;
    if (__pxe_fd_lookup(fd, &kind, &handle, NULL) != 0) {
        errno = EBADF;
        return -1;
    }
    if (kind == PXE_FD_KIND_CONSOLE) return 0; /* fd 0..2 are process consoles */
    int rc = 0;
    if (kind == PXE_FD_KIND_FILE) {
        rc = pxe_close(handle);
    } else if (kind == PXE_FD_KIND_SOCKET) {
        rc = pxe_sock_close(handle);
    } else if (kind == PXE_FD_KIND_WAKER) {
        rc = pxe_sock_waker_close(handle);
    } else {
        errno = EBADF;
        return -1;
    }
    __pxe_fd_free(fd);
    if (rc < 0 && rc != -2) { /* -ENOENT on an already-closed peer is harmless */
        __pxe_fail_neko(rc, EBADF);
        return -1;
    }
    return 0;
}

ssize_t read(int fd, void* buf, size_t count) {
    int kind, handle, flags;
    if (!buf && count) { errno = EFAULT; return -1; }
    if (__pxe_fd_lookup(fd, &kind, &handle, &flags) != 0) {
        errno = EBADF;
        return -1;
    }
    if (count == 0) return 0;
    if (kind == PXE_FD_KIND_CONSOLE) {
        if (fd == 0) return 0; /* no console input in the PXE bring-up */
        errno = EBADF;
        return -1;
    }
    if (kind == PXE_FD_KIND_FILE) {
        if (!(flags & PXE_FD_FLAG_READ)) { errno = EBADF; return -1; }
        uint64_t pos = 0;
        fd_table_pos(fd, &pos);
        int rc = pxe_read(handle, buf, count);
        if (rc < 0) { __pxe_fail_neko(rc, EIO); return -1; }
        fd_table_set_pos(fd, pos + (uint64_t)rc);
        return rc;
    }
    if (kind == PXE_FD_KIND_SOCKET) {
        int nonblock = (flags & PXE_FD_FLAG_NONBLOCK) != 0;
        for (;;) {
            int rc = pxe_sock_recv(handle, buf, count);
            if (rc >= 0) return rc;
            if (rc == -11) {
                if (nonblock) { errno = EAGAIN; return -1; }
                int ev = sock_wait_events(handle, PXE_POLLIN);
                if (ev < 0) { __pxe_fail_neko(ev, EIO); return -1; }
                if (ev & PXE_POLLERR) {
                    int err = 0;
                    (void)pxe_sock_get_error(handle, &err);
                    errno = err ? __pxe_errno_from_neko(err, ECONNRESET) : ECONNRESET;
                    return -1;
                }
                continue;
            }
            __pxe_fail_neko(rc, EIO);
            return -1;
        }
    }
    if (kind == PXE_FD_KIND_WAKER) {
        if (count < sizeof(uint64_t)) { errno = EINVAL; return -1; }
        int nonblock = (flags & PXE_FD_FLAG_NONBLOCK) != 0;
        for (;;) {
            uint64_t val = 0;
            int rc = pxe_sock_waker_read(handle, &val);
            if (rc == 0) {
                memcpy(buf, &val, sizeof(val));
                return (ssize_t)sizeof(val);
            }
            if (rc == -11) {
                if (nonblock) { errno = EAGAIN; return -1; }
                int ev = sock_wait_events(handle, PXE_POLLIN);
                if (ev < 0) { __pxe_fail_neko(ev, EIO); return -1; }
                continue;
            }
            __pxe_fail_neko(rc, EIO);
            return -1;
        }
    }
    errno = EBADF;
    return -1;
}

ssize_t write(int fd, const void* buf, size_t count) {
    int kind, handle, flags;
    if (!buf && count) { errno = EFAULT; return -1; }
    if (__pxe_fd_lookup(fd, &kind, &handle, &flags) != 0) {
        errno = EBADF;
        return -1;
    }
    if (count == 0) return 0;
    if (kind == PXE_FD_KIND_CONSOLE) {
        if (fd == 1 || fd == 2) return __pxe_console_write((const char*)buf, count);
        errno = EBADF;
        return -1;
    }
    if (kind == PXE_FD_KIND_FILE) {
        if (!(flags & PXE_FD_FLAG_WRITE)) { errno = EBADF; return -1; }
        uint64_t pos = 0;
        fd_table_pos(fd, &pos);
        if (flags & PXE_FD_FLAG_APPEND) {
            /* PXE streams have no append mode; seek to the tracked end. */
            if (pxe_seek(handle, pos) < 0) { __pxe_fail_neko(-1, EIO); return -1; }
        }
        int rc = pxe_write(handle, buf, count);
        if (rc < 0) { __pxe_fail_neko(rc, EIO); return -1; }
        fd_table_set_pos(fd, pos + (uint64_t)rc);
        return rc;
    }
    if (kind == PXE_FD_KIND_SOCKET) {
        int nonblock = (flags & PXE_FD_FLAG_NONBLOCK) != 0;
        for (;;) {
            int rc = pxe_sock_send(handle, buf, count);
            if (rc >= 0) return rc;
            if (rc == -11) {
                if (nonblock) { errno = EAGAIN; return -1; }
                int ev = sock_wait_events(handle, PXE_POLLOUT);
                if (ev < 0) { __pxe_fail_neko(ev, EIO); return -1; }
                if (ev & (PXE_POLLERR | PXE_POLLHUP)) {
                    errno = EPIPE;
                    return -1;
                }
                continue;
            }
            __pxe_fail_neko(rc, EIO);
            return -1;
        }
    }
    if (kind == PXE_FD_KIND_WAKER) {
        if (count < sizeof(uint64_t)) { errno = EINVAL; return -1; }
        uint64_t val = 1;
        memcpy(&val, buf, sizeof(val));
        int rc = pxe_sock_waker_write(handle, val);
        if (rc < 0) { __pxe_fail_neko(rc, EIO); return -1; }
        return count;
    }
    errno = EBADF;
    return -1;
}

off_t lseek(int fd, off_t offset, int whence) {
    int kind, handle;
    if (__pxe_fd_lookup(fd, &kind, &handle, NULL) != 0) { errno = EBADF; return (off_t)-1; }
    if (kind != PXE_FD_KIND_FILE) { errno = ESPIPE; return (off_t)-1; }
    uint64_t pos = 0;
    fd_table_pos(fd, &pos);
    int64_t base;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = (int64_t)pos;
    else if (whence == SEEK_END) {
        pxe_dirent_t de;
        base = -1;
        if (fd >= 0 && fd < PXE_POSIX_MAX_FDS && g_fd_table[fd].path &&
            pxe_stat(g_fd_table[fd].path, &de) == 0) {
            base = (int64_t)de.size;
        }
        if (base < 0) { errno = EINVAL; return (off_t)-1; }
    } else {
        errno = EINVAL;
        return (off_t)-1;
    }
    int64_t npos = base + (int64_t)offset;
    if (npos < 0) { errno = EINVAL; return (off_t)-1; }
    if (pxe_seek(handle, (uint64_t)npos) < 0) { errno = EIO; return (off_t)-1; }
    fd_table_set_pos(fd, (uint64_t)npos);
    return (off_t)npos;
}

static void fill_stat_common(struct stat* st, mode_t mode, uint64_t size) {
    memset(st, 0, sizeof(*st));
    st->st_mode = mode;
    st->st_nlink = 1;
    st->st_size = (off_t)size;
    st->st_blksize = 512;
    st->st_ino = 1;
    struct timespec now;
    if (__pxe_time_realtime(&now) == 0) {
        st->st_atim = now;
        st->st_mtim = now;
        st->st_ctim = now;
    }
}

int stat(const char* path, struct stat* st) {
    if (!path || !st) { errno = EFAULT; return -1; }
    pxe_dirent_t de;
    memset(&de, 0, sizeof(de));
    if (pxe_stat(path, &de) != 0) { errno = ENOENT; return -1; }
    fill_stat_common(st, de.is_dir ? (S_IFDIR | 0755) : (S_IFREG | 0644), de.size);
    return 0;
}

int lstat(const char* path, struct stat* st) {
    return stat(path, st);
}

int fstat(int fd, struct stat* st) {
    if (!st) { errno = EFAULT; return -1; }
    int kind, handle;
    if (__pxe_fd_lookup(fd, &kind, &handle, NULL) != 0) { errno = EBADF; return -1; }
    if (kind == PXE_FD_KIND_CONSOLE) {
        fill_stat_common(st, S_IFCHR | 0666, 0);
        return 0;
    }
    if (kind == PXE_FD_KIND_SOCKET || kind == PXE_FD_KIND_WAKER) {
        fill_stat_common(st, S_IFSOCK | 0777, 0);
        return 0;
    }
    if (kind == PXE_FD_KIND_FILE) {
        pxe_dirent_t de;
        memset(&de, 0, sizeof(de));
        char* path = (fd >= 0 && fd < PXE_POSIX_MAX_FDS) ? g_fd_table[fd].path : NULL;
        int ok = (path && pxe_stat(path, &de) == 0);
        fill_stat_common(st, (ok && de.is_dir) ? (S_IFDIR | 0755) : (S_IFREG | 0644),
                         ok ? de.size : 0);
        return 0;
    }
    errno = EBADF;
    return -1;
}

int isatty(int fd) {
    int kind;
    if (__pxe_fd_lookup(fd, &kind, NULL, NULL) == 0 && kind == PXE_FD_KIND_CONSOLE) return 1;
    errno = ENOTTY;
    return 0;
}

int unlink(const char* path) {
    if (!path) { errno = EFAULT; return -1; }
    if (pxe_unlink(path) != 0) { errno = ENOENT; return -1; }
    return 0;
}

int rmdir(const char* path) {
    (void)path;
    errno = ENOSYS;
    return -1;
}

int mkdir(const char* path, mode_t mode) {
    (void)mode;
    if (!path) { errno = EFAULT; return -1; }
    if (pxe_mkdir(path) != 0) { errno = EEXIST; return -1; }
    return 0;
}

int rename(const char* oldpath, const char* newpath) {
    if (!oldpath || !newpath) { errno = EFAULT; return -1; }
    if (pxe_rename(oldpath, newpath) != 0) { errno = ENOENT; return -1; }
    return 0;
}

int access(const char* path, int mode) {
    (void)mode;
    if (!path) { errno = EFAULT; return -1; }
    pxe_dirent_t de;
    if (pxe_stat(path, &de) != 0) { errno = ENOENT; return -1; }
    return 0;
}

int truncate(const char* path, off_t length) {
    (void)path; (void)length;
    errno = ENOSYS;
    return -1;
}

int ftruncate(int fd, off_t length) {
    (void)fd; (void)length;
    errno = ENOSYS;
    return -1;
}

int fsync(int fd) {
    int kind;
    if (__pxe_fd_lookup(fd, &kind, NULL, NULL) != 0) { errno = EBADF; return -1; }
    return 0; /* PXE streams are unbuffered kernel-side */
}

int dup(int fd) { (void)fd; errno = ENOSYS; return -1; }
int dup2(int oldfd, int newfd) { (void)oldfd; (void)newfd; errno = ENOSYS; return -1; }
int pipe(int fds[2]) { (void)fds; errno = ENOSYS; return -1; }

int chdir(const char* path) { (void)path; errno = ENOSYS; return -1; }
char* getcwd(char* buf, size_t size) {
    if (!buf || size == 0) { errno = EINVAL; return NULL; }
    const char* cwd = "C:\\";
    if (strlen(cwd) + 1 > size) { errno = ERANGE; return NULL; }
    strcpy(buf, cwd);
    return buf;
}

/* =========================================================================
 * fcntl / ioctl (non-blocking sockets, FIONREAD, ...)
 * ========================================================================= */

int fcntl(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    int arg = va_arg(ap, int);
    va_end(ap);

    int kind, handle, flags;
    if (__pxe_fd_lookup(fd, &kind, &handle, &flags) != 0) { errno = EBADF; return -1; }

    switch (cmd) {
    case F_GETFL: {
        int acc = 0;
        int has_r = (flags & PXE_FD_FLAG_READ) != 0;
        int has_w = (flags & PXE_FD_FLAG_WRITE) != 0;
        if (has_r && has_w) acc = O_RDWR;
        else if (has_w) acc = O_WRONLY;
        else acc = O_RDONLY;
        if (flags & PXE_FD_FLAG_NONBLOCK) acc |= O_NONBLOCK;
        if (flags & PXE_FD_FLAG_APPEND) acc |= O_APPEND;
        return acc;
    }
    case F_SETFL:
        if (arg & O_NONBLOCK) flags |= PXE_FD_FLAG_NONBLOCK;
        else flags &= ~PXE_FD_FLAG_NONBLOCK;
        if (arg & O_APPEND) flags |= PXE_FD_FLAG_APPEND;
        else flags &= ~PXE_FD_FLAG_APPEND;
        __pxe_fd_set_flags(fd, flags);
        return 0;
    case F_GETFD:
        return 0;
    case F_SETFD:
        return 0;
    case F_DUPFD:
    case F_DUPFD_CLOEXEC:
        errno = ENOSYS;
        return -1;
    default:
        errno = EINVAL;
        return -1;
    }
}

int ioctl(int fd, unsigned long request, ...) {
    va_list ap;
    va_start(ap, request);
    void* arg = va_arg(ap, void*);
    va_end(ap);

    int kind, handle, flags;
    if (__pxe_fd_lookup(fd, &kind, &handle, &flags) != 0) { errno = EBADF; return -1; }

    if (request == FIONBIO) {
        if (!arg) { errno = EFAULT; return -1; }
        int on = *(int*)arg;
        if (on) flags |= PXE_FD_FLAG_NONBLOCK;
        else flags &= ~PXE_FD_FLAG_NONBLOCK;
        __pxe_fd_set_flags(fd, flags);
        return 0;
    }
    if (request == FIONREAD) {
        if (!arg) { errno = EFAULT; return -1; }
        int n = 0;
        if (kind == PXE_FD_KIND_SOCKET) {
            int ev = pxe_sock_poll(handle, PXE_POLLIN, 0);
            if (ev < 0) { __pxe_fail_neko(ev, EIO); return -1; }
            n = (ev & PXE_POLLIN) ? 1 : 0;
        } else if (kind == PXE_FD_KIND_FILE) {
            pxe_dirent_t de;
            char* path = (fd >= 0 && fd < PXE_POSIX_MAX_FDS) ? g_fd_table[fd].path : NULL;
            uint64_t pos = 0;
            fd_table_pos(fd, &pos);
            if (path && pxe_stat(path, &de) == 0 && de.size > pos) {
                uint64_t rem = de.size - pos;
                n = rem > (uint64_t)INT_MAX ? INT_MAX : (int)rem;
            }
        }
        *(int*)arg = n;
        return 0;
    }
    errno = ENOTTY;
    return -1;
}

/* =========================================================================
 * Anonymous memory mappings (PXE VM_MAP / VM_UNMAP / VM_PROTECT)
 * ========================================================================= */

static uint32_t prot_to_pxe(int prot) {
    uint32_t p = 0;
    if (prot & PROT_READ) p |= PXE_PROT_READ;
    if (prot & PROT_WRITE) p |= PXE_PROT_WRITE;
    if (prot & PROT_EXEC) p |= PXE_PROT_EXEC;
    return p;
}

void* mmap(void* addr, size_t length, int prot, int flags, int fd, off_t offset) {
    if (length == 0) { errno = EINVAL; return MAP_FAILED; }
    if (!(flags & MAP_ANONYMOUS)) { errno = EOPNOTSUPP; return MAP_FAILED; }
    if (fd != -1 && !(flags & MAP_ANONYMOUS)) { errno = EBADF; return MAP_FAILED; }
    if (offset != 0) { errno = EINVAL; return MAP_FAILED; }
    if (flags & MAP_SHARED) { errno = EOPNOTSUPP; return MAP_FAILED; }
    void* out = NULL;
    int rc = pxe_vm_map_ex((flags & MAP_FIXED) ? addr : NULL, length,
                           prot_to_pxe(prot), &out);
    if (rc < 0) {
        errno = __pxe_errno_from_neko(rc, ENOMEM);
        return MAP_FAILED;
    }
    return out;
}

int munmap(void* addr, size_t length) {
    if (!addr || length == 0) { errno = EINVAL; return -1; }
    int rc = pxe_vm_unmap(addr, length);
    if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
    return 0;
}

int mprotect(void* addr, size_t length, int prot) {
    if (!addr || length == 0) { errno = EINVAL; return -1; }
    int rc = pxe_vm_protect(addr, length, prot_to_pxe(prot));
    if (rc < 0) { __pxe_fail_neko(rc, EINVAL); return -1; }
    return 0;
}

int msync(void* addr, size_t length, int flags) {
    (void)addr; (void)length; (void)flags;
    return 0;
}

int posix_madvise(void* addr, size_t length, int advice) {
    (void)addr; (void)length; (void)advice;
    return 0;
}
