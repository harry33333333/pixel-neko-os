/*
 * Mbed TLS 3.6.8 client integration (Apache-2.0) for Neko Browse.
 *
 * - Custom Mbed TLS config: compat/browser_mbedtls_config.h
 * - RNG: pxe_getrandom() via mbedtls_ssl_conf_rng() and PSA external RNG hook
 * - Time: CMOS RTC UTC through compat time() + mbedtls_platform_set_time()
 * - Trust store: <drive>:\system\CAROOTS.PEM (system_drive, then cdrom_drive)
 * - Transport: pxe_sock_* non-blocking BIO callbacks with poll/sleep waits
 */
#include "tls.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pxe/sys.h>
#include <pxe/thread.h>

#include <mbedtls/error.h>
#include <mbedtls/platform.h>
#include <mbedtls/platform_time.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include "browser_net.h"
#include "netutil.h"
#include "sysutil.h"

struct bnet_tls {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config  conf;
    int      fd;
    int      closed;
    int      handshake_done;
    int      eof;
    int      io_err;
    int      cert_warning;
    uint32_t verify_flags;
    int (*is_canceled)(void*);
    void*    cancel_user;
    char     hostname[256];
};

static pxe_mutex_t g_tls_lock = PXE_MUTEX_INIT;
static int g_platform_ready;
static int g_roots_loaded;
static mbedtls_x509_crt g_ca_chain;
static int g_ca_chain_inited;
static size_t g_ca_count;
static char g_ca_path[300];

/* =========================================================================
 * Mbed TLS platform hooks
 * ========================================================================= */

static mbedtls_time_t tls_time_cb(mbedtls_time_t* timer) {
    time_t now = time(NULL);
    if (timer) *timer = (mbedtls_time_t)now;
    return (mbedtls_time_t)now;
}

struct tm* mbedtls_platform_gmtime_r(const mbedtls_time_t* tt, struct tm* tm_buf);
struct tm* mbedtls_platform_gmtime_r(const mbedtls_time_t* tt, struct tm* tm_buf) {
    time_t t = (time_t)*tt;
    return gmtime_r(&t, tm_buf);
}

mbedtls_ms_time_t mbedtls_ms_time(void);
mbedtls_ms_time_t mbedtls_ms_time(void) {
    return (mbedtls_ms_time_t)(pxe_get_time_ns() / 1000000ULL);
}

static int tls_rng_fill(unsigned char* out, size_t len) {
    size_t done = 0;
    while (done < len) {
        size_t chunk = len - done;
        if (chunk > 256u) chunk = 256u;
        int rc = pxe_getrandom(out + done, chunk);
        if (rc < 0) return -1;
        done += chunk;
    }
    return 0;
}

static int tls_ssl_rng(void* ctx, unsigned char* out, size_t len) {
    (void)ctx;
    return tls_rng_fill(out, len);
}

/* PSA external RNG (required by Mbed TLS 3.6 TLS 1.3 key schedule). */
psa_status_t mbedtls_psa_external_get_random(mbedtls_psa_external_random_context_t* context,
                                             uint8_t* output, size_t output_size,
                                             size_t* output_length) {
    (void)context;
    if (tls_rng_fill(output, output_size) != 0) return PSA_ERROR_INSUFFICIENT_ENTROPY;
    if (output_length) *output_length = output_size;
    return PSA_SUCCESS;
}

/* =========================================================================
 * Trust store
 * ========================================================================= */

static size_t count_pem_certs(const char* buf, size_t len) {
    static const char marker[] = "-----BEGIN CERTIFICATE-----";
    const size_t mlen = sizeof(marker) - 1;
    size_t count = 0;
    for (size_t i = 0; i + mlen <= len; ) {
        if (memcmp(buf + i, marker, mlen) == 0) {
            count++;
            i += mlen;
        } else {
            i++;
        }
    }
    return count;
}

