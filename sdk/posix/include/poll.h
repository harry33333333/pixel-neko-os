#ifndef _PXE_POLL_H
#define _PXE_POLL_H

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned long nfds_t;

struct pollfd {
    int   fd;      /* POSIX fd, or a raw PXE waker handle (>= 1024) */
    short events;
    short revents;
};

/* Event masks match the PXE socket poll ABI. */
#define POLLIN   0x0001
#define POLLPRI  0x0002
#define POLLOUT  0x0004
#define POLLERR  0x0008
#define POLLHUP  0x0010
#define POLLNVAL 0x0020
#define POLLRDNORM POLLIN
#define POLLWRNORM POLLOUT

/* timeout: <0 infinite, 0 non-blocking, >0 milliseconds.
 * Accepts POSIX fds created by socket()/open() and raw PXE waker handles. */
int poll(struct pollfd* fds, nfds_t nfds, int timeout);

#ifdef __cplusplus
}
#endif

#endif /* _PXE_POLL_H */
