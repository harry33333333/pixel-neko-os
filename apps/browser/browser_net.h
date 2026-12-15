#ifndef BROWSER_NET_H
#define BROWSER_NET_H

/*
 * Neko Browse v2 networking layer public API.
 *
 * Implements HTTP/1.1 over plain TCP and TLS 1.2/1.3 (Mbed TLS 3.6.8),
 * gzip/deflate/br content decoding, kernel proxy configuration (HTTP proxy
 * and SOCKS5 with CONNECT tunnels), redirects, cookies and streaming
 * downloads. Freestanding: only the PXE SDK headers and the compat shim are used.
 */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- */
/* Result codes                                                              */
/* ------------------------------------------------------------------------- */
#define BNET_OK                  0
#define BNET_ERR_INVALID        (-1)  /* bad URL/arguments */
#define BNET_ERR_NOMEM          (-2)  /* out of memory */
#define BNET_ERR_DNS            (-3)  /* host resolution failed */
#define BNET_ERR_CONNECT        (-4)  /* TCP connect failed */
#define BNET_ERR_TIMEOUT        (-5)  /* overall timeout elapsed */
#define BNET_ERR_TLS            (-6)  /* TLS handshake / record error */
#define BNET_ERR_CERT           (-7)  /* certificate verification failed */
#define BNET_ERR_PROXY          (-8)  /* proxy negotiation failed */
#define BNET_ERR_HTTP           (-9)  /* malformed HTTP response */
#define BNET_ERR_TOO_LARGE      (-10) /* buffered body exceeded cap */
#define BNET_ERR_DECODE         (-11) /* content decoding failed */
#define BNET_ERR_ABORTED        (-12) /* stream callback / cancel hook */
#define BNET_ERR_IO             (-13) /* socket I/O error */
#define BNET_ERR_UNSUPPORTED    (-14) /* unsupported URL scheme/encoding */
#define BNET_ERR_BLOCKED        (-15) /* blocked by mixed-content / security policy */
#define BNET_ERR_CORS           (-16) /* blocked by CORS check */
#define BNET_ERR_LIMIT          (-17) /* per-tab request/memory breaker tripped */
#define BNET_ERR_CACHE_MISS     (-18) /* only-if-cached request had no cached entry */
#define BNET_ERR_QUOTA          (-19) /* storage quota exceeded */

#define BNET_DEFAULT_TIMEOUT_MS    15000
#define BNET_DEFAULT_MAX_REDIRECTS 20
/* v3: buffered bodies (documents/scripts) up to 64 MiB. Streaming transfers
 * (stream callback without buffer_body) remain uncapped. */
#define BNET_MAX_BODY_BYTES        (64u * 1024u * 1024u)
#define BNET_MAX_URL               2048
#define BNET_MAX_ERROR             160

#define BNET_METHOD_GET     0
#define BNET_METHOD_POST    1
#define BNET_METHOD_HEAD    2
#define BNET_METHOD_OPTIONS 3
#define BNET_METHOD_PUT     4
#define BNET_METHOD_DELETE  5
#define BNET_METHOD_PATCH   6

typedef struct bnet_cookiejar bnet_cookiejar_t;

/* ------------------------------------------------------------------------- */
/* URL helpers                                                               */
/* ------------------------------------------------------------------------- */
typedef struct {
    char     scheme[8];             /* "http" or "https" (lowercase) */
    char     host[256];             /* lowercase hostname or dotted IPv4 */
    uint16_t port;                  /* effective port (default 80/443) */
    uint8_t  https;                 /* 1 for https */
    char     path[BNET_MAX_URL];    /* path + query, always starts with '/' */
} bnet_url_t;

/* Parses an absolute http:// or https:// URL. Returns BNET_OK or negative. */
int bnet_url_parse(const char* url, bnet_url_t* out);
/* Resolves ref against base (RFC 3986 subset: absolute, scheme-relative,
 * absolute-path, relative path, query, fragment). out holds an absolute URL.
 * Returns BNET_OK or negative. */
int bnet_resolve_url(const char* base, const char* ref, char* out, size_t out_cap);
/* Parses dotted-quad IPv4 ("A.B.C.D") into 0xAABBCCDD. Returns 1 if valid. */
int bnet_parse_ipv4(const char* s, uint32_t* out_ip);
/* Serialises a parsed URL back to "scheme://host[:port]path" (default ports
 * omitted). Returns 0 on success, -1 when the output buffer is too small. */
int bnet_url_serialize(const bnet_url_t* u, char* out, size_t out_cap);