static void tls_load_roots_locked(void) {
    g_roots_loaded = 0;
    g_ca_count = 0;
    if (!g_ca_chain_inited) {
        mbedtls_x509_crt_init(&g_ca_chain);
        g_ca_chain_inited = 1;
    } else {
        mbedtls_x509_crt_free(&g_ca_chain);
        mbedtls_x509_crt_init(&g_ca_chain);
    }
    char path[300];
    path[0] = '\0';
    (void)bsys_find_system_file("system\\CAROOTS.PEM", path, sizeof(path));
    snprintf(g_ca_path, sizeof(g_ca_path), "%s", path);
    if (path[0] == '\0') return;
    void* buf = NULL;
    size_t len = 0;
    if (bsys_read_file(path, &buf, &len, 4u * 1024u * 1024u) != 0) return;
    size_t certs = count_pem_certs((const char*)buf, len);
    int ret = mbedtls_x509_crt_parse(&g_ca_chain, (const unsigned char*)buf, len + 1u);
    free(buf);
    if (ret < 0) {
        /* Nothing usable was parsed. */
        mbedtls_x509_crt_free(&g_ca_chain);
        mbedtls_x509_crt_init(&g_ca_chain);
        return;
    }
    g_ca_count = certs;
    g_roots_loaded = 1;
}

static int tls_init_locked(void) {
    if (!g_platform_ready) {
        (void)mbedtls_platform_set_time(tls_time_cb);
        if (psa_crypto_init() != PSA_SUCCESS) return BNET_TLS_ERR_CONFIG;
        g_platform_ready = 1;
    }
    if (!g_roots_loaded) tls_load_roots_locked();
    return g_roots_loaded ? BNET_TLS_OK : BNET_TLS_ERR_NO_ROOTS;
}

int bnet_tls_global_init(void) {
    pxe_mutex_lock(&g_tls_lock);
    int rc = tls_init_locked();
    pxe_mutex_unlock(&g_tls_lock);
    return rc;
}

int bnet_tls_reload_roots(void) {
    pxe_mutex_lock(&g_tls_lock);
    int rc = tls_init_locked();
    if (rc == BNET_TLS_OK) {
        tls_load_roots_locked();
        rc = g_roots_loaded ? BNET_TLS_OK : BNET_TLS_ERR_NO_ROOTS;
    }
    pxe_mutex_unlock(&g_tls_lock);
    return rc;
}

void bnet_tls_global_deinit(void) {
    pxe_mutex_lock(&g_tls_lock);
    if (g_ca_chain_inited) {
        mbedtls_x509_crt_free(&g_ca_chain);
        g_ca_chain_inited = 0;
    }
    g_roots_loaded = 0;
    g_ca_count = 0;
    pxe_mutex_unlock(&g_tls_lock);
}

int bnet_tls_has_roots(void) {
    pxe_mutex_lock(&g_tls_lock);
    int v = g_roots_loaded;
    pxe_mutex_unlock(&g_tls_lock);
    return v;
}

size_t bnet_tls_root_count(void) {
    pxe_mutex_lock(&g_tls_lock);
    size_t v = g_ca_count;
    pxe_mutex_unlock(&g_tls_lock);
    return v;
}

const char* bnet_tls_ca_path(void) {
    return g_ca_path;
}

/* =========================================================================
 * Error helpers
 * ========================================================================= */

static void tls_verify_message(uint32_t flags, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    char info[256];
    info[0] = '\0';
    int rc = mbedtls_x509_crt_verify_info(info, sizeof(info), "", flags);
    if (rc <= 0) {
        snprintf(out, cap, "certificate verification failed (flags 0x%x)", (unsigned)flags);
        return;
    }
    /* Make it a single line. */
    size_t o = 0;
    for (size_t i = 0; info[i] && o + 4 < cap; i++) {
        char c = info[i];
        if (c == '\n') {
            if (o >= 2 && out[o - 2] == ';' && out[o - 1] == ' ') continue;
            out[o++] = ';';
            out[o++] = ' ';
        } else if (c != '\r') {
            out[o++] = c;
        }
    }
    while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == ';')) o--;
    out[o] = '\0';
}

