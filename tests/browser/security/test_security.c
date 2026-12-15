#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser_net.h"
#include "bnet_platform.h"
#include "test_util.h"

static void test_psl(void) {
    CHECK_INT(bnet_psl_is_public_suffix("com"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("cn"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("uk"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("com.cn"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("net.cn"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("org.cn"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("gov.cn"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("edu.cn"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("ac.cn"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("sh.cn"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("bj.cn"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("gd.cn"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("com.hk"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("com.tw"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("co.jp"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("co.uk"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("org.uk"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("com.au"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("co.kr"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("com.br"), 1);
    CHECK_INT(bnet_psl_is_public_suffix("example.com"), 0);
    CHECK_INT(bnet_psl_is_public_suffix("www.example.com"), 0);
    CHECK_INT(bnet_psl_is_public_suffix("example.com.cn"), 0);
    CHECK_INT(bnet_psl_is_public_suffix("www.example.co.uk"), 0);

    char out[256];
    CHECK_INT(bnet_psl_registrable_domain("www.example.com", out, sizeof(out)), 0);
    CHECK_STR(out, "example.com");
    CHECK_INT(bnet_psl_registrable_domain("a.b.example.com", out, sizeof(out)), 0);
    CHECK_STR(out, "example.com");
    CHECK_INT(bnet_psl_registrable_domain("www.example.com.cn", out, sizeof(out)), 0);
    CHECK_STR(out, "example.com.cn");
    CHECK_INT(bnet_psl_registrable_domain("a.b.com.cn", out, sizeof(out)), 0);
    CHECK_STR(out, "b.com.cn");
    CHECK_INT(bnet_psl_registrable_domain("www.example.co.uk", out, sizeof(out)), 0);
    CHECK_STR(out, "example.co.uk");
    CHECK_INT(bnet_psl_registrable_domain("WWW.Example.COM.", out, sizeof(out)), 0);
    CHECK_STR(out, "example.com");
    CHECK_INT(bnet_psl_registrable_domain("localhost", out, sizeof(out)), -1);
    CHECK_INT(bnet_psl_registrable_domain("192.168.1.10", out, sizeof(out)), 0);
    CHECK_STR(out, "192.168.1.10");
    CHECK_INT(bnet_psl_registrable_domain("com", out, sizeof(out)), -1);
    CHECK_INT(bnet_psl_registrable_domain("com.cn", out, sizeof(out)), -1);
    CHECK_INT(bnet_psl_registrable_domain("co.uk", out, sizeof(out)), -1);
    CHECK_INT(bnet_psl_registrable_domain("", out, sizeof(out)), -1);

    CHECK_INT(bnet_psl_domain_matches("www.example.com", "example.com"), 1);
    CHECK_INT(bnet_psl_domain_matches("example.com", "example.com"), 1);
    CHECK_INT(bnet_psl_domain_matches("badexample.com", "example.com"), 0);
    CHECK_INT(bnet_psl_domain_matches("example.com", "www.example.com"), 0);
    CHECK_INT(bnet_psl_is_ip("10.0.0.1"), 1);
    CHECK_INT(bnet_psl_is_ip("example.com"), 0);
    CHECK(bnet_psl_table_version() != NULL);
}

static void test_origin_site(void) {
    char out[300];
    CHECK_INT(bnet_origin_serialize("https://WWW.Example.COM:443/a/b?q=1#f", out, sizeof(out)),
              BNET_OK);
    CHECK_STR(out, "https://www.example.com");
    CHECK_INT(bnet_origin_serialize("http://example.com:8080/a", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "http://example.com:8080");
    CHECK_INT(bnet_origin_serialize("http://example.com:80/a", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "http://example.com");
    CHECK_INT(bnet_origin_serialize("file:///x", out, sizeof(out)), BNET_ERR_INVALID);
    CHECK_INT(bnet_origin_serialize("about:blank", out, sizeof(out)), BNET_ERR_INVALID);
    CHECK_INT(bnet_origin_equal("https://Example.com", "https://example.com:443"), 1);
    CHECK_INT(bnet_origin_equal("https://example.com", "https://example.com:444"), 0);
    CHECK_INT(bnet_origin_equal("http://example.com", "https://example.com"), 0);
    CHECK_INT(bnet_origin_equal("null", "null"), 1);
    CHECK_INT(bnet_origin_equal("null", "https://example.com"), 0);
    CHECK_INT(bnet_urls_same_origin("https://example.com/a", "https://example.com/b?c=1"), 1);
    CHECK_INT(bnet_urls_same_origin("http://example.com/a", "https://example.com/a"), 0);
    CHECK_INT(bnet_urls_same_origin("https://a.example.com/", "https://b.example.com/"), 0);

    CHECK_INT(bnet_site_for_url("https://a.b.example.com/x", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "https://example.com");
    CHECK_INT(bnet_site_for_url("http://www.example.com.cn/x", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "http://example.com.cn");
    CHECK_INT(bnet_site_for_url("https://192.168.1.1/x", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "https://192.168.1.1");
    CHECK_INT(bnet_urls_same_site("https://a.example.com/", "https://example.com/"), 1);
    CHECK_INT(bnet_urls_same_site("http://example.com/", "https://example.com/"), 0);
    CHECK_INT(bnet_urls_same_site("https://example.com/", "https://example.org/"), 0);
    CHECK_INT(bnet_sites_equal("https://Example.com", "https://example.com"), 1);
}

static void test_referrer(void) {
    char out[BNET_MAX_URL];
    int strict = BNET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
    CHECK_INT(bnet_referrer_generate(strict, "https://example.com/a/b?q=1#frag",
                                     "https://example.com/x", out, sizeof(out)), 0);
    CHECK_STR(out, "https://example.com/a/b?q=1");
    CHECK_INT(bnet_referrer_generate(strict, "https://example.com/a/b",
                                     "https://other.com/x", out, sizeof(out)), 0);
    CHECK_STR(out, "https://example.com");
    CHECK_INT(bnet_referrer_generate(strict, "https://example.com/a/b",
                                     "http://other.com/x", out, sizeof(out)), 0);
    CHECK_STR(out, "");
    CHECK_INT(bnet_referrer_generate(strict, "https://example.com:8443/a/b",
                                     "https://other.com/x", out, sizeof(out)), 0);
    CHECK_STR(out, "https://example.com:8443");
    CHECK_INT(bnet_referrer_generate(strict, "http://example.com/page",
                                     "https://other.com/x", out, sizeof(out)), 0);
    CHECK_STR(out, "http://example.com");

    CHECK_INT(bnet_referrer_generate(BNET_REFERRER_NO_REFERRER, "https://example.com/a",
                                     "https://example.com/b", out, sizeof(out)), 0);
    CHECK_STR(out, "");
    CHECK_INT(bnet_referrer_generate(BNET_REFERRER_ORIGIN, "https://example.com/a",
                                     "https://example.com/b", out, sizeof(out)), 0);
    CHECK_STR(out, "https://example.com");
    CHECK_INT(bnet_referrer_generate(BNET_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN,
                                     "https://example.com/a", "https://other.com/b", out,
                                     sizeof(out)), 0);
    CHECK_STR(out, "https://example.com");
    CHECK_INT(bnet_referrer_generate(BNET_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN,
                                     "https://example.com/a", "https://example.com/b", out,
                                     sizeof(out)), 0);
    CHECK_STR(out, "https://example.com/a");
    CHECK_INT(bnet_referrer_generate(BNET_REFERRER_SAME_ORIGIN, "https://example.com/a",
                                     "https://other.com/b", out, sizeof(out)), 0);
    CHECK_STR(out, "");
    CHECK_INT(bnet_referrer_generate(BNET_REFERRER_SAME_ORIGIN, "https://example.com/a",
                                     "https://example.com/b", out, sizeof(out)), 0);
    CHECK_STR(out, "https://example.com/a");
    CHECK_INT(bnet_referrer_generate(BNET_REFERRER_STRICT_ORIGIN, "https://example.com/a",
                                     "http://other.com/b", out, sizeof(out)), 0);
    CHECK_STR(out, "");
    CHECK_INT(bnet_referrer_generate(BNET_REFERRER_STRICT_ORIGIN, "https://example.com/a",
                                     "https://other.com/b", out, sizeof(out)), 0);
    CHECK_STR(out, "https://example.com");
    CHECK_INT(bnet_referrer_generate(BNET_REFERRER_NO_REFERRER_WHEN_DOWNGRADE,
                                     "https://example.com/a", "http://other.com/b", out,
                                     sizeof(out)), 0);
    CHECK_STR(out, "");
    CHECK_INT(bnet_referrer_generate(BNET_REFERRER_NO_REFERRER_WHEN_DOWNGRADE,
                                     "https://example.com/a", "https://other.com/b", out,
                                     sizeof(out)), 0);
    CHECK_STR(out, "https://example.com/a");
    CHECK_INT(bnet_referrer_generate(BNET_REFERRER_UNSAFE_URL, "https://example.com/a?x=1",
                                     "http://other.com/b", out, sizeof(out)), 0);
    CHECK_STR(out, "https://example.com/a?x=1");
    /* Missing initiator document. */
    CHECK_INT(bnet_referrer_generate(strict, NULL, "https://example.com/", out, sizeof(out)), 0);
    CHECK_STR(out, "");

    CHECK_INT(bnet_referrer_policy_parse("no-referrer"), BNET_REFERRER_NO_REFERRER);
    CHECK_INT(bnet_referrer_policy_parse("no-referrer, strict-origin"), BNET_REFERRER_STRICT_ORIGIN);
    CHECK_INT(bnet_referrer_policy_parse("strict-origin-when-cross-origin, bogus"),
              BNET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN);
    CHECK_INT(bnet_referrer_policy_parse("same-origin"), BNET_REFERRER_SAME_ORIGIN);
    CHECK_INT(bnet_referrer_policy_parse("unsafe-url"), BNET_REFERRER_UNSAFE_URL);
    CHECK_INT(bnet_referrer_policy_parse("unknown-token"),
              BNET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN);
    CHECK_INT(bnet_referrer_policy_parse(NULL), BNET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN);
    CHECK_STR(bnet_referrer_policy_name(BNET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN),
              "strict-origin-when-cross-origin");
    CHECK_STR(bnet_referrer_policy_name(BNET_REFERRER_SAME_ORIGIN), "same-origin");
}

static void test_mixed_content(void) {
    char out[BNET_MAX_URL];
    CHECK_INT(bnet_mixed_content_action("https://example.com/page", "http://example.com/a.png",
                                        BNET_RT_IMAGE, out, sizeof(out)), BNET_MIXED_UPGRADE);
    CHECK_STR(out, "https://example.com/a.png");
    CHECK_INT(bnet_mixed_content_action("https://example.com/page", "http://cdn.com:80/a.mp4",
                                        BNET_RT_MEDIA, out, sizeof(out)), BNET_MIXED_UPGRADE);
    CHECK_STR(out, "https://cdn.com/a.mp4");
    CHECK_INT(bnet_mixed_content_action("https://example.com/page", "http://example.com/a.js",
                                        BNET_RT_SCRIPT, out, sizeof(out)), BNET_MIXED_BLOCK);
    CHECK_INT(bnet_mixed_content_action("https://example.com/page", "http://example.com/a.css",
                                        BNET_RT_STYLESHEET, out, sizeof(out)), BNET_MIXED_BLOCK);
    CHECK_INT(bnet_mixed_content_action("https://example.com/page", "http://api.example.com/x",
                                        BNET_RT_XHR, out, sizeof(out)), BNET_MIXED_BLOCK);
    CHECK_INT(bnet_mixed_content_action("https://example.com/page", "http://example.com/f.woff2",
                                        BNET_RT_FONT, out, sizeof(out)), BNET_MIXED_BLOCK);
    CHECK_INT(bnet_mixed_content_action("https://example.com/page", "http://example.com/frame",
                                        BNET_RT_FRAME, out, sizeof(out)), BNET_MIXED_BLOCK);
    CHECK_INT(bnet_mixed_content_action("https://example.com/page", "http://example.com/w.js",
                                        BNET_RT_WORKER, out, sizeof(out)), BNET_MIXED_BLOCK);
    CHECK_INT(bnet_mixed_content_action("https://example.com/page", "http://example.com/beacon",
                                        BNET_RT_BEACON, out, sizeof(out)), BNET_MIXED_BLOCK);
    /* HTTPS resource and HTTP pages are unaffected. */
    CHECK_INT(bnet_mixed_content_action("https://example.com/page", "https://example.com/a.js",
                                        BNET_RT_SCRIPT, out, sizeof(out)), BNET_MIXED_ALLOW);
    CHECK_STR(out, "https://example.com/a.js");
    CHECK_INT(bnet_mixed_content_action("http://example.com/page", "http://example.com/a.js",
                                        BNET_RT_SCRIPT, out, sizeof(out)), BNET_MIXED_ALLOW);
    CHECK_STR(out, "http://example.com/a.js");
    CHECK_STR(bnet_mixed_content_action_name(BNET_MIXED_BLOCK), "block");
    CHECK_STR(bnet_mixed_content_action_name(BNET_MIXED_UPGRADE), "upgrade");
}

static void test_cors(void) {
    CHECK_INT(bnet_cors_method_is_simple("GET"), 1);
    CHECK_INT(bnet_cors_method_is_simple("head"), 1);
    CHECK_INT(bnet_cors_method_is_simple("POST"), 1);
    CHECK_INT(bnet_cors_method_is_simple("PUT"), 0);
    CHECK_INT(bnet_cors_method_is_simple("DELETE"), 0);
    CHECK_INT(bnet_cors_content_type_is_simple("application/x-www-form-urlencoded"), 1);
    CHECK_INT(bnet_cors_content_type_is_simple("multipart/form-data; boundary=x"), 1);
    CHECK_INT(bnet_cors_content_type_is_simple("text/plain; charset=utf-8"), 1);
    CHECK_INT(bnet_cors_content_type_is_simple("application/json"), 0);
    CHECK_INT(bnet_cors_content_type_is_simple("text/html"), 0);
    CHECK_INT(bnet_cors_header_is_safelisted("Accept-Language", "zh-CN"), 1);
    CHECK_INT(bnet_cors_header_is_safelisted("Content-Type", "text/plain"), 1);
    CHECK_INT(bnet_cors_header_is_safelisted("Content-Type", "application/json"), 0);
    CHECK_INT(bnet_cors_header_is_safelisted("Authorization", "Bearer x"), 0);
    CHECK_INT(bnet_cors_header_is_safelisted("X-Custom", "1"), 0);
    CHECK_INT(bnet_cors_header_is_safelisted("Range", "bytes=0-9"), 1);
    CHECK_INT(bnet_cors_header_is_safelisted("Range", "bytes=0-9, 10-19"), 0);

    CHECK_INT(bnet_cors_request_needs_preflight("GET", NULL, NULL), 0);
    CHECK_INT(bnet_cors_request_needs_preflight("POST", "Accept-Language", "text/plain"), 0);
    CHECK_INT(bnet_cors_request_needs_preflight("PUT", NULL, NULL), 1);
    CHECK_INT(bnet_cors_request_needs_preflight("POST", "X-Custom", "text/plain"), 1);
    CHECK_INT(bnet_cors_request_needs_preflight("POST", NULL, "application/json"), 1);
    CHECK_INT(bnet_cors_request_needs_preflight("DELETE", NULL, NULL), 1);
    CHECK_INT(bnet_cors_request_needs_preflight("POST", "Content-Type", "application/json"), 1);

    const char* origin = "https://app.example";
    CHECK_INT(bnet_cors_check_actual(origin, 0, "*", NULL), BNET_OK);
    CHECK_INT(bnet_cors_check_actual(origin, 1, "*", "true"), BNET_ERR_CORS);
    CHECK_INT(bnet_cors_check_actual(origin, 0, origin, NULL), BNET_OK);
    CHECK_INT(bnet_cors_check_actual(origin, 0, "https://evil.example", NULL), BNET_ERR_CORS);
    CHECK_INT(bnet_cors_check_actual(origin, 0, NULL, NULL), BNET_ERR_CORS);
    CHECK_INT(bnet_cors_check_actual(origin, 1, origin, "true"), BNET_OK);
    CHECK_INT(bnet_cors_check_actual(origin, 1, origin, " true "), BNET_OK);
    CHECK_INT(bnet_cors_check_actual(origin, 1, origin, NULL), BNET_ERR_CORS);
    CHECK_INT(bnet_cors_check_actual(origin, 1, origin, "false"), BNET_ERR_CORS);
    CHECK_INT(bnet_cors_check_actual("null", 0, "null", NULL), BNET_OK);
    CHECK_INT(bnet_cors_check_actual("null", 0, "*", NULL), BNET_OK);
    CHECK_INT(bnet_cors_check_actual(NULL, 0, "*", NULL), BNET_ERR_CORS);

    CHECK_INT(bnet_cors_check_preflight(origin, 0, "PUT", "X-Token, Content-Type", origin,
                                        NULL, "GET, PUT, POST", "X-Token, Content-Type"),
              BNET_OK);
    CHECK_INT(bnet_cors_check_preflight(origin, 0, "DELETE", NULL, origin, NULL, "GET, PUT",
                                        NULL), BNET_ERR_CORS);
    CHECK_INT(bnet_cors_check_preflight(origin, 0, "PUT", "X-Token", origin, NULL, "PUT",
                                        NULL), BNET_ERR_CORS);
    CHECK_INT(bnet_cors_check_preflight(origin, 1, "PUT", "X-Token", origin, "true",
                                        "PUT", "X-Token"), BNET_OK);
    CHECK_INT(bnet_cors_check_preflight(origin, 1, "PUT", "X-Token", origin, NULL, "PUT",
                                        "X-Token"), BNET_ERR_CORS);
    /* Wildcards allowed only without credentials. */
    CHECK_INT(bnet_cors_check_preflight(origin, 0, "PUT", "X-Token", "*", NULL, "*", "*"),
              BNET_OK);
    CHECK_INT(bnet_cors_check_preflight(origin, 1, "PUT", "X-Token", origin, "true", "*", "*"),
              BNET_ERR_CORS);
    /* Requested headers case-insensitive. */
    CHECK_INT(bnet_cors_check_preflight(origin, 0, "put", "x-token", origin, NULL, "PUT",
                                        "X-Token"), BNET_OK);

    char hdrs[512];
    int n = bnet_cors_build_preflight_headers(origin, "PUT", "X-Token, Content-Type", hdrs,
                                              sizeof(hdrs));
    CHECK(n > 0);
    CHECK_STR(hdrs, "Origin: https://app.example\r\nAccess-Control-Request-Method: PUT\r\n"
                    "Access-Control-Request-Headers: X-Token, Content-Type\r\n");
    n = bnet_cors_build_preflight_headers(origin, "POST", NULL, hdrs, sizeof(hdrs));
    CHECK(n > 0);
    CHECK_STR(hdrs, "Origin: https://app.example\r\nAccess-Control-Request-Method: POST\r\n");
}

static int64_t g_hsts_now = 1000;
static int64_t hsts_clock(void* user) {
    (void)user;
    return g_hsts_now;
}

static int count_cb(const char* name, void* user) {
    (void)name;
    (*(int*)user)++;
    return 0;
}

static void test_hsts(void) {
    /* Built-in list covers target sites. */
    bnet_hsts_store_t* s = bnet_hsts_new();
    CHECK(s != NULL);
    CHECK_INT(bnet_hsts_should_upgrade(s, "www.baidu.com"), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "www.bilibili.com"), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "api.bilibili.com"), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "i0.hdslb.com"), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "www.zhihu.com"), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "pic.zhimg.com"), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "cn.bing.com"), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "example.com"), 0);
    size_t builtin_total = bnet_hsts_count(s);
    CHECK(builtin_total >= 10);

    g_hsts_now = 1000;
    bnet_hsts_set_clock(s, hsts_clock, NULL);
    /* Ignored over plain HTTP or malformed headers. */
    CHECK_INT(bnet_hsts_observe(s, "example.com", "max-age=3600", g_hsts_now, 0), 0);
    CHECK_INT(bnet_hsts_should_upgrade(s, "example.com"), 0);
    CHECK_INT(bnet_hsts_observe(s, "example.com", "includeSubDomains", g_hsts_now, 1), 0);
    CHECK_INT(bnet_hsts_observe(s, "example.com", "max-age=abc", g_hsts_now, 1), 0);
    CHECK_INT(bnet_hsts_should_upgrade(s, "example.com"), 0);
    CHECK_INT(bnet_hsts_observe(s, "example.com", "max-age=3600; includeSubDomains", g_hsts_now, 1),
              1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "example.com"), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "sub.example.com"), 1);
    CHECK_INT(bnet_hsts_observe(s, "other.test", "max-age=100", g_hsts_now, 1), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "other.test"), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "sub.other.test"), 0);
    g_hsts_now = 1101;
    CHECK_INT(bnet_hsts_should_upgrade(s, "other.test"), 0); /* expired */
    CHECK_INT(bnet_hsts_should_upgrade(s, "example.com"), 1);
    g_hsts_now = 1000;
    /* max-age=0 deletes a dynamic entry but not built-ins. */
    CHECK_INT(bnet_hsts_observe(s, "example.com", "max-age=0", g_hsts_now, 1), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "example.com"), 0);
    CHECK_INT(bnet_hsts_observe(s, "www.baidu.com", "max-age=0", g_hsts_now, 1), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s, "www.baidu.com"), 1);

    /* Persistence roundtrip. */
    bnet_hsts_delete(s, "other.test");
    CHECK_INT(bnet_hsts_observe(s, "persist.test", "max-age=500; includeSubDomains", g_hsts_now, 1),
              1);
    const char* path = ".build-tmp/hosttest-work/hsts_test/hsts.txt";
    (void)bnet_fs_unlink(path);
    CHECK_INT(bnet_hsts_save(s, path), 0);
    void* raw = NULL;
    size_t len = 0;
    CHECK_INT(bnet_fs_read(path, &raw, &len, 1024 * 1024), 0);
    if (raw) {
        CHECK(strncmp((const char*)raw, "# NekoBrowse hsts v1", 19) == 0);
        CHECK(strstr((const char*)raw, "persist.test") != NULL);
        free(raw);
    }
    bnet_hsts_store_t* s2 = bnet_hsts_new();
    bnet_hsts_set_clock(s2, hsts_clock, NULL);
    CHECK_INT(bnet_hsts_load(s2, path), 0);
    CHECK_INT(bnet_hsts_should_upgrade(s2, "persist.test"), 1);
    CHECK_INT(bnet_hsts_should_upgrade(s2, "a.persist.test"), 1);
    g_hsts_now = 1600;
    CHECK_INT(bnet_hsts_should_upgrade(s2, "persist.test"), 0);
    g_hsts_now = 1000;
    CHECK_INT(bnet_hsts_count(s2), builtin_total + 1);
    bnet_hsts_info_t* list = NULL;
    size_t n = 0;
    CHECK_INT(bnet_hsts_list(s2, &list, &n), 0);
    CHECK_INT(n, builtin_total + 1);
    int saw_builtin = 0, saw_dynamic = 0;
    for (size_t i = 0; i < n; i++) {
        if (list[i].builtin && strcmp(list[i].domain, "www.baidu.com") == 0) saw_builtin = 1;
        if (!list[i].builtin && strcmp(list[i].domain, "persist.test") == 0) saw_dynamic = 1;
    }
    CHECK(saw_builtin && saw_dynamic);
    bnet_hsts_list_free(list);
    CHECK_INT(bnet_hsts_delete(s2, "persist.test"), 0);
    CHECK_INT(bnet_hsts_should_upgrade(s2, "persist.test"), 0);
    CHECK_INT(bnet_hsts_clear(s2), 0);
    CHECK_INT(bnet_hsts_count(s2), builtin_total);
    bnet_hsts_free(s2);
    bnet_hsts_free(s);
    (void)bnet_fs_unlink(path);

    /* Global store exists and has the built-ins. */
    bnet_hsts_store_t* g = bnet_hsts_global();
    CHECK(g != NULL);
    CHECK_INT(bnet_hsts_should_upgrade(g, "cn.bing.com"), 1);
}

static int dummy_fetch(const bnet_transport_ops_t* self, const bnet_transport_request_t* req,
                       bnet_transport_response_t* resp) {
    (void)self;
    (void)req;
    memset(resp, 0, sizeof(*resp));
    resp->struct_size = sizeof(*resp);
    resp->status = 204;
    return BNET_OK;
}

static void test_priority_and_transport(void) {
    CHECK(bnet_priority_for_resource(BNET_RT_DOCUMENT) == BNET_PRIO_MAIN_DOCUMENT);
    CHECK(bnet_priority_for_resource(BNET_RT_STYLESHEET) == BNET_PRIO_STYLESHEET);
    CHECK(bnet_priority_for_resource(BNET_RT_SCRIPT) == BNET_PRIO_SYNC_SCRIPT);
    CHECK(bnet_priority_for_resource(BNET_RT_FONT) == BNET_PRIO_FONT);
    CHECK(bnet_priority_for_resource(BNET_RT_IMAGE) == BNET_PRIO_OTHER);
    CHECK(bnet_priority_for_resource(BNET_RT_BEACON) == BNET_PRIO_BEACON);
    CHECK(BNET_PRIO_MAIN_DOCUMENT < BNET_PRIO_STYLESHEET);
    CHECK(BNET_PRIO_STYLESHEET < BNET_PRIO_SYNC_SCRIPT);
    CHECK(BNET_PRIO_SYNC_SCRIPT < BNET_PRIO_FONT);
    CHECK(BNET_PRIO_FONT < BNET_PRIO_IMAGE_FIRST);
    CHECK(BNET_PRIO_IMAGE_FIRST < BNET_PRIO_OTHER);
    CHECK(BNET_PRIO_OTHER < BNET_PRIO_BEACON);

    bnet_transport_reset_for_tests();
    CHECK_INT(bnet_transport_backend(), BNET_BACKEND_LEGACY);
    CHECK_STR(bnet_transport_backend_name(), "legacy");
    CHECK_INT(bnet_transport_supports_http2(), 0);
    CHECK_INT(bnet_transport_alpn_h2_requested(), 0);
    bnet_transport_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.abi_version = BNET_TRANSPORT_ABI_VERSION;
    ops.name = "curl";
    ops.supports_http2 = 1;
    ops.supports_streaming = 1;
    ops.fetch = dummy_fetch;
    CHECK_INT(bnet_transport_register_ops(BNET_BACKEND_CURL, &ops), 0);
    CHECK(bnet_transport_ops(BNET_BACKEND_CURL) == &ops);
    CHECK_INT(bnet_transport_set_active_backend(BNET_BACKEND_CURL), 0);
    CHECK_STR(bnet_transport_backend_name(), "curl");
    CHECK_INT(bnet_transport_supports_http2(), 1);
    CHECK_INT(bnet_transport_alpn_h2_requested(), 1);
    /* Wrong ABI / missing fetch are rejected. */
    bnet_transport_ops_t bad = ops;
    bad.abi_version = 999;
    CHECK_INT(bnet_transport_register_ops(BNET_BACKEND_CURL, &bad), -1);
    bad = ops;
    bad.fetch = NULL;
    CHECK_INT(bnet_transport_register_ops(BNET_BACKEND_CURL, &bad), -1);
    CHECK_INT(bnet_transport_register_ops(99, &ops), -1);
    bnet_transport_reset_for_tests();
    CHECK_INT(bnet_transport_backend(), BNET_BACKEND_LEGACY);

    /* Priority queue: urgent first, FIFO within one priority. */
    bnet_prio_queue_t* q = bnet_prio_queue_new();
    int a = 1, b = 2, c = 3, d = 4, e = 5;
    CHECK_INT(bnet_prio_queue_push(q, BNET_PRIO_BEACON, 10, &a), 0);
    CHECK_INT(bnet_prio_queue_push(q, BNET_PRIO_MAIN_DOCUMENT, 11, &b), 0);
    CHECK_INT(bnet_prio_queue_push(q, BNET_PRIO_STYLESHEET, 12, &c), 0);
    CHECK_INT(bnet_prio_queue_push(q, BNET_PRIO_MAIN_DOCUMENT, 13, &d), 0);
    CHECK_INT(bnet_prio_queue_push(q, BNET_PRIO_FONT, 14, &e), 0);
    CHECK_INT(bnet_prio_queue_count(q), 5);
    uint64_t id = 0;
    int prio = -1;
    CHECK(bnet_prio_queue_pop(q, &id, &prio) == &b);
    CHECK_INT(id, 11);
    CHECK_INT(prio, BNET_PRIO_MAIN_DOCUMENT);
    CHECK(bnet_prio_queue_pop(q, &id, &prio) == &d);
    CHECK_INT(id, 13);
    CHECK(bnet_prio_queue_pop(q, &id, &prio) == &c);
    CHECK_INT(prio, BNET_PRIO_STYLESHEET);
    CHECK_INT(bnet_prio_queue_remove(q, 14), 1);
    CHECK_INT(bnet_prio_queue_remove(q, 14), 0);
    CHECK(bnet_prio_queue_pop(q, &id, &prio) == &a);
    CHECK_INT(prio, BNET_PRIO_BEACON);
    CHECK(bnet_prio_queue_pop(q, &id, &prio) == NULL);
    CHECK_INT(bnet_prio_queue_count(q), 0);
    bnet_prio_queue_free(q);
}

static int g_trip_count = 0;
static char g_trip_reason[64];
static void trip_cb(void* user, const char* reason, uint64_t value, uint64_t limit) {
    (void)user; (void)value; (void)limit;
    g_trip_count++;
    snprintf(g_trip_reason, sizeof(g_trip_reason), "%s", reason ? reason : "");
}

static void test_limiter(void) {
    bnet_limiter_t* l = bnet_limiter_new(2, 8, 1000);
    CHECK(l != NULL);
    g_trip_count = 0;
    g_trip_reason[0] = '\0';
    bnet_limiter_set_hook(l, trip_cb, NULL);
    CHECK_INT(bnet_limiter_begin(l, BNET_PRIO_MAIN_DOCUMENT), 0);
    CHECK_INT(bnet_limiter_begin(l, BNET_PRIO_OTHER), 0);
    CHECK_INT(bnet_limiter_begin(l, BNET_PRIO_OTHER), BNET_ERR_LIMIT); /* request limit */
    CHECK_INT(bnet_limiter_tripped(l), 1);
    CHECK_INT(g_trip_count, 1);
    CHECK(strstr(g_trip_reason, "request") != NULL);
    CHECK(strlen(bnet_limiter_message(l)) > 0);
    uint32_t requests = 0, concurrent = 0;
    uint64_t memory = 0;
    bnet_limiter_stats(l, &requests, &concurrent, &memory);
    CHECK_INT(requests, 2);
    CHECK_INT(concurrent, 2);
    CHECK_INT(memory, 0);
    bnet_limiter_end(l, 100);
    bnet_limiter_stats(l, &requests, &concurrent, &memory);
    CHECK_INT(concurrent, 1);
    CHECK_INT(memory, 100);
    CHECK_INT(bnet_limiter_begin(l, BNET_PRIO_OTHER), BNET_ERR_LIMIT); /* still tripped */
    bnet_limiter_reset(l);
    CHECK_INT(bnet_limiter_tripped(l), 0);
    CHECK_INT(bnet_limiter_begin(l, BNET_PRIO_MAIN_DOCUMENT), 0);
    g_trip_count = 0;
    bnet_limiter_end(l, 2000); /* over 1000-byte memory budget */
    CHECK_INT(bnet_limiter_tripped(l), 1);
    CHECK_INT(g_trip_count, 1);
    CHECK(strstr(g_trip_reason, "memory") != NULL);
    bnet_limiter_reset(l);
    CHECK_INT(bnet_limiter_begin(l, 0), 0);
    CHECK_INT(bnet_limiter_begin(l, 0), 0);
    CHECK_INT(bnet_limiter_begin(l, 0), BNET_ERR_LIMIT); /* requests: 2 max */
    bnet_limiter_free(l);

    /* Concurrency limit rejects new work without tripping the breaker. */
    bnet_limiter_t* l2 = bnet_limiter_new(10, 1, 1000);
    CHECK_INT(bnet_limiter_begin(l2, 0), 0);
    CHECK_INT(bnet_limiter_begin(l2, 0), BNET_ERR_LIMIT);
    CHECK_INT(bnet_limiter_tripped(l2), 0);
    bnet_limiter_end(l2, 0);
    CHECK_INT(bnet_limiter_begin(l2, 0), 0);
    bnet_limiter_free(l2);

    bnet_limiter_t* d = bnet_limiter_new_default();
    CHECK(d != NULL);
    CHECK_INT(bnet_limiter_tripped(d), 0);
    bnet_limiter_free(d);
}

static void test_ua_accept(void) {
    CHECK_INT(bnet_user_agent_mode(), BNET_UA_MODE_CHROMIUM_NEKO);
    const char* ua = bnet_user_agent();
    CHECK(strncmp(ua, "Mozilla/5.0 (X11; PixelNeko x86_64) AppleWebKit/537.36", 54) == 0);
    CHECK(strstr(ua, "Chrome/" BNET_CHROME_VERSION) != NULL);
    CHECK(strstr(ua, "NekoBrowse/3.0") != NULL);
    CHECK(strstr(ua, "NekoBrowse/2.0") == NULL);
    bnet_set_user_agent_mode(BNET_UA_MODE_NEKO_ONLY);
    CHECK_INT(bnet_user_agent_mode(), BNET_UA_MODE_NEKO_ONLY);
    CHECK_STR(bnet_user_agent(), "NekoBrowse/3.0");
    CHECK_STR(bnet_user_agent_for_mode(BNET_UA_MODE_NEKO_ONLY), "NekoBrowse/3.0");
    bnet_set_user_agent_mode(BNET_UA_MODE_CHROMIUM_NEKO);
    CHECK_INT(bnet_user_agent_mode(), BNET_UA_MODE_CHROMIUM_NEKO);
    CHECK(strstr(bnet_user_agent(), "Chrome/" BNET_CHROME_VERSION) != NULL);

    CHECK_STR(bnet_platform_name(), "Linux x86_64");
    CHECK_STR(bnet_accept_language(), "zh-CN,zh;q=0.9,en;q=0.8");
    CHECK(strstr(bnet_accept_for_resource(BNET_RT_DOCUMENT), "text/html") != NULL);
    CHECK(strstr(bnet_accept_for_resource(BNET_RT_IMAGE), "image/webp") != NULL);
    CHECK(strstr(bnet_accept_for_resource(BNET_RT_IMAGE), "image/svg+xml") != NULL);
    CHECK(strstr(bnet_accept_for_resource(BNET_RT_IMAGE), "image/png") != NULL);
    CHECK(strstr(bnet_accept_for_resource(BNET_RT_IMAGE), "image/*") != NULL);
    CHECK(strstr(bnet_accept_for_resource(BNET_RT_STYLESHEET), "text/css") != NULL);
    CHECK_STR(bnet_accept_for_resource(BNET_RT_SCRIPT), "*/*");

    CHECK_INT(bnet_header_has_token("keep-alive, close", "close"), 1);
    CHECK_INT(bnet_header_has_token("gzip, deflate, br", "br"), 1);
    CHECK_INT(bnet_header_has_token("keep-alive", "close"), 0);
    CHECK_INT(bnet_header_has_token(NULL, "x"), 0);
}

int main(void) {
    setenv("BNET_HOST_SYSTEM_ROOT", ".build-tmp/hosttest-work/sysroot", 1);
    test_psl();
    test_origin_site();
    test_referrer();
    test_mixed_content();
    test_cors();
    test_hsts();
    test_priority_and_transport();
    test_limiter();
    test_ua_accept();
    TEST_SUMMARY("security/cors/psl/hsts/policy");
}
