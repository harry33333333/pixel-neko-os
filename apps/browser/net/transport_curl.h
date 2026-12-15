#ifndef BROWSER_NET_TRANSPORT_CURL_H
#define BROWSER_NET_TRANSPORT_CURL_H

/*
 * Neko Browse v3 libcurl transport (B1)
 * =====================================
 *
 * apps/browser/net/transport_curl.c owns ONE libcurl multi handle driven by
 * one network thread:
 *
 *   - HTTP/1.1 + HTTP/2 (nghttp2, ALPN "h2" via Mbed TLS), HTTPS via Mbed TLS
 *     3.6.8, Brotli, gzip/deflate (miniz-backed zlib subset, see
 *     third_party/curl/curl_zlib_miniz.c), HTTP proxy CONNECT and SOCKS5h from
 *     PXE_NET_CTRL_GET_PROXY, CA blob from CAROOTS.PEM, TLS 1.2/1.3 session
 *     cache (curl's SSL session cache, TLS 1.3 NewSessionTicket enabled).
 *   - One hop only: redirects are NEVER followed here (CURLOPT_FOLLOWLOCATION
 *     = 0) and curl's cookie engine is compiled out (CURL_DISABLE_COOKIES).
 *     The browser layer owns redirects, CookieJar, Referer/Origin, CORS, HSTS
 *     and the cache.
 *   - Upload bodies are borrowed (must stay valid until on_complete); response
 *     bodies are delivered already decoded through on_body as they arrive (no
 *     8 MiB buffering cap; the transport itself never accumulates the body).
 *
 * Two ways to use it:
 *
 *  1. Async multi API (this header): bcurl_engine_new[_system](),
 *     bcurl_engine_submit() from any thread (wakes the network thread), and
 *     per-request callbacks including on_complete(). Requests wait in a
 *     priority queue (lower priority value first, FIFO within one priority)
 *     and are promoted to the multi handle while active slots are free
 *     (default 64); curl itself enforces 6 connections per host and 64 total
 *     and multiplexes HTTP/2 streams over one connection.
 *  2. bnet_transport_ops_t seam (net/transport.h): bcurl_transport_ops()
 *     exposes a synchronous one-hop fetch() backed by a lazily created shared
 *     engine (system CA + proxy). Register with bcurl_transport_register()
 *     or bnet_transport_register_ops(BNET_BACKEND_CURL, bcurl_transport_ops()).
 *     fetch() blocks the calling thread until the network thread finishes the
 *     hop; do not call it from a transport callback / the network thread.
 *
 * Threading: the multi handle is only touched by the network thread. Submit
 * and engine stop are the only entry points safe to call from other threads.
 * Callbacks run on the network thread; is_canceled() must be safe to call
 * from another thread (e.g. atomic flag) and is polled by libcurl during the
 * transfer.
 *
 * Callback ordering: on_headers (once per received response header block,
 * 1xx included, status line + headers, CRLF terminated) -> on_body (zero or
 * more decoded chunks) -> on_complete (exactly once, last). If a callback
 * returns nonzero from on_headers/on_body the transfer aborts with
 * BNET_ERR_ABORTED and on_complete still fires with that error.
 *
 * TLS certificate errors: with allow_insecure == 0 the hop fails with
 * BNET_ERR_CERT (cert_subject/issuer/not_before/not_after are filled from
 * curl's CERTINFO when available, cert_warning = 0, cert_warning_text has
 * the TLS error string). With allow_insecure != 0 the transfer is retried
 * once with verification disabled; only then cert_warning = 1 and
 * cert_warning_text explains that verification was bypassed.
 *
 * Free-form notes:
 *  - h2 is requested through CURLOPT_HTTP_VERSION = CURL_HTTP_VERSION_2TLS;
 *    result.http_version is "HTTP/1.0", "HTTP/1.1", "h2" or "h3".
 *  - CA roots are passed as CURLOPT_CAINFO_BLOB with CURL_BLOB_NOCOPY, so
 *    the blob bytes are stored once per engine. NOTE: curl's Mbed TLS backend
 *    parses the PEM chain for every new connection (there is no CA cache for
 *    mbedTLS in curl 8.24); 206 roots in CAROOTS.PEM make this measurable on
 *    PXE. See README_curl_build.md.
 *  - TLS verify flags (mbedtls X509 flag bits) are not exposed by curl's
 *    mbedtls backend (CURLINFO_SSL_VERIFYRESULT is unsupported); result
 *    keeps tls_verify_flags = 0. Browser code should key on cert_warning,
 *    cert_warning_text and the error code.
 */

#include <stddef.h>
#include <stdint.h>

#include "browser_net.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bcurl_engine bcurl_engine_t;

/* Snapshot of the kernel proxy configuration (PXE_NET_CTRL_GET_PROXY), also
 * used by the host test as a hook input. type: 0 none, 1 HTTP, 2 SOCKS5. */
typedef struct bcurl_proxy_config {
    int      type;
    char     host[64];
    uint16_t port;
    char     user[32];
    char     pass[32];
    char     bypass[128];
} bcurl_proxy_config_t;

