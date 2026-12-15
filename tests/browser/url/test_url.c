#include <stdio.h>
#include <string.h>

#include "browser_net.h"
#include "test_util.h"

static void test_url_parse(void) {
    bnet_url_t u;
    CHECK_INT(bnet_url_parse("http://Example.COM:8080/a/b/../c?x=1#frag", &u), BNET_OK);
    CHECK_STR(u.scheme, "http");
    CHECK_STR(u.host, "example.com");
    CHECK_INT(u.port, 8080);
    CHECK_INT(u.https, 0);
    CHECK_STR(u.path, "/a/c?x=1");

    CHECK_INT(bnet_url_parse("https://example.com", &u), BNET_OK);
    CHECK_INT(u.port, 443);
    CHECK_INT(u.https, 1);
    CHECK_STR(u.path, "/");

    CHECK_INT(bnet_url_parse("https://example.com?x=1", &u), BNET_OK);
    CHECK_STR(u.path, "/?x=1");

    CHECK_INT(bnet_url_parse("http://user:pass@example.com/", &u), BNET_OK);
    CHECK_STR(u.host, "example.com");

    CHECK_INT(bnet_url_parse("http://example.com./", &u), BNET_OK);
    CHECK_STR(u.host, "example.com");

    CHECK_INT(bnet_url_parse("http://example.com/a/./b/../c/", &u), BNET_OK);
    CHECK_STR(u.path, "/a/c/");

    CHECK_INT(bnet_url_parse("http://example.com/../../x", &u), BNET_OK);
    CHECK_STR(u.path, "/x");

    CHECK_INT(bnet_url_parse("ftp://example.com/", &u), BNET_ERR_UNSUPPORTED);
    CHECK_INT(bnet_url_parse("http:/example.com/", &u), BNET_ERR_INVALID);
    CHECK_INT(bnet_url_parse("http://example.com:99999/", &u), BNET_ERR_INVALID);
    CHECK_INT(bnet_url_parse("http://example.com:0/", &u), BNET_ERR_INVALID);
    CHECK_INT(bnet_url_parse("http://[::1]/", &u), BNET_ERR_UNSUPPORTED);
    CHECK_INT(bnet_url_parse("http:///path", &u), BNET_ERR_INVALID);
    CHECK_INT(bnet_url_parse("", &u), BNET_ERR_INVALID);
    CHECK_INT(bnet_url_parse("http://exa mple.com/", &u), BNET_ERR_INVALID);

    char out[256];
    CHECK_INT(bnet_url_serialize(&u, out, sizeof(out)), 0);
    CHECK_INT(bnet_url_parse("https://example.com:443/a?b=1", &u), BNET_OK);
    CHECK_INT(bnet_url_serialize(&u, out, sizeof(out)), 0);
    CHECK_STR(out, "https://example.com/a?b=1");
    CHECK_INT(bnet_url_parse("http://example.com:8080/a", &u), BNET_OK);
    CHECK_INT(bnet_url_serialize(&u, out, sizeof(out)), 0);
    CHECK_STR(out, "http://example.com:8080/a");
    CHECK_INT(bnet_url_serialize(&u, out, 8), -1);
}

