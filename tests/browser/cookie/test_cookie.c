#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser_net.h"
#include "bnet_platform.h"
#include "test_util.h"

#define NOW 1700000000LL

static const char* jsget(bnet_cookiejar_t* jar, const char* url) {
    static char buf[16384];
    bnet_cookie_js_get(jar, url, buf, sizeof(buf));
    return buf;
}

static void test_basic_domain_path(void) {
    bnet_cookiejar_t* jar = bnet_cookie_jar_new();
    CHECK(jar != NULL);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/", "a=1; Path=/"), 0);
    CHECK_STR(jsget(jar, "https://example.com/"), "a=1");

    /* Host-only cookie set at www.example.com is not sent to api.example.com. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://www.example.com/", "hostonly=1"), 0);
    CHECK_STR(jsget(jar, "https://www.example.com/x"), "hostonly=1");
    {
        bnet_cookie_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        char out[256];
        bnet_cookie_js_get(jar, "https://api.example.com/", out, sizeof(out));
        CHECK(strstr(out, "hostonly") == NULL);
    }

    /* Domain cookie is sent to subdomains and siblings; leading dot ignored. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://www.example.com/",
                                       "dom=1; Domain=.example.com"), 0);
    CHECK_INT(bnet_cookie_store_header(jar, "https://other.org/",
                                       "dom=2; Domain=example.com"), BNET_ERR_INVALID);
    char out[512];
    bnet_cookie_js_get(jar, "https://api.example.com/", out, sizeof(out));
    CHECK(strstr(out, "dom=1") != NULL);
    bnet_cookie_js_get(jar, "https://notexample.com/", out, sizeof(out));
    CHECK(strstr(out, "dom=1") == NULL);

    /* Trailing dot in Domain attribute is ignored => host-only. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://www.example.com/",
                                       "trail=1; Domain=example.com."), 0);
    bnet_cookie_js_get(jar, "https://api.example.com/", out, sizeof(out));
    CHECK(strstr(out, "trail=1") == NULL);
    bnet_cookie_js_get(jar, "https://www.example.com/", out, sizeof(out));
    CHECK(strstr(out, "trail=1") != NULL);

    /* Default path algorithm: /a/b/c -> /a/b; query must not confuse it. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/a/b/c?x=/y", "dp=1"), 0);
    bnet_cookie_js_get(jar, "https://example.com/a/b/d", out, sizeof(out));
    CHECK(strstr(out, "dp=1") != NULL);
    bnet_cookie_js_get(jar, "https://example.com/a/x", out, sizeof(out));
    CHECK(strstr(out, "dp=1") == NULL);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/only", "root=1"), 0);
    bnet_cookie_js_get(jar, "https://example.com/anything", out, sizeof(out));
    CHECK(strstr(out, "root=1") != NULL);
    /* Path matching: cookie Path=/a matches /a/b but not /ab. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/", "pa=1; Path=/a"), 0);
    bnet_cookie_js_get(jar, "https://example.com/a/b", out, sizeof(out));
    CHECK(strstr(out, "pa=1") != NULL);
    bnet_cookie_js_get(jar, "https://example.com/ab", out, sizeof(out));
    CHECK(strstr(out, "pa=1") == NULL);

    /* Secure: not sent over http, JS getter on http hides it too. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/", "sec=1; Secure; Path=/"), 0);
    bnet_cookie_build_header(jar, "http://example.com/", out, sizeof(out));
    CHECK(strstr(out, "sec=1") == NULL);
    bnet_cookie_js_get(jar, "http://example.com/", out, sizeof(out));
    CHECK(strstr(out, "sec=1") == NULL);
    bnet_cookie_build_header(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "sec=1") != NULL);

    /* HttpOnly: sent on HTTP, hidden from document.cookie, rejected from JS. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "ho=1; HttpOnly; Path=/"), 0);
    bnet_cookie_build_header(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "ho=1") != NULL);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "ho=1") == NULL);
    CHECK(bnet_cookie_js_set(jar, "https://example.com/", "ho2=1; HttpOnly") < 0);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "ho2") == NULL);

    bnet_cookie_jar_free(jar);
}

static void test_expires_max_age(void) {
    bnet_host_set_time(NOW);
    bnet_cookiejar_t* jar = bnet_cookie_jar_new();
    char out[256];
    /* Max-Age wins over an already-expired Expires. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "m=1; Max-Age=100; Expires=Thu, 01 Jan 1970 00:00:00 GMT"),
              0);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "m=1") != NULL);
    bnet_host_set_time(NOW + 101);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "m=1") == NULL);
    bnet_host_set_time(NOW);

    /* Expires alone. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "e=1; Expires=Wed, 21 Oct 2037 07:28:00 GMT"), 0);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "e=1") != NULL);
    bnet_host_set_time(2200000000LL);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "e=1") == NULL);
    bnet_host_set_time(NOW);

    /* Max-Age=0 deletes existing cookie. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/", "del=1; Path=/"), 0);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "del=1") != NULL);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "del=1; Path=/; Max-Age=0"), 0);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "del=1") == NULL);

    /* Invalid Max-Age is ignored (falls back to session). */
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/", "bad=1; Max-Age=abc"), 0);
    bnet_host_set_time(NOW + 1000000);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "bad=1") != NULL);
    bnet_host_set_time(NOW);

    /* Invalid Expires is ignored. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "bade=1; Expires=not a date"), 0);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "bade=1") != NULL);

    bnet_cookie_jar_free(jar);
    bnet_host_reset_time();
}

static void test_size_limits(void) {
    bnet_cookiejar_t* jar = bnet_cookie_jar_new();
    char* big = (char*)malloc(5000);
    memset(big, 'x', 4093);
    big[4093] = '\0';
    char line[4200];
    /* name "big" (3) + value 4093 = 4096 => accepted (v2's 512 limit is gone). */
    snprintf(line, sizeof(line), "big=%s", big);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/", line), 0);
    big[4093] = 'x';
    big[4094] = '\0';
    snprintf(line, sizeof(line), "big=%s", big);
    /* 3 + 4094 = 4097 => rejected. */
    CHECK(bnet_cookie_store_header(jar, "https://example.com/", line) < 0);
    free(big);
    CHECK_INT(bnet_cookie_count(jar), 1);

    /* Malformed / empty names. */
    CHECK(bnet_cookie_store_header(jar, "https://example.com/", "noequals") < 0);
    CHECK(bnet_cookie_store_header(jar, "https://example.com/", "=v") == 0);
    CHECK(bnet_cookie_store_header(jar, "https://example.com/", "=") < 0);
    CHECK(bnet_cookie_store_header(jar, "https://example.com/", "a b=1") < 0);
    bnet_cookie_jar_free(jar);
}

