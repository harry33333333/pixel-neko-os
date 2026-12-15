/* Host tests for the event loop, timers, rAF/idle callbacks, fetch/XHR,
 * Headers/Request/Response/AbortController, postMessage and visibility. */
#include "neko_test_util.h"
#include "neko_js.h"

static neko_js_t *make_loop_realm(test_host_t *h, neko_js_host_t *host, neko_js_config_t *cfg,
                                  lxb_html_document_t **doc)
{
    test_host_init(h, host, cfg);
    *doc = test_parse_html("<!DOCTYPE html><html><body><button id=\"b\">b</button></body></html>");
    neko_js_t *js = neko_js_create(*doc, "https://example.com/loop.html", host, cfg);
    h->js = js;
    return js;
}

static void complete_fetch(test_host_t *h, neko_js_t *js, int idx, int status,
                           const char *body, const char *ctype, const char *hname, const char *hval)
{
    neko_js_http_header_t hdrs[2];
    neko_js_http_response_t res;
    if (idx >= h->req_count)
        return;
    memset(&res, 0, sizeof(res));
    memset(hdrs, 0, sizeof(hdrs));
    res.request_id = h->reqs[idx].request_id;
    res.status = status;
    res.status_text = status == 204 ? "No Content" : "OK";
    res.body = body;
    res.body_len = body ? strlen(body) : 0;
    res.url = h->reqs[idx].url;
    if (ctype) {
        hdrs[0].name = "content-type";
        hdrs[0].value = ctype;
    }
    if (hname && hval) {
        hdrs[1].name = hname;
        hdrs[1].value = hval;
    }
    res.headers = hdrs;
    res.header_count = (hname && hval) ? 2 : (ctype ? 1 : 0);
    neko_js_fetch_complete(js, &res);
}

