/*
 * Neko Browse v3 libcurl transport (B1) — implementation.
 *
 * See net/transport_curl.h for the API contract and README_curl_build.md for
 * the build configuration. Summary:
 *
 *   - One libcurl multi handle, owned by one network thread.
 *   - Requests are queued from any thread (priority queue, lower value
 *     first), woken through a PXE waker (or a pipe on the host test) and
 *     polled through curl_multi_poll() with the waker as an extra fd. On PXE,
 *     poll() is the SDK POSIX wrapper around pxe_sock_poll_multi().
 *   - Redirects are not followed, cookies are compiled out of curl; the
 *     browser layer owns both.
 *   - Response bodies are decoded by curl (gzip/deflate/br) and streamed to
 *     on_body; nothing is buffered by this file.
 *   - Proxy: PXE_NET_CTRL_GET_PROXY => CURLOPT_PROXY (http:// or socks5h://),
 *     CURLOPT_PROXYUSERNAME/PASSWORD and a normalized CURLOPT_NOPROXY.
 *   - TLS: CA blob via CURLOPT_CAINFO_BLOB (NOCOPY), ALPN h2, cert details
 *     from CURLINFO_CERTINFO, allow_insecure as a one-shot verified->insecure
 *     retry, TLS session cache enabled (CURLOPT_SSL_SESSIONID_CACHE).
 *
 * Host verification build: compiled with -DBNET_TRANSPORT_HOST_TEST, which
 * replaces the PXE waker with a pipe and system CA/proxy lookups with the
 * bcurl_host_* hooks (scripts/curl_host_test/host_main.c).
 */
#include "transport_curl.h"

#include <curl/curl.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#ifdef BNET_TRANSPORT_HOST_TEST
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#else
#include <pxe/sys.h>
#include "../compat/sysutil.h"
#endif

#ifdef BNET_TRANSPORT_HOST_TEST
/* Host test hooks (scripts/curl_host_test/host_main.c). */
int bcurl_host_proxy_config(bcurl_proxy_config_t *cfg);
int bcurl_host_load_ca(void **out, size_t *out_len);
#else
/*
 * Mbed TLS entropy source for the target build. curl's mbedtls backend seeds
 * its CTR_DRBG (required by vtls/mbedtls.c for Mbed TLS 3.x) from
 * mbedtls_entropy_func(); with MBEDTLS_ENTROPY_HARDWARE_ALT the Mbed TLS
 * configuration (compat/browser_mbedtls_config.h) routes that to this hook,
 * which uses the kernel CSPRNG. The legacy TLS path shares the same config
 * and therefore also relies on this function once the config is updated.
 */
int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen);
int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen) {
    (void)data;
    if (!olen) return -1;
    *olen = 0;
    if (!output || !len) return 0;
    if (pxe_getrandom(output, len) < 0) return -1;
    *olen = len;
    return 0;
}
#endif

#define BCURL_DEFAULT_TIMEOUT_MS   15000
#define BCURL_DEFAULT_MAX_TOTAL    64
#define BCURL_DEFAULT_MAX_HOST     6
#define BCURL_DEFAULT_MAX_ACTIVE   64
#define BCURL_MAX_HEADER_BLOCK     (1024u * 1024u)
#define BCURL_THREAD_STACK         (512u * 1024u)

typedef struct bcurl_xfer bcurl_xfer_t;

struct bcurl_xfer {
    bcurl_xfer_t *next;
    bcurl_engine_t *engine;
    uint64_t id;
    uint64_t seq;
    bcurl_request_t req;            /* copy; string/body pointers stay borrowed */
    CURL *easy;
    struct curl_slist *hdrs;
    int in_multi;
    int proxy_used;

    /* response header aggregation */
    char *hdr_buf;
    size_t hdr_len;
    size_t hdr_cap;
    int status_from_hdr;
    int64_t content_length;
    int has_content_encoding;

    /* progress / callbacks */
    uint64_t bytes;
    int64_t total_hint;
    int hdr_aborted;
    int body_aborted;
    int cancel_aborted;
    int oom;

    /* allow_insecure retry bookkeeping */
    int insecure_retry_done;
    char retry_error[BNET_MAX_ERROR];
    char retry_subject[128];
    char retry_issuer[128];
    char retry_not_before[24];
    char retry_not_after[24];
};

struct bcurl_engine {
    CURLM *multi;
    pthread_t thread;
    int thread_started;
    int stop;
    pthread_mutex_t mu;
    bcurl_xfer_t *submit_head;
    bcurl_xfer_t *submit_tail;
    uint64_t next_seq;
    int wake_fd;
    int wake_write_fd;
    uint8_t *ca_blob;
    size_t ca_len;
    int max_total_conn;
    int max_host_conn;
    int max_active;

    /* Network-thread-owned lists; counts are updated under mu so diagnostics
     * (bcurl_engine_active/queued) can be read from other threads. */
    bcurl_xfer_t *pending;
    bcurl_xfer_t *active;
    int active_count;
    int queued_count;
};