static void test_samesite_matrix(void) {
    bnet_cookiejar_t* jar = bnet_cookie_jar_new();
    char out[512];
    const char* target = "https://example.com/app";
    bnet_cookie_ctx_t cross_fetch = { "https://other.com/page", 0, 1, 0, 0 };
    bnet_cookie_ctx_t cross_nav = { "https://other.com/page", 1, 0, 0, 0 };
    bnet_cookie_ctx_t cross_form = { "https://other.com/page", 1, 0, 1, 0 };
    bnet_cookie_ctx_t same_fetch = { "https://www.example.com/page", 0, 1, 0, 0 };
    bnet_cookie_ctx_t same_nav = { "https://www.example.com/page", 1, 0, 0, 0 };
    bnet_cookie_ctx_t insecure_fetch = { "http://example.com/page", 0, 1, 0, 0 };

    /* Default SameSite is Lax. */
    CHECK_INT(bnet_cookie_store_header(jar, target, "laxdef=1; Path=/"), 0);
    bnet_cookie_build_header_ctx(jar, target, &cross_fetch, out, sizeof(out));
    CHECK(strstr(out, "laxdef=1") == NULL);
    bnet_cookie_build_header_ctx(jar, target, &cross_form, out, sizeof(out));
    CHECK(strstr(out, "laxdef=1") == NULL);
    bnet_cookie_build_header_ctx(jar, target, &cross_nav, out, sizeof(out));
    CHECK(strstr(out, "laxdef=1") != NULL);
    bnet_cookie_build_header_ctx(jar, target, &same_fetch, out, sizeof(out));
    CHECK(strstr(out, "laxdef=1") != NULL);
    bnet_cookie_build_header_ctx(jar, target, &same_nav, out, sizeof(out));
    CHECK(strstr(out, "laxdef=1") != NULL);
    /* Same-site determination is schemeful: http page -> https target differs. */
    bnet_cookie_build_header_ctx(jar, target, &insecure_fetch, out, sizeof(out));
    CHECK(strstr(out, "laxdef=1") == NULL);

    /* Strict. */
    CHECK_INT(bnet_cookie_store_header(jar, target, "strict=1; Path=/; SameSite=Strict"), 0);
    bnet_cookie_build_header_ctx(jar, target, &cross_nav, out, sizeof(out));
    CHECK(strstr(out, "strict=1") == NULL);
    bnet_cookie_build_header_ctx(jar, target, &same_fetch, out, sizeof(out));
    CHECK(strstr(out, "strict=1") != NULL);
    bnet_cookie_build_header_ctx(jar, target, &same_nav, out, sizeof(out));
    CHECK(strstr(out, "strict=1") != NULL);

    /* SameSite=None requires Secure. */
    CHECK(bnet_cookie_store_header(jar, target, "none1=1; Path=/; SameSite=None") < 0);
    CHECK_INT(bnet_cookie_store_header(jar, target,
                                       "none2=1; Path=/; SameSite=None; Secure"), 0);
    bnet_cookie_build_header_ctx(jar, target, &cross_fetch, out, sizeof(out));
    CHECK(strstr(out, "none2=1") != NULL);
    bnet_cookie_build_header_ctx(jar, target, &same_fetch, out, sizeof(out));
    CHECK(strstr(out, "none2=1") != NULL);
    /* http target never gets Secure cookie. */
    bnet_cookie_build_header_ctx(jar, "http://example.com/app", &cross_fetch, out, sizeof(out));
    CHECK(strstr(out, "none2=1") == NULL);

    /* Third-party policy default allows SameSite=None; Secure; setting blocks. */
    CHECK_INT(bnet_cookie_get_third_party_block(jar), 0);
    bnet_cookie_set_third_party_block(jar, 1);
    CHECK_INT(bnet_cookie_get_third_party_block(jar), 1);
    bnet_cookie_build_header_ctx(jar, target, &cross_fetch, out, sizeof(out));
    CHECK(strstr(out, "none2=1") == NULL);
    bnet_cookie_build_header_ctx(jar, target, &cross_nav, out, sizeof(out));
    CHECK(strstr(out, "none2=1") != NULL);
    bnet_cookie_build_header_ctx(jar, target, &same_fetch, out, sizeof(out));
    CHECK(strstr(out, "none2=1") != NULL);
    bnet_cookie_set_third_party_block(jar, 0);

    /* omit_credentials context suppresses everything. */
    bnet_cookie_ctx_t omit = { "https://other.com/page", 0, 1, 0, 1 };
    bnet_cookie_build_header_ctx(jar, target, &omit, out, sizeof(out));
    CHECK_STR(out, "");

    /* NULL context / legacy API remains first-party: everything sent. */
    bnet_cookie_build_header(jar, target, out, sizeof(out));
    CHECK(strstr(out, "strict=1") != NULL);
    CHECK(strstr(out, "none2=1") != NULL);
    CHECK(strstr(out, "laxdef=1") != NULL);

    /* SameSite attribute parsing (case-insensitive). */
    CHECK_INT(bnet_cookie_store_header(jar, target, "ss1=1; SameSite=STRICT; Secure; Path=/"), 0);
    bnet_cookie_build_header_ctx(jar, target, &cross_fetch, out, sizeof(out));
    CHECK(strstr(out, "ss1=1") == NULL);
    bnet_cookie_build_header_ctx(jar, target, &same_fetch, out, sizeof(out));
    CHECK(strstr(out, "ss1=1") != NULL);
    bnet_cookie_jar_free(jar);
    (void)cross_fetch;
}

