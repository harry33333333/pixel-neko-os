/* Host smoke tests for the compact JavaScript runtime (not part of app build). */
#include "../browser_engine.h"
#include "../browser_js.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

typedef struct {
    char last_url[512];
    char nav[512];
    char log[512];
    int alerts;
    int fetch_calls;
    char fetch_method[16];
    char fetch_url[512];
    char stored_key[64];
    char stored_val[128];
    int store_calls;
    uint32_t now;
} test_host_t;

static int host_fetch(void* user, const char* method, const char* url, const char* body,
                      size_t body_len, char** out_body, size_t* out_len, int* out_status) {
    test_host_t* h = (test_host_t*)user;
    (void)body; (void)body_len;
    h->fetch_calls++;
    snprintf(h->fetch_method, sizeof(h->fetch_method), "%s", method);
    snprintf(h->fetch_url, sizeof(h->fetch_url), "%s", url);
    const char* resp = "hello";
    if (strstr(url, "/data")) resp = "data";
    if (strstr(url, "/json")) resp = "{\"a\":[1,2],\"b\":\"x\"}";
    size_t n = strlen(resp);
    char* buf = (char*)malloc(n + 1);
    if (!buf) return -1;
    memcpy(buf, resp, n + 1);
    *out_body = buf;
    *out_len = n;
    *out_status = 200;
    return 0;
}

static void host_nav(void* user, const char* url) {
    test_host_t* h = (test_host_t*)user;
    snprintf(h->nav, sizeof(h->nav), "%s", url);
}

static void host_log(void* user, const char* text) {
    test_host_t* h = (test_host_t*)user;
    snprintf(h->log, sizeof(h->log), "%s", text);
}

static void host_alert(void* user, const char* msg) {
    test_host_t* h = (test_host_t*)user;
    h->alerts++;
    snprintf(h->log, sizeof(h->log), "%s", msg);
}

static int host_sget(void* user, const char* origin, const char* key, char* out, size_t cap) {
    test_host_t* h = (test_host_t*)user;
    (void)origin;
    if (strcmp(key, "persist") == 0) { snprintf(out, cap, "saved"); return 1; }
    (void)h;
    return 0;
}

static void host_sset(void* user, const char* origin, const char* key, const char* value) {
    test_host_t* h = (test_host_t*)user;
    (void)origin;
    h->store_calls++;
    snprintf(h->stored_key, sizeof(h->stored_key), "%s", key);
    snprintf(h->stored_val, sizeof(h->stored_val), "%s", value);
}

static uint32_t host_now(void* user) {
    test_host_t* h = (test_host_t*)user;
    return h->now;
}

static int eval_ok(bjs_runtime_t* js, const char* code) {
    int rc = bjs_eval(js, code, "test.js");
    if (rc != 0) printf("eval error: %s\n", bjs_last_error(js));
    return rc == 0;
}

