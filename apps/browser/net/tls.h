#ifndef BROWSER_NET_TLS_H
#define BROWSER_NET_TLS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * TLS client wrapper around Mbed TLS 3.6.8 (Apache-2.0).
 * Trust store: <drive>:\system\CAROOTS.PEM (PEM bundle, loaded through
 * pxe_fs_* syscalls, never stdio file I/O). Uses SNI, ALPN "http/1.1",
 * hostname verification, TLS 1.2 + TLS 1.3, RTC UTC time for validity checks
 * and pxe_getrandom() for all randomness.
 */

typedef struct bnet_tls bnet_tls_t;

/* bnet_tls_error_t.code values */
#define BNET_TLS_OK              0
#define BNET_TLS_ERR_CONFIG     (-1)
#define BNET_TLS_ERR_HANDSHAKE  (-2)
#define BNET_TLS_ERR_CERT       (-3)
#define BNET_TLS_ERR_IO         (-4)
#define BNET_TLS_ERR_TIMEOUT    (-5)
#define BNET_TLS_ERR_ABORTED    (-6)
#define BNET_TLS_ERR_NO_ROOTS   (-7)
#define BNET_TLS_ERR_NOMEM      (-8)

/* Flags for bnet_tls_wrap()/bnet_tls_connect() */
#define BNET_TLS_ALLOW_INVALID_CERT 0x1u /* proceed despite bad cert (warning page) */

typedef struct {
    int      code;              /* BNET_TLS_* */
    uint32_t verify_flags;      /* mbedtls_x509_crt_verify flags (0 = trusted) */
    int      cert_warning;      /* 1 if cert checks failed but flag allowed it */
    char     message[160];      /* human readable (no %f needed) */
    char     subject[128];      /* peer certificate subject */
    char     issuer[128];       /* peer certificate issuer */
    char     not_before[24];    /* YYYY-MM-DD HH:MM:SS UTC */
    char     not_after[24];
    char     protocol[16];      /* negotiated version, e.g. "TLSv1.3" */
    char     cipher[64];        /* negotiated cipher suite name */
} bnet_tls_error_t;

/* Loads CA roots and initialises Mbed TLS platform hooks (idempotent, thread-safe).
 * Returns BNET_TLS_OK, or negative on failure (still retries on next call). */
int  bnet_tls_global_init(void);
void bnet_tls_global_deinit(void);
int  bnet_tls_reload_roots(void);
int  bnet_tls_has_roots(void);
size_t bnet_tls_root_count(void);
const char* bnet_tls_ca_path(void); /* last path tried/loaded */

/* TLS over an already-connected TCP socket. Takes ownership of fd on success
 * AND on failure (fd is closed either way). hostname is used for SNI and
 * certificate hostname verification. timeout_ms covers the handshake
 * (<= 0 => BNET_DEFAULT_TIMEOUT_MS). */
bnet_tls_t* bnet_tls_wrap(int fd, const char* hostname, int timeout_ms,
                          unsigned flags, bnet_tls_error_t* err);
/* Convenience: connects TCP to host:port (kernel DNS) then performs TLS.
 * timeout_ms covers DNS/connect/handshake. */
bnet_tls_t* bnet_tls_connect(const char* host, uint16_t port, int timeout_ms,
                             unsigned flags, bnet_tls_error_t* err);
/* Writes all len bytes. timeout_ms <= 0 => 30000. Returns len on success,
 * or negative BNET_TLS_ERR_*. */
int  bnet_tls_write(bnet_tls_t* tls, const void* data, size_t len, int timeout_ms);
/* Reads up to len bytes. Returns >0 bytes, 0 on clean EOF, negative
 * BNET_TLS_ERR_* on error/timeout. timeout_ms <= 0 => 30000. */
int  bnet_tls_read(bnet_tls_t* tls, void* buf, size_t len, int timeout_ms);
int  bnet_tls_pending(const bnet_tls_t* tls);
int  bnet_tls_shutdown(bnet_tls_t* tls);
void bnet_tls_close(bnet_tls_t* tls);
int  bnet_tls_fd(const bnet_tls_t* tls);
void bnet_tls_set_cancel(bnet_tls_t* tls, int (*is_canceled)(void*), void* user);
void bnet_tls_get_info(const bnet_tls_t* tls, char* protocol, size_t protocol_cap,
                       char* cipher, size_t cipher_cap);

#ifdef __cplusplus
}
#endif

#endif