static void test_prefixes(void) {
    bnet_cookiejar_t* jar = bnet_cookie_jar_new();
    char out[256];
    /* __Secure- */
    CHECK(bnet_cookie_store_header(jar, "https://example.com/", "__Secure-a=1") < 0);
    CHECK(bnet_cookie_store_header(jar, "http://example.com/",
                                   "__Secure-a=1; Secure") < 0);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "__Secure-a=1; Secure"), 0);
    /* __Host- */
    CHECK(bnet_cookie_store_header(jar, "https://example.com/",
                                   "__Host-a=1; Secure; Domain=example.com; Path=/") < 0);
    CHECK(bnet_cookie_store_header(jar, "https://example.com/",
                                   "__Host-a=1; Secure; Path=/foo") < 0);
    CHECK(bnet_cookie_store_header(jar, "https://example.com/",
                                   "__Host-a=1; Path=/") < 0);
    CHECK(bnet_cookie_store_header(jar, "http://example.com/",
                                   "__Host-a=1; Secure; Path=/") < 0);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "__Host-a=1; Secure; Path=/"), 0);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "__Secure-a=1") != NULL);
    CHECK(strstr(out, "__Host-a=1") != NULL);

    /* Partitioned is stored as a normal cookie. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "part=1; Partitioned; Secure; SameSite=None; Path=/"), 0);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "part=1") != NULL);
    /* SameSite=None with Secure required even for Partitioned. */
    CHECK(bnet_cookie_store_header(jar, "https://example.com/",
                                   "part2=1; Partitioned; SameSite=None") < 0);
    bnet_cookie_jar_free(jar);
}