static void test_timers(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    js = make_loop_realm(&h, &host, &cfg, &doc);

    test_eval_ok(js, "globalThis.__order = [];"
                     "setTimeout(() => __order.push('a'), 10);"
                     "setTimeout(() => __order.push('b'), 0);"
                     "setTimeout(() => __order.push('c'), 5);", "timer setup");
    CHECK(neko_js_has_pending_work(js), "pending work with timers");
    test_string(js, "__order.join(',')", "", "no timer runs before tick");
    h.now_ms = 0; neko_js_tick(js, 0);
    test_string(js, "__order.join(',')", "b", "0ms timer at t=0");
    h.now_ms = 4; neko_js_tick(js, 4);
    test_string(js, "__order.join(',')", "b", "5ms timer not due at t=4");
    h.now_ms = 5; neko_js_tick(js, 5);
    test_string(js, "__order.join(',')", "b,c", "5ms timer due at t=5");
    h.now_ms = 10; neko_js_tick(js, 10);
    test_string(js, "__order.join(',')", "b,c,a", "10ms timer due at t=10");

    /* clearTimeout + interval */
    h.now_ms = 20;
    test_eval_ok(js, "globalThis.__cleared = 0; const id = setTimeout(() => { __cleared = 1; }, 20); clearTimeout(id);", "clearTimeout setup");
    h.now_ms = 30; neko_js_tick(js, 30);
    test_string(js, "__cleared", "0", "cleared timer does not fire");
    h.now_ms = 40;
    test_eval_ok(js, "globalThis.__int = 0; globalThis.__iid = setInterval(() => { __int++; if (__int === 3) clearInterval(__iid); }, 10);", "interval setup");
    h.now_ms = 50; neko_js_tick(js, 50);
    test_string(js, "__int", "1", "interval first fire");
    h.now_ms = 60; neko_js_tick(js, 60);
    h.now_ms = 70; neko_js_tick(js, 70);
    test_string(js, "__int", "3", "interval stops after clearInterval");
    h.now_ms = 100; neko_js_tick(js, 100);
    test_string(js, "__int", "3", "interval stays cleared");

    /* nested timer clamping: after 5 nesting levels 0ms timers are clamped to 4ms */
    h.now_ms = 150;
    test_eval_ok(js, "globalThis.__nest = 0; globalThis.__nestAt4 = 0; function chain() { __nest++; if (__nest < 10) setTimeout(chain, 0); } setTimeout(chain, 0);", "nested timer setup");
    h.now_ms = 150; neko_js_tick(js, 150);
    test_bool(js, "__nest === 5", 1, "nested 0ms timers clamp at nesting level 6");
    h.now_ms = 154; neko_js_tick(js, 154);
    test_bool(js, "__nest === 6", 1, "clamped timer fires at +4ms");
    for (unsigned t = 158; t <= 260; t += 4) { h.now_ms = t; neko_js_tick(js, t); }
    test_bool(js, "__nest === 10", 1, "full nested chain eventually completes");

    /* background tab throttling */
    h.now_ms = 300;
    neko_js_set_background(js, 1);
    test_eval_ok(js, "globalThis.__bg = 0; setTimeout(() => { __bg = 1; }, 10);", "background timer setup");
    h.now_ms = 1299; neko_js_tick(js, 1299);
    test_string(js, "__bg", "0", "background timer not due before 1000ms clamp");
    h.now_ms = 1300; neko_js_tick(js, 1300);
    test_string(js, "__bg", "1", "background timer due after 1000ms");
    neko_js_set_background(js, 0);

    /* microtasks */
    h.now_ms = 1400;
    test_eval_ok(js, "globalThis.__micro = []; queueMicrotask(() => __micro.push('q')); Promise.resolve().then(() => __micro.push('p')); setTimeout(() => __micro.push('t'), 0);", "microtask setup");
    h.now_ms = 1400; neko_js_tick(js, 1400);
    test_string(js, "__micro.join(',')", "q,p,t", "microtasks before timers");

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

static void test_raf_idle(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    js = make_loop_realm(&h, &host, &cfg, &doc);

    test_eval_ok(js, "globalThis.__raf = []; let id = requestAnimationFrame(t => { __raf.push('first:' + t); requestAnimationFrame(t2 => { __raf.push('second:' + t2); }); });"
                     "globalThis.__cancel = requestAnimationFrame(() => __raf.push('canceled')); cancelAnimationFrame(__cancel);", "rAF setup");
    neko_js_tick(js, 16);
    test_string(js, "__raf.join(',')", "", "rAF does not run in tick");
    h.now_ms = 16; neko_js_begin_frame(js, 16);
    test_string(js, "__raf.join(',')", "first:16", "rAF runs on begin_frame with timestamp");
    h.now_ms = 32; neko_js_begin_frame(js, 32);
    test_string(js, "__raf.join(',')", "first:16,second:32", "rAF scheduled inside callback runs next frame");
    test_bool(js, "__raf.indexOf('canceled') < 0", 1, "cancelAnimationFrame works");

    test_eval_ok(js, "globalThis.__idle = 0; let iid = requestIdleCallback(deadline => { __idle = (typeof deadline.timeRemaining === 'function' && deadline.didTimeout === false) ? 1 : 2; });", "idle setup");
    h.now_ms = 64; neko_js_tick(js, 64);
    test_string(js, "__idle", "1", "requestIdleCallback deadline");
    test_eval_ok(js, "globalThis.__idle2 = 0; let iid2 = requestIdleCallback(() => { __idle2 = 1; }); cancelIdleCallback(iid2);", "idle cancel setup");
    h.now_ms = 80; neko_js_tick(js, 80);
    test_string(js, "__idle2", "0", "cancelIdleCallback");
    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

static void test_fetch_xhr(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    js = make_loop_realm(&h, &host, &cfg, &doc);
    h.async_fetch = 1;
    test_host_add_file(&h, "https://example.com/sync.txt", "sync body", 200);
    test_host_add_file(&h, "https://example.com/sync.json", "{\"v\":7}", 200);

    /* async fetch */
    test_eval_ok(js, "globalThis.__fetch = null; globalThis.__fetchStatus = 0; globalThis.__fetchType = null; globalThis.__fetchErr = null;"
                     "fetch('/data.json').then(r => { __fetchStatus = r.status; __fetchType = r.headers.get('content-type'); return r.json(); })"
                     ".then(j => { __fetch = j.x; }).catch(e => { __fetchErr = String(e); });", "async fetch setup");
    CHECK_EQ_INT(h.req_count, 1, "fetch_start called");
    CHECK_EQ_STR(h.reqs[0].method, "GET", "fetch method GET");
    CHECK_EQ_STR(h.reqs[0].url, "https://example.com/data.json", "fetch URL resolved");
    test_string(js, "String(__fetch)", "null", "fetch promise pending before completion");
    complete_fetch(&h, js, 0, 200, "{\"x\":42}", "application/json", "x-test", "yes");
    neko_js_tick(js, 100);
    neko_js_run_microtasks(js);
    test_string(js, "String(__fetch)", "42", "fetch JSON resolves after completion task");
    test_string(js, "__fetchStatus", "200", "fetch status");
    test_string(js, "__fetchType", "application/json", "fetch response content-type header");
    test_string(js, "String(__fetchErr)", "null", "fetch no error");

    /* empty 204 response */
    test_eval_ok(js, "globalThis.__empty = null; globalThis.__emptyErr = null; fetch('/empty').then(r => r.text()).then(t => { __empty = t; }, e => { __emptyErr = String(e); });", "204 fetch setup");
    complete_fetch(&h, js, 1, 204, NULL, NULL, NULL, NULL);
    neko_js_tick(js, 120);
    neko_js_run_microtasks(js);
    test_string(js, "String(__empty)", "", "204 empty body resolves empty text");
    test_string(js, "String(__emptyErr)", "null", "204 fetch does not reject");

    /* POST with headers/body */
    test_eval_ok(js, "globalThis.__post = null; fetch('/api', {method:'POST', headers:{'X-Test':'1','Content-Type':'text/plain'}, body:'hello'})"
                     ".then(r => r.text()).then(t => { __post = t; });", "POST fetch setup");
    {
        test_req_t *r = &h.reqs[2];
        int found = 0;
        CHECK_EQ_INT(h.req_count, 3, "POST fetch_start called");
        CHECK_EQ_STR(r->method, "POST", "POST method passed");
        CHECK_EQ_STR(r->body ? r->body : "", "hello", "POST body passed");
        for (int i = 0; i < r->hcount; i++)
            if (strcmp(r->hnames[i], "x-test") == 0 && strcmp(r->hvals[i], "1") == 0)
                found = 1;
        CHECK(found, "custom request header passed to host");
    }
    complete_fetch(&h, js, 2, 200, "posted", "text/plain", NULL, NULL);
    neko_js_tick(js, 140);
    neko_js_run_microtasks(js);
    test_string(js, "__post", "posted", "POST response body");
    CHECK(h.aborted == 0, "no abort yet");

    /* AbortController aborts pending fetch */
    test_eval_ok(js, "globalThis.__abortErr = null; globalThis.__ac = new AbortController();"
                     "fetch('/slow', {signal: __ac.signal}).then(() => { __abortErr = 'resolved'; }, e => { __abortErr = e.name; }); __ac.abort();", "fetch abort setup");
    CHECK_EQ_INT(h.req_count, 4, "aborted fetch started");
    CHECK_EQ_INT(h.aborted, h.reqs[3].request_id, "host.fetch_abort called");
    neko_js_tick(js, 160);
    test_string(js, "__abortErr", "AbortError", "aborted fetch rejects AbortError");

    /* pre-aborted signal */
    test_eval_ok(js, "globalThis.__preAbort = null; const ac2 = new AbortController(); ac2.abort(); fetch('/never', {signal: ac2.signal}).catch(e => { __preAbort = e.name; });", "pre-aborted fetch setup");
    CHECK_EQ_INT(h.req_count, 4, "pre-aborted fetch not sent to host");
    neko_js_tick(js, 170);
    test_string(js, "__preAbort", "AbortError", "pre-aborted fetch rejects");

    /* fetch sync fallback (host without fetch_start and without async transport) */
    {
        test_host_t hs;
        neko_js_host_t hosts;
        neko_js_config_t cfgs;
        lxb_html_document_t *docs;
        neko_js_t *jss;
        test_host_init(&hs, &hosts, &cfgs);
        hosts.fetch_start = NULL;
        test_host_add_file(&hs, "https://example.com/sync.txt", "sync body", 200);
        docs = test_parse_html("<!DOCTYPE html><html><body></body></html>");
        jss = neko_js_create(docs, "https://example.com/loop.html", &hosts, &cfgs);
        hs.js = jss;
        test_eval_ok(jss, "globalThis.__syncFetch = null; fetch('/sync.txt').then(r => r.text()).then(t => { __syncFetch = t; });", "sync fetch setup");
        neko_js_tick(jss, 0);
        neko_js_run_microtasks(jss);
        test_string(jss, "__syncFetch", "sync body", "fetch sync fallback resolves via fetch_sync");
        neko_js_destroy(jss);
        lxb_html_document_destroy(docs);
    }

    /* XHR async with responseType json */
    h.async_fetch = 1;
    test_eval_ok(js, "globalThis.__xhr = new XMLHttpRequest(); globalThis.__xhrEvents = [];"
                     "__xhr.open('GET', '/sync.json'); __xhr.responseType = 'json';"
                     "__xhr.onreadystatechange = () => __xhrEvents.push('rs' + __xhr.readyState);"
                     "__xhr.onload = () => __xhrEvents.push('load');"
                     "__xhr.onloadend = () => __xhrEvents.push('loadend');"
                     "__xhr.send();", "XHR async setup");
    CHECK_EQ_INT(h.req_count, 5, "XHR fetch_start called");
    complete_fetch(&h, js, 4, 200, "{\"v\":7}", "application/json", NULL, NULL);
    neko_js_tick(js, 180);
    test_string(js, "__xhr.readyState", "4", "XHR readyState DONE");
    test_string(js, "__xhr.status", "200", "XHR status");
    test_string(js, "__xhr.response.v", "7", "XHR responseType json");
    test_bool(js, "__xhrEvents.indexOf('load') >= 0 && __xhrEvents.indexOf('loadend') >= 0 && __xhrEvents.indexOf('rs4') >= 0", 1, "XHR events fired");

    /* XHR sync */
    test_bool(js, "(() => { const x = new XMLHttpRequest(); x.open('GET', '/sync.txt', false); x.send(); return x.status === 200 && x.responseText === 'sync body' && x.readyState === 4; })()", 1, "XHR synchronous GET");

    /* fetch via session async again for request/response objects */
    test_eval_ok(js, "globalThis.__respTest = null;"
                     "const h = new Headers({'Content-Type':'application/json'}); h.append('X-A','1'); h.set('X-B','2');"
                     "const r = new Response('{\"a\":1}', {status:201, headers:h});"
                     "globalThis.__respInfo = r.status + ':' + r.headers.get('x-b') + ':' + h.has('x-a');"
                     "const c = r.clone(); r.json().then(j => { __respTest = j.a; }); c.text().then(t => { globalThis.__cloneText = t; });", "Response/Headers setup");
    neko_js_run_microtasks(js);
    test_string(js, "__respInfo", "201:2:true", "Headers/Response metadata");
    test_string(js, "__respTest", "1", "Response.json promise");
    test_string(js, "__cloneText", "{\"a\":1}", "Response.clone text");
    test_string(js, "(() => { const req = new Request('/api', {method:'POST', headers:{'X-R':'r'}, body:'b'}); return req.method + ':' + req.headers.get('x-r') + ':' + req.url; })()", "POST:r:https://example.com/api", "Request constructor");

    test_eval_ok(js, "globalThis.__headers = []; const hh = new Headers([['a','1'],['a','2']]); hh.forEach((v,k) => __headers.push(k + '=' + v)); hh.delete('a'); __headers.push('has=' + hh.has('a'));", "Headers forEach/delete");
    test_string(js, "__headers.join('|')", "a=1|a=2|has=false", "Headers iteration order/combine");

    /* Headers iterator shim */
    test_string(js, "[...new Headers([['x','1'],['y','2']])].map(e => e[0] + e[1]).join(',')", "x1,y2", "Headers iterator (base.js shim)");

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

static void test_messages_visibility(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    js = make_loop_realm(&h, &host, &cfg, &doc);
    test_string(js, "document.visibilityState", "visible", "initial visibilityState");
    test_eval_ok(js, "globalThis.__msg = null; window.addEventListener('message', e => { __msg = e.data.x + ':' + e.origin; }); postMessage({x:5}, '*');", "postMessage setup");
    neko_js_tick(js, 0);
    test_string(js, "__msg", "5:https://example.com", "postMessage delivered as task");

    test_eval_ok(js, "globalThis.__vis = []; document.addEventListener('visibilitychange', () => __vis.push(document.visibilityState));", "visibility listener");
    neko_js_set_visibility(js, 0);
    neko_js_tick(js, 10);
    test_string(js, "document.visibilityState", "hidden", "hidden visibilityState");
    test_string(js, "__vis.join(',')", "hidden", "visibilitychange fired on hide");
    neko_js_set_visibility(js, 1);
    neko_js_tick(js, 20);
    test_string(js, "__vis.join(',')", "hidden,visible", "visibilitychange fired on show");

    test_eval_ok(js, "window.name = 'neko'; window.status = 'ready';", "window name/status");
    test_string(js, "window.name + ':' + window.status", "neko:ready", "window.name/status");
    test_string(js, "String(window.innerWidth) + 'x' + String(window.innerHeight)", "1024x768", "window viewport metrics");
    test_bool(js, "window === window.window && window === window.self && window === globalThis", 1, "window aliases");
    test_bool(js, "window.onresize === null", 1, "window onresize default null");
    test_eval_ok(js, "globalThis.__res = 0; window.onresize = () => { __res++; };", "window.onresize setter");
    neko_js_set_viewport(js, 800, 600, 2.0);
    test_string(js, "String(window.innerWidth) + 'x' + String(window.innerHeight) + '@' + String(window.devicePixelRatio)", "800x600@2", "set_viewport updates window");
    test_string(js, "__res", "1", "onresize handler fired by set_viewport");

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    test_timers();
    test_raf_idle();
    test_fetch_xhr();
    test_messages_visibility();
    return test_summary("test_event_loop");
}