/* ------------------------------------------------------------------------- */
/* Request / fetch                                                           */
/* ------------------------------------------------------------------------- */
typedef struct bnet_request {
    /* Request inputs */
    int         method;             /* BNET_METHOD_GET (0) / BNET_METHOD_POST (1) */
    const void* body;               /* POST body (may be NULL when body_len == 0) */
    size_t      body_len;
    const char* post_content_type;  /* POST Content-Type, default application/x-www-form-urlencoded */
    int         follow_redirects;   /* nonzero: follow 301/302/303/307/308 */
    int         max_redirects;      /* 0 => BNET_DEFAULT_MAX_REDIRECTS (5) */
    int         timeout_ms;         /* total budget for the whole fetch; 0 => 15000 */
    int         allow_insecure;     /* nonzero: proceed on certificate errors (cert_warning is set) */
    int         buffer_body;        /* with stream callback: nonzero also keeps decoded body in *out_body */
    int         disable_cookies;    /* nonzero: do not send or store cookies */
    const char* extra_headers;      /* optional raw "Name: value\r\n" lines appended to every request */
    bnet_cookiejar_t* jar;          /* optional cookie jar; NULL => global jar */

    /* Streaming callbacks. stream() receives DECODED body bytes as they arrive.
     * If stream is set and buffer_body == 0, *out_body is NULL and *out_len is 0
     * (used for downloads). Return nonzero from stream() to abort the fetch. */
    int (*stream)(void* user, const uint8_t* data, size_t len);
    void* stream_user;
    /* Progress: decoded bytes received so far and total decoded length when
     * known (Content-Length with identity encoding), otherwise -1. */
    void (*progress)(void* user, uint64_t received, int64_t total);
    void* progress_user;
    /* Optional cancellation hook polled by all network wait loops. */
    int (*is_canceled)(void* user);
    void* cancel_user;

    /* Outputs filled by bnet_fetch() */
    int      status;                    /* final HTTP status code */
    char     final_url[BNET_MAX_URL];   /* URL of the final response */
    char     content_type[128];         /* final Content-Type header value ("" if none) */
    char     error[BNET_MAX_ERROR];     /* human readable error, "" on success */
    int64_t  content_length;            /* decoded body length when known, else -1 */
    uint64_t received;                  /* decoded bytes delivered (stream/body) */
    int      cert_warning;              /* nonzero if TLS cert was not verified */
    char     cert_warning_text[BNET_MAX_ERROR];
    int      redirect_count;            /* number of redirects followed */
    int      reused_connection;         /* nonzero if the final hop reused a keep-alive connection */

    /* ---- v3 extensions (append-only; zero/0 defaults keep v2 behaviour) ---- */
    int         resource_type;          /* BNET_RT_* (0 = document) */
    int         priority;               /* BNET_PRIO_*; -1 => derived from resource_type */
    const char* initiator_url;          /* document URL that initiated this request */
    int         is_navigation;          /* nonzero: top-level navigation (SameSite Lax) */
    int         referrer_policy;        /* BNET_REFERRER_*; 0 = strict-origin-when-cross-origin */
    int         cors_mode;              /* BNET_CORS_MODE_* */
    int         credentials_mode;       /* BNET_CRED_* */
    int         cache_mode;             /* BNET_CACHE_MODE_* */
    int         disable_cache;          /* nonzero: bypass the HTTP cache completely */
    void*       limiter;                /* optional bnet_limiter_t* accounting/breaker */
    const char* if_none_match;          /* conditional request header (set by cache layer) */
    const char* if_modified_since;      /* conditional request header (set by cache layer) */
    const char* origin_override;        /* optional Origin header value ("null", ...) */
    uint32_t    max_body_bytes;         /* 0 => BNET_MAX_BODY_BYTES */
    int         force_conditional;      /* nonzero: validate with server even if fresh */

    /* v3 outputs */
    int      from_cache;                /* nonzero if body came from the HTTP cache */
    int      cache_status;              /* BNET_CACHE_STATUS_* */
    int      cors_blocked;              /* nonzero if BNET_ERR_CORS was raised */
    int      mixed_content_blocked;     /* nonzero if BNET_ERR_BLOCKED (mixed content) */
    int      hsts_upgraded;             /* nonzero if an http URL was upgraded by HSTS */
    /* Raw CORS response headers of the final response (for JS fetch/XHR and
     * bnet_cors_preflight_fetch). Empty when absent. */
    char     cors_allow_origin[256];
    char     cors_allow_credentials[16];
    char     cors_allow_methods[256];
    char     cors_allow_headers[512];
    /* Response Referrer-Policy header (parsed with bnet_referrer_policy_parse). */
    char     response_referrer_policy[64];
} bnet_request_t;