/* Result of one HTTP hop. All char arrays are NUL terminated. */
typedef struct bcurl_result {
    int      status;                    /* HTTP status code, 0 when no response */
    int      error;                     /* BNET_OK or negative BNET_ERR_* */
    char     error_text[BNET_MAX_ERROR];/* human readable error ("" on BNET_OK) */
    char     final_url[BNET_MAX_URL];   /* effective URL of this hop */
    char     content_type[256];         /* Content-Type response header or "" */
    char     http_version[16];          /* "HTTP/1.0", "HTTP/1.1", "h2", "h3" */
    int      cert_warning;              /* 1 when TLS verification was bypassed */
    char     cert_warning_text[BNET_MAX_ERROR];
    char     cert_subject[128];         /* leaf certificate subject (if known) */
    char     cert_issuer[128];
    char     cert_not_before[24];
    char     cert_not_after[24];
    uint32_t tls_verify_flags;          /* always 0 with curl/mbedTLS (see above) */
    int      reused_connection;         /* 1 if no new connection was needed */
    int      proxy_used;                /* 1 if a proxy was configured for the hop */
    int      redirect_count;            /* always 0 (not followed here) */
    uint64_t bytes_received;            /* decoded body bytes delivered to on_body */
    uint64_t time_total_ms;             /* whole hop (connect + TLS + headers + body) */
} bcurl_result_t;

/* Callbacks for one request. `user` is passed to every callback. */
typedef struct bcurl_callbacks {
    void *user;
    /* Raw response header block (status line + headers + final CRLF), once
     * per response block (1xx included). Return nonzero to abort. */
    int  (*on_headers)(void *user, int status, const char *headers_block, size_t headers_len);
    /* Decoded body chunk. Return nonzero to abort. */
    int  (*on_body)(void *user, const uint8_t *data, size_t len);
    /* Decoded bytes received so far; total is the decoded length when known
     * (identity Content-Length) else -1. May be NULL. */
    void (*on_progress)(void *user, uint64_t received, int64_t total);
    /* Polled during the transfer; nonzero aborts with BNET_ERR_ABORTED. */
    int  (*is_canceled)(void *user);
    /* Called exactly once on the network thread when the hop is finished
     * (after on_headers/on_body). The result pointer is only valid during
     * this call. Required for bcurl_engine_submit(). */
    void (*on_complete)(void *user, const bcurl_result_t *result);
} bcurl_callbacks_t;

/* One HTTP hop request. All pointers are borrowed until on_complete fires. */
typedef struct bcurl_request {
    uint32_t    struct_size;        /* sizeof(bcurl_request_t) */
    int         method;             /* BNET_METHOD_GET / BNET_METHOD_POST */
    const char *method_name;        /* optional custom method ("GET","POST","HEAD",...);
                                     * NULL => derive from method */
    const char *url;                /* absolute http:// or https:// URL */
    /* Complete header block "Name: value\r\n..." WITHOUT request line and
     * without a terminating empty line. Host, User-Agent, Accept,
     * Accept-Encoding, Cookie, Referer, Origin, Content-Type, ... all come
     * from the browser layer; curl will not add duplicates of headers it
     * finds here. May be NULL for an empty block. */
    const char *headers;
    const uint8_t *body;            /* request body (may be NULL when body_len == 0) */
    size_t      body_len;
    int         timeout_ms;         /* whole-hop budget; 0 => 15000 */
    int         connect_timeout_ms; /* optional, 0 => min(timeout, 10000) */
    int         allow_insecure;     /* retry once without cert verification; cert_warning=1 */
    int         priority;           /* lower = more urgent (BNET_PRIO_*); 0 default */
    int         resource_type;      /* BNET_RT_* (informational) */
    bcurl_callbacks_t cb;
} bcurl_request_t;

/* Engine-wide options. Zero-initialize => defaults. */
typedef struct bcurl_engine_options {
    uint32_t    struct_size;        /* sizeof(bcurl_engine_options_t) */
    /* CA roots PEM blob (e.g. CAROOTS.PEM contents). Copied into the engine.
     * NULL/0 => load "<sysdrive>:\system\CAROOTS.PEM" (system build) or the
     * host test hook. */
    const void *ca_blob;
    size_t      ca_blob_len;
    int         max_total_connections; /* 0 => 64  (CURLMOPT_MAX_TOTAL_CONNECTIONS) */
    int         max_host_connections;  /* 0 => 6   (CURLMOPT_MAX_HOST_CONNECTIONS) */
    int         max_active;            /* 0 => 64  transfers in the multi at once */
} bcurl_engine_options_t;

void bcurl_request_init(bcurl_request_t *req);

/* Creates the engine and starts its network thread. Returns NULL on error. */
bcurl_engine_t *bcurl_engine_new(const bcurl_engine_options_t *opts);
/* Same, loading CA roots (and proxy at request time) from the system. */
bcurl_engine_t *bcurl_engine_new_system(void);
/* Stops the network thread, aborts in-flight transfers, frees everything. */
void bcurl_engine_free(bcurl_engine_t *e);

/* Queues one hop; safe to call from any thread. Copies the bcurl_request_t
 * (headers/body pointers stay borrowed). req->cb.on_complete is required.
 * Returns BNET_OK and optionally the request id, or negative BNET_ERR_*. */
int bcurl_engine_submit(bcurl_engine_t *e, const bcurl_request_t *req, uint64_t *out_id);

/* Number of transfers currently in the multi handle / queued (diagnostics). */
int bcurl_engine_active(const bcurl_engine_t *e);
int bcurl_engine_queued(const bcurl_engine_t *e);

/* Static ops table for the net/transport.h seam (one-hop synchronous fetch
 * backed by a shared engine using system options). */
const bnet_transport_ops_t *bcurl_transport_ops(void);
/* Registers bcurl_transport_ops() as BNET_BACKEND_CURL. Returns 0 on success. */
int bcurl_transport_register(void);

/* Short English description of a BNET_OK/BNET_ERR_* transport result. */
const char *bcurl_strerror(int bcurl_rc);

#ifdef __cplusplus
}
#endif

#endif /* BROWSER_NET_TRANSPORT_CURL_H */