static void tls_fill_cert_info(mbedtls_ssl_context* ssl, bnet_tls_error_t* err) {
    const mbedtls_x509_crt* cert = mbedtls_ssl_get_peer_cert(ssl);
    if (!cert) return;
    char dn[160];
    if (mbedtls_x509_dn_gets(dn, sizeof(dn), &cert->subject) > 0)
        snprintf(err->subject, sizeof(err->subject), "%s", dn);
    if (mbedtls_x509_dn_gets(dn, sizeof(dn), &cert->issuer) > 0)
        snprintf(err->issuer, sizeof(err->issuer), "%s", dn);
    snprintf(err->not_before, sizeof(err->not_before), "%04d-%02d-%02d %02d:%02d:%02d",
             (int)cert->valid_from.year, (int)cert->valid_from.mon, (int)cert->valid_from.day,
             (int)cert->valid_from.hour, (int)cert->valid_from.min, (int)cert->valid_from.sec);
    snprintf(err->not_after, sizeof(err->not_after), "%04d-%02d-%02d %02d:%02d:%02d",
             (int)cert->valid_to.year, (int)cert->valid_to.mon, (int)cert->valid_to.day,
             (int)cert->valid_to.hour, (int)cert->valid_to.min, (int)cert->valid_to.sec);
}

static void tls_fill_proto(mbedtls_ssl_context* ssl, bnet_tls_error_t* err) {
    const char* ver = mbedtls_ssl_get_version(ssl);
    const char* cs = mbedtls_ssl_get_ciphersuite(ssl);
    snprintf(err->protocol, sizeof(err->protocol), "%s", ver ? ver : "TLS");
    snprintf(err->cipher, sizeof(err->cipher), "%s", cs ? cs : "unknown");
}

static void tls_error_text(int ret, char* out, size_t cap, const char* prefix) {
    char detail[120];
    detail[0] = '\0';
    mbedtls_strerror(ret, detail, sizeof(detail));
    if (detail[0]) snprintf(out, cap, "%s: %s", prefix, detail);
    else snprintf(out, cap, "%s (mbedtls -0x%04x)", prefix, (unsigned)(-ret));
}

/* =========================================================================
 * Socket BIO callbacks
 * ========================================================================= */