/* Zeroes req and sets defaults: method=GET, follow_redirects=1,
 * max_redirects=5, timeout_ms=15000, content_length=-1. */
void bnet_request_init(bnet_request_t* req);

/*
 * High-level fetch. Returns BNET_OK when an HTTP response was received (even
 * for 4xx/5xx: inspect req->status). On BNET_OK, *out_body (when non-NULL) is
 * a malloc'd buffer owned by the caller (free with bnet_free) unless the
 * stream callback was provided without buffer_body. On error, *out_body is
 * NULL, req->error describes the failure and any partial body is discarded.
 *
 * Redirects: 301/302/303 change POST to GET without body; 307/308 keep method
 * and body. Location is resolved with bnet_resolve_url. Set-Cookie is stored
 * on every hop. Non-http(s) redirect targets fail with BNET_ERR_UNSUPPORTED.
 * A total budget of req->timeout_ms covers connection, TLS, headers and body.
 */
int bnet_fetch(const char* url, bnet_request_t* req, uint8_t** out_body, size_t* out_len);
void bnet_free(void* ptr);
const char* bnet_strerror(int rc);
/* High-level CORS preflight for fetch/XHR: sends an OPTIONS request with
 * Origin / Access-Control-Request-Method / Access-Control-Request-Headers and
 * validates the response with bnet_cors_check_preflight(). Returns BNET_OK,
 * BNET_ERR_CORS or another BNET_ERR_*. error/error_cap may be NULL/0. */
int bnet_cors_preflight_fetch(const char* url, const char* request_origin,
                              const char* method, const char* requested_headers,
                              int credentials, int timeout_ms,
                              char* error, size_t error_cap);

/* ------------------------------------------------------------------------- */
/* Cookie jar                                                                */
/* ------------------------------------------------------------------------- */
bnet_cookiejar_t* bnet_cookie_jar_new(void);
void  bnet_cookie_jar_free(bnet_cookiejar_t* jar);
void  bnet_cookie_jar_clear(bnet_cookiejar_t* jar);
size_t bnet_cookie_count(bnet_cookiejar_t* jar);
/* Global jar used when bnet_request_t.jar == NULL. Never freed. */
bnet_cookiejar_t* bnet_cookie_global(void);
/* Parses one Set-Cookie header value (without the "Set-Cookie:" prefix) in
 * the context of url and stores it. Returns 0 on store, negative if rejected. */
int bnet_cookie_store_header(bnet_cookiejar_t* jar, const char* url, const char* set_cookie);
/* Builds the value for a Cookie: request header ("a=1; b=2"). Returns length. */
int bnet_cookie_build_header(bnet_cookiejar_t* jar, const char* url, char* out, size_t out_cap);
/* Default persistence file: <drive>:\system\browser\cookies.txt. Returns 0. */
int bnet_cookie_default_path(char* out, size_t out_cap);
/* Persistence: path == NULL uses the default path. Missing dir/file is
 * tolerated (load returns BNET_ERR_INVALID/negative, save creates the dir
 * and writes atomically through a temp file + rename). Format is the
 * versioned TSV "# NekoBrowse cookies v2" (session cookies are omitted). */
int bnet_cookie_jar_load(bnet_cookiejar_t* jar, const char* path);
int bnet_cookie_jar_save(bnet_cookiejar_t* jar, const char* path);
/* Convenience wrappers around the global jar. */
int bnet_cookies_load(void);
int bnet_cookies_save(void);
void bnet_cookies_clear(void);

/* ---- v3 CookieJar (RFC 6265bis) ---------------------------------------- */
/* Hard limits: 4000 cookies total, 180 per registrable domain, 4096 bytes
 * name+value. Hash buckets by registrable domain; expired then LRU eviction. */
#define BNET_COOKIE_MAX_TOTAL      4000
#define BNET_COOKIE_MAX_PER_DOMAIN 180
#define BNET_COOKIE_MAX_NAME_VALUE 4096
#define BNET_COOKIE_PERSIST_VERSION 2

#define BNET_COOKIE_SAMESITE_LAX    0
#define BNET_COOKIE_SAMESITE_STRICT 1
#define BNET_COOKIE_SAMESITE_NONE   2