/* ------------------------------------------------------------------------- */
/* Small string helpers (no locale / libc extensions)                        */
/* ------------------------------------------------------------------------- */
static void bc_copy(char *dst, size_t cap, const char *src) {
    if (!dst || !cap) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static char bc_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int bc_ci_equal(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (bc_lower(*a) != bc_lower(*b)) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* Length-aware case-insensitive prefix check (line buffers are not NUL
 * terminated in curl's header callback). */
static int bc_ci_prefix_n(const char *s, size_t n, const char *prefix) {
    size_t i = 0;
    for (; prefix[i]; i++) {
        if (i >= n) return 0;
        if (bc_lower(s[i]) != bc_lower(prefix[i])) return 0;
    }
    return 1;
}

static int bc_ci_prefix(const char *s, const char *prefix) {
    return s && bc_ci_prefix_n(s, strlen(s), prefix);
}

static int bc_parse_status(const char *line, size_t n) {
    size_t i = 0;
    int v = 0, digits = 0;
    while (i < n && line[i] != ' ') i++;
    while (i < n && line[i] == ' ') i++;
    while (i < n && line[i] >= '0' && line[i] <= '9' && digits < 3) {
        v = v * 10 + (line[i] - '0');
        i++;
        digits++;
    }
    return digits ? v : 0;
}

static int64_t bc_parse_i64(const char *s, size_t n, int *ok) {
    size_t i = 0;
    int64_t v = 0;
    int digits = 0;
    if (ok) *ok = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        if (v < (INT64_MAX - 9) / 10) v = v * 10 + (s[i] - '0');
        i++;
        digits++;
    }
    if (!digits) return -1;
    if (ok) *ok = 1;
    return v;
}

static int bc_url_scheme_ok(const char *url) {
    return url && (bc_ci_prefix(url, "http://") || bc_ci_prefix(url, "https://"));
}

/* ------------------------------------------------------------------------- */
/* Waker: PXE waker handle on target, non-blocking pipe on the host test     */
/* ------------------------------------------------------------------------- */
static int bc_waker_init(bcurl_engine_t *e) {
#ifdef BNET_TRANSPORT_HOST_TEST
    int fds[2];
    if (pipe(fds) != 0) return -1;
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(fds[i], F_GETFL, 0);
        if (fl >= 0) (void)fcntl(fds[i], F_SETFL, fl | O_NONBLOCK);
    }
    e->wake_fd = fds[0];
    e->wake_write_fd = fds[1];
    return 0;
#else
    int h = pxe_sock_waker_open(0);
    if (h < 0) return -1;
    e->wake_fd = h;
    e->wake_write_fd = h;
    return 0;
#endif
}

static void bc_waker_signal(bcurl_engine_t *e) {
#ifdef BNET_TRANSPORT_HOST_TEST
    char c = 1;
    ssize_t r = write(e->wake_write_fd, &c, 1);
    (void)r;
#else
    (void)pxe_sock_waker_write(e->wake_write_fd, 1);
#endif
}

static void bc_waker_drain(bcurl_engine_t *e) {
#ifdef BNET_TRANSPORT_HOST_TEST
    char buf[64];
    while (read(e->wake_fd, buf, sizeof(buf)) > 0) { }
#else
    uint64_t v = 0;
    while (pxe_sock_waker_read(e->wake_fd, &v) == 0) { }
#endif
}

static void bc_waker_close(bcurl_engine_t *e) {
#ifdef BNET_TRANSPORT_HOST_TEST
    if (e->wake_fd >= 0) close(e->wake_fd);
    if (e->wake_write_fd >= 0) close(e->wake_write_fd);
#else
    if (e->wake_fd >= 0) (void)pxe_sock_waker_close(e->wake_fd);
#endif
    e->wake_fd = -1;
    e->wake_write_fd = -1;
}

/* ------------------------------------------------------------------------- */
/* System CA / proxy                                                         */
/* ------------------------------------------------------------------------- */
static int bc_load_ca_system(void **out, size_t *out_len) {
    *out = NULL;
    *out_len = 0;
#ifdef BNET_TRANSPORT_HOST_TEST
    return bcurl_host_load_ca(out, out_len);
#else
    {
        char path[300];
        void *buf = NULL;
        size_t len = 0;
        path[0] = '\0';
        if (!bsys_find_system_file("system\\CAROOTS.PEM", path, sizeof(path)) || !path[0])
            return -1;
        if (bsys_read_file(path, &buf, &len, 4u * 1024u * 1024u) != 0 || !buf || len == 0) {
            free(buf);
            return -1;
        }
        *out = buf;
        *out_len = len;
        return 0;
    }
#endif
}

static int bc_read_proxy(bcurl_proxy_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
#ifdef BNET_TRANSPORT_HOST_TEST
    return bcurl_host_proxy_config(cfg) > 0 ? 1 : 0;
#else
    {
        pxe_net_ctrl_t req;
        pxe_net_ctrl_init(&req, PXE_NET_CTRL_GET_PROXY);
        if (pxe_net_ctrl(&req) != 0) return 0;
        if (req.proxy_type == PXE_NET_PROXY_HTTP) cfg->type = 1;
        else if (req.proxy_type == PXE_NET_PROXY_SOCKS5) cfg->type = 2;
        else return 0;
        bc_copy(cfg->host, sizeof(cfg->host), req.proxy_host);
        bc_copy(cfg->user, sizeof(cfg->user), req.proxy_user);
        bc_copy(cfg->pass, sizeof(cfg->pass), req.proxy_pass);
        bc_copy(cfg->bypass, sizeof(cfg->bypass), req.proxy_bypass);
        cfg->port = (req.proxy_port > 65535u) ? 0 : (uint16_t)req.proxy_port;
        if (!cfg->host[0] || cfg->port == 0) {
            cfg->type = 0;
            return 0;
        }
        return 1;
    }
#endif
}

/* Kernel bypass rules (comma/semicolon/space separated, "*.domain", ".domain",
 * "domain", "*") -> curl NOPROXY list. Rules curl cannot express (e.g.
 * "192.168.*" IP prefixes, CIDR is supported natively by curl) are passed
 * through unchanged; the browser layer should not rely on those forms. */
static void bc_normalize_noproxy(const char *in, char *out, size_t cap) {
    size_t o = 0;
    const char *p = in ? in : "";
    if (!cap) return;
    out[0] = '\0';
    while (*p) {
        while (*p == ',' || *p == ';' || *p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != ',' && *p != ';' && *p != ' ' && *p != '\t') p++;
        size_t n = (size_t)(p - s);
        if (n == 1 && s[0] == '*') {
            bc_copy(out, cap, "*");
            return;
        }
        if (n >= 2 && s[0] == '*' && s[1] == '.') { s++; n--; }
        while (n > 0 && s[n - 1] == '.') n--;
        if (n > 0 && s[0] == '.') { s++; n--; }
        if (!n) continue;
        if (o && o + 1 < cap) out[o++] = ',';
        for (size_t i = 0; i < n && o + 1 < cap; i++) out[o++] = bc_lower(s[i]);
    }
    out[o] = '\0';
}

static void bc_apply_proxy(CURL *easy, int *proxy_used) {
    bcurl_proxy_config_t cfg;
    *proxy_used = 0;
    if (!bc_read_proxy(&cfg)) {
        /* Explicitly disable proxy + environment proxy variables. */
        curl_easy_setopt(easy, CURLOPT_PROXY, "");
        return;
    }
    {
        char proxy[160];
        snprintf(proxy, sizeof(proxy), "%s%s:%u",
                 cfg.type == 2 ? "socks5h://" : "http://",
                 cfg.host, (unsigned)cfg.port);
        curl_easy_setopt(easy, CURLOPT_PROXY, proxy);
        if (cfg.user[0] || cfg.pass[0]) {
            curl_easy_setopt(easy, CURLOPT_PROXYUSERNAME, cfg.user);
            curl_easy_setopt(easy, CURLOPT_PROXYPASSWORD, cfg.pass);
        }
        if (cfg.bypass[0]) {
            char nop[160];
            bc_normalize_noproxy(cfg.bypass, nop, sizeof(nop));
            if (nop[0]) curl_easy_setopt(easy, CURLOPT_NOPROXY, nop);
        }
        *proxy_used = 1;
    }
}

/* ------------------------------------------------------------------------- */
/* Request header list                                                       */
/* ------------------------------------------------------------------------- */
static struct curl_slist *bc_make_headers(const char *block, int *oom) {
    struct curl_slist *list = NULL;
    int has_expect = 0;
    const char *p = block ? block : "";
    *oom = 0;
    while (*p) {
        const char *e = p;
        size_t len;
        char *line;
        struct curl_slist *nl;
        while (*e && *e != '\n') e++;
        len = (size_t)(e - p);
        if (len && p[len - 1] == '\r') len--;
        if (len) {
            if (bc_ci_prefix_n(p, len, "expect:")) has_expect = 1;
            line = (char *)malloc(len + 1);
            if (!line) goto oom;
            memcpy(line, p, len);
            line[len] = '\0';
            nl = curl_slist_append(list, line);
            free(line);
            if (!nl) goto oom;
            list = nl;
        }
        p = *e ? e + 1 : e;
    }
    if (!has_expect) {
        /* Suppress curl's automatic "Expect: 100-continue" for large POSTs. */
        struct curl_slist *nl = curl_slist_append(list, "Expect:");
        if (!nl) goto oom;
        list = nl;
    }
    return list;
oom:
    *oom = 1;
    curl_slist_free_all(list);
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* curl callbacks (network thread)                                           */
/* ------------------------------------------------------------------------- */
static int bc_hdr_append(bcurl_xfer_t *x, const char *data, size_t n) {
    if (x->hdr_len + n + 1 > x->hdr_cap) {
        size_t ncap = x->hdr_cap ? x->hdr_cap * 2 : 1024;
        char *nb;
        while (ncap < x->hdr_len + n + 1) ncap *= 2;
        if (ncap > BCURL_MAX_HEADER_BLOCK) return -1;
        nb = (char *)realloc(x->hdr_buf, ncap);
        if (!nb) return -1;
        x->hdr_buf = nb;
        x->hdr_cap = ncap;
    }
    memcpy(x->hdr_buf + x->hdr_len, data, n);
    x->hdr_len += n;
    x->hdr_buf[x->hdr_len] = '\0';
    return 0;
}

static size_t bc_cb_header(char *buf, size_t size, size_t nitems, void *ud) {
    bcurl_xfer_t *x = (bcurl_xfer_t *)ud;
    size_t n = size * nitems;
    int blank;
    if (!x || !n) return 0;
    if (bc_hdr_append(x, buf, n) != 0) {
        x->oom = 1;
        return 0;
    }
    blank = (n == 1 && (buf[0] == '\n' || buf[0] == '\r')) ||
            (n == 2 && buf[0] == '\r' && buf[1] == '\n');
    if (blank) {
        int st = x->status_from_hdr;
        x->total_hint = (st >= 200 && !x->has_content_encoding) ? x->content_length : -1;
        if (x->req.cb.on_headers) {
            int rc = x->req.cb.on_headers(x->req.cb.user, st, x->hdr_buf, x->hdr_len);
            if (rc) {
                x->hdr_aborted = 1;
                return 0;
            }
        }
        x->hdr_len = 0;
        if (x->hdr_buf) x->hdr_buf[0] = '\0';
        x->status_from_hdr = 0;
        x->content_length = -1;
        x->has_content_encoding = 0;
        return n;
    }
    if (bc_ci_prefix_n(buf, n, "http/")) {
        x->status_from_hdr = bc_parse_status(buf, n);
        x->content_length = -1;
        x->has_content_encoding = 0;
    } else if (bc_ci_prefix_n(buf, n, "content-length:")) {
        int ok = 0;
        int64_t v = bc_parse_i64(buf + 15, n > 15 ? n - 15 : 0, &ok);
        if (ok) x->content_length = v;
    } else if (bc_ci_prefix_n(buf, n, "content-encoding:")) {
        size_t i = 17;
        while (i < n && (buf[i] == ' ' || buf[i] == '\t')) i++;
        size_t j = i;
        while (j < n && buf[j] != '\r' && buf[j] != '\n') j++;
        if (j > i && !(j - i == 8 && bc_ci_prefix_n(buf + i, j - i, "identity")))
            x->has_content_encoding = 1;
    }
    return n;
}

static size_t bc_cb_body(char *ptr, size_t size, size_t nmemb, void *ud) {
    bcurl_xfer_t *x = (bcurl_xfer_t *)ud;
    size_t n = size * nmemb;
    if (!x || !n) return 0;
    x->bytes += n;
    if (x->req.cb.on_body) {
        if (x->req.cb.on_body(x->req.cb.user, (const uint8_t *)ptr, n) != 0) {
            x->body_aborted = 1;
            return 0;
        }
    }
    if (x->req.cb.on_progress)
        x->req.cb.on_progress(x->req.cb.user, x->bytes, x->total_hint);
    return n;
}

static int bc_cb_xferinfo(void *ud, curl_off_t dltotal, curl_off_t dlnow,
                          curl_off_t ultotal, curl_off_t ulnow) {
    bcurl_xfer_t *x = (bcurl_xfer_t *)ud;
    (void)dltotal;
    (void)dlnow;
    (void)ultotal;
    (void)ulnow;
    if (!x) return 0;
    if (x->req.cb.is_canceled && x->req.cb.is_canceled(x->req.cb.user)) {
        x->cancel_aborted = 1;
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Result building                                                           */
/* ------------------------------------------------------------------------- */
static int bc_map_error(CURLcode code, int aborted, int oom) {
    if (oom) return BNET_ERR_NOMEM;
    if (aborted) return BNET_ERR_ABORTED;
    switch (code) {
    case CURLE_OK: return BNET_OK;
    case CURLE_URL_MALFORMAT: return BNET_ERR_INVALID;
    case CURLE_UNSUPPORTED_PROTOCOL: return BNET_ERR_UNSUPPORTED;
    case CURLE_COULDNT_RESOLVE_PROXY:
    case CURLE_COULDNT_RESOLVE_HOST: return BNET_ERR_DNS;
    case CURLE_COULDNT_CONNECT: return BNET_ERR_CONNECT;
    case CURLE_OPERATION_TIMEDOUT: return BNET_ERR_TIMEOUT;
    case CURLE_SSL_CONNECT_ERROR:
    case CURLE_SSL_CIPHER:
    case CURLE_SSL_ENGINE_NOTFOUND:
    case CURLE_SSL_ENGINE_SETFAILED:
    case CURLE_SSL_ENGINE_INITFAILED:
    case CURLE_SSL_CERTPROBLEM:
    case CURLE_USE_SSL_FAILED:
    case CURLE_SSL_CACERT_BADFILE:
    case CURLE_SSL_SHUTDOWN_FAILED: return BNET_ERR_TLS;
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_ISSUER_ERROR:
    case CURLE_SSL_INVALIDCERTSTATUS:
    case CURLE_SSL_PINNEDPUBKEYNOTMATCH: return BNET_ERR_CERT;
    case CURLE_PROXY: return BNET_ERR_PROXY;
    case CURLE_OUT_OF_MEMORY: return BNET_ERR_NOMEM;
    case CURLE_BAD_CONTENT_ENCODING: return BNET_ERR_DECODE;
    case CURLE_ABORTED_BY_CALLBACK: return BNET_ERR_ABORTED;
    case CURLE_HTTP2:
    case CURLE_HTTP2_STREAM:
    case CURLE_WEIRD_SERVER_REPLY: return BNET_ERR_HTTP;
    case CURLE_GOT_NOTHING:
    case CURLE_SEND_ERROR:
    case CURLE_RECV_ERROR:
    case CURLE_PARTIAL_FILE:
    case CURLE_WRITE_ERROR:
    case CURLE_SEND_FAIL_REWIND: return BNET_ERR_IO;
    default: return BNET_ERR_IO;
    }
}

static void bc_trim_copy(char *dst, size_t cap, const char *s) {
    size_t n;
    if (!dst || !cap) return;
    dst[0] = '\0';
    if (!s) return;
    while (*s == ' ' || *s == '\t') s++;
    n = strlen(s);
    while (n && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(dst, s, n);
    dst[n] = '\0';
}

static void bc_fill_certinfo(CURL *easy, bcurl_result_t *r) {
    struct curl_certinfo *ci = NULL;
    struct curl_slist *n;
    if (curl_easy_getinfo(easy, CURLINFO_CERTINFO, &ci) != CURLE_OK || !ci ||
        ci->num_of_certs < 1 || !ci->certinfo || !ci->certinfo[0])
        return;
    for (n = ci->certinfo[0]; n; n = n->next) {
        const char *s = n->data;
        if (!s) continue;
        if (bc_ci_prefix(s, "subject:")) bc_trim_copy(r->cert_subject, sizeof(r->cert_subject), s + 8);
        else if (bc_ci_prefix(s, "issuer:")) bc_trim_copy(r->cert_issuer, sizeof(r->cert_issuer), s + 7);
        else if (bc_ci_prefix(s, "start date:")) bc_trim_copy(r->cert_not_before, sizeof(r->cert_not_before), s + 11);
        else if (bc_ci_prefix(s, "expire date:")) bc_trim_copy(r->cert_not_after, sizeof(r->cert_not_after), s + 12);
    }
}

static void bc_result_init(bcurl_result_t *r) {
    memset(r, 0, sizeof(*r));
    r->error = BNET_OK;
}

static void bc_fill_result(bcurl_xfer_t *x, CURLcode code, bcurl_result_t *r) {
    CURL *easy = x->easy;
    int aborted = x->hdr_aborted || x->body_aborted || x->cancel_aborted;
    bc_result_init(r);
    r->bytes_received = x->bytes;
    r->proxy_used = x->proxy_used;
    if (easy) {
        long status = 0, httpv = 0, nconn = 0;
        const char *s = NULL;
        curl_off_t us = 0;
        if (curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status) == CURLE_OK)
            r->status = (int)status;
        if (curl_easy_getinfo(easy, CURLINFO_EFFECTIVE_URL, &s) == CURLE_OK && s)
            bc_copy(r->final_url, sizeof(r->final_url), s);
        if (curl_easy_getinfo(easy, CURLINFO_CONTENT_TYPE, &s) == CURLE_OK && s)
            bc_copy(r->content_type, sizeof(r->content_type), s);
        if (curl_easy_getinfo(easy, CURLINFO_HTTP_VERSION, &httpv) == CURLE_OK) {
            if (httpv == CURL_HTTP_VERSION_1_0) bc_copy(r->http_version, sizeof(r->http_version), "HTTP/1.0");
            else if (httpv == CURL_HTTP_VERSION_1_1) bc_copy(r->http_version, sizeof(r->http_version), "HTTP/1.1");
            else if (httpv == CURL_HTTP_VERSION_2_0) bc_copy(r->http_version, sizeof(r->http_version), "h2");
            else if (httpv == CURL_HTTP_VERSION_3) bc_copy(r->http_version, sizeof(r->http_version), "h3");
        }
        if (curl_easy_getinfo(easy, CURLINFO_TOTAL_TIME_T, &us) == CURLE_OK && us > 0)
            r->time_total_ms = (uint64_t)(us / 1000);
        if (curl_easy_getinfo(easy, CURLINFO_NUM_CONNECTS, &nconn) == CURLE_OK)
            r->reused_connection = (nconn == 0 && r->status > 0) ? 1 : 0;
        bc_fill_certinfo(easy, r);
    }
    if (!r->final_url[0]) bc_copy(r->final_url, sizeof(r->final_url), x->req.url);
    if (code == CURLE_OK) {
        r->error = aborted ? BNET_ERR_ABORTED : BNET_OK;
    } else {
        r->error = bc_map_error(code, aborted, x->oom);
    }
    if (r->error != BNET_OK) {
        if (aborted) bc_copy(r->error_text, sizeof(r->error_text), "request aborted by callback");
        else if (x->oom) bc_copy(r->error_text, sizeof(r->error_text), "out of memory");
        else bc_copy(r->error_text, sizeof(r->error_text), curl_easy_strerror(code));
    }
}

/* Complete a transfer that never reached curl (validation, queue cancel,
 * engine shutdown, easy init/add failure). */
static void bc_complete_error(bcurl_engine_t *e, bcurl_xfer_t *x, int err, const char *text) {
    bcurl_result_t r;
    (void)e;
    bc_result_init(&r);
    r.error = err;
    bc_copy(r.error_text, sizeof(r.error_text), text ? text : "");
    bc_copy(r.final_url, sizeof(r.final_url), x->req.url);
    r.bytes_received = x->bytes;
    if (x->req.cb.on_complete) x->req.cb.on_complete(x->req.cb.user, &r);
    if (x->easy) curl_easy_cleanup(x->easy);
    if (x->hdrs) curl_slist_free_all(x->hdrs);
    free(x->hdr_buf);
    free(x);
}

/* ------------------------------------------------------------------------- */
/* Easy handle setup                                                         */
/* ------------------------------------------------------------------------- */
static int bc_build_easy(bcurl_engine_t *e, bcurl_xfer_t *x) {
    CURL *easy = curl_easy_init();
    struct curl_slist *hdrs;
    int oom = 0;
    int timeout, connect_timeout;
    int kind = 0; /* 0 GET, 1 POST, 2 HEAD, 3 custom */
    const char *m;

    if (!easy) return BNET_ERR_NOMEM;
    x->easy = easy;

    hdrs = bc_make_headers(x->req.headers, &oom);
    if (!hdrs) {
        if (oom) return BNET_ERR_NOMEM;
        return BNET_ERR_INVALID;
    }
    x->hdrs = hdrs;

    timeout = (x->req.timeout_ms > 0) ? x->req.timeout_ms : BCURL_DEFAULT_TIMEOUT_MS;
    connect_timeout = (x->req.connect_timeout_ms > 0) ? x->req.connect_timeout_ms :
                      (timeout < 10000 ? timeout : 10000);

    curl_easy_setopt(easy, CURLOPT_URL, x->req.url);
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 0L);
    curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(easy, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_2TLS);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(easy, CURLOPT_CERTINFO, 1L);
    curl_easy_setopt(easy, CURLOPT_SSL_SESSIONID_CACHE, 1L);
    curl_easy_setopt(easy, CURLOPT_TCP_NODELAY, 1L);
    curl_easy_setopt(easy, CURLOPT_PIPEWAIT, 1L);
    curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(easy, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, (long)timeout);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, (long)connect_timeout);

    if (e->ca_blob && e->ca_len) {
        struct curl_blob b;
        b.data = e->ca_blob;
        b.len = e->ca_len;
        b.flags = CURL_BLOB_NOCOPY;
        curl_easy_setopt(easy, CURLOPT_CAINFO_BLOB, &b);
    }

    curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, bc_cb_header);
    curl_easy_setopt(easy, CURLOPT_HEADERDATA, x);
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, bc_cb_body);
    curl_easy_setopt(easy, CURLOPT_WRITEDATA, x);
    curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, bc_cb_xferinfo);
    curl_easy_setopt(easy, CURLOPT_XFERINFODATA, x);
    curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(easy, CURLOPT_PRIVATE, x);

    m = (x->req.method_name && x->req.method_name[0]) ? x->req.method_name : NULL;
    if (m) {
        if (bc_ci_equal(m, "GET")) kind = 0;
        else if (bc_ci_equal(m, "POST")) kind = 1;
        else if (bc_ci_equal(m, "HEAD")) kind = 2;
        else kind = 3;
    } else {
        kind = (x->req.method == BNET_METHOD_POST) ? 1 : 0;
    }
    if (kind == 1) {
        const char *data = x->req.body ? (const char *)x->req.body : "";
        curl_easy_setopt(easy, CURLOPT_POSTFIELDS, data);
        curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)x->req.body_len);
        curl_easy_setopt(easy, CURLOPT_POST, 1L);
    } else if (kind == 2) {
        curl_easy_setopt(easy, CURLOPT_NOBODY, 1L);
    } else if (kind == 3) {
        curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, m);
        if (x->req.body || x->req.body_len) {
            curl_easy_setopt(easy, CURLOPT_POSTFIELDS, x->req.body ? (const char *)x->req.body : "");
            curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)x->req.body_len);
        }
    } else {
        curl_easy_setopt(easy, CURLOPT_HTTPGET, 1L);
    }

    bc_apply_proxy(easy, &x->proxy_used);
    return BNET_OK;
}

/* ------------------------------------------------------------------------- */
/* Engine internals (network thread)                                         */
/* ------------------------------------------------------------------------- */
static void bc_pending_insert(bcurl_engine_t *e, bcurl_xfer_t *x) {
    bcurl_xfer_t **pp = &e->pending;
    while (*pp) {
        bcurl_xfer_t *cur = *pp;
        int before = (cur->req.priority > x->req.priority) ||
                     (cur->req.priority == x->req.priority && cur->seq > x->seq);
        if (before) break;
        pp = &cur->next;
    }
    x->next = *pp;
    *pp = x;
    pthread_mutex_lock(&e->mu);
    e->queued_count++;
    pthread_mutex_unlock(&e->mu);
}

static void bc_active_remove(bcurl_engine_t *e, bcurl_xfer_t *x) {
    bcurl_xfer_t **pp = &e->active;
    while (*pp) {
        if (*pp == x) {
            *pp = x->next;
            break;
        }
        pp = &(*pp)->next;
    }
    x->next = NULL;
    pthread_mutex_lock(&e->mu);
    e->active_count--;
    pthread_mutex_unlock(&e->mu);
}

static void bc_queued_dec(bcurl_engine_t *e) {
    pthread_mutex_lock(&e->mu);
    e->queued_count--;
    pthread_mutex_unlock(&e->mu);
}

static void bc_active_inc(bcurl_engine_t *e) {
    pthread_mutex_lock(&e->mu);
    e->active_count++;
    pthread_mutex_unlock(&e->mu);
}

static void bc_collect_submits(bcurl_engine_t *e) {
    bcurl_xfer_t *list;
    pthread_mutex_lock(&e->mu);
    list = e->submit_head;
    e->submit_head = NULL;
    e->submit_tail = NULL;
    pthread_mutex_unlock(&e->mu);
    while (list) {
        bcurl_xfer_t *x = list;
        list = list->next;
        x->next = NULL;
        if (x->req.cb.is_canceled && x->req.cb.is_canceled(x->req.cb.user)) {
            bc_complete_error(e, x, BNET_ERR_ABORTED, "request canceled before start");
            continue;
        }
        bc_pending_insert(e, x);
    }
}

static void bc_promote(bcurl_engine_t *e) {
    for (;;) {
        bcurl_xfer_t *x;
        int rc;
        if (e->active_count >= e->max_active || !e->pending) break;
        x = e->pending;
        e->pending = x->next;
        x->next = NULL;
        bc_queued_dec(e);
        if (x->req.cb.is_canceled && x->req.cb.is_canceled(x->req.cb.user)) {
            bc_complete_error(e, x, BNET_ERR_ABORTED, "request canceled in queue");
            continue;
        }
        rc = bc_build_easy(e, x);
        if (rc != BNET_OK) {
            bc_complete_error(e, x, rc, rc == BNET_ERR_NOMEM ? "out of memory" : "could not initialize request");
            continue;
        }
        if (curl_multi_add_handle(e->multi, x->easy) != CURLM_OK) {
            bc_complete_error(e, x, BNET_ERR_IO, "could not add transfer to multi handle");
            continue;
        }
        x->in_multi = 1;
        x->next = e->active;
        e->active = x;
        bc_active_inc(e);
    }
}

static void bc_cancel_pending(bcurl_engine_t *e) {
    bcurl_xfer_t **pp = &e->pending;
    while (*pp) {
        bcurl_xfer_t *x = *pp;
        if (x->req.cb.is_canceled && x->req.cb.is_canceled(x->req.cb.user)) {
            *pp = x->next;
            x->next = NULL;
            bc_queued_dec(e);
            bc_complete_error(e, x, BNET_ERR_ABORTED, "request canceled in queue");
        } else {
            pp = &x->next;
        }
    }
}

static void bc_reset_transfer(bcurl_xfer_t *x) {
    x->hdr_len = 0;
    if (x->hdr_buf) x->hdr_buf[0] = '\0';
    x->status_from_hdr = 0;
    x->content_length = -1;
    x->has_content_encoding = 0;
    x->bytes = 0;
    x->total_hint = -1;
    x->hdr_aborted = x->body_aborted = x->cancel_aborted = 0;
    x->oom = 0;
}

static void bc_handle_done(bcurl_engine_t *e, CURL *easy, CURLcode code) {
    char *priv = NULL;
    bcurl_xfer_t *x;
    bcurl_result_t res;

    if (curl_easy_getinfo(easy, CURLINFO_PRIVATE, &priv) != CURLE_OK || !priv) return;
    x = (bcurl_xfer_t *)priv;

    bc_fill_result(x, code, &res);

    /* One-shot retry without certificate verification. */
    if (code != CURLE_OK && !x->insecure_retry_done && x->req.allow_insecure &&
        res.error == BNET_ERR_CERT) {
        x->insecure_retry_done = 1;
        bc_copy(x->retry_error, sizeof(x->retry_error), res.error_text);
        bc_copy(x->retry_subject, sizeof(x->retry_subject), res.cert_subject);
        bc_copy(x->retry_issuer, sizeof(x->retry_issuer), res.cert_issuer);
        bc_copy(x->retry_not_before, sizeof(x->retry_not_before), res.cert_not_before);
        bc_copy(x->retry_not_after, sizeof(x->retry_not_after), res.cert_not_after);
        bc_reset_transfer(x);
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 0L);
        curl_multi_remove_handle(e->multi, easy);
        x->in_multi = 0;
        if (curl_multi_add_handle(e->multi, easy) == CURLM_OK) {
            x->in_multi = 1;
            return; /* remains active; transfer restarts on next perform */
        }
        /* Fall through and complete as an error (re-add failed). */
        res.error = BNET_ERR_IO;
        bc_copy(res.error_text, sizeof(res.error_text), "could not restart request after certificate error");
    }

    if (x->insecure_retry_done) {
        res.cert_warning = 1;
        if (res.error == BNET_OK) {
            snprintf(res.cert_warning_text, sizeof(res.cert_warning_text),
                     "TLS certificate verification was disabled after: %.110s",
                     x->retry_error);
        } else {
            snprintf(res.cert_warning_text, sizeof(res.cert_warning_text),
                     "TLS certificate verification was disabled; %s", res.error_text);
        }
        if (!res.cert_subject[0]) bc_copy(res.cert_subject, sizeof(res.cert_subject), x->retry_subject);
        if (!res.cert_issuer[0]) bc_copy(res.cert_issuer, sizeof(res.cert_issuer), x->retry_issuer);
        if (!res.cert_not_before[0]) bc_copy(res.cert_not_before, sizeof(res.cert_not_before), x->retry_not_before);
        if (!res.cert_not_after[0]) bc_copy(res.cert_not_after, sizeof(res.cert_not_after), x->retry_not_after);
    }

    curl_multi_remove_handle(e->multi, easy);
    x->in_multi = 0;
    bc_active_remove(e, x);

    if (x->req.cb.on_complete) x->req.cb.on_complete(x->req.cb.user, &res);

    if (x->easy) curl_easy_cleanup(x->easy);
    if (x->hdrs) curl_slist_free_all(x->hdrs);
    free(x->hdr_buf);
    free(x);
}

static void bc_drain_messages(bcurl_engine_t *e) {
    for (;;) {
        int left = 0;
        CURLMsg *msg = curl_multi_info_read(e->multi, &left);
        if (!msg) break;
        if (msg->msg != CURLMSG_DONE) continue;
        bc_handle_done(e, msg->easy_handle, msg->data.result);
    }
}

static void *bc_thread_main(void *arg) {
    bcurl_engine_t *e = (bcurl_engine_t *)arg;
    for (;;) {
        int stop;
        int running = 0;
        int nf = 0;
        int timeout;
        struct curl_waitfd wf;

        pthread_mutex_lock(&e->mu);
        stop = e->stop;
        pthread_mutex_unlock(&e->mu);
        if (stop) break;

        bc_collect_submits(e);
        bc_promote(e);

        (void)curl_multi_perform(e->multi, &running);
        bc_drain_messages(e);
        bc_promote(e);
        bc_cancel_pending(e);

        wf.fd = e->wake_fd;
        wf.events = CURL_WAIT_POLLIN;
        wf.revents = 0;
        timeout = e->queued_count > 0 ? 250 : 1000;
        (void)curl_multi_poll(e->multi, &wf, 1, timeout, &nf);
        if (wf.revents & CURL_WAIT_POLLIN) bc_waker_drain(e);
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* Public async engine API                                                   */
/* ------------------------------------------------------------------------- */
void bcurl_request_init(bcurl_request_t *req) {
    if (!req) return;
    memset(req, 0, sizeof(*req));
    req->struct_size = (uint32_t)sizeof(*req);
    req->method = BNET_METHOD_GET;
    req->timeout_ms = BCURL_DEFAULT_TIMEOUT_MS;
    req->allow_insecure = 0;
}

bcurl_engine_t *bcurl_engine_new(const bcurl_engine_options_t *opts) {
    bcurl_engine_t *e;
    pthread_attr_t attr;
    int have_attr = 0;

    e = (bcurl_engine_t *)calloc(1, sizeof(*e));
    if (!e) return NULL;
    e->wake_fd = -1;
    e->wake_write_fd = -1;
    e->max_total_conn = BCURL_DEFAULT_MAX_TOTAL;
    e->max_host_conn = BCURL_DEFAULT_MAX_HOST;
    e->max_active = BCURL_DEFAULT_MAX_ACTIVE;
    if (opts) {
        if (opts->max_total_connections > 0) e->max_total_conn = opts->max_total_connections;
        if (opts->max_host_connections > 0) e->max_host_conn = opts->max_host_connections;
        if (opts->max_active > 0) e->max_active = opts->max_active;
        if (opts->ca_blob && opts->ca_blob_len) {
            e->ca_blob = (uint8_t *)malloc(opts->ca_blob_len);
            if (!e->ca_blob) goto fail;
            memcpy(e->ca_blob, opts->ca_blob, opts->ca_blob_len);
            e->ca_len = opts->ca_blob_len;
        }
    }
    if (!e->ca_blob) {
        void *buf = NULL;
        size_t len = 0;
        if (bc_load_ca_system(&buf, &len) == 0 && buf && len) {
            e->ca_blob = (uint8_t *)buf;
            e->ca_len = len;
        }
    }

    if (pthread_mutex_init(&e->mu, NULL) != 0) goto fail;
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        pthread_mutex_destroy(&e->mu);
        goto fail;
    }
    e->multi = curl_multi_init();
    if (!e->multi) {
        pthread_mutex_destroy(&e->mu);
        goto fail;
    }
    curl_multi_setopt(e->multi, CURLMOPT_MAX_TOTAL_CONNECTIONS, (long)e->max_total_conn);
    curl_multi_setopt(e->multi, CURLMOPT_MAX_HOST_CONNECTIONS, (long)e->max_host_conn);
    curl_multi_setopt(e->multi, CURLMOPT_MAXCONNECTS, (long)(e->max_total_conn * 2));
    curl_multi_setopt(e->multi, CURLMOPT_PIPELINING, (long)CURLPIPE_MULTIPLEX);
    curl_multi_setopt(e->multi, CURLMOPT_MAX_CONCURRENT_STREAMS, 100L);

    if (bc_waker_init(e) != 0) {
        curl_multi_cleanup(e->multi);
        pthread_mutex_destroy(&e->mu);
        goto fail;
    }

    (void)pthread_attr_init(&attr);
    have_attr = 1;
    (void)pthread_attr_setstacksize(&attr, BCURL_THREAD_STACK);
    if (pthread_create(&e->thread, &attr, bc_thread_main, e) != 0) {
        pthread_attr_destroy(&attr);
        bc_waker_close(e);
        curl_multi_cleanup(e->multi);
        pthread_mutex_destroy(&e->mu);
        goto fail;
    }
    pthread_attr_destroy(&attr);
    e->thread_started = 1;
    return e;

fail:
    (void)have_attr;
    free(e->ca_blob);
    free(e);
    return NULL;
}

bcurl_engine_t *bcurl_engine_new_system(void) {
    return bcurl_engine_new(NULL);
}

static void bc_reap_list(bcurl_engine_t *e, bcurl_xfer_t *list) {
    while (list) {
        bcurl_xfer_t *x = list;
        list = list->next;
        x->next = NULL;
        if (x->in_multi && x->easy) {
            curl_multi_remove_handle(e->multi, x->easy);
            x->in_multi = 0;
        }
        bc_complete_error(e, x, BNET_ERR_ABORTED, "transport stopped");
    }
}

void bcurl_engine_free(bcurl_engine_t *e) {
    if (!e) return;
    pthread_mutex_lock(&e->mu);
    e->stop = 1;
    pthread_mutex_unlock(&e->mu);
    if (e->thread_started) {
        bc_waker_signal(e);
        pthread_join(e->thread, NULL);
    }
    /* Reap everything that is left: queued submits, pending queue, active. */
    {
        bcurl_xfer_t *list;
        pthread_mutex_lock(&e->mu);
        list = e->submit_head;
        e->submit_head = e->submit_tail = NULL;
        pthread_mutex_unlock(&e->mu);
        bc_reap_list(e, list);
    }
    bc_reap_list(e, e->pending);
    e->pending = NULL;
    bc_reap_list(e, e->active);
    e->active = NULL;

    if (e->multi) curl_multi_cleanup(e->multi);
    bc_waker_close(e);
    free(e->ca_blob);
    pthread_mutex_destroy(&e->mu);
    free(e);
}

int bcurl_engine_submit(bcurl_engine_t *e, const bcurl_request_t *req, uint64_t *out_id) {
    bcurl_xfer_t *x;
    if (!e || !req) return BNET_ERR_INVALID;
    if (req->struct_size && req->struct_size != sizeof(bcurl_request_t)) return BNET_ERR_INVALID;
    if (!req->url || !req->url[0]) return BNET_ERR_INVALID;
    if (!bc_url_scheme_ok(req->url)) return BNET_ERR_UNSUPPORTED;
    if (!req->cb.on_complete) return BNET_ERR_INVALID;

    x = (bcurl_xfer_t *)calloc(1, sizeof(*x));
    if (!x) return BNET_ERR_NOMEM;
    x->engine = e;
    x->req = *req;
    x->req.struct_size = (uint32_t)sizeof(bcurl_request_t);
    x->total_hint = -1;
    x->content_length = -1;

    pthread_mutex_lock(&e->mu);
    x->id = ++e->next_seq;
    x->seq = x->id;
    if (e->submit_tail) e->submit_tail->next = x;
    else e->submit_head = x;
    e->submit_tail = x;
    pthread_mutex_unlock(&e->mu);

    bc_waker_signal(e);
    if (out_id) *out_id = x->id;
    return BNET_OK;
}

int bcurl_engine_active(const bcurl_engine_t *e) {
    int n;
    if (!e) return 0;
    pthread_mutex_lock((pthread_mutex_t *)&e->mu);
    n = e->active_count;
    pthread_mutex_unlock((pthread_mutex_t *)&e->mu);
    return n;
}

int bcurl_engine_queued(const bcurl_engine_t *e) {
    int n;
    if (!e) return 0;
    pthread_mutex_lock((pthread_mutex_t *)&e->mu);
    n = e->queued_count;
    pthread_mutex_unlock((pthread_mutex_t *)&e->mu);
    return n;
}

const char *bcurl_strerror(int rc) {
    switch (rc) {
    case BNET_OK: return "ok";
    case BNET_ERR_INVALID: return "invalid request";
    case BNET_ERR_NOMEM: return "out of memory";
    case BNET_ERR_DNS: return "host resolution failed";
    case BNET_ERR_CONNECT: return "connect failed";
    case BNET_ERR_TIMEOUT: return "timed out";
    case BNET_ERR_TLS: return "TLS error";
    case BNET_ERR_CERT: return "certificate verification failed";
    case BNET_ERR_PROXY: return "proxy error";
    case BNET_ERR_HTTP: return "HTTP protocol error";
    case BNET_ERR_TOO_LARGE: return "body too large";
    case BNET_ERR_DECODE: return "content decoding failed";
    case BNET_ERR_ABORTED: return "aborted";
    case BNET_ERR_IO: return "I/O error";
    case BNET_ERR_UNSUPPORTED: return "unsupported";
    default: return "unknown error";
    }
}

/* ------------------------------------------------------------------------- */
/* net/transport.h seam: synchronous one-hop fetch backed by a shared engine  */
/* ------------------------------------------------------------------------- */
typedef struct bc_fetch_ctx {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int done;
    bnet_transport_callbacks_t outer;
    bcurl_result_t result;
} bc_fetch_ctx_t;

static int bc_fetch_on_headers(void *user, int status, const char *block, size_t len) {
    bc_fetch_ctx_t *c = (bc_fetch_ctx_t *)user;
    return c->outer.on_headers ? c->outer.on_headers(c->outer.user, status, block, len) : 0;
}

static int bc_fetch_on_body(void *user, const uint8_t *data, size_t len) {
    bc_fetch_ctx_t *c = (bc_fetch_ctx_t *)user;
    return c->outer.on_body ? c->outer.on_body(c->outer.user, data, len) : 0;
}

static void bc_fetch_on_progress(void *user, uint64_t received, int64_t total) {
    bc_fetch_ctx_t *c = (bc_fetch_ctx_t *)user;
    if (c->outer.on_progress) c->outer.on_progress(c->outer.user, received, total);
}

static int bc_fetch_is_canceled(void *user) {
    bc_fetch_ctx_t *c = (bc_fetch_ctx_t *)user;
    return c->outer.is_canceled ? c->outer.is_canceled(c->outer.user) : 0;
}

static void bc_fetch_on_complete(void *user, const bcurl_result_t *r) {
    bc_fetch_ctx_t *c = (bc_fetch_ctx_t *)user;
    pthread_mutex_lock(&c->mu);
    c->result = *r;
    c->done = 1;
    pthread_cond_signal(&c->cv);
    pthread_mutex_unlock(&c->mu);
}

static pthread_mutex_t g_shared_mu = PTHREAD_MUTEX_INITIALIZER;
static bcurl_engine_t *g_shared_engine;

static bcurl_engine_t *bc_shared_engine(void) {
    bcurl_engine_t *e;
    pthread_mutex_lock(&g_shared_mu);
    if (!g_shared_engine) g_shared_engine = bcurl_engine_new_system();
    e = g_shared_engine;
    pthread_mutex_unlock(&g_shared_mu);
    return e;
}

static int bc_ops_fetch(const bnet_transport_ops_t *self, const bnet_transport_request_t *req,
                        bnet_transport_response_t *resp) {
    bcurl_engine_t *e;
    bc_fetch_ctx_t ctx;
    bcurl_request_t br;
    int rc;
    uint64_t id = 0;
    (void)self;

    if (!req || !resp || !req->url || !req->url[0]) return BNET_ERR_INVALID;
    memset(resp, 0, sizeof(*resp));
    resp->struct_size = (uint32_t)sizeof(*resp);

    e = bc_shared_engine();
    if (!e) return BNET_ERR_NOMEM;

    memset(&ctx, 0, sizeof(ctx));
    if (pthread_mutex_init(&ctx.mu, NULL) != 0) return BNET_ERR_NOMEM;
    if (pthread_cond_init(&ctx.cv, NULL) != 0) {
        pthread_mutex_destroy(&ctx.mu);
        return BNET_ERR_NOMEM;
    }
    ctx.outer = req->cb;

    bcurl_request_init(&br);
    br.method = req->method;
    br.method_name = req->method_name;
    br.url = req->url;
    br.headers = req->headers;
    br.body = req->body;
    br.body_len = req->body_len;
    br.timeout_ms = req->timeout_ms;
    br.allow_insecure = req->allow_insecure;
    br.priority = req->priority;
    br.resource_type = req->resource_type;
    br.cb.user = &ctx;
    br.cb.on_headers = bc_fetch_on_headers;
    br.cb.on_body = bc_fetch_on_body;
    br.cb.on_progress = bc_fetch_on_progress;
    br.cb.is_canceled = bc_fetch_is_canceled;
    br.cb.on_complete = bc_fetch_on_complete;
    (void)id;

    rc = bcurl_engine_submit(e, &br, &id);
    if (rc != BNET_OK) {
        pthread_cond_destroy(&ctx.cv);
        pthread_mutex_destroy(&ctx.mu);
        return rc;
    }

    pthread_mutex_lock(&ctx.mu);
    while (!ctx.done) pthread_cond_wait(&ctx.cv, &ctx.mu);
    pthread_mutex_unlock(&ctx.mu);

    {
        const bcurl_result_t *r = &ctx.result;
        resp->status = r->status;
        bc_copy(resp->final_url, sizeof(resp->final_url), r->final_url);
        bc_copy(resp->content_type, sizeof(resp->content_type), r->content_type);
        bc_copy(resp->http_version, sizeof(resp->http_version), r->http_version);
        bc_copy(resp->error, sizeof(resp->error), r->error_text);
        resp->cert_warning = r->cert_warning;
        bc_copy(resp->cert_warning_text, sizeof(resp->cert_warning_text), r->cert_warning_text);
        bc_copy(resp->cert_subject, sizeof(resp->cert_subject), r->cert_subject);
        bc_copy(resp->cert_issuer, sizeof(resp->cert_issuer), r->cert_issuer);
        bc_copy(resp->cert_not_before, sizeof(resp->cert_not_before), r->cert_not_before);
        bc_copy(resp->cert_not_after, sizeof(resp->cert_not_after), r->cert_not_after);
        resp->tls_verify_flags = r->tls_verify_flags;
        resp->reused_connection = r->reused_connection;
        resp->bytes_received = r->bytes_received;
        resp->time_total_ms = r->time_total_ms;
        rc = r->error;
    }
    pthread_cond_destroy(&ctx.cv);
    pthread_mutex_destroy(&ctx.mu);
    return rc;
}

static const bnet_transport_ops_t g_curl_ops = {
    BNET_TRANSPORT_ABI_VERSION,
    "curl",
    1, /* supports_http2 */
    1, /* supports_streaming */
    bc_ops_fetch,
    NULL
};

const bnet_transport_ops_t *bcurl_transport_ops(void) {
    return &g_curl_ops;
}

int bcurl_transport_register(void) {
    return bnet_transport_register_ops(BNET_BACKEND_CURL, &g_curl_ops);
}