static void test_public_suffix_and_domain(void) {
    bnet_cookiejar_t* jar = bnet_cookie_jar_new();
    char out[256];
    /* Domain=public suffix must be rejected (unless host == suffix). */
    CHECK(bnet_cookie_store_header(jar, "https://foo.com/", "p=1; Domain=com") < 0);
    CHECK(bnet_cookie_store_header(jar, "https://foo.com.cn/", "p=1; Domain=com.cn") < 0);
    CHECK(bnet_cookie_store_header(jar, "https://foo.co.uk/", "p=1; Domain=co.uk") < 0);
    CHECK(bnet_cookie_store_header(jar, "https://foo.com.hk/", "p=1; Domain=com.hk") < 0);
    CHECK(bnet_cookie_store_header(jar, "https://foo.bj.cn/", "p=1; Domain=bj.cn") < 0);
    /* Public suffix host itself can set host-only cookie. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://com.cn/", "p=1; Domain=com.cn"), 0);
    bnet_cookie_js_get(jar, "https://com.cn/", out, sizeof(out));
    CHECK(strstr(out, "p=1") != NULL);
    /* Registrable-domain sibling sharing under com.cn. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://www.example.com.cn/",
                                       "cn=1; Domain=example.com.cn; Path=/"), 0);
    bnet_cookie_js_get(jar, "https://api.example.com.cn/", out, sizeof(out));
    CHECK(strstr(out, "cn=1") != NULL);
    bnet_cookie_js_get(jar, "https://other.com.cn/", out, sizeof(out));
    CHECK(strstr(out, "cn=1") == NULL);
    /* Wrong domain. */
    CHECK(bnet_cookie_store_header(jar, "https://example.com/",
                                   "x=1; Domain=other.com") < 0);
    CHECK(bnet_cookie_store_header(jar, "https://example.com/",
                                   "x=1; Domain=ample.com") < 0);
    bnet_cookie_jar_free(jar);
}

