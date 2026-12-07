/* Host-side tests for the pure browser parsers. Run on GitHub Actions. */
#include "web.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static web_page_t page;

static void urls(void) {
    web_url_t url;
    char redirect[WEB_URL_CAP];
    assert(web_url_parse("HTTP://10.0.2.100:8080/a/b/index?old#fragment", &url) == WEB_OK);
    assert(url.port == 8080 && url.ip == 0x0a000264u);
    assert(!strcmp(url.target, "/a/b/index?old"));
    assert(web_follow(&url, "../next?q=1", redirect) == WEB_OK);
    assert(!strcmp(redirect, "http://10.0.2.100:8080/a/next?q=1"));
    assert(web_follow(&url, "?new", redirect) == WEB_OK);
    assert(!strcmp(redirect, "http://10.0.2.100:8080/a/b/index?new"));
    assert(web_follow(&url, "//example.org/path", redirect) == WEB_OK);
    assert(!strcmp(redirect, "http://example.org/path"));
    assert(web_follow(&url, "https://example.org", redirect) == WEB_UNSUPPORTED);
    assert(web_follow(&url, "javascript:invalid", redirect) == WEB_UNSUPPORTED);
    assert(web_url_parse("https://example.org/", &url) == WEB_UNSUPPORTED);
    assert(web_url_parse("http://example.org:65536/", &url) == WEB_INVALID);
    assert(web_url_parse("http://example.org/?q=not%20a%20space", &url) == WEB_OK);
    assert(web_url_parse("example.org:80?a=1", &url) == WEB_OK && !strcmp(url.target, "/?a=1"));
}

static void http(void) {
    web_response_t response;
    char normal[] = "HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 3\r\n\r\nhey";
    assert(web_http_parse(normal, sizeof(normal) - 1, 1, &response) == WEB_OK);
    assert(response.status == 200 && response.length == 3 && !response.html && !memcmp(response.body, "hey", 3));
    char chunked[] = "HTTP/1.1 200 OK\r\nContent-Type: Text/HTML; charset=utf-8\r\nTransfer-Encoding: chunked\r\n\r\n"
                     "3\r\n<h1\r\n5;x=1\r\n>Test\r\n0\r\nX-Test: ok\r\n\r\n";
    char prefix[sizeof(chunked)];
    memcpy(prefix, chunked, sizeof(prefix));
    assert(web_http_parse(chunked, sizeof(chunked) - 6, 0, &response) == WEB_INCOMPLETE);
    assert(!memcmp(chunked, prefix, sizeof(chunked)));
    assert(web_http_parse(chunked, sizeof(chunked) - 1, 0, &response) == WEB_OK);
    assert(response.html && response.length == 8 && !memcmp(response.body, "<h1>Test", 8));
    char redirect[] = "HTTP/1.1 302 Found\r\nLocation: /another\r\nContent-Length: 0\r\n\r\n";
    assert(web_http_parse(redirect, sizeof(redirect) - 1, 1, &response) == WEB_REDIRECT);
    assert(!strcmp(response.location, "/another"));
    char incomplete[] = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhi";
    assert(web_http_parse(incomplete, sizeof(incomplete) - 1, 0, &response) == WEB_INCOMPLETE);
    assert(web_http_parse(incomplete, sizeof(incomplete) - 1, 1, &response) == WEB_INVALID);
    char compressed[] = "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\n\r\n";
    assert(web_http_parse(compressed, sizeof(compressed) - 1, 1, &response) == WEB_UNSUPPORTED);
    char no_end[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n";
    assert(web_http_parse(no_end, sizeof(no_end) - 1, 1, &response) == WEB_INVALID);
}

static void layout(void) {
    const char html[] = "<!doctype html><head><title>Hello &amp; world</title></head><body>"
                        "<!-- do not show --><script>hidden()</script><style>hidden</style>"
                        "<h1>Heading</h1><p><a data-x='>' href='/a?one=1&amp;two=2'>Link</a></p>"
                        "<p>&#x6d4b;&#35797;</p></body>";
    web_layout(html, sizeof(html) - 1, 1, 40, &page);
    assert(!strcmp(page.title, "Hello & world"));
    assert(page.lines == 3 && page.run_count == 3 && page.link_count == 1);
    assert(page.runs[0].style == WEB_STYLE_HEADING);
    assert(page.runs[1].link == 1 && !strcmp(page.links[0], "/a?one=1&two=2"));
    assert(page.runs[2].length == 6);
    assert(!memcmp(page.text, "HeadingLink\xe6\xb5\x8b\xe8\xaf\x95", page.text_used));
    const char plain[] = "12345\n6789";
    web_layout(plain, sizeof(plain) - 1, 0, 4, &page);
    assert(page.lines == 3 && page.run_count == 3);
    const char unfinished[] = "hello<script without close";
    web_layout(unfinished, sizeof(unfinished) - 1, 1, 80, &page);
    assert(page.text_used == 5 && !memcmp(page.text, "hello", 5));
}

int main(void) {
    urls();
    http();
    layout();
    puts("PASS: browser URL, HTTP and static HTML layout");
    return 0;
}