static int tls_bio_send(void* ctx, const unsigned char* buf, size_t len) {
    bnet_tls_t* t = (bnet_tls_t*)ctx;
    if (t->fd < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    int rc = pxe_sock_send(t->fd, buf, len);
    if (rc > 0) return rc;
    if (rc == 0 || rc == -11 /* NEKO_EAGAIN */) return MBEDTLS_ERR_SSL_WANT_WRITE;
    t->io_err = rc;
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int tls_bio_recv(void* ctx, unsigned char* buf, size_t len) {
    bnet_tls_t* t = (bnet_tls_t*)ctx;
    if (t->fd < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    int rc = pxe_sock_recv(t->fd, buf, len);
    if (rc > 0) return rc;
    if (rc == 0) return MBEDTLS_ERR_SSL_CONN_EOF;
    if (rc == -11 /* NEKO_EAGAIN */) return MBEDTLS_ERR_SSL_WANT_READ;
    t->io_err = rc;
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

/* =========================================================================
 * Connect / handshake
 * ========================================================================= */

static void tls_free_internal(bnet_tls_t* t, int send_close) {
    if (!t) return;
    if (send_close && t->handshake_done && !t->closed) {
        (void)mbedtls_ssl_close_notify(&t->ssl);
    }
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    if (t->fd >= 0) {
        pxe_sock_close(t->fd);
        t->fd = -1;
    }
    t->closed = 1;
}

bnet_tls_t* bnet_tls_wrap(int fd, const char* hostname, int timeout_ms,
                          unsigned flags, bnet_tls_error_t* err) {
    bnet_tls_error_t local_err;
    if (!err) err = &local_err;
    memset(err, 0, sizeof(*err));
    if (fd < 0 || !hostname || !hostname[0]) {
        if (fd >= 0) pxe_sock_close(fd);
        err->code = BNET_TLS_ERR_CONFIG;
        bnet_copy_error(err->message, sizeof(err->message), "invalid TLS parameters");
        return NULL;
    }
    if (timeout_ms <= 0) timeout_ms = BNET_DEFAULT_TIMEOUT_MS;
    uint64_t deadline = bnet_now_ms() + (uint64_t)timeout_ms;

    pxe_mutex_lock(&g_tls_lock);
    int init_rc = tls_init_locked();
    pxe_mutex_unlock(&g_tls_lock);
    if (init_rc != BNET_TLS_OK && !(flags & BNET_TLS_ALLOW_INVALID_CERT)) {
        err->code = init_rc;
        if (init_rc == BNET_TLS_ERR_NO_ROOTS)
            snprintf(err->message, sizeof(err->message), "no trusted CA roots loaded (%s)",
                     g_ca_path[0] ? g_ca_path : "CAROOTS.PEM not found");
        else
            bnet_copy_error(err->message, sizeof(err->message), "TLS library initialisation failed");
        pxe_sock_close(fd);
        return NULL;
    }

    bnet_tls_t* t = (bnet_tls_t*)calloc(1, sizeof(bnet_tls_t));
    if (!t) {
        err->code = BNET_TLS_ERR_NOMEM;
        bnet_copy_error(err->message, sizeof(err->message), "out of memory");
        pxe_sock_close(fd);
        return NULL;
    }
    t->fd = fd;
    snprintf(t->hostname, sizeof(t->hostname), "%s", hostname);
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->conf);

    int ret = mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_CLIENT,
                                          MBEDTLS_SSL_TRANSPORT_STREAM,
                                          MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) {
        err->code = BNET_TLS_ERR_CONFIG;
        tls_error_text(ret, err->message, sizeof(err->message), "TLS config failed");
        goto fail;
    }
    mbedtls_ssl_conf_rng(&t->conf, tls_ssl_rng, NULL);
    if (g_ca_chain_inited) mbedtls_ssl_conf_ca_chain(&t->conf, &g_ca_chain, NULL);
    mbedtls_ssl_conf_authmode(&t->conf,
                              (flags & BNET_TLS_ALLOW_INVALID_CERT)
                                  ? MBEDTLS_SSL_VERIFY_OPTIONAL
                                  : MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_min_tls_version(&t->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&t->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    static const char* alpn[] = { "http/1.1", NULL };
    mbedtls_ssl_conf_alpn_protocols(&t->conf, alpn);

    ret = mbedtls_ssl_setup(&t->ssl, &t->conf);
    if (ret != 0) {
        err->code = BNET_TLS_ERR_CONFIG;
        tls_error_text(ret, err->message, sizeof(err->message), "TLS setup failed");
        goto fail;
    }
    ret = mbedtls_ssl_set_hostname(&t->ssl, t->hostname);
    if (ret != 0) {
        err->code = BNET_TLS_ERR_CONFIG;
        tls_error_text(ret, err->message, sizeof(err->message), "TLS hostname setup failed");
        goto fail;
    }
    mbedtls_ssl_set_bio(&t->ssl, t, tls_bio_send, tls_bio_recv, NULL);

    for (;;) {
        ret = mbedtls_ssl_handshake(&t->ssl);
        if (ret == 0) break;
        if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            int want = (ret == MBEDTLS_ERR_SSL_WANT_READ) ? PXE_POLLIN : PXE_POLLOUT;
            int wrc = bnet_poll_wait(t->fd, want, deadline, NULL, NULL);
            if (wrc == 1) continue;
            if (wrc == 0) {
                err->code = BNET_TLS_ERR_TIMEOUT;
                bnet_copy_error(err->message, sizeof(err->message), "TLS handshake timed out");
            } else {
                err->code = BNET_TLS_ERR_IO;
                bnet_copy_error(err->message, sizeof(err->message), "socket wait failed during TLS handshake");
            }
            goto fail;
        }
        uint32_t vflags = mbedtls_ssl_get_verify_result(&t->ssl);
        tls_fill_cert_info(&t->ssl, err);
        tls_fill_proto(&t->ssl, err);
        err->verify_flags = vflags;
        if (vflags != 0 && vflags != 0xFFFFFFFFu) {
            err->code = BNET_TLS_ERR_CERT;
            err->cert_warning = 1;
            tls_verify_message(vflags, err->message, sizeof(err->message));
        } else if (t->io_err != 0) {
            err->code = BNET_TLS_ERR_IO;
            snprintf(err->message, sizeof(err->message),
                     "TLS handshake I/O error (%d)", t->io_err);
        } else {
            err->code = BNET_TLS_ERR_HANDSHAKE;
            tls_error_text(ret, err->message, sizeof(err->message), "TLS handshake failed");
        }
        goto fail;
    }

    uint32_t vflags = mbedtls_ssl_get_verify_result(&t->ssl);
    if (vflags == 0xFFFFFFFFu) vflags = 0; /* result not available */
    tls_fill_cert_info(&t->ssl, err);
    tls_fill_proto(&t->ssl, err);
    err->verify_flags = vflags;
    t->verify_flags = vflags;
    t->handshake_done = 1;
    if (vflags != 0) {
        err->cert_warning = 1;
        t->cert_warning = 1;
        tls_verify_message(vflags, err->message, sizeof(err->message));
        if (!(flags & BNET_TLS_ALLOW_INVALID_CERT)) {
            err->code = BNET_TLS_ERR_CERT;
            goto fail;
        }
    }
    err->code = BNET_TLS_OK;
    return t;

fail:
    /* Fill cert info if the handshake progressed far enough. */
    if (err->subject[0] == '\0') {
        tls_fill_cert_info(&t->ssl, err);
        tls_fill_proto(&t->ssl, err);
    }
    if (err->code == 0) err->code = BNET_TLS_ERR_HANDSHAKE;
    tls_free_internal(t, 0);
    free(t);
    return NULL;
}

bnet_tls_t* bnet_tls_connect(const char* host, uint16_t port, int timeout_ms,
                             unsigned flags, bnet_tls_error_t* err) {
    bnet_tls_error_t local_err;
    if (!err) err = &local_err;
    memset(err, 0, sizeof(*err));
    if (!host || !host[0] || port == 0) {
        err->code = BNET_TLS_ERR_CONFIG;
        bnet_copy_error(err->message, sizeof(err->message), "invalid host or port");
        return NULL;
    }
    if (timeout_ms <= 0) timeout_ms = BNET_DEFAULT_TIMEOUT_MS;
    uint64_t deadline = bnet_now_ms() + (uint64_t)timeout_ms;
    char neterr[128];
    neterr[0] = '\0';
    int fd = bnet_tcp_connect(host, port, deadline, NULL, NULL, neterr, sizeof(neterr));
    if (fd < 0) {
        err->code = (fd == BNET_ERR_TIMEOUT) ? BNET_TLS_ERR_TIMEOUT : BNET_TLS_ERR_IO;
        bnet_copy_error(err->message, sizeof(err->message),
                        neterr[0] ? neterr : "TCP connection failed");
        return NULL;
    }
    uint64_t now = bnet_now_ms();
    int remaining = deadline > now ? (int)(deadline - now) : 1;
    return bnet_tls_wrap(fd, host, remaining, flags, err);
}

/* =========================================================================
 * Record I/O
 * ========================================================================= */

int bnet_tls_write(bnet_tls_t* t, const void* data, size_t len, int timeout_ms) {
    if (!t || t->closed || (!data && len)) return BNET_TLS_ERR_CONFIG;
    if (len == 0) return 0;
    if (timeout_ms <= 0) timeout_ms = 30000;
    uint64_t deadline = bnet_now_ms() + (uint64_t)timeout_ms;
    const unsigned char* p = (const unsigned char*)data;
    size_t off = 0;
    while (off < len) {
        if (bnet_is_canceled(t->is_canceled, t->cancel_user)) return BNET_TLS_ERR_ABORTED;
        int chunk = (len - off) > 16384u ? 16384 : (int)(len - off);
        int ret = mbedtls_ssl_write(&t->ssl, p + off, (size_t)chunk);
        if (ret > 0) {
            off += (size_t)ret;
            continue;
        }
        int want;
        if (ret == MBEDTLS_ERR_SSL_WANT_READ) want = PXE_POLLIN;
        else if (ret == MBEDTLS_ERR_SSL_WANT_WRITE) want = PXE_POLLOUT;
        else if (ret == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
        else return BNET_TLS_ERR_IO;
        int wrc = bnet_poll_wait(t->fd, want, deadline, t->is_canceled, t->cancel_user);
        if (wrc == 1) continue;
        if (wrc == 0) return BNET_TLS_ERR_TIMEOUT;
        if (wrc == -1) return BNET_TLS_ERR_ABORTED;
        return BNET_TLS_ERR_IO;
    }
    return (int)len;
}

int bnet_tls_read(bnet_tls_t* t, void* buf, size_t len, int timeout_ms) {
    if (!t || t->closed || (!buf && len)) return BNET_TLS_ERR_CONFIG;
    if (len == 0) return 0;
    if (t->eof) return 0;
    if (timeout_ms <= 0) timeout_ms = 30000;
    uint64_t deadline = bnet_now_ms() + (uint64_t)timeout_ms;
    size_t want_len = len > 16384u ? 16384u : len;
    for (;;) {
        if (bnet_is_canceled(t->is_canceled, t->cancel_user)) return BNET_TLS_ERR_ABORTED;
        int ret = mbedtls_ssl_read(&t->ssl, (unsigned char*)buf, want_len);
        if (ret > 0) return ret;
        if (ret == 0) {
            t->eof = 1;
            return 0;
        }
        if (ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || ret == MBEDTLS_ERR_SSL_CONN_EOF) {
            /* Clean close_notify or bare TCP close: both are EOF for HTTP/1.1. */
            t->eof = 1;
            return 0;
        }
        int want;
        if (ret == MBEDTLS_ERR_SSL_WANT_READ) want = PXE_POLLIN;
        else if (ret == MBEDTLS_ERR_SSL_WANT_WRITE) want = PXE_POLLOUT;
        else if (ret == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
        else return BNET_TLS_ERR_IO;
        int wrc = bnet_poll_wait(t->fd, want, deadline, t->is_canceled, t->cancel_user);
        if (wrc == 1) continue;
        if (wrc == 0) return BNET_TLS_ERR_TIMEOUT;
        if (wrc == -1) return BNET_TLS_ERR_ABORTED;
        return BNET_TLS_ERR_IO;
    }
}

int bnet_tls_pending(const bnet_tls_t* t) {
    if (!t || t->closed) return 0;
    return (int)mbedtls_ssl_get_bytes_avail(&t->ssl);
}

int bnet_tls_shutdown(bnet_tls_t* t) {
    if (!t || t->closed || !t->handshake_done) return 0;
    /* Best-effort non-blocking close_notify. */
    (void)mbedtls_ssl_close_notify(&t->ssl);
    return 0;
}

void bnet_tls_close(bnet_tls_t* t) {
    if (!t) return;
    tls_free_internal(t, 1);
    free(t);
}

int bnet_tls_fd(const bnet_tls_t* t) {
    return t ? t->fd : -1;
}

void bnet_tls_set_cancel(bnet_tls_t* t, int (*is_canceled)(void*), void* user) {
    if (!t) return;
    t->is_canceled = is_canceled;
    t->cancel_user = user;
}

void bnet_tls_get_info(const bnet_tls_t* t, char* protocol, size_t protocol_cap,
                       char* cipher, size_t cipher_cap) {
    if (!t || t->closed) {
        if (protocol && protocol_cap) protocol[0] = '\0';
        if (cipher && cipher_cap) cipher[0] = '\0';
        return;
    }
    const char* ver = mbedtls_ssl_get_version(&t->ssl);
    const char* cs = mbedtls_ssl_get_ciphersuite(&t->ssl);
    if (protocol && protocol_cap) snprintf(protocol, protocol_cap, "%s", ver ? ver : "");
    if (cipher && cipher_cap) snprintf(cipher, cipher_cap, "%s", cs ? cs : "");
}