static void test_order_and_update(void) {
    bnet_cookiejar_t* jar = bnet_cookie_jar_new();
    char out[512];
    /* Set in deliberately unsorted path order. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "root=1; Path=/"), 0);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "deep=1; Path=/a/b"), 0);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "mid=1; Path=/a"), 0);
    bnet_cookie_build_header(jar, "https://example.com/a/b/c", out, sizeof(out));
    CHECK_STR(out, "deep=1; mid=1; root=1");

    /* Same path: creation time order. */
    bnet_cookie_jar_clear(jar);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/", "first=1; Path=/"), 0);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/", "second=1; Path=/"), 0);
    /* Update "first": value changes but creation time must be preserved. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/", "first=2; Path=/"), 0);
    bnet_cookie_build_header(jar, "https://example.com/", out, sizeof(out));
    CHECK_STR(out, "first=2; second=1");
    CHECK_INT(bnet_cookie_count(jar), 2);
    bnet_cookie_jar_free(jar);
}

static void test_eviction(void) {
    bnet_cookiejar_t* jar = bnet_cookie_jar_new();
    char line[128], out[8192];
    /* Per-domain limit 180 (bucket example.com). c000 lives on
     * only.example.com so it can be touched individually; the other 179 live
     * on www.example.com (same registrable-domain bucket). */
    CHECK_INT(bnet_cookie_store_header(jar, "https://only.example.com/",
                                       "c000=1; Path=/; Max-Age=100000"), 0);
    for (int i = 1; i < 180; i++) {
        snprintf(line, sizeof(line), "c%03d=1; Path=/; Max-Age=100000", i);
        CHECK_INT(bnet_cookie_store_header(jar, "https://www.example.com/", line), 0);
    }
    CHECK_INT(bnet_cookie_count(jar), 180);
    /* Touch only c000: request to only.example.com makes c000 MRU while the
     * www.example.com cookies keep their creation-order last_access. */
    bnet_cookie_build_header(jar, "https://only.example.com/", out, sizeof(out));
    CHECK(strstr(out, "c000=1") != NULL);
    snprintf(line, sizeof(line), "new=1; Path=/; Max-Age=100000");
    CHECK_INT(bnet_cookie_store_header(jar, "https://www.example.com/", line), 0);
    CHECK_INT(bnet_cookie_count(jar), 180);
    bnet_cookie_build_header(jar, "https://only.example.com/", out, sizeof(out));
    CHECK(strstr(out, "c000=1") != NULL);   /* recently accessed => kept */
    bnet_cookie_build_header(jar, "https://www.example.com/", out, sizeof(out));
    CHECK(strstr(out, "new=1") != NULL);
    /* c001 had the oldest last_access and is evicted by LRU. */
    CHECK(strstr(out, "c001=1") == NULL);
    CHECK(strstr(out, "c002=1") != NULL);

    /* Expired cookies are cleaned before LRU eviction. */
    bnet_host_set_time(1700000000LL);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "exp=1; Max-Age=1; Path=/"), 0);
    bnet_host_set_time(1700000100LL);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "fresh=1; Max-Age=100000; Path=/"), 0);
    CHECK_INT(bnet_cookie_count(jar), 180); /* expired removed, no live cookie evicted */
    bnet_cookie_build_header(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "exp=1") == NULL);
    CHECK(strstr(out, "fresh=1") != NULL);

    /* Total limit 4000 across domains (each under 180 per domain). */
    bnet_cookie_jar_clear(jar);
    int domains = 25;
    for (int d = 0; d < domains; d++) {
        char url[64];
        snprintf(url, sizeof(url), "https://d%d.test/", d);
        for (int i = 0; i < 160; i++) {
            snprintf(line, sizeof(line), "k%d=1; Path=/; Max-Age=100000", i);
            bnet_cookie_store_header(jar, url, line);
        }
    }
    CHECK_INT(bnet_cookie_count(jar), 4000);
    CHECK_INT(bnet_cookie_store_header(jar, "https://new.test/", "x=1; Max-Age=100000"), 0);
    CHECK_INT(bnet_cookie_count(jar), 4000);
    bnet_host_reset_time();
    bnet_cookie_jar_free(jar);
}

