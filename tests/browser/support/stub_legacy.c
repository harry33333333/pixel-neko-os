/*
 * Host-test link stubs for the legacy transport dependencies of net/http.c
 * (PXE sockets/TLS/proxy/miniz/Brotli). The mock backend test routes every hop
 * through bnet_transport_ops_t, so none of these functions are executed; they
 * only satisfy the linker for the compiled legacy path.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <pthread.h>

#include <pxe/sys.h>
#include <pxe/thread.h>

#include "browser_net.h"
#include "netutil.h"
#include "proxy.h"
#include "tls.h"
#include "miniz.h"
#include <brotli/decode.h>

/* pxe/sys.h + pxe/thread.h stubs */
int pxe_sock_close(int fd) { (void)fd; return 0; }
void pxe_mutex_lock(pxe_mutex_t* mtx) { (void)mtx; }
void pxe_mutex_unlock(pxe_mutex_t* mtx) { (void)mtx; }

/* netutil.h */
uint64_t bnet_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000);
}
uint64_t bnet_deadline_after(int timeout_ms) {
    return bnet_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 15000);
}
int bnet_poll_wait(int fd, int events, uint64_t deadline_ms,
                   int (*canceled)(void*), void* cancel_user) {
    (void)fd; (void)events; (void)deadline_ms; (void)canceled; (void)cancel_user;
    return 0;
}
int bnet_is_canceled(int (*canceled)(void*), void* cancel_user) {
    return canceled && canceled(cancel_user);
}
void bnet_copy_error(char* dst, size_t cap, const char* text) {
    if (!dst || !cap) return;
    if (!text) text = "";
    size_t n = strlen(text);
    if (n >= cap) n = cap - 1;
    memcpy(dst, text, n);
    dst[n] = '\0';
}
int bnet_fd_write_all(int fd, const void* data, size_t len, uint64_t deadline_ms,
                      int (*canceled)(void*), void* cancel_user) {
    (void)fd; (void)data; (void)len; (void)deadline_ms; (void)canceled; (void)cancel_user;
    return -3;
}
int bnet_fd_read_some(int fd, void* buf, size_t cap, uint64_t deadline_ms,
                      int (*canceled)(void*), void* cancel_user) {
    (void)fd; (void)buf; (void)cap; (void)deadline_ms; (void)canceled; (void)cancel_user;
    return -3;
}
int bnet_fd_read_exact(int fd, void* buf, size_t len, uint64_t deadline_ms,
                       int (*canceled)(void*), void* cancel_user) {
    (void)fd; (void)buf; (void)len; (void)deadline_ms; (void)canceled; (void)cancel_user;
    return -3;
}
int bnet_tcp_connect(const char* host, uint16_t port, uint64_t deadline_ms,
                     int (*canceled)(void*), void* cancel_user,
                     char* err, size_t err_cap) {
    (void)host; (void)port; (void)deadline_ms; (void)canceled; (void)cancel_user;
    bnet_copy_error(err, err_cap, "legacy TCP stub");
    return BNET_ERR_CONNECT;
}

/* proxy.h */
int bnet_proxy_read_config(bnet_proxy_t* cfg) {
    if (cfg) memset(cfg, 0, sizeof(*cfg));
    return 0;
}
void bnet_proxy_select(const bnet_proxy_t* cfg, const char* target_host, bnet_proxy_t* out) {
    if (out) { if (cfg) *out = *cfg; else memset(out, 0, sizeof(*out)); }
    (void)target_host;
}
void bnet_proxy_resolve(const char* target_host, bnet_proxy_t* out) {
    (void)target_host;
    if (out) memset(out, 0, sizeof(*out));
}
int bnet_proxy_bypass_match(const char* rules, const char* host) {
    (void)rules; (void)host; return 0;
}
int bnet_proxy_basic_auth(const char* user, const char* pass, char* out, size_t cap) {
    (void)user; (void)pass;
    if (out && cap) out[0] = '\0';
    return -1;
}
void bnet_proxy_format_key(const bnet_proxy_t* proxy, char* out, size_t cap) {
    (void)proxy;
    if (out && cap) out[0] = '\0';
}
int bnet_proxy_http_tunnel_open(const bnet_proxy_t* proxy,
                                const char* target_host, uint16_t target_port,
                                uint64_t deadline_ms, int (*canceled)(void*), void* cu,
                                char* err, size_t err_cap) {
    (void)proxy; (void)target_host; (void)target_port; (void)deadline_ms;
    (void)canceled; (void)cu;
    bnet_copy_error(err, err_cap, "legacy proxy stub");
    return BNET_ERR_PROXY;
}
int bnet_proxy_socks5_open(const bnet_proxy_t* proxy,
                           const char* target_host, uint16_t target_port,
                           uint64_t deadline_ms, int (*canceled)(void*), void* cu,
                           char* err, size_t err_cap) {
    (void)proxy; (void)target_host; (void)target_port; (void)deadline_ms;
    (void)canceled; (void)cu;
    bnet_copy_error(err, err_cap, "legacy proxy stub");
    return BNET_ERR_PROXY;
}

