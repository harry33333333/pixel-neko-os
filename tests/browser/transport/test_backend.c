#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser_net.h"
#include "bnet_platform.h"
#include "test_util.h"

/* -------------------------------------------------------------------------
 * Mock transport backend: implements bnet_transport_ops_t as a scripted HTTP
 * hop producer. The script is a list of responses consumed in order by
 * successive bnet_transport_ops_t->fetch() calls (i.e. one entry per redirect
 * hop). It records every request the browser layer sends so tests can assert
 * on URLs, headers, methods and bodies.
 * ------------------------------------------------------------------------- */
#define MOCK_CALLS 32
#define MOCK_HEADERS_MAX 8192
#define MOCK_BODY_MAX 1024

typedef struct mock_resp {
    int         status;
    const char* extra_headers; /* each line must end with CRLF */
    const char* body;
    size_t      body_len;
    int         fail_rc;       /* nonzero: fail the hop with this BNET_ERR_* */
    const char* fail_text;
    int         cert_warning;
    const char* cert_text;
    int         reused_connection;
} mock_resp_t;

static struct {
    mock_resp_t script[MOCK_CALLS];
    int         nscript;
    int         call;
    char        url[MOCK_CALLS][BNET_MAX_URL];
    char        headers[MOCK_CALLS][MOCK_HEADERS_MAX];
    int         method[MOCK_CALLS];
    char        method_name[MOCK_CALLS][16];
    uint8_t     body[MOCK_CALLS][MOCK_BODY_MAX];
    size_t      body_len[MOCK_CALLS];
    int         priority[MOCK_CALLS];
    int         resource_type[MOCK_CALLS];
    int         allow_insecure[MOCK_CALLS];
} g;

static void mock_reset(const mock_resp_t* script, int n) {
    memset(&g, 0, sizeof(g));
    if (script && n > 0) {
        if (n > MOCK_CALLS) n = MOCK_CALLS;
        memcpy(g.script, script, (size_t)n * sizeof(*script));
        g.nscript = n;
    }
}

static void mock_reset_one(int status, const char* extra, const char* body) {
    mock_resp_t r;
    memset(&r, 0, sizeof(r));
    r.status = status;
    r.extra_headers = extra;
    r.body = body;
    r.body_len = body ? strlen(body) : 0;
    mock_reset(&r, 1);
}