static void test_js_and_management(void) {
    bnet_cookiejar_t* jar = bnet_cookie_jar_new();
    char out[1024];
    /* Opaque origins: empty getter and rejected setter. */
    CHECK_STR(jsget(jar, "file:///tmp/x"), "");
    CHECK_STR(jsget(jar, "data:text/html,hi"), "");
    CHECK_STR(jsget(jar, "about:blank"), "");
    CHECK(bnet_cookie_js_set(jar, "file:///tmp/x", "a=1") < 0);
    CHECK(bnet_cookie_js_set(jar, "data:text/html,hi", "a=1") < 0);
    /* JS setter/getter share the jar with HTTP Set-Cookie. */
    CHECK_INT(bnet_cookie_js_set(jar, "https://example.com/page", "js=1"), 0);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/page2", "http=2"), 0);
    bnet_cookie_js_get(jar, "https://example.com/page", out, sizeof(out));
    CHECK(strstr(out, "js=1") != NULL);
    CHECK(strstr(out, "http=2") != NULL);
    bnet_cookie_build_header(jar, "https://example.com/page", out, sizeof(out));
    CHECK(strstr(out, "js=1") != NULL);
    CHECK(strstr(out, "http=2") != NULL);
    /* JS default path is the default-path algorithm (/page -> /). */
    CHECK_INT(bnet_cookie_js_set(jar, "https://example.com/a/b/c", "p=1"), 0);
    bnet_cookie_js_get(jar, "https://example.com/a/b/x", out, sizeof(out));
    CHECK(strstr(out, "p=1") != NULL);
    bnet_cookie_js_get(jar, "https://example.com/", out, sizeof(out));
    CHECK(strstr(out, "p=1") == NULL);
    /* JS SameSite/prefix validation applies. */
    CHECK(bnet_cookie_js_set(jar, "https://example.com/", "s=1; SameSite=None") < 0);
    CHECK(bnet_cookie_js_set(jar, "http://example.com/", "__Host-x=1; Secure; Path=/") < 0);
    CHECK_INT(bnet_cookie_js_set(jar, "https://example.com/",
                                 "__Host-ok=1; Secure; Path=/"), 0);
    /* Global jar convenience wrappers use the shared global jar. */
    bnet_cookies_clear();
    CHECK_INT(bnet_cookies_js_set("https://global.test/", "g=1"), 0);
    bnet_cookies_js_get("https://global.test/", out, sizeof(out));
    CHECK_STR(out, "g=1");
    bnet_cookie_store_header(bnet_cookie_global(), "https://global.test/", "h=2");
    bnet_cookies_js_get("https://global.test/", out, sizeof(out));
    CHECK_STR(out, "g=1; h=2");
    /* Management API. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://sub.example.com/",
                                       "sub=1; Path=/; HttpOnly; SameSite=Strict; Max-Age=500"),
              0);
    bnet_cookie_info_t* list = NULL;
    size_t n = 0;
    CHECK_INT(bnet_cookie_list(jar, "example.com", &list, &n), 0);
    size_t example_count = n;
    CHECK(n >= 4);
    int found_httponly = 0, found_strict = 0;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(list[i].name, "sub") == 0) {
            found_httponly = list[i].http_only;
            found_strict = list[i].same_site == BNET_COOKIE_SAMESITE_STRICT;
            CHECK_INT(list[i].expires != 0, 1);
        }
    }
    CHECK(found_httponly);
    CHECK(found_strict);
    bnet_cookie_list_free(list, n);
    list = NULL;
    n = 0;
    CHECK_INT(bnet_cookie_list(jar, "other.org", &list, &n), 0);
    CHECK_INT(n, 0);
    bnet_cookie_site_info_t* sites = NULL;
    size_t ns = 0;
    CHECK_INT(bnet_cookie_site_list(jar, &sites, &ns), 0);
    CHECK(ns >= 1);
    int site_found = 0;
    for (size_t i = 0; i < ns; i++) {
        if (strcmp(sites[i].site, "example.com") == 0) {
            site_found = 1;
            CHECK(sites[i].cookie_count >= 4);
            CHECK(sites[i].bytes > 0);
        }
    }
    CHECK(site_found);
    bnet_cookie_site_list_free(sites);
    CHECK_INT(bnet_cookie_delete_site(jar, "example.com"), (int)example_count);
    /* delete_site removed all example.com-domain cookies; count should drop. */
    CHECK_INT(bnet_cookie_count(jar), 0);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/", "one=1"), 0);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/", "two=1"), 0);
    CHECK_INT(bnet_cookie_delete_one(jar, "one", "example.com", "/"), 1);
    CHECK_INT(bnet_cookie_count(jar), 1);
    CHECK_INT(bnet_cookie_delete_domain(jar, "example.com", 1), 1);
    CHECK_INT(bnet_cookie_count(jar), 0);
    bnet_cookie_clear_all(jar);
    bnet_cookies_clear();
    bnet_cookie_jar_free(jar);
}

