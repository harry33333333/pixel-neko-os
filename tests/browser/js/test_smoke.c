/* Host smoke test for the Neko JS platform. */
#include "neko_test_util.h"
#include "neko_js.h"

int main(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    neko_js_stats_t stats;

    setvbuf(stdout, NULL, _IONBF, 0);
    test_host_init(&h, &host, &cfg);
    doc = test_parse_html("<!DOCTYPE html><html><head><title>Smoke</title></head>"
                          "<body><div id=\"app\" class=\"a b\">hello</div></body></html>");
    js = neko_js_create(doc, "https://example.com/index.html", &host, &cfg);
    if (!js) {
        printf("neko_js_create failed\n");
        return 1;
    }
    h.js = js;

    test_bool(js, "1 + 1 === 2", 1, "basic math");
    test_string(js, "typeof document", "object", "document global");
    test_string(js, "document.getElementById('app').textContent", "hello", "textContent");
    test_string(js, "document.querySelector('.a').id", "app", "querySelector");
    test_bool(js, "(() => { const d = document.getElementById('app'); return d === document.getElementById('app'); })()", 1, "node identity");
    test_string(js, "JSON.stringify(Object.keys(Object.getOwnPropertyDescriptor(Element.prototype, 'className') || {}))", "[\"get\",\"set\",\"enumerable\",\"configurable\"]", "className descriptor");
    test_bool(js, "Object.getPrototypeOf(HTMLDivElement.prototype) === HTMLElement.prototype", 1, "proto chain div");
    test_string(js, "(() => { const d = document.createElement('div'); d.className = 'x y'; d.classList.add('z'); return d.className; })()", "x y z", "classList add");
    test_string(js, "(() => { const d = document.createElement('div'); d.innerHTML = '<b id=\"b\">bold</b><i>i</i>'; return d.querySelector('#b').textContent; })()", "bold", "innerHTML");
    test_string(js, "window.navigator.userAgent.slice(0, 8)", "Mozilla/", "UA");
    test_string(js, "new URL('/a/b?x=1#h', location.href).search", "?x=1", "URL search");
    test_string(js, "(() => { const u = new URL('https://example.com/p?a=1'); u.searchParams.set('b', '2'); return u.search; })()", "?a=1&b=2", "URLSearchParams sync");
    test_string(js, "new TextDecoder('gbk').decode(new Uint8Array([0xd6,0xd0,0xce,0xc4]))", "中文", "GBK decode");
    test_bool(js, "(() => { let n = 0; const el = document.getElementById('app'); el.addEventListener('click', () => n++); el.dispatchEvent(new Event('click')); return n === 1; })()", 1, "event listener");

    neko_js_gc(js);
    neko_js_get_stats(js, &stats);
    printf("memory_used=%zu malloc_count=%zu cache_hits=%llu\n", stats.memory_used, stats.malloc_count,
           (unsigned long long)stats.cache_hits);
    CHECK(stats.memory_used > 0, "memory stats populated");

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
    return test_summary("test_smoke");
}