static int mock_fetch(const bnet_transport_ops_t* self, const bnet_transport_request_t* req,
                      bnet_transport_response_t* resp) {
    (void)self;
    memset(resp, 0, sizeof(*resp));
    resp->struct_size = (uint32_t)sizeof(*resp);
    if (!req || !resp) return BNET_ERR_INVALID;
    int idx = g.call;
    if (idx >= MOCK_CALLS) idx = MOCK_CALLS - 1;
    if (idx < 0) idx = 0;
    snprintf(g.url[idx], sizeof(g.url[idx]), "%s", req->url ? req->url : "");
    snprintf(g.headers[idx], sizeof(g.headers[idx]), "%s", req->headers ? req->headers : "");
    g.method[idx] = req->method;
    snprintf(g.method_name[idx], sizeof(g.method_name[idx]), "%s",
             req->method_name ? req->method_name : "");
    g.body_len[idx] = req->body_len < MOCK_BODY_MAX ? req->body_len : MOCK_BODY_MAX;
    if (req->body && g.body_len[idx]) memcpy(g.body[idx], req->body, g.body_len[idx]);
    g.priority[idx] = req->priority;
    g.resource_type[idx] = req->resource_type;
    g.allow_insecure[idx] = req->allow_insecure;
    g.call++;

    static const mock_resp_t default_resp = {
        .status = 200,
        .extra_headers = "Cache-Control: no-store\r\n"
    };
    const mock_resp_t* r = g.nscript ? &g.script[idx < g.nscript ? idx : g.nscript - 1]
                                     : &default_resp;
    if (r->fail_rc != 0) {
        resp->error[0] = '\0';
        snprintf(resp->error, sizeof(resp->error), "%s", r->fail_text ? r->fail_text : "mock failure");
        resp->cert_warning = r->cert_warning;
        snprintf(resp->cert_warning_text, sizeof(resp->cert_warning_text), "%s",
                 r->cert_text ? r->cert_text : "");
        return r->fail_rc;
    }

    char block[4096];
    size_t body_len = r->body ? (r->body_len ? r->body_len : strlen(r->body)) : 0;
    const char* extra = r->extra_headers ? r->extra_headers : "";
    int has_cl = strstr(extra, "Content-Length:") != NULL || strstr(extra, "content-length:") != NULL;
    int n;
    if (has_cl) {
        n = snprintf(block, sizeof(block), "HTTP/1.1 %d OK\r\n%s\r\n", r->status, extra);
    } else {
        n = snprintf(block, sizeof(block),
                     "HTTP/1.1 %d OK\r\nContent-Length: %llu\r\n%s\r\n", r->status,
                     (unsigned long long)body_len, extra);
    }
    if (n <= 0 || (size_t)n >= sizeof(block)) return BNET_ERR_HTTP;
    int hr = req->cb.on_headers ? req->cb.on_headers(req->cb.user, r->status, block, (size_t)n) : 0;
    if (hr != 0) return BNET_ERR_ABORTED;

    if (r->status != 204 && r->status != 304 && req->method != BNET_METHOD_HEAD && body_len > 0) {
        /* Deliver in at most two chunks so streaming callers see multiple
         * callbacks (already "decoded" by the backend contract). */
        size_t split = body_len > 4 ? body_len / 2 : body_len;
        if (req->cb.on_body) {
            int br = req->cb.on_body(req->cb.user, (const uint8_t*)r->body, split);
            if (br != 0) return BNET_ERR_ABORTED;
            if (split < body_len) {
                br = req->cb.on_body(req->cb.user, (const uint8_t*)r->body + split, body_len - split);
                if (br != 0) return BNET_ERR_ABORTED;
            }
        }
        if (req->cb.on_progress) {
            req->cb.on_progress(req->cb.user, body_len,
                                has_cl ? (int64_t)body_len : -1);
        }
        resp->bytes_received = body_len;
    }
    resp->status = r->status;
    snprintf(resp->final_url, sizeof(resp->final_url), "%s", req->url);
    snprintf(resp->content_type, sizeof(resp->content_type), "text/plain");
    snprintf(resp->http_version, sizeof(resp->http_version), "h2");
    resp->cert_warning = r->cert_warning;
    if (r->cert_text) snprintf(resp->cert_warning_text, sizeof(resp->cert_warning_text), "%s",
                               r->cert_text);
    resp->reused_connection = r->reused_connection;
    resp->error[0] = '\0';
    return BNET_OK;
}

static const bnet_transport_ops_t g_mock_ops = {
    BNET_TRANSPORT_ABI_VERSION,
    "mock-curl",
    1, /* supports_http2 */
    1, /* supports_streaming */
    mock_fetch,
    NULL
};

static void use_mock_backend(void) {
    bnet_transport_reset_for_tests();
    CHECK_INT(bnet_transport_register_ops(BNET_BACKEND_CURL, &g_mock_ops), 0);
    CHECK_INT(bnet_transport_set_active_backend(BNET_BACKEND_CURL), 0);
}

static void expect_contains(const char* hay, const char* needle) {
    g_test_checks++;
    if (!hay || !strstr(hay, needle)) {
        printf("FAIL expected \"%s\" in:\n%s\n", needle, hay ? hay : "(null)");
        g_test_failures++;
    }
}

static void expect_not_contains(const char* hay, const char* needle) {
    g_test_checks++;
    if (hay && strstr(hay, needle)) {
        printf("FAIL unexpected \"%s\" in:\n%s\n", needle, hay);
        g_test_failures++;
    }
}

#define NS "Cache-Control: no-store\r\n"

