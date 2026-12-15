#ifndef NEKO_BROWSER_CURL_CONFIG_H
#define NEKO_BROWSER_CURL_CONFIG_H

/*
 * Hand-maintained libcurl 8.24.0 configuration for Neko Browse v3.
 *
 * This header replaces curl's configure/CMake output. It is used for both the
 * host verification build (MSYS2/Linux, Mbed TLS + nghttp2 + Brotli + miniz
 * zlib wrapper) and the freestanding PXE Ring 3 build, so it only assumes the
 * POSIX subset that the PXE runtime (picolibc + bsdsock) provides:
 *
 *   - BSD sockets: socket/connect/send/recv/close/shutdown, fcntl O_NONBLOCK,
 *     poll(), select() and getaddrinfo()/freeaddrinfo() (IPv4 only)
 *   - gettimeofday() and time() (curl timers use gettimeofday; the PXE libc
 *     headers do not expose CLOCK_MONOTONIC even though clock_gettime exists)
 *   - pthread mutexes (curl's global-init/option locks; the multi handle
 *     itself is only ever touched by the transport network thread)
 *
 * Deliberately NOT defined: USE_IPV6, HAVE_GETSOCKNAME, HAVE_GETPEERNAME
 * (PXE bsdsock has no local/peer address), HAVE_GETIFADDRS, HAVE_FORK,
 * HAVE_ALARM/HAVE_SIGNAL (no signal-based timeouts or SIGPIPE handling; the
 * kernel never raises SIGPIPE for sockets), HAVE_SOCKETPAIR (no socketpair in
 * PXE: transport_curl provides the cross-thread waker), USE_THREADS (no
 * threaded resolver / thread pool: resolver is the synchronous getaddrinfo).
 */

/* ---------------------------------------------------------------------- */
/* Protocols / features                                                   */
/* ---------------------------------------------------------------------- */
#define CURL_DISABLE_ALTSVC 1
#define CURL_DISABLE_AWS 1
#define CURL_DISABLE_BEARER_AUTH 1
#define CURL_DISABLE_BINDLOCAL 1
#define CURL_DISABLE_COOKIES 1
#define CURL_DISABLE_DICT 1
#define CURL_DISABLE_DOH 1
#define CURL_DISABLE_FILE 1
#define CURL_DISABLE_FORM_API 1
#define CURL_DISABLE_FTP 1
#define CURL_DISABLE_GETOPTIONS 1
#define CURL_DISABLE_GOPHER 1
#define CURL_DISABLE_HEADERS_API 1
#define CURL_DISABLE_HSTS 1
#define CURL_DISABLE_HTTPSIG 1
#define CURL_DISABLE_IMAP 1
#define CURL_DISABLE_IPFS 1
#define CURL_DISABLE_KERBEROS_AUTH 1
#define CURL_DISABLE_LDAP 1
#define CURL_DISABLE_LDAPS 1
#define CURL_DISABLE_LIBCURL_OPTION 1
#define CURL_DISABLE_MIME 1
#define CURL_DISABLE_MQTT 1
#define CURL_DISABLE_NEGOTIATE_AUTH 1
#define CURL_DISABLE_NETRC 1
#define CURL_DISABLE_POP3 1
#define CURL_DISABLE_RTSP 1
#define CURL_DISABLE_SMTP 1
#define CURL_DISABLE_SOCKETPAIR 1
#define CURL_DISABLE_TELNET 1
#define CURL_DISABLE_TFTP 1
#define CURL_DISABLE_WEBSOCKETS 1

/* Proxy support (HTTP CONNECT + SOCKS5/SOCKS5h) stays enabled; HTTP auth and
 * digest stay enabled so curl can answer proxy 407 challenges itself. */

