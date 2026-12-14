#ifndef _BROWSER_COMPAT_SYS_SOCKET_H
#define _BROWSER_COMPAT_SYS_SOCKET_H
/* Intentionally minimal: Mbed TLS probes this header with __has_include() to
 * decide whether a platform inet_pton() is available. Providing the header
 * without AF_INET6 selects its portable software implementation. */
#endif