static void test_persistence(void) {
    bnet_host_set_time(NOW);
    setenv("BNET_HOST_SYSTEM_ROOT", ".build-tmp/hosttest-work/sysroot", 1);
    const char* path = ".build-tmp/hosttest-work/cookie_test/cookies.txt";
    (void)bnet_fs_unlink(path);
    bnet_cookiejar_t* jar = bnet_cookie_jar_new();
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "persist=hello%20world; Path=/; Max-Age=3600; HttpOnly; SameSite=None; Secure"),
              0);
    CHECK_INT(bnet_cookie_store_header(jar, "https://example.com/",
                                       "session=1; Path=/"), 0);
    CHECK_INT(bnet_cookie_store_header(jar, ".example.com" /* placeholder ignored */, "x=1"),
              BNET_ERR_INVALID);
    /* Domain cookie with creation/order and SameSite=Strict. */
    CHECK_INT(bnet_cookie_store_header(jar, "https://www.example.com/",
                                       "dom=2; Domain=example.com; Path=/a; Max-Age=7200; SameSite=Strict"),
              0);
    CHECK_INT(bnet_cookie_jar_save(jar, path), BNET_OK);
    void* raw = NULL;
    size_t len = 0;
    CHECK_INT(bnet_fs_read(path, &raw, &len, 1024 * 1024), 0);
    CHECK(raw != NULL && len > 20);
    if (raw) CHECK(strncmp((char*)raw, "# NekoBrowse cookies v2", 23) == 0);
    if (raw) CHECK(strstr((char*)raw, "session=1") == NULL);
    free(raw);

    bnet_cookiejar_t* jar2 = bnet_cookie_jar_new();
    CHECK_INT(bnet_cookie_jar_load(jar2, path), BNET_OK);
    CHECK_INT(bnet_cookie_count(jar2), 2); /* session cookie not persisted */
    bnet_cookie_info_t* list = NULL;
    size_t n = 0;
    CHECK_INT(bnet_cookie_list(jar2, NULL, &list, &n), 0);
    CHECK_INT(n, 2);
    int saw_persist = 0, saw_dom = 0;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(list[i].name, "persist") == 0) {
            saw_persist = 1;
            CHECK_STR(list[i].value, "hello%20world");
            CHECK_INT(list[i].http_only, 1);
            CHECK_INT(list[i].secure, 1);
            CHECK_INT(list[i].same_site, BNET_COOKIE_SAMESITE_NONE);
            CHECK_INT(list[i].expires, NOW + 3600);
        } else if (strcmp(list[i].name, "dom") == 0) {
            saw_dom = 1;
            CHECK_STR(list[i].domain, "example.com");
            CHECK_INT(list[i].host_only, 0);
            CHECK_STR(list[i].path, "/a");
            CHECK_INT(list[i].same_site, BNET_COOKIE_SAMESITE_STRICT);
        }
    }
    CHECK(saw_persist);
    CHECK(saw_dom);
    bnet_cookie_list_free(list, n);
    /* Creation order / update behavior survives roundtrip: persist was created
     * before dom even though both share path length? Path /a sorts before /,
     * so use HTTP header check for /a path. */
    char out[512];
    bnet_cookie_build_header(jar2, "https://example.com/a/b", out, sizeof(out));
    CHECK(strstr(out, "dom=2") != NULL);
    CHECK(strstr(out, "persist=hello%20world") != NULL);
    CHECK(strstr(out, "dom=2; persist=hello%20world") != NULL);

    /* Update preserves creation time across reload: update "dom" value. */
    CHECK_INT(bnet_cookie_store_header(jar2, "https://www.example.com/",
                                       "dom=3; Domain=example.com; Path=/a; Max-Age=7200"),
              0);
    CHECK_INT(bnet_cookie_jar_save(jar2, path), BNET_OK);
    bnet_cookiejar_t* jar3 = bnet_cookie_jar_new();
    CHECK_INT(bnet_cookie_jar_load(jar3, path), BNET_OK);
    bnet_cookie_build_header(jar3, "https://example.com/a/b", out, sizeof(out));
    CHECK(strstr(out, "dom=3") != NULL);
    CHECK_INT(bnet_cookie_count(jar3), 2);

    /* Corrupt / missing file tolerated. */
    CHECK(bnet_cookie_jar_load(jar3, ".build-tmp/hosttest-work/cookie_test/does-not-exist.txt") != BNET_OK);
    CHECK_INT(bnet_cookie_jar_load(jar3, NULL) != BNET_OK, 1); /* no default file yet */

    /* Debounced autosave to default path. */
    unsetenv("BNET_HOST_SYSTEM_ROOT"); /* default path under .build-tmp/hosttest-work/sysroot */
    setenv("BNET_HOST_SYSTEM_ROOT", ".build-tmp/hosttest-work/sysroot", 1);
    bnet_cookiejar_t* jar4 = bnet_cookie_jar_new();
    bnet_cookie_store_header(jar4, "https://debounce.test/", "d=1; Max-Age=1000");
    CHECK_INT(bnet_cookie_jar_is_dirty(jar4), 1);
    uint64_t now_mono = bnet_mono_ms();
    CHECK_INT(bnet_cookie_jar_autosave(jar4, now_mono), 0); /* not yet 2s */
    CHECK_INT(bnet_cookie_jar_autosave(jar4, now_mono + 2500), 1);
    CHECK_INT(bnet_cookie_jar_is_dirty(jar4), 0);
    char default_path[320];
    CHECK_INT(bnet_cookie_default_path(default_path, sizeof(default_path)), 0);
    CHECK(strstr(default_path, "cookies.txt") != NULL);
    CHECK_INT(bnet_fs_exists(default_path), 1);
    bnet_cookie_jar_free(jar4);
    (void)bnet_fs_unlink(default_path);

    /* Persistence availability / notice hook on read-only simulation is not
     * possible on host (bnet_fs_is_readonly=0); test enabled/disabled flag. */
    bnet_cookie_set_persist_enabled(jar3, 0);
    CHECK_INT(bnet_cookie_persistence_available(jar3), 0);
    bnet_cookie_set_persist_enabled(jar3, 1);
    CHECK_INT(bnet_cookie_persistence_available(jar3), 1);

    bnet_cookie_jar_free(jar);
    bnet_cookie_jar_free(jar2);
    bnet_cookie_jar_free(jar3);
    (void)bnet_fs_unlink(path);
    bnet_host_reset_time();
}

int main(void) {
    test_basic_domain_path();
    test_expires_max_age();
    test_size_limits();
    test_samesite_matrix();
    test_prefixes();
    test_public_suffix_and_domain();
    test_order_and_update();
    test_eviction();
    test_js_and_management();
    test_persistence();
    TEST_SUMMARY("cookie");
}