/* Request context used for SameSite / third-party decisions. A NULL ctx (or
 * NULL top_level_url) means first-party/top-level context: all non-expired
 * matching cookies are sent (v2-compatible). */
typedef struct bnet_cookie_ctx {
    const char* top_level_url;  /* top-level document URL (scheme+host used) */
    int         is_navigation;  /* top-level navigation request */
    int         is_http_api;    /* fetch/XHR (third-party policy applies) */
    int         is_form_post;   /* cross-site top-level form POST */
    int         omit_credentials;
} bnet_cookie_ctx_t;

typedef struct bnet_cookie_info {
    char*   name;
    char*   value;
    char*   domain;
    char*   path;
    int64_t expires;      /* 0 = session cookie */
    int64_t created;      /* creation sequence (order) */
    int64_t last_access;  /* last send/store sequence (LRU) */
    int     same_site;    /* BNET_COOKIE_SAMESITE_* */
    int     secure;
    int     http_only;
    int     host_only;
    int     partitioned;
} bnet_cookie_info_t;

typedef struct bnet_cookie_site_info {
    char   site[256];     /* registrable domain bucket (or host for IP/single-label) */
    size_t cookie_count;
    size_t bytes;         /* sum of name+value bytes */
    int64_t last_access;
} bnet_cookie_site_info_t;

/* Stores one Set-Cookie header value in the HTTP context of url. Returns 0 if
 * stored/updated/expired-deleted, negative if rejected (malformed input or a
 * cookie policy violation such as a public-suffix Domain, bad SameSite=None,
 * __Secure-/__Host- prefix failure). Existing v2 callers treat any negative
 * as rejected. */
int bnet_cookie_store_header(bnet_cookiejar_t* jar, const char* url, const char* set_cookie);
/* Same, with explicit source: from_js=1 rejects HttpOnly and ignores errors
 * silently; returns 0 stored, negative rejected. */
int bnet_cookie_store_ex(bnet_cookiejar_t* jar, const char* url, const char* set_cookie,
                         int from_js);
/* Builds "Cookie:" value with SameSite/third-party policy. ctx may be NULL. */
int bnet_cookie_build_header_ctx(bnet_cookiejar_t* jar, const char* url,
                                 const bnet_cookie_ctx_t* ctx,
                                 char* out, size_t out_cap);
/* Malloc'd variant (*out must be freed with bnet_free; set to NULL when no
 * cookies apply). Returns length (>=0) or negative on error. */
int bnet_cookie_build_header_alloc(bnet_cookiejar_t* jar, const char* url,
                                   const bnet_cookie_ctx_t* ctx, char** out);
/* document.cookie getter/setter: excludes HttpOnly; opaque origins (file:,
 * data:, about:, invalid URLs) return empty/are rejected. */
int bnet_cookie_js_get(bnet_cookiejar_t* jar, const char* url, char* out, size_t out_cap);
int bnet_cookie_js_get_alloc(bnet_cookiejar_t* jar, const char* url, char** out);
int bnet_cookie_js_set(bnet_cookiejar_t* jar, const char* url, const char* cookie);

/* Global-jar conveniences for the JS bindings. */
int bnet_cookies_js_get(const char* url, char* out, size_t out_cap);
int bnet_cookies_js_set(const char* url, const char* cookie);

/* Third-party cookie policy: 0 = allow SameSite=None; Secure (default),
 * 1 = block all cookies on cross-site subresource requests. */
void bnet_cookie_set_third_party_block(bnet_cookiejar_t* jar, int block);
int  bnet_cookie_get_third_party_block(bnet_cookiejar_t* jar);
/* Clock override for tests / deterministic expiry checks. */
void bnet_cookie_set_clock(bnet_cookiejar_t* jar, int64_t (*now_fn)(void*), void* user);

/* Management APIs (UI "Cookies and site data"). */
int  bnet_cookie_list(bnet_cookiejar_t* jar, const char* site_filter,
                      bnet_cookie_info_t** out_list, size_t* out_count);
void bnet_cookie_list_free(bnet_cookie_info_t* list, size_t count);
int  bnet_cookie_site_list(bnet_cookiejar_t* jar, bnet_cookie_site_info_t** out_list,
                           size_t* out_count);
void bnet_cookie_site_list_free(bnet_cookie_site_info_t* list);
int  bnet_cookie_delete_site(bnet_cookiejar_t* jar, const char* site);
int  bnet_cookie_delete_one(bnet_cookiejar_t* jar, const char* name,
                            const char* domain, const char* path);
int  bnet_cookie_delete_domain(bnet_cookiejar_t* jar, const char* domain,
                               int include_subdomains);