static void test_basic_routing_headers(void) {
    mock_reset_one(200, "Content-Type: text/html; charset=utf-8\r\n" NS, "hello backend");
    bnet_cookiejar_t* jar = bnet_cookie_jar_new();
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "sid=abc; Path=/; Secure"), 0);
    bnet_request_t req;
    bnet_request_init(&req);
    req.jar = jar;
    req.initiator_url = "https://example.com/page";
    req.resource_type = BNET_RT_DOCUMENT;
    req.is_navigation = 1;
    uint8_t* body = NULL;
    size_t len = 0;
    int rc = bnet_fetch("https://example.com/data", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 1); /* routed through the mock ops, not legacy TCP/TLS */
    CHECK_STR(g.url[0], "https://example.com/data");
    CHECK_INT(g.method[0], BNET_METHOD_GET);
    CHECK_STR(g.method_name[0], "GET");
    CHECK_INT(g.priority[0], BNET_PRIO_MAIN_DOCUMENT);
    CHECK_INT(g.resource_type[0], BNET_RT_DOCUMENT);
    CHECK_INT(req.status, 200);
    CHECK_INT(len, 13);
    CHECK(len == 13 && body && memcmp(body, "hello backend", 13) == 0);
    CHECK_STR(req.content_type, "text/html; charset=utf-8");
    CHECK_STR(req.final_url, "https://example.com/data");
    /* Header block: no request line, no blank-line terminator, no proxy auth. */
    CHECK(strncmp(g.headers[0], "Host: example.com\r\n", 19) == 0);
    expect_not_contains(g.headers[0], "GET /");
    expect_not_contains(g.headers[0], "\r\n\r\n");
    expect_not_contains(g.headers[0], "Proxy-Authorization:");
    expect_contains(g.headers[0], "User-Agent: Mozilla/5.0");
    expect_contains(g.headers[0], "NekoBrowse/3.0");
    expect_contains(g.headers[0], "Accept: text/html");
    expect_contains(g.headers[0], "Accept-Language: zh-CN,zh;q=0.9,en;q=0.8");
    expect_contains(g.headers[0], "Accept-Encoding: gzip, deflate, br");
    expect_contains(g.headers[0], "Cookie: sid=abc");
    expect_contains(g.headers[0], "Referer: https://example.com/page");
    bnet_free(body);
    bnet_cookie_jar_free(jar);
}

static void test_post_and_methods(void) {
    mock_reset_one(200, NS, "ok");
    bnet_request_t req;
    bnet_request_init(&req);
    req.method = BNET_METHOD_POST;
    req.body = "a=1";
    req.body_len = 3;
    req.post_content_type = "application/x-www-form-urlencoded";
    req.initiator_url = "https://example.com/page";
    req.resource_type = BNET_RT_XHR;
    uint8_t* body = NULL;
    size_t len = 0;
    int rc = bnet_fetch("https://api.example.com/submit", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 1);
    CHECK_INT(g.method[0], BNET_METHOD_POST);
    CHECK_STR(g.method_name[0], "POST");
    CHECK_INT(g.body_len[0], 3);
    CHECK(memcmp(g.body[0], "a=1", 3) == 0);
    expect_contains(g.headers[0], "Content-Type: application/x-www-form-urlencoded");
    expect_contains(g.headers[0], "Content-Length: 3");
    expect_contains(g.headers[0], "Origin: https://example.com");
    expect_contains(g.headers[0], "Referer: https://example.com");
    expect_contains(g.headers[0], "Host: api.example.com");
    bnet_free(body);

    /* Custom method: PUT with body. */
    mock_reset_one(200, NS, "ok");
    bnet_request_init(&req);
    req.method = BNET_METHOD_PUT;
    req.body = "xyz";
    req.body_len = 3;
    req.post_content_type = "text/plain";
    rc = bnet_fetch("https://api.example.com/item", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.method[0], BNET_METHOD_PUT);
    CHECK_STR(g.method_name[0], "PUT");
    CHECK_INT(g.body_len[0], 3);
    CHECK(memcmp(g.body[0], "xyz", 3) == 0);
    expect_contains(g.headers[0], "Content-Type: text/plain");
    bnet_free(body);
}

