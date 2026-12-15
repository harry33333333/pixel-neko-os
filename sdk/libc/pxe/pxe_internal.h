/*
 * Pixel Neko OS POSIX runtime - internal interfaces shared by picolibc glue
 * (pxe_posix.c), the BSD socket layer (sdk/libpxe/bsdsock.c) and pthread
 * (sdk/libpxe/pthread.c).
 */
#ifndef _PXE_POSIX_INTERNAL_H
#define _PXE_POSIX_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* POSIX file descriptors are allocated from a private table.  Kernel socket
 * handles (1..256) and waker handles (>=1024) never collide with table fds
 * because table fds are always < 1024. */
#define PXE_POSIX_MAX_FDS 1024

enum {
    PXE_FD_KIND_FREE   = 0,
    PXE_FD_KIND_CONSOLE = 1, /* fd 0,1,2 */
    PXE_FD_KIND_FILE   = 2,  /* pxe_open()/pxe_create() stream */
    PXE_FD_KIND_SOCKET = 3,  /* pxe_sock_open() handle */
    PXE_FD_KIND_WAKER  = 4,  /* pxe_sock_waker_open() handle */
    PXE_FD_KIND_OTHER  = 5
};

/* Open-file flags stored in the table (values are the POSIX O_* bits that we
 * need; see <fcntl.h> from picolibc for O_RDONLY/O_WRONLY/O_RDWR/...). */
#define PXE_FD_FLAG_NONBLOCK 0x0001
#define PXE_FD_FLAG_APPEND   0x0002
#define PXE_FD_FLAG_READ     0x0004
#define PXE_FD_FLAG_WRITE    0x0008
#define PXE_FD_FLAG_DGRAM    0x0010 /* socket was created with SOCK_DGRAM */

/* Allocate a table slot.  Returns the POSIX fd or -1 (errno = EMFILE). */
int __pxe_fd_alloc(int kind, int handle, int flags, const char* path);
/* Release a table slot without touching the kernel object. */
int __pxe_fd_free(int fd);
/* Look up a table entry.  Returns 0 on success. */
int __pxe_fd_lookup(int fd, int* kind, int* handle, int* flags);
/* Translate a POSIX fd to its kernel handle.  fd < 0, or a waker handle that
 * was not registered, returns -1 with errno = EBADF. */
int __pxe_fd_handle(int fd);
int __pxe_fd_kind(int fd);
int __pxe_fd_flags(int fd);
void __pxe_fd_set_flags(int fd, int flags);

/* Map a negative NEKO errno (e.g. -11) to the positive POSIX errno value.
 * Generic failures (-1) map to fallback. */
int __pxe_errno_from_neko(int rc, int fallback);
/* Set errno from a negative NEKO errno and return -1. */
int __pxe_fail_neko(int rc, int fallback);

/* Shared helpers implemented in pxe_posix.c. */
int __pxe_time_realtime(struct timespec* ts);
int __pxe_time_monotonic(struct timespec* ts);
int __pxe_console_write(const char* data, size_t len);
/* Sleep for a relative number of nanoseconds (used by poll/select/timeouts). */
int __pxe_sleep_ns(uint64_t ns);

#ifdef __cplusplus
}
#endif

#endif /* _PXE_POSIX_INTERNAL_H */