/* ---------------------------------------------------------------------- */
/* TLS backend, HTTP/2, content decoders                                  */
/* ---------------------------------------------------------------------- */
#define USE_MBEDTLS 1
#define USE_NGHTTP2 1
#define HAVE_NGHTTP2_NGHTTP2_H 1
#define HAVE_BROTLI 1
#define HAVE_BROTLI_DECODE_H 1
/* gzip/deflate via the miniz-backed zlib subset in
 * third_party/curl/pxe_include/zlib.h (not real zlib). */
#define CURL_HAVE_ZLIB 1

/* ---------------------------------------------------------------------- */
/* Platform / ABI                                                         */
/* ---------------------------------------------------------------------- */
#define STDC_HEADERS 1
#define SIZEOF_INT 4
#define SIZEOF_LONG 8
#define SIZEOF_OFF_T 8
#define SIZEOF_SIZE_T 8
#define SIZEOF_TIME_T 8
#define SIZEOF_CURL_OFF_T 8
#define SIZEOF_CURL_SOCKET_T 4
#define CURL_OS "x86_64-pc-neko"

#define PACKAGE_NAME "curl"
#define PACKAGE_TARNAME "curl"
#define PACKAGE_VERSION "8.24.0"
#define PACKAGE_STRING "curl 8.24.0"
#define PACKAGE_URL "https://curl.se/"
#define PACKAGE_BUGREPORT "https://github.com/curl/curl/issues"
#define VERSION "8.24.0"

/* ---------------------------------------------------------------------- */
/* Headers provided by the PXE POSIX runtime (picolibc + bsdsock)         */
/* ---------------------------------------------------------------------- */
#define HAVE_ARPA_INET_H 1
#define HAVE_NETDB_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_STDBOOL_H 1
#define HAVE_BOOL_T 1
#define HAVE_STDINT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_STRINGS_H 1
#define HAVE_UNISTD_H 1
#define HAVE_FCNTL_H 1
#define HAVE_POLL_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_STRUCT_TIMEVAL 1
#define HAVE_SA_FAMILY_T 1

/* ---------------------------------------------------------------------- */
/* Library functions                                                      */
/* ---------------------------------------------------------------------- */
#define HAVE_SOCKET 1
#define HAVE_SEND 1
#define HAVE_RECV 1
#define HAVE_GETADDRINFO 1
#define HAVE_FREEADDRINFO 1
/* Both the PXE bsdsock getaddrinfo (heap-allocated addrinfo nodes) and the
 * host libc resolver are thread-safe; without this curl's IPv4 host resolution
 * path falls back to gethostbyname() (not provided by PXE bsdsock). */
#define HAVE_GETADDRINFO_THREADSAFE 1
#define HAVE_FCNTL 1
#define HAVE_FCNTL_O_NONBLOCK 1
#define HAVE_POLL 1
#define HAVE_GETTIMEOFDAY 1
/* HAVE_CLOCK_GETTIME_MONOTONIC is deliberately NOT defined: picolibc 1.8.10
 * only exposes CLOCK_MONOTONIC when _POSIX_MONOTONIC_CLOCK is defined (the
 * PXE runtime implements clock_gettime(CLOCK_MONOTONIC) but its libc headers
 * do not define the macro; sdk/libc/pxe/pxe_posix.c uses its own fallback). 
 * curl then uses gettimeofday() (provided by libpxec), which is sufficient
 * for curl's internal timers. */
#define HAVE_STRCASECMP 1
#define HAVE_STRNCASECMP 1
#define HAVE_THREADS_POSIX 1

/* SSL session reuse: curl's mbedtls backend requires CTR_DRBG+entropy for
 * its process-wide RNG and uses mbedtls session save/load (curl's SSL session
 * cache) for both TLS 1.2 sessions and TLS 1.3 tickets; the matching macros
 * (MBEDTLS_CTR_DRBG_C, MBEDTLS_ENTROPY_C, MBEDTLS_SSL_SESSION_TICKETS) live in
 * the Mbed TLS configuration. See README_curl_build.md. */

#endif /* NEKO_BROWSER_CURL_CONFIG_H */