static void test_redirects(void) {
    mock_resp_t script[4];
    memset(script, 0, sizeof(script));
    script[0].status = 302;
    script[0].extra_headers = "Location: /next\r\nSet-Cookie: hop=1; Path=/\r\n" NS;
    script[0].body = "";
    script[1].status = 200;
    script[1].extra_headers = "Set-Cookie: final=1; Path=/\r\n" NS;
    script[1].body = "done";
    mock_reset(script, 2);
    bnet_cookiejar_t* jar = bnet_cookie_jar_new();
    bnet_request_t req;
    bnet_request_init(&req);
    req.jar = jar;
    req.follow_redirects = 1;
    req.initiator_url = "http://example.com/page";
    uint8_t* body = NULL;
    size_t len = 0;
    int rc = bnet_fetch("http://example.com/start", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 2); /* browser layer followed the redirect, one hop per call */
    CHECK_STR(g.url[0], "http://example.com/start");
    CHECK_STR(g.url[1], "http://example.com/next");
    CHECK_STR(req.final_url, "http://example.com/next");
    CHECK_INT(req.redirect_count, 1);
    CHECK_INT(req.status, 200);
    CHECK(len == 4 && body && memcmp(body, "done", 4) == 0);
    expect_contains(g.headers[1], "Cookie: hop=1");
    expect_contains(g.headers[0], "Referer: http://example.com/page");
    expect_contains(g.headers[1], "Referer: http://example.com/page");
    char ck[128];
    bnet_cookie_js_get(jar, "http://example.com/", ck, sizeof(ck));
    CHECK(strstr(ck, "hop=1") != NULL);
    CHECK(strstr(ck, "final=1") != NULL);
    bnet_free(body);

    /* 303 changes POST to GET without body/Content-Length on the next hop. */
    memset(script, 0, sizeof(script));
    script[0].status = 303;
    script[0].extra_headers = "Location: /done\r\n" NS;
    script[1].status = 200;
    script[1].extra_headers = NS;
    script[1].body = "ok";
    mock_reset(script, 2);
    bnet_request_init(&req);
    req.jar = jar;
    req.method = BNET_METHOD_POST;
    req.body = "x=1";
    req.body_len = 3;
    req.follow_redirects = 1;
    rc = bnet_fetch("http://example.com/submit", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 2);
    CHECK_INT(g.method[0], BNET_METHOD_POST);
    CHECK_INT(g.method[1], BNET_METHOD_GET);
    CHECK_STR(g.method_name[1], "GET");
    CHECK_INT(g.body_len[1], 0);
    expect_not_contains(g.headers[1], "Content-Length:");
    expect_not_contains(g.headers[1], "Content-Type:");
    CHECK_STR(req.final_url, "http://example.com/done");
    bnet_free(body);

    /* Explicit max_redirects=2: two redirects then 200 succeed (3 hops). */
    memset(script, 0, sizeof(script));
    for (int i = 0; i < 2; i++) {
        script[i].status = 302;
        script[i].extra_headers = "Location: /r\r\n" NS;
    }
    script[2].status = 200;
    script[2].extra_headers = NS;
    script[2].body = "end";
    mock_reset(script, 3);
    bnet_request_init(&req);
    req.jar = jar;
    req.follow_redirects = 1;
    req.max_redirects = 2;
    rc = bnet_fetch("http://example.com/loop", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 3);
    CHECK_INT(req.redirect_count, 2);
    bnet_free(body);

    /* One redirect too many (3 redirects with max_redirects=2) fails. */
    memset(script, 0, sizeof(script));
    for (int i = 0; i < 3; i++) {
        script[i].status = 302;
        script[i].extra_headers = "Location: /r\r\n" NS;
    }
    mock_reset(script, 3);
    bnet_request_init(&req);
    req.jar = jar;
    req.follow_redirects = 1;
    req.max_redirects = 2;
    rc = bnet_fetch("http://example.com/loop2", &req, &body, &len);
    CHECK_INT(rc, BNET_ERR_HTTP);
    CHECK(strstr(req.error, "too many redirects") != NULL);
    CHECK_INT(g.call, 3);
    CHECK(body == NULL && len == 0);

    /* Browser-layer loop guard: default max is 20 => 21 hops then error. */
    mock_resp_t inf[24];
    memset(inf, 0, sizeof(inf));
    for (int i = 0; i < 24; i++) {
        inf[i].status = 302;
        inf[i].extra_headers = "Location: /r\r\n" NS;
    }
    mock_reset(inf, 24);
    bnet_request_init(&req);
    req.jar = jar;
    req.follow_redirects = 1; /* max_redirects defaults to BNET_DEFAULT_MAX_REDIRECTS (20) */
    rc = bnet_fetch("http://example.com/infinite", &req, &body, &len);
    CHECK_INT(rc, BNET_ERR_HTTP);
    CHECK(strstr(req.error, "too many redirects") != NULL);
    CHECK_INT(g.call, 21);
    CHECK_INT(BNET_DEFAULT_MAX_REDIRECTS, 20);
    bnet_cookie_jar_free(jar);
}