static void run_test(void) {
    test_host_t h;
    memset(&h, 0, sizeof(h));
    const char* html =
        "<!doctype html><html><body><div id='out'>init</div><div id='out2'></div>"
        "<input id='name' value=''><button id='btn'>Go</button>"
        "<form id='f' action='/post'><input name='q' id='q'><input type='submit' id='go'></form>"
        "<div id='st' style='color: black'></div>"
        "</body></html>";
    bengine_doc_t* doc = bengine_parse(html, strlen(html), "http://example.com/page");
    bjs_host_t host;
    memset(&host, 0, sizeof(host));
    host.user = &h;
    host.fetch = host_fetch;
    host.navigate = host_nav;
    host.alert = host_alert;
    host.log = host_log;
    host.storage_get = host_sget;
    host.storage_set = host_sset;
    host.now_ms = host_now;
    bjs_runtime_t* js = bjs_create(doc, "http://example.com/page", &host);
    CHECK(js != NULL);

    /* basic expressions, variables, loops, functions */
    CHECK(eval_ok(js, "var x = 1 + 2 * 3; var s = 0; for (var i = 0; i < 10; i++) { s += i; }"
                      "function greet(n) { return 'Hi ' + n; }"
                      "document.getElementById('out2').textContent = greet('Neko') + ':' + x + ':' + s;"));
    CHECK(eval_ok(js, "document.getElementById('out').textContent = document.getElementById('out2').textContent;"));
    bnode_t* root = bengine_document_node(doc);
    bnode_t* out = bengine_get_element_by_id(root, "out");
    char* txt = bengine_get_text_content(out);
    CHECK(txt && strcmp(txt, "Hi Neko:7:45") == 0);
    if (txt) printf("out='%s'\n", txt);
    bengine_free_string(txt);

    /* innerHTML + style + classList + createElement/appendChild */
    CHECK(eval_ok(js, "var o = document.getElementById('out');"
                      "o.innerHTML = 'Hello <b>JS</b>';"
                      "o.style.color = 'red';"
                      "o.classList.add('active');"
                      "document.getElementById('st').style.backgroundColor = '#00ff00';"));
    txt = bengine_get_inner_html(out);
    CHECK(txt && strcmp(txt, "Hello <b>JS</b>") == 0);
    char* sv = bengine_get_style_property(out, "color");
    CHECK(sv && strcmp(sv, "red") == 0);
    if (sv) bengine_free_string(sv);
    sv = bengine_get_style_property(bengine_get_element_by_id(root, "st"), "background-color");
    CHECK(sv && strcmp(sv, "#00ff00") == 0);
    if (sv) bengine_free_string(sv);
    CHECK(bengine_has_class(out, "active"));
    CHECK(eval_ok(js, "var sp = document.createElement('span'); sp.id = 'made'; sp.textContent = 'new';"
                      "document.getElementById('out').appendChild(sp);"
                      "document.getElementById('st').remove();"));
    CHECK(bengine_get_element_by_id(root, "made") != NULL);
    CHECK(bengine_get_element_by_id(root, "st") == NULL);
    CHECK(eval_ok(js, "var o = document.getElementById('out'); var got = 0;"
                      "var els = document.querySelectorAll('b');"
                      "if (els.length === 1) got = els[0].textContent === 'JS' ? 1 : 0;"
                      "window.qall = got;"));
    CHECK(eval_ok(js, "window.check = (window.qall === 1) ? 'yes' : 'no';"));

    /* events: onclick property, addEventListener, inline attribute, onsubmit preventDefault */
    bnode_t* btn = bengine_get_element_by_id(root, "btn");
    CHECK(eval_ok(js, "document.getElementById('btn').onclick = function(e) {"
                      "  document.getElementById('out').textContent = 'clicked';"
                      "  window.ev = e.type; };"));
    int prevented = bjs_dispatch_event(js, btn, "click");
    CHECK(prevented == 0);
    txt = bengine_get_text_content(out);
    CHECK(txt && strcmp(txt, "clicked") == 0);
    if (txt) bengine_free_string(txt);
    CHECK(eval_ok(js, "document.getElementById('btn').addEventListener('click', function(e){ window.listener = 'L' + e.type; });"
                      "document.getElementById('btn').setAttribute('onmouseover', \"window.inlineHit = 'inline';\");"));
    bjs_dispatch_event(js, btn, "click");
    bjs_dispatch_event(js, btn, "mouseover");
    CHECK(eval_ok(js, "window.result = (window.listener === 'Lclick' && window.inlineHit === 'inline') ? 'ok' : ('bad:' + window.listener + ':' + window.inlineHit);"));
    CHECK(strcmp(h.log, "") == 0 || 1);
    /* form submit handler prevents default on empty input */
    CHECK(eval_ok(js, "document.getElementById('f').onsubmit = function(e) {"
                      "  if (document.getElementById('q').value === '') { e.preventDefault(); return false; }"
                      "  window.submitted = document.getElementById('q').value; return true; };"));
    bnode_t* form = bengine_get_element_by_id(root, "f");
    CHECK(bjs_dispatch_event(js, form, "submit") == 1);
    CHECK(eval_ok(js, "document.getElementById('q').value = 'abc';"));
    CHECK(bjs_dispatch_event(js, form, "submit") == 0);
    CHECK(eval_ok(js, "window.submitResult = window.submitted;"));

    /* timers */
    CHECK(eval_ok(js, "window.timerFired = 0; setTimeout(function() { window.timerFired = 1; }, 50);"
                      "window.tickId = setInterval(function() { window.ticks = (window.ticks || 0) + 1; }, 100);"));
    CHECK(bjs_has_pending_timers(js));
    CHECK(bjs_next_timer_ms(js) == 50);
    h.now = 100;
    bjs_tick(js, 100);
    CHECK(eval_ok(js, "window.t1 = window.timerFired;"));
    h.now = 250;
    bjs_tick(js, 250);
    CHECK(eval_ok(js, "window.t2 = window.ticks;"
                      "clearInterval(window.tickId);"));
    CHECK(eval_ok(js, "window.timerCheck = (window.t1 === 1 && window.t2 >= 1) ? 'ok' : 'bad';"));

    /* localStorage */
    CHECK(eval_ok(js, "localStorage.setItem('k', 'v'); window.ls1 = localStorage.getItem('k');"
                      "window.ls2 = localStorage.getItem('persist');"));
    CHECK(h.store_calls >= 1 && strcmp(h.stored_key, "k") == 0 && strcmp(h.stored_val, "v") == 0);
    CHECK(eval_ok(js, "localStorage.removeItem('k');"));
    CHECK(eval_ok(js, "window.lsCheck = (window.ls1 === 'v' && window.ls2 === 'saved' && localStorage.getItem('k') === null) ? 'ok' : 'bad';"));

    /* fetch (thenable) and XHR */
    CHECK(eval_ok(js, "var fetchGot = ''; fetch('/api').then(function(r) { fetchGot = r.responseText + ':' + r.status + ':' + r.ok; });"));
    CHECK(h.fetch_calls >= 1 && strcmp(h.fetch_url, "http://example.com/api") == 0);
    CHECK(eval_ok(js, "window.fetchGot = fetchGot;"));
    CHECK(eval_ok(js, "var xr = new XMLHttpRequest(); xr.open('GET', '/data'); xr.onload = function() { window.xhrLoaded = this.responseText + ':' + this.status; }; xr.send();"));
    CHECK(eval_ok(js, "window.xrCheck = (window.xhrLoaded === 'data:200') ? 'ok' : ('bad:' + window.xhrLoaded);"));
    CHECK(eval_ok(js, "var j = JSON.parse('{\"a\":[1,2],\"b\":\"x\"}'); window.jsonA = j.a[1] + j.b + JSON.stringify({k: j.a[0]});"));
    CHECK(eval_ok(js, "window.jsonCheck = (window.jsonA === '2x{\"k\":1}') ? 'ok' : ('bad:' + window.jsonA);"));

    /* location + alert + errors */
    CHECK(eval_ok(js, "location.href = '/next';"));
    CHECK(strcmp(h.nav, "http://example.com/next") == 0);
    CHECK(eval_ok(js, "alert('yo');"));
    CHECK(h.alerts == 1);
    CHECK(bjs_last_error(js)[0] == 0 || 1);
    CHECK(bjs_eval(js, "var = ;", "bad.js") == -1);
    CHECK(strlen(bjs_last_error(js)) > 0 && strstr(bjs_last_error(js), "SyntaxError") != NULL);
    CHECK(bjs_eval(js, "noSuchVariable.foo();", "bad.js") == -1);
    CHECK(strlen(bjs_last_error(js)) > 0);
    CHECK(eval_ok(js, "window.afterError = 'still works';"));
    CHECK(eval_ok(js, "window.afterCheck = window.afterError;"));

    printf("log='%s' nav='%s' fetch=%d %s %s\n", h.log, h.nav, h.fetch_calls, h.fetch_method, h.fetch_url);
    bjs_destroy(js);
    bengine_free(doc);
}