static void test_resolve(void) {
    char out[BNET_MAX_URL];
    const char* base = "https://example.com/a/b/c.html?q=1";
    CHECK_INT(bnet_resolve_url(base, "d.html", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "https://example.com/a/b/d.html");
    CHECK_INT(bnet_resolve_url(base, "../x", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "https://example.com/a/x");
    CHECK_INT(bnet_resolve_url(base, "/root", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "https://example.com/root");
    CHECK_INT(bnet_resolve_url(base, "//cdn.example.org/lib.js", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "https://cdn.example.org/lib.js");
    CHECK_INT(bnet_resolve_url(base, "?x=2", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "https://example.com/a/b/c.html?x=2");
    CHECK_INT(bnet_resolve_url(base, "#frag", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "https://example.com/a/b/c.html?q=1");
    CHECK_INT(bnet_resolve_url(base, "https://other.com/x", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "https://other.com/x");
    CHECK_INT(bnet_resolve_url("http://example.com:8080/a/b", "c", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "http://example.com:8080/a/c");
    CHECK_INT(bnet_resolve_url(base, "../../../x", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "https://example.com/x");
    CHECK_INT(bnet_resolve_url(base, "", out, sizeof(out)), BNET_OK);
    CHECK_STR(out, "https://example.com/a/b/c.html?q=1");
    /* Non-http(s) absolute references are rejected. */
    CHECK(bnet_resolve_url(base, "javascript:alert(1)", out, sizeof(out)) != BNET_OK);
    CHECK(bnet_resolve_url(base, "data:text/html,hi", out, sizeof(out)) != BNET_OK);
    CHECK(bnet_resolve_url("not a base", "x", out, sizeof(out)) != BNET_OK);
}

static void test_ipv4(void) {
    uint32_t ip = 0;
    CHECK_INT(bnet_parse_ipv4("1.2.3.4", &ip), 1);
    CHECK_INT(ip, 0x01020304u);
    CHECK_INT(bnet_parse_ipv4("255.255.255.255", &ip), 1);
    CHECK_INT(ip, 0xFFFFFFFFu);
    CHECK_INT(bnet_parse_ipv4("0.0.0.0", &ip), 1);
    CHECK_INT(ip, 0);
    CHECK_INT(bnet_parse_ipv4("256.1.1.1", &ip), 0);
    CHECK_INT(bnet_parse_ipv4("1.2.3", &ip), 0);
    CHECK_INT(bnet_parse_ipv4("1.2.3.4.5", &ip), 0);
    CHECK_INT(bnet_parse_ipv4("a.b.c.d", &ip), 0);
    CHECK_INT(bnet_parse_ipv4("", &ip), 0);
}

static void test_http_date(void) {
    int64_t t = 0;
    CHECK_INT(bnet_http_date_parse("Sun, 06 Nov 1994 08:49:37 GMT", &t), 1);
    CHECK_INT(t, 784111777LL);
    CHECK_INT(bnet_http_date_parse("Sunday, 06-Nov-94 08:49:37 GMT", &t), 1);
    CHECK_INT(t, 784111777LL);
    CHECK_INT(bnet_http_date_parse("Sun Nov  6 08:49:37 1994", &t), 1);
    CHECK_INT(t, 784111777LL);
    CHECK_INT(bnet_http_date_parse("Thu, 01 Jan 1970 00:00:00 GMT", &t), 1);
    CHECK_INT(t, 0);
    CHECK_INT(bnet_http_date_parse("Wed, 21 Oct 2015 07:28:00 GMT", &t), 1);
    CHECK_INT(t, 1445412480LL);
    CHECK_INT(bnet_http_date_parse("Wed, 21 Oct 2037 07:28:00 GMT", &t), 1);
    CHECK(t > 2000000000LL);
    CHECK_INT(bnet_http_date_parse("not a date", &t), 0);
    CHECK_INT(bnet_http_date_parse("Sun, 32 Jan 2020 00:00:00 GMT", &t), 0);
    CHECK_INT(bnet_http_date_parse("Sun, 06 Nov 1994 25:00:00 GMT", &t), 0);
    CHECK_INT(bnet_http_date_parse("", &t), 0);
    CHECK_INT(bnet_http_date_parse(NULL, &t), 0);

    char buf[64];
    CHECK_INT(bnet_http_date_parse("Sun, 06 Nov 1994 08:49:37 GMT", &t), 1);
    CHECK_INT(bnet_http_date_format(t, buf, sizeof(buf)), 0);
    CHECK_STR(buf, "Sun, 06 Nov 1994 08:49:37 GMT");
    CHECK_INT(bnet_http_date_format(0, buf, sizeof(buf)), 0);
    CHECK_STR(buf, "Thu, 01 Jan 1970 00:00:00 GMT");
    CHECK_INT(bnet_http_date_format(1445412480LL, buf, sizeof(buf)), 0);
    CHECK_STR(buf, "Wed, 21 Oct 2015 07:28:00 GMT");
    CHECK_INT(bnet_http_date_format(0, buf, 10), -1);
}

int main(void) {
    test_url_parse();
    test_resolve();
    test_ipv4();
    test_http_date();
    TEST_SUMMARY("url");
}