static void test_hsts_and_mixed_content(void) {
    /* Built-in HSTS list upgrades http://www.baidu.com/ before the hop. */
    mock_reset_one(200, NS, "ok");
    bnet_request_t req;
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    uint8_t* body = NULL;
    size_t len = 0;
    int rc = bnet_fetch("http://www.baidu.com/", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 1);
    CHECK_STR(g.url[0], "https://www.baidu.com/");
    CHECK_INT(req.hsts_upgraded, 1);
    bnet_free(body);

    /* Dynamic HSTS learned from a Strict-Transport-Security response. */
    mock_reset_one(200, "Strict-Transport-Security: max-age=3600\r\n" NS, "ok");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    rc = bnet_fetch("https://hsts-dyn.example/", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    bnet_free(body);
    mock_reset_one(200, NS, "ok");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    rc = bnet_fetch("http://hsts-dyn.example/path", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_STR(g.url[0], "https://hsts-dyn.example/path");
    CHECK_INT(req.hsts_upgraded, 1);
    bnet_free(body);

    /* Mixed content: http image on https page is upgraded before the hop. */
    mock_reset_one(200, NS, "img");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.initiator_url = "https://page.example/";
    req.resource_type = BNET_RT_IMAGE;
    rc = bnet_fetch("http://cdn.example/a.png", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_STR(g.url[0], "https://cdn.example/a.png");
    bnet_free(body);

    /* Mixed content: http script on https page is blocked before the hop. */
    mock_reset_one(200, NS, "evil");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.initiator_url = "https://page.example/";
    req.resource_type = BNET_RT_SCRIPT;
    int before = g.call;
    rc = bnet_fetch("http://cdn.example/a.js", &req, &body, &len);
    CHECK_INT(rc, BNET_ERR_BLOCKED);
    CHECK_INT(req.mixed_content_blocked, 1);
    CHECK_INT(g.call, before);
    CHECK(body == NULL && len == 0);
}

static void test_cors(void) {
    bnet_request_t req;
    uint8_t* body = NULL;
    size_t len = 0;

    /* Cross-origin fetch without ACAO is blocked after the hop. */
    mock_reset_one(200, NS, "secret");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.initiator_url = "https://app.example/page";
    req.resource_type = BNET_RT_XHR;
    req.cors_mode = BNET_CORS_MODE_CORS;
    req.credentials_mode = BNET_CRED_INCLUDE;
    int rc = bnet_fetch("https://api.example/data", &req, &body, &len);
    CHECK_INT(rc, BNET_ERR_CORS);
    CHECK_INT(req.cors_blocked, 1);
    CHECK(body == NULL && len == 0);
    CHECK_INT(g.call, 1);
    expect_contains(g.headers[0], "Origin: https://app.example");
    expect_contains(g.headers[0], "Referer: https://app.example");

    /* Correct ACAO + ACAC for credentialed request succeeds and exposes CORS
     * response headers on req. */
    mock_reset_one(200, "Access-Control-Allow-Origin: https://app.example\r\n"
                        "Access-Control-Allow-Credentials: true\r\n"
                        "Access-Control-Allow-Methods: GET, PUT\r\n"
                        "Access-Control-Allow-Headers: X-Token\r\n" NS, "public");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.initiator_url = "https://app.example/page";
    req.resource_type = BNET_RT_XHR;
    req.cors_mode = BNET_CORS_MODE_CORS;
    req.credentials_mode = BNET_CRED_INCLUDE;
    rc = bnet_fetch("https://api.example/data", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(req.cors_blocked, 0);
    CHECK_STR(req.cors_allow_origin, "https://app.example");
    CHECK_STR(req.cors_allow_credentials, "true");
    CHECK_STR(req.cors_allow_methods, "GET, PUT");
    CHECK_STR(req.cors_allow_headers, "X-Token");
    bnet_free(body);

    /* No credentials: ACAO "*" is accepted. */
    mock_reset_one(200, "Access-Control-Allow-Origin: *\r\n" NS, "pub");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.initiator_url = "https://app.example/page";
    req.resource_type = BNET_RT_XHR;
    req.cors_mode = BNET_CORS_MODE_CORS;
    req.credentials_mode = BNET_CRED_OMIT;
    rc = bnet_fetch("https://api.example/data", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    bnet_free(body);

    /* mode=no-cors: cross-origin response is not CORS-checked. */
    mock_reset_one(200, NS, "opaque");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.initiator_url = "https://app.example/page";
    req.resource_type = BNET_RT_XHR;
    req.cors_mode = BNET_CORS_MODE_NO_CORS;
    rc = bnet_fetch("https://api.example/data", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    bnet_free(body);

    /* mode=same-origin: cross-origin request is rejected before any hop. */
    mock_reset_one(200, NS, "x");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.initiator_url = "https://app.example/page";
    req.resource_type = BNET_RT_XHR;
    req.cors_mode = BNET_CORS_MODE_SAME_ORIGIN;
    int before = g.call;
    rc = bnet_fetch("https://api.example/data", &req, &body, &len);
    CHECK_INT(rc, BNET_ERR_CORS);
    CHECK_INT(req.cors_blocked, 1);
    CHECK_INT(g.call, before);

    /* Preflight helper sends OPTIONS with the right headers and validates. */
    mock_reset_one(204, "Access-Control-Allow-Origin: https://app.example\r\n"
                        "Access-Control-Allow-Credentials: true\r\n"
                        "Access-Control-Allow-Methods: PUT\r\n"
                        "Access-Control-Allow-Headers: X-Token\r\n", "");
    char err[160] = "";
    rc = bnet_cors_preflight_fetch("https://api.example/data", "https://app.example",
                                   "PUT", "X-Token", 1, 5000, err, sizeof(err));
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 1); /* mock_reset_one above: only the preflight hop ran */
    CHECK_INT(g.method[0], BNET_METHOD_OPTIONS);
    CHECK_STR(g.method_name[0], "OPTIONS");
    expect_contains(g.headers[0], "Origin: https://app.example");
    expect_contains(g.headers[0], "Access-Control-Request-Method: PUT");
    expect_contains(g.headers[0], "Access-Control-Request-Headers: X-Token");

    /* Preflight rejected when the server does not allow the method. */
    mock_reset_one(204, "Access-Control-Allow-Origin: https://app.example\r\n"
                        "Access-Control-Allow-Methods: GET\r\n", "");
    rc = bnet_cors_preflight_fetch("https://api.example/data", "https://app.example",
                                   "PUT", NULL, 0, 5000, err, sizeof(err));
    CHECK_INT(rc, BNET_ERR_CORS);
    CHECK(strlen(err) > 0);
}

static void test_cache_conditional(void) {
    bnet_cache_t* cache = bnet_cache_global();
    CHECK(cache != NULL);
    bnet_cache_clear(cache);
    bnet_request_t req;
    uint8_t* body = NULL;
    size_t len = 0;

    mock_resp_t script[3];
    memset(script, 0, sizeof(script));
    script[0].status = 200;
    script[0].extra_headers = "Cache-Control: max-age=60\r\nETag: \"v1\"\r\n";
    script[0].body = "cached-body";
    mock_reset(script, 1);

    bnet_request_init(&req);
    int rc = bnet_fetch("https://cache-test.example/a.js", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 1);
    CHECK_INT(req.from_cache, 0);
    CHECK(len == 11 && body && memcmp(body, "cached-body", 11) == 0);
    bnet_free(body);
    CHECK_INT(req.cache_status, BNET_CACHE_STATUS_MISS);

    /* Second request is served from the HTTP cache without calling the hop. */
    mock_reset_one(500, NS, "should-not-be-called");
    bnet_request_init(&req);
    rc = bnet_fetch("https://cache-test.example/a.js", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 0);
    CHECK_INT(req.from_cache, 1);
    CHECK_INT(req.cache_status, BNET_CACHE_STATUS_HIT);
    CHECK(len == 11 && body && memcmp(body, "cached-body", 11) == 0);
    bnet_free(body);

    /* Normal reload sends If-None-Match; a 304 refreshes metadata and returns
     * the cached body as a revalidated hit. */
    memset(script, 0, sizeof(script));
    script[0].status = 304;
    script[0].extra_headers = "Cache-Control: max-age=120\r\nETag: \"v1\"\r\n";
    script[0].body = "";
    mock_reset(script, 1);
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_RELOAD;
    rc = bnet_fetch("https://cache-test.example/a.js", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 1);
    expect_contains(g.headers[0], "If-None-Match: \"v1\"");
    CHECK_INT(req.status, 200);
    CHECK_INT(req.from_cache, 1);
    CHECK_INT(req.cache_status, BNET_CACHE_STATUS_REVALIDATED);
    CHECK(len == 11 && body && memcmp(body, "cached-body", 11) == 0);
    bnet_free(body);

    /* Refreshed entry is still fresh and served from cache. */
    mock_reset_one(500, NS, "nope");
    bnet_request_init(&req);
    rc = bnet_fetch("https://cache-test.example/a.js", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 0);
    CHECK_INT(req.from_cache, 1);
    bnet_free(body);

    /* Bypass skips both cache read and write. */
    mock_reset_one(200, "Cache-Control: max-age=60\r\n", "fresh-from-net");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    rc = bnet_fetch("https://cache-test.example/a.js", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 1);
    CHECK_INT(req.from_cache, 0);
    CHECK_INT(req.cache_status, BNET_CACHE_STATUS_BYPASS);
    CHECK(len == 14 && body && memcmp(body, "fresh-from-net", 14) == 0);
    bnet_free(body);

    /* only-if-cached: hit for a cached URL, BNET_ERR_CACHE_MISS otherwise. */
    mock_reset_one(500, NS, "nope");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_ONLY_IF_CACHED;
    rc = bnet_fetch("https://cache-test.example/a.js", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 0);
    CHECK_INT(req.from_cache, 1);
    bnet_free(body);
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_ONLY_IF_CACHED;
    rc = bnet_fetch("https://cache-test.example/missing.js", &req, &body, &len);
    CHECK_INT(rc, BNET_ERR_CACHE_MISS);
    CHECK_INT(g.call, 0);
    CHECK(body == NULL && len == 0);

    bnet_cache_clear(cache);
}

typedef struct {
    char buf[128];
    size_t len;
    int calls;
} sink_ctx_t;

static int test_sink_cb(void* user, const uint8_t* data, size_t n) {
    sink_ctx_t* sink = (sink_ctx_t*)user;
    if (sink->len + n >= sizeof(sink->buf)) return 1;
    memcpy(sink->buf + sink->len, data, n);
    sink->len += n;
    sink->calls++;
    return 0;
}

static void test_no_double_decode_and_streaming(void) {
    bnet_request_t req;
    uint8_t* body = NULL;
    size_t len = 0;

    /* Backend already decoded the body (per transport contract); the browser
     * layer must NOT run the legacy gzip/deflate/br decoder again even though
     * the response carries Content-Encoding: gzip. */
    mock_reset_one(200, "Content-Encoding: gzip\r\n"
                        "Content-Type: application/octet-stream\r\n" NS, "decoded-body");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    int rc = bnet_fetch("https://decode.example/gz", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK(len == 12 && body && memcmp(body, "decoded-body", 12) == 0);
    CHECK_INT(req.received, 12);
    CHECK_INT(req.content_length, -1); /* compressed length unknown after decoding */
    bnet_free(body);

    /* Streaming callback receives decoded chunks; body is not buffered when
     * stream is set without buffer_body. */
    mock_reset_one(200, "Content-Type: application/octet-stream\r\n", "streamed-body-123");
    sink_ctx_t sink;
    memset(&sink, 0, sizeof(sink));
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.stream = test_sink_cb;
    req.stream_user = &sink;
    int rc2 = bnet_fetch("https://stream.example/file", &req, NULL, NULL);
    CHECK_INT(rc2, BNET_OK);
    CHECK_INT(sink.len, 17);
    CHECK(sink.len == 17 && memcmp(sink.buf, "streamed-body-123", 17) == 0);
    CHECK(sink.calls >= 2); /* mock splits body into two chunks */
    CHECK_INT(req.received, 17);
    CHECK_INT(req.content_length, 17);

    /* Buffer limit applies to backend-delivered decoded bytes too. */
    mock_reset_one(200, NS, "0123456789");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.max_body_bytes = 5;
    rc = bnet_fetch("https://limit.example/big", &req, &body, &len);
    CHECK_INT(rc, BNET_ERR_TOO_LARGE);
    CHECK(body == NULL && len == 0);
    CHECK(strstr(req.error, "buffer") != NULL || strstr(req.error, "large") != NULL);

    /* HEAD: no body delivered, Content-Length preserved. */
    mock_reset_one(200, "Content-Length: 100\r\n" NS, "");
    bnet_request_init(&req);
    req.method = BNET_METHOD_HEAD;
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    rc = bnet_fetch("https://head.example/x", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.method[0], BNET_METHOD_HEAD);
    CHECK_INT(req.status, 200);
    CHECK_INT(req.content_length, 100);
    CHECK_INT(req.received, 0);
    CHECK(body == NULL && len == 0);

    /* 204 No Content: no body, content_length -1. */
    mock_reset_one(204, NS, "");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    rc = bnet_fetch("https://nocontent.example/x", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(req.status, 204);
    CHECK_INT(req.content_length, -1);
    CHECK(body == NULL && len == 0);
}

typedef struct {
    uint64_t last_received;
    int64_t last_total;
    int calls;
} progress_ctx_t;

static void progress_cb(void* user, uint64_t received, int64_t total) {
    progress_ctx_t* p = (progress_ctx_t*)user;
    p->last_received = received;
    p->last_total = total;
    p->calls++;
}

static void test_cert_progress_limiter(void) {
    bnet_request_t req;
    uint8_t* body = NULL;
    size_t len = 0;

    /* cert_warning on success (allow_insecure retry path in the backend). */
    mock_reset_one(200, NS, "ok");
    g.script[0].cert_warning = 1;
    g.script[0].cert_text = "self-signed certificate";
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.allow_insecure = 1;
    int rc = bnet_fetch("https://cert.example/", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.allow_insecure[0], 1);
    CHECK_INT(req.cert_warning, 1);
    CHECK_STR(req.cert_warning_text, "self-signed certificate");
    bnet_free(body);

    /* Hard certificate failure. */
    mock_reset_one(200, NS, "never");
    g.script[0].fail_rc = BNET_ERR_CERT;
    g.script[0].fail_text = "certificate verification failed";
    g.script[0].cert_text = "certificate has expired";
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    rc = bnet_fetch("https://cert.example/", &req, &body, &len);
    CHECK_INT(rc, BNET_ERR_CERT);
    CHECK_INT(req.cert_warning, 0);
    CHECK(strstr(req.error, "certificate") != NULL);
    CHECK(strstr(req.cert_warning_text, "expired") != NULL);
    CHECK(body == NULL && len == 0);

    /* Progress callback: initial 0/total and per-chunk updates. */
    mock_reset_one(200, "Content-Length: 3\r\n" NS, "abc");
    progress_ctx_t pc;
    memset(&pc, 0, sizeof(pc));
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.progress = progress_cb;
    req.progress_user = &pc;
    rc = bnet_fetch("https://progress.example/", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK(pc.calls >= 2);
    CHECK_INT(pc.last_received, 3);
    CHECK_INT(pc.last_total, 3);
    bnet_free(body);

    /* Per-tab limiter/breaker integrated around the backend hop. */
    bnet_limiter_t* lim = bnet_limiter_new(1, 8, 1024 * 1024);
    mock_reset_one(200, NS, "ok");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.limiter = lim;
    rc = bnet_fetch("https://limiter.example/1", &req, &body, &len);
    CHECK_INT(rc, BNET_OK);
    CHECK_INT(g.call, 1);
    bnet_free(body);
    mock_reset_one(200, NS, "ok");
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    req.limiter = lim;
    rc = bnet_fetch("https://limiter.example/2", &req, &body, &len);
    CHECK_INT(rc, BNET_ERR_LIMIT);
    CHECK_INT(g.call, 0); /* breaker rejects before any transport hop */
    CHECK_INT(bnet_limiter_tripped(lim), 1);
    bnet_limiter_free(lim);

    /* A transport-level failure (DNS/connect/timeout) propagates req->error. */
    mock_reset_one(200, NS, "never");
    g.script[0].fail_rc = BNET_ERR_DNS;
    g.script[0].fail_text = "DNS lookup failed";
    bnet_request_init(&req);
    req.cache_mode = BNET_CACHE_MODE_BYPASS;
    rc = bnet_fetch("https://dns.example/", &req, &body, &len);
    CHECK_INT(rc, BNET_ERR_DNS);
    CHECK_STR(req.error, "DNS lookup failed");
    CHECK(body == NULL && len == 0);
}

int main(void) {
    setenv("BNET_HOST_SYSTEM_ROOT", ".build-tmp/hosttest-work/sysroot", 1);
    use_mock_backend();
    CHECK_STR(bnet_transport_backend_name(), "mock-curl");
    CHECK_INT(bnet_transport_supports_http2(), 1);
    test_basic_routing_headers();
    test_post_and_methods();
    test_redirects();
    test_hsts_and_mixed_content();
    test_cors();
    test_cache_conditional();
    test_no_double_decode_and_streaming();
    test_cert_progress_limiter();
    /* Startup selection APIs used by browser_v3.c work for the real curl ops
     * table shape as well (registration/selection of a backend). */
    bnet_transport_reset_for_tests();
    CHECK_INT(bnet_transport_backend(), BNET_BACKEND_LEGACY);
    CHECK_STR(bnet_transport_backend_name(), "legacy");
    TEST_SUMMARY("transport backend routing (mock)");
}