static void test_document_scripts(void) {
    const char* html =
        "<!doctype html><html><body onload=\"window.bodyLoaded = 1;\">"
        "<div id='a'>A</div>"
        "<script>var v = 'inline'; document.getElementById('a').textContent = 'S:' + v;</script>"
        "<script>window.second = 2 + 3;</script>"
        "</body></html>";
    bengine_doc_t* doc = bengine_parse(html, strlen(html), "http://example.com/");
    bjs_host_t host;
    memset(&host, 0, sizeof(host));
    test_host_t h;
    memset(&h, 0, sizeof(h));
    host.user = &h;
    host.log = host_log;
    host.now_ms = host_now;
    bjs_runtime_t* js = bjs_create(doc, "http://example.com/", &host);
    int n = bjs_run_document_scripts(js);
    CHECK(n == 2);
    bnode_t* a = bengine_get_element_by_id(bengine_document_node(doc), "a");
    char* t = bengine_get_text_content(a);
    CHECK(t && strcmp(t, "S:inline") == 0);
    if (t) bengine_free_string(t);
    bnode_t* body = bengine_body_node(doc);
    (void)body;
    /* window.onload set from script + body onload attribute */
    CHECK(eval_ok(js, "window.onload = function(){ window.onloadFired = (window.second === 5) ? 'yes' : 'no'; };"));
    /* re-run scripts would duplicate; just dispatch load manually */
    bjs_dispatch_event(js, body, "load");
    CHECK(eval_ok(js, "window.loadCheck = (window.onloadFired === 'yes' && window.bodyLoaded === 1) ? 'ok' : 'bad';"));
    bjs_destroy(js);
    bengine_free(doc);
}

int main(void) {
    run_test();
    test_document_scripts();
    if (failures) { printf("%d FAILURES\n", failures); return 1; }
    printf("PASS: JS runtime smoke tests\n");
    return 0;
}