/* tls.h */
bnet_tls_t* bnet_tls_wrap(int fd, const char* hostname, int timeout_ms,
                          unsigned flags, bnet_tls_error_t* err) {
    (void)fd; (void)hostname; (void)timeout_ms; (void)flags;
    if (err) {
        memset(err, 0, sizeof(*err));
        err->code = BNET_TLS_ERR_HANDSHAKE;
        bnet_copy_error(err->message, sizeof(err->message), "legacy TLS stub");
    }
    return NULL;
}
bnet_tls_t* bnet_tls_connect(const char* host, uint16_t port, int timeout_ms,
                             unsigned flags, bnet_tls_error_t* err) {
    (void)host; (void)port; (void)timeout_ms; (void)flags; (void)err;
    return NULL;
}
int bnet_tls_write(bnet_tls_t* tls, const void* data, size_t len, int timeout_ms) {
    (void)tls; (void)data; (void)len; (void)timeout_ms; return BNET_TLS_ERR_IO;
}
int bnet_tls_read(bnet_tls_t* tls, void* buf, size_t len, int timeout_ms) {
    (void)tls; (void)buf; (void)len; (void)timeout_ms; return BNET_TLS_ERR_IO;
}
int bnet_tls_pending(const bnet_tls_t* tls) { (void)tls; return 0; }
int bnet_tls_shutdown(bnet_tls_t* tls) { (void)tls; return 0; }
void bnet_tls_close(bnet_tls_t* tls) { (void)tls; }
int bnet_tls_fd(const bnet_tls_t* tls) { (void)tls; return -1; }
void bnet_tls_set_cancel(bnet_tls_t* tls, int (*is_canceled)(void*), void* user) {
    (void)tls; (void)is_canceled; (void)user;
}
void bnet_tls_get_info(const bnet_tls_t* tls, char* protocol, size_t protocol_cap,
                       char* cipher, size_t cipher_cap) {
    (void)tls;
    if (protocol && protocol_cap) protocol[0] = '\0';
    if (cipher && cipher_cap) cipher[0] = '\0';
}

/* miniz inflate stub */
tinfl_status tinfl_decompress(tinfl_decompressor* r, const uint8_t* in_buf,
                              size_t* in_bytes, uint8_t* out_buf, uint8_t* out_next,
                              size_t* out_bytes, uint32_t flags) {
    (void)r; (void)in_buf; (void)out_buf; (void)out_next; (void)flags;
    if (in_bytes) *in_bytes = 0;
    if (out_bytes) *out_bytes = 0;
    return TINFL_STATUS_FAILED;
}

/* Brotli decoder stubs */
BrotliDecoderState* BrotliDecoderCreateInstance(void* alloc, void* freefunc, void* opaque) {
    (void)alloc; (void)freefunc; (void)opaque;
    return NULL;
}
void BrotliDecoderDestroyInstance(BrotliDecoderState* state) { (void)state; }
BrotliDecoderResult BrotliDecoderDecompressStream(BrotliDecoderState* state,
                                                  size_t* available_in,
                                                  const uint8_t** next_in,
                                                  size_t* available_out,
                                                  uint8_t** next_out,
                                                  size_t* total_out) {
    (void)state; (void)available_in; (void)next_in; (void)available_out;
    (void)next_out; (void)total_out;
    return BROTLI_DECODER_RESULT_ERROR;
}
