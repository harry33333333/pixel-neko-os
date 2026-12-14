#ifndef BROWSER_NET_NETUTIL_H
#define BROWSER_NET_NETUTIL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint64_t bnet_now_ms(void);
uint64_t bnet_deadline_after(int timeout_ms);

/* Waits until fd is ready for events, errored/hung up, deadline expires or
 * canceled(user) returns nonzero.
 * Returns 1 = ready/error (caller should retry the operation and inspect it),
 *         0 = timeout, -1 = canceled, -2 = poll syscall error. */
int bnet_poll_wait(int fd, int events, uint64_t deadline_ms,
                   int (*canceled)(void*), void* cancel_user);

/* Returns 1 if the cancellation hook fired, 0 otherwise. */
int bnet_is_canceled(int (*canceled)(void*), void* cancel_user);
void bnet_copy_error(char* dst, size_t cap, const char* text);

/* Plain TCP write/read with deadline + cancellation.
 * Write_all returns 0 on success, -1 timeout, -2 canceled, -3 I/O error.
 * Read_some returns >0 bytes, 0 on EOF, -1 timeout, -2 canceled, -3 I/O error.
 * Read_exact returns 0 on success or negative as above. */
int bnet_fd_write_all(int fd, const void* data, size_t len, uint64_t deadline_ms,
                      int (*canceled)(void*), void* cancel_user);
int bnet_fd_read_some(int fd, void* buf, size_t cap, uint64_t deadline_ms,
                      int (*canceled)(void*), void* cancel_user);
int bnet_fd_read_exact(int fd, void* buf, size_t len, uint64_t deadline_ms,
                       int (*canceled)(void*), void* cancel_user);

/* Opens a TCP socket and asynchronously connects to host:port (IPv4 literal or
 * kernel DNS via pxe_net_resolve). Returns fd >= 0 or negative BNET_ERR_*. */
int bnet_tcp_connect(const char* host, uint16_t port, uint64_t deadline_ms,
                     int (*canceled)(void*), void* cancel_user,
                     char* err, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif
