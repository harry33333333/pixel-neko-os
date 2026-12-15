/*
 * Host verification harness for apps/browser/net/transport_curl.c.
 *
 * It links the vendored libcurl 8.24.0 (Mbed TLS + nghttp2 + Brotli +
 * miniz-zlib), the net/transport.h seam and a real transport_curl.c, and
 * performs live HTTP(S) requests through bcurl_transport_ops()->fetch() or
 * the async engine API. PXE-only system calls are replaced by two hooks:
 *   bcurl_host_load_ca()      - CA PEM blob (NEKO_CA_BUNDLE / --ca)
 *   bcurl_host_proxy_config() - proxy config (--proxy / --noproxy)
 */
#include "transport_curl.h"

#include <curl/curl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char *g_ca;
static size_t g_ca_len;
static bcurl_proxy_config_t g_proxy;
static int g_proxy_set;

int bcurl_host_load_ca(void **out, size_t *out_len) {
    void *p;
    if (!g_ca || !g_ca_len) return -1;
    p = malloc(g_ca_len);
    if (!p) return -1;
    memcpy(p, g_ca, g_ca_len);
    *out = p;
    *out_len = g_ca_len;
    return 0;
}

int bcurl_host_proxy_config(bcurl_proxy_config_t *cfg) {
    if (!g_proxy_set || g_proxy.type == 0) return 0;
    *cfg = g_proxy;
    return 1;
}

static unsigned char *read_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    long n;
    unsigned char *buf;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    n = ftell(f);
    if (n <= 0) { fclose(f); return NULL; }
    rewind(f);
    buf = (unsigned char *)malloc((size_t)n);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *out_len = (size_t)n;
    return buf;
}

/* ------------------------------------------------------------------------- */
/* Shared per-request I/O state                                              */
/* ------------------------------------------------------------------------- */
typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int done;
    unsigned char *body;
    size_t len;
    size_t cap;
    int header_blocks;
    int last_status;
    char last_headers[4096];
    bcurl_result_t result;
} io_t;

static void io_init(io_t *io) {
    memset(io, 0, sizeof(*io));
    pthread_mutex_init(&io->mu, NULL);
    pthread_cond_init(&io->cv, NULL);
}

static void io_destroy(io_t *io) {
    pthread_mutex_destroy(&io->mu);
    pthread_cond_destroy(&io->cv);
    free(io->body);
}

static int io_on_headers(void *user, int status, const char *block, size_t len) {
    io_t *io = (io_t *)user;
    io->header_blocks++;
    io->last_status = status;
    if (len >= sizeof(io->last_headers)) len = sizeof(io->last_headers) - 1;
    memcpy(io->last_headers, block, len);
    io->last_headers[len] = '\0';
    return 0;
}

static int io_on_body(void *user, const uint8_t *data, size_t len) {
    io_t *io = (io_t *)user;
    if (io->len + len > io->cap) {
        size_t ncap = io->cap ? io->cap * 2 : 8192;
        unsigned char *nb;
        while (ncap < io->len + len) ncap *= 2;
        nb = (unsigned char *)realloc(io->body, ncap);
        if (!nb) return 1;
        io->body = nb;
        io->cap = ncap;
    }
    memcpy(io->body + io->len, data, len);
    io->len += len;
    return 0;
}

static void io_on_progress(void *user, uint64_t received, int64_t total) {
    (void)user;
    (void)received;
    (void)total;
}

static int io_is_canceled(void *user) {
    (void)user;
    return 0;
}

static void io_on_complete(void *user, const bcurl_result_t *r) {
    io_t *io = (io_t *)user;
    pthread_mutex_lock(&io->mu);
    io->result = *r;
    io->done = 1;
    pthread_cond_signal(&io->cv);
    pthread_mutex_unlock(&io->mu);
}

static void make_headers(const char *url, char *headers, size_t cap) {
    char host[256];
    const char *p = strstr(url, "://");
    size_t n = 0;
    p = p ? p + 3 : url;
    while (p[n] && p[n] != '/' && p[n] != ':' && p[n] != '?' && p[n] != '#' && n + 1 < sizeof(host))
        n++;
    memcpy(host, p, n);
    host[n] = '\0';
    snprintf(headers, cap,
             "Host: %s\r\n"
             "User-Agent: Mozilla/5.0 (X11; PixelNeko x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 Safari/537.36 NekoBrowse/3.0\r\n"
             "Accept: */*\r\n"
             "Accept-Encoding: gzip, deflate, br\r\n"
             "Accept-Language: zh-CN,zh;q=0.9,en;q=0.8\r\n",
             host);
}

typedef struct {
    int allow_insecure;
    const char *body_contains;
    int dump_headers;
    int require_h2;
    long long expect_bytes;
    int expect_status;
} opts_t;

static int check_body(const char *url, const io_t *io, const opts_t *o) {
    int ok = 1;
    if (io->result.error != BNET_OK) {
        printf("FAIL %s: error=%d (%s)\n", url, io->result.error, io->result.error_text);
        return 0;
    }
    if (o->body_contains) {
        size_t bl = strlen(o->body_contains);
        int found = 0;
        if (io->len >= bl) {
            for (size_t i = 0; i + bl <= io->len; i++) {
                if (memcmp(io->body + i, o->body_contains, bl) == 0) { found = 1; break; }
            }
        }
        if (!found) { printf("FAIL %s: body does not contain '%s'\n", url, o->body_contains); ok = 0; }
    }
    if (o->require_h2 && strcmp(io->result.http_version, "h2") != 0) {
        printf("FAIL %s: expected h2, got '%s'\n", url, io->result.http_version);
        ok = 0;
    }
    if (o->expect_bytes > 0 && (long long)io->result.bytes_received != o->expect_bytes) {
        printf("FAIL %s: expected %lld decoded bytes, got %llu\n", url, o->expect_bytes,
               (unsigned long long)io->result.bytes_received);
        ok = 0;
    }
    if (o->expect_status > 0 && io->result.status != o->expect_status) {
        printf("FAIL %s: expected status %d, got %d\n", url, o->expect_status, io->result.status);
        ok = 0;
    }
    return ok;
}

static void print_result(const char *url, const io_t *io, int dump_headers) {
    const bcurl_result_t *r = &io->result;
    printf("URL        : %s\n", url);
    printf("status     : %d  error=%d  http=%s\n", r->status, r->error, r->http_version[0] ? r->http_version : "-");
    printf("bytes      : %llu  headers_blocks=%d  time=%llums  reused=%d  proxy=%d\n",
           (unsigned long long)r->bytes_received, io->header_blocks,
           (unsigned long long)r->time_total_ms, r->reused_connection, r->proxy_used);
    printf("content    : %s\n", r->content_type[0] ? r->content_type : "-");
    if (r->cert_subject[0] || r->cert_issuer[0]) {
        printf("cert       : subject='%s'\n             issuer='%s'\n             not_before='%s' not_after='%s'\n",
               r->cert_subject, r->cert_issuer, r->cert_not_before, r->cert_not_after);
    }
    if (r->cert_warning) printf("cert_warn  : %s\n", r->cert_warning_text);
    if (r->error_text[0]) printf("error_text : %s\n", r->error_text);
    if (dump_headers && io->last_headers[0]) {
        printf("--- last header block ---\n%s---\n", io->last_headers);
    }
    if (io->body && io->len) {
        size_t show = io->len < 120 ? io->len : 120;
        printf("body[:%zu]  : %.*s\n", show, (int)show, (const char *)io->body);
    }
}

/* One hop through the synchronous transport seam. */
static int do_fetch(const char *url, const opts_t *o) {
    const bnet_transport_ops_t *ops = bcurl_transport_ops();
    bnet_transport_request_t req;
    bnet_transport_response_t resp;
    char headers[1024];
    io_t io;
    int rc;

    io_init(&io);
    make_headers(url, headers, sizeof(headers));
    memset(&req, 0, sizeof(req));
    req.struct_size = (uint32_t)sizeof(req);
    req.method = BNET_METHOD_GET;
    req.method_name = "GET";
    req.url = url;
    req.headers = headers;
    req.timeout_ms = 20000;
    req.allow_insecure = o->allow_insecure;
    req.priority = 0;
    req.cb.user = &io;
    req.cb.on_headers = io_on_headers;
    req.cb.on_body = io_on_body;
    req.cb.on_progress = io_on_progress;
    req.cb.is_canceled = io_is_canceled;

    rc = ops->fetch(ops, &req, &resp);
    if (rc == BNET_OK) {
        /* Fill a result copy for uniform printing/checking. */
        io.result.error = BNET_OK;
        io.result.status = resp.status;
        snprintf(io.result.final_url, sizeof(io.result.final_url), "%s", resp.final_url);
        snprintf(io.result.content_type, sizeof(io.result.content_type), "%s", resp.content_type);
        snprintf(io.result.http_version, sizeof(io.result.http_version), "%s", resp.http_version);
        snprintf(io.result.cert_subject, sizeof(io.result.cert_subject), "%s", resp.cert_subject);
        snprintf(io.result.cert_issuer, sizeof(io.result.cert_issuer), "%s", resp.cert_issuer);
        snprintf(io.result.cert_not_before, sizeof(io.result.cert_not_before), "%s", resp.cert_not_before);
        snprintf(io.result.cert_not_after, sizeof(io.result.cert_not_after), "%s", resp.cert_not_after);
        io.result.cert_warning = resp.cert_warning;
        snprintf(io.result.cert_warning_text, sizeof(io.result.cert_warning_text), "%s", resp.cert_warning_text);
        io.result.reused_connection = resp.reused_connection;
        io.result.bytes_received = resp.bytes_received;
        io.result.time_total_ms = resp.time_total_ms;
        io.result.proxy_used = 0;
    } else {
        io.result.error = rc;
        io.result.status = resp.status;
        snprintf(io.result.error_text, sizeof(io.result.error_text), "%s", resp.error);
        snprintf(io.result.http_version, sizeof(io.result.http_version), "%s", resp.http_version);
    }
    print_result(url, &io, o->dump_headers);
    printf("seam fetch : rc=%d (%s)\n\n", rc, bcurl_strerror(rc));
    {
        int ok = (rc == BNET_OK) && check_body(url, &io, o);
        io_destroy(&io);
        return ok ? 0 : 1;
    }
}

/* Several requests through the async multi engine (priority/FIFO queue). */
static int do_async(char **urls, int count, const opts_t *o) {
    bcurl_engine_options_t eo;
    bcurl_engine_t *e;
    io_t *ios;
    int *ids;
    int failures = 0;

    memset(&eo, 0, sizeof(eo));
    eo.struct_size = (uint32_t)sizeof(eo);
    eo.ca_blob = g_ca;
    eo.ca_blob_len = g_ca_len;
    eo.max_total_connections = 16;
    eo.max_host_connections = 6;
    eo.max_active = 16;

    e = bcurl_engine_new(&eo);
    if (!e) { printf("FAIL: engine creation\n"); return 1; }
    ios = (io_t *)calloc((size_t)count, sizeof(*ios));
    ids = (int *)calloc((size_t)count, sizeof(*ids));
    if (!ios || !ids) { free(ios); free(ids); bcurl_engine_free(e); return 1; }

    for (int i = 0; i < count; i++) {
        bcurl_request_t br;
        char headers[1024];
        int rc;
        io_init(&ios[i]);
        make_headers(urls[i], headers, sizeof(headers));
        bcurl_request_init(&br);
        br.method = BNET_METHOD_GET;
        br.method_name = "GET";
        br.url = urls[i];
        br.headers = headers;
        br.timeout_ms = 20000;
        br.allow_insecure = o->allow_insecure;
        br.priority = i; /* first URL highest priority */
        br.cb.user = &ios[i];
        br.cb.on_headers = io_on_headers;
        br.cb.on_body = io_on_body;
        br.cb.on_progress = io_on_progress;
        br.cb.is_canceled = io_is_canceled;
        br.cb.on_complete = io_on_complete;
        rc = bcurl_engine_submit(e, &br, NULL);
        ids[i] = rc;
    }
    for (int i = 0; i < count; i++) {
        if (ids[i] != BNET_OK) {
            printf("FAIL submit %s: %d\n", urls[i], ids[i]);
            failures++;
            continue;
        }
        pthread_mutex_lock(&ios[i].mu);
        while (!ios[i].done) pthread_cond_wait(&ios[i].cv, &ios[i].mu);
        pthread_mutex_unlock(&ios[i].mu);
        print_result(urls[i], &ios[i], o->dump_headers);
        if (!check_body(urls[i], &ios[i], o)) failures++;
        io_destroy(&ios[i]);
    }
    free(ios);
    free(ids);
    bcurl_engine_free(e);
    return failures ? 1 : 0;
}

int main(int argc, char **argv) {
    const char *ca_path = getenv("NEKO_CA_BUNDLE");
    const char *proxy = NULL;
    const char *noproxy = NULL;
    const char *body_contains = NULL;
    int allow_insecure = 0, dump_headers = 0, require_h2 = 0, asynchronous = 0;
    long long expect_bytes = 0;
    int expect_status = 0;
    char *urls[32];
    int nurls = 0;
    int failures = 0;

    for (int i = 1; i < argc && nurls < 32; i++) {
        if (strcmp(argv[i], "--ca") == 0 && i + 1 < argc) ca_path = argv[++i];
        else if (strcmp(argv[i], "--proxy") == 0 && i + 1 < argc) proxy = argv[++i];
        else if (strcmp(argv[i], "--noproxy") == 0 && i + 1 < argc) noproxy = argv[++i];
        else if (strcmp(argv[i], "--body-contains") == 0 && i + 1 < argc) body_contains = argv[++i];
        else if (strcmp(argv[i], "--insecure") == 0) allow_insecure = 1;
        else if (strcmp(argv[i], "--dump-headers") == 0) dump_headers = 1;
        else if (strcmp(argv[i], "--require-http2") == 0) require_h2 = 1;
        else if (strcmp(argv[i], "--async") == 0) asynchronous = 1;
        else if (strcmp(argv[i], "--expect-bytes") == 0 && i + 1 < argc) expect_bytes = atoll(argv[++i]);
        else if (strcmp(argv[i], "--expect-status") == 0 && i + 1 < argc) expect_status = atoi(argv[++i]);
        else urls[nurls++] = argv[i];
    }
    if (!nurls) {
        printf("usage: %s [--ca FILE] [--proxy URL] [--noproxy LIST] [--insecure]\n"
               "          [--dump-headers] [--require-http2] [--async]\n"
               "          [--expect-bytes N] [--expect-status N]\n"
               "          [--body-contains TEXT] URL...\n", argv[0]);
        return 2;
    }
    if (!ca_path) ca_path = "system/CAROOTS.PEM";
    g_ca = read_file(ca_path, &g_ca_len);
    if (!g_ca) {
        printf("note: no CA bundle at %s (HTTPS verification will fail)\n", ca_path);
    } else {
        printf("CA bundle  : %s (%zu bytes)\n", ca_path, g_ca_len);
    }
    if (proxy) {
        const char *p = proxy;
        char hostport[128];
        size_t n = 0;
        const char *at;
        memset(&g_proxy, 0, sizeof(g_proxy));
        if (strncmp(p, "socks5h://", 10) == 0) { g_proxy.type = 2; p += 10; }
        else if (strncmp(p, "socks5://", 9) == 0) { g_proxy.type = 2; p += 9; }
        else if (strncmp(p, "http://", 7) == 0) { g_proxy.type = 1; p += 7; }
        else g_proxy.type = 1;
        at = strrchr(p, '@');
        if (at) {
            const char *colon = strchr(p, ':');
            if (colon && colon < at) {
                size_t ul = (size_t)(colon - p), pl = (size_t)(at - colon - 1);
                if (ul >= sizeof(g_proxy.user)) ul = sizeof(g_proxy.user) - 1;
                if (pl >= sizeof(g_proxy.pass)) pl = sizeof(g_proxy.pass) - 1;
                memcpy(g_proxy.user, p, ul); g_proxy.user[ul] = '\0';
                memcpy(g_proxy.pass, colon + 1, pl); g_proxy.pass[pl] = '\0';
            }
            p = at + 1;
        }
        while (p[n] && p[n] != '/' && n + 1 < sizeof(hostport)) n++;
        memcpy(hostport, p, n); hostport[n] = '\0';
        {
            char *colon = strrchr(hostport, ':');
            if (colon) {
                *colon = '\0';
                g_proxy.port = (uint16_t)atoi(colon + 1);
            }
        }
        snprintf(g_proxy.host, sizeof(g_proxy.host), "%s", hostport);
        if (noproxy) snprintf(g_proxy.bypass, sizeof(g_proxy.bypass), "%s", noproxy);
        g_proxy_set = 1;
        printf("proxy      : type=%d host=%s port=%u bypass='%s'\n",
               g_proxy.type, g_proxy.host, (unsigned)g_proxy.port, g_proxy.bypass);
    } else if (noproxy) {
        memset(&g_proxy, 0, sizeof(g_proxy));
        g_proxy.type = 1; /* placeholder, no proxy unless --proxy */
        g_proxy_set = 0;
    }

    {
        opts_t o;
        o.allow_insecure = allow_insecure;
        o.body_contains = body_contains;
        o.dump_headers = dump_headers;
        o.require_h2 = require_h2;
        o.expect_bytes = expect_bytes;
        o.expect_status = expect_status;
        if (asynchronous) {
            failures = do_async(urls, nurls, &o);
        } else {
            for (int i = 0; i < nurls; i++) failures += do_fetch(urls[i], &o);
        }
    }
    free(g_ca);
    printf("%s (%d failure%s)\n", failures ? "RESULT: FAIL" : "RESULT: OK", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