void bnet_cookie_clear_all(bnet_cookiejar_t* jar);

/* Persistence scheduling: mutations mark the jar dirty (timestamp taken with
 * the platform monotonic clock). autosave() writes only when the jar has been
 * dirty for at least 2000 ms; save() is the forced flush (e.g. on exit). */
int  bnet_cookie_jar_autosave(bnet_cookiejar_t* jar, uint64_t now_ms);
int  bnet_cookie_jar_is_dirty(bnet_cookiejar_t* jar);
int  bnet_cookies_autosave_tick(uint64_t now_ms);
int  bnet_cookies_flush(void);
void bnet_cookie_set_persist_enabled(bnet_cookiejar_t* jar, int enabled);
/* Persistence availability: 1 = last save succeeded / enabled, 0 = read-only
 * (Live CD) or failed. On Live CD cookies stay memory-only and a UI notice is
 * raised once through the notice hook. */
int  bnet_cookie_persistence_available(bnet_cookiejar_t* jar);
typedef void (*bnet_cookie_notice_fn)(void* user, const char* message);
void bnet_cookie_set_notice_hook(bnet_cookie_notice_fn fn, void* user);
/* Synchronous destruction of the global jar contents for exit paths. */
void bnet_cookies_flush_on_exit(void);

/* ------------------------------------------------------------------------- */
/* Downloads                                                                 */
/* ------------------------------------------------------------------------- */
/* Buffered file sink over <pxe/fs.h> (pxe_create/pxe_write/pxe_close). */
typedef struct bnet_file_sink {
    int      fd;
    int      failed;
    uint64_t total;
    size_t   used;
    size_t   cap;
    uint8_t* buf;
    char     path[260];
} bnet_file_sink_t;

int  bnet_file_sink_open(bnet_file_sink_t* sink, const char* path);
int  bnet_file_sink_write(bnet_file_sink_t* sink, const void* data, size_t len);
int  bnet_file_sink_finish(bnet_file_sink_t* sink, int commit);
/* Convenience: streams url into dest_path synchronously (blocking). */
int  bnet_download_to_file(const char* url, const char* dest_path,
                           void (*progress)(void* user, uint64_t received, int64_t total),
                           void* progress_user,
                           int (*canceled)(void* user), void* cancel_user,
                           char* final_url, size_t final_url_cap);

/* Asynchronous download job (runs bnet_fetch on its own 128 KiB stack thread).
 * The destination file is only kept when the transfer completes; on failure
 * or cancel the partial file is removed. */
typedef struct bnet_download bnet_download_t;
enum {
    BNET_DL_RUNNING  = 0,
    BNET_DL_DONE     = 1,
    BNET_DL_FAILED   = 2,
    BNET_DL_CANCELED = 3
};
/* progress(user, received, total, state) is called from the download thread;
 * total is -1 when unknown; state is BNET_DL_RUNNING then a final state. */
typedef void (*bnet_download_progress_fn)(void* user, uint64_t received, int64_t total, int state);

/* Starts a download thread. Returns BNET_OK and sets *out_job on success. */
int  bnet_download_start(const char* url, const char* dest_path,
                         bnet_download_progress_fn progress, void* user,
                         bnet_download_t** out_job);
/* Snapshot of job state; optional out_received/out_total may be NULL. */
int  bnet_download_state(bnet_download_t* job, uint64_t* out_received, int64_t* out_total);
int  bnet_download_cancel(bnet_download_t* job);
/* Waits up to timeout_ms for completion. Returns final state (DONE/FAILED/
 * CANCELED), BNET_DL_RUNNING on timeout, or negative on bad job. */
int  bnet_download_wait(bnet_download_t* job, int timeout_ms);
/* Copies results when requested; returns final state. */
int  bnet_download_result(bnet_download_t* job, char* final_url, size_t final_url_cap,
                          int* status, char* error, size_t error_cap);
/* Waits for the worker thread to exit and frees the job (cancels if running). */
void bnet_download_free(bnet_download_t* job);

/* ------------------------------------------------------------------------- */
/* v3 network services (headers in net/, included here for convenience)      */
/* ------------------------------------------------------------------------- */
#include "net/policy.h"
#include "net/psl_min.h"
#include "net/http_date.h"
#include "net/cors.h"
#include "net/hsts.h"
#include "net/cache.h"
#include "net/storage.h"
#include "net/transport.h"

#ifdef __cplusplus
}
#endif

#endif /* BROWSER_NET_H */
