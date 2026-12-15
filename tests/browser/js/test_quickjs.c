/* Host tests for QuickJS integration: modern JS, modules, memory limit,
 * slow-script interrupt/watchdog, bytecode cache, GC and teardown. */
#include "neko_test_util.h"
#include "neko_js.h"

static int g_intr_now_calls = 0;
static uint64_t intr_now_ms(void *user)
{
    (void)user;
    g_intr_now_calls++;
    return (uint64_t)g_intr_now_calls * 20;
}

static int g_intr_wait_once = 0;
static int g_intr_calls = 0;
static int intr_stop_after_wait(void *user, uint64_t elapsed)
{
    (void)user; (void)elapsed;
    g_intr_calls++;
    if (g_intr_wait_once && g_intr_calls == 1)
        return 0; /* ask again */
    return 1;
}

static void test_modern_js(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    test_host_init(&h, &host, &cfg);
    doc = test_parse_html("<!DOCTYPE html><html><body></body></html>");
    js = neko_js_create(doc, "https://example.com/q.html", &host, &cfg);
    h.js = js;
    CHECK(js != NULL, "create realm");

    test_string(js, "(() => { class A { constructor(x){this.x=x;} get dbl(){return this.x*2;} static make(){return new A(4);} } class B extends A { get dbl(){return super.dbl+1;} } return new B(3).dbl; })()", "7", "class/extends/super/getter");
    test_string(js, "(() => { let out=''; for (const x of [1,2,3]) out += x; return out; })()", "123", "for-of");
    test_string(js, "`a${1+1}b${'c'.repeat(2)}`", "a2bcc", "template literals");
    test_bool(js, "/^\\d+$/.test('123') && /(?<n>\\w+)-\\k<n>/.exec('ab-ab')[1] === 'ab'", 1, "regex (named groups/backref)");
    test_string(js, "(() => { try { null.x; return 'no'; } catch (e) { return e instanceof TypeError ? 'TypeError' : 'other'; } })()", "TypeError", "try/catch TypeError");
    test_string(js, "(() => { const a = [1,2,3].map(x => x * 2).filter(x => x > 2); return a.join(','); })()", "4,6", "arrow/map/filter");
    test_string(js, "(() => { const [a, ...rest] = [1,2,3]; const {x, y = 5} = {x: 1}; return `${a}${rest.length}${x}${y}`; })()", "1215", "destructuring/defaults");
    test_string(js, "(() => { const m = new Map([['a',1]]); const s = new Set([1,2,2]); return m.get('a') + ':' + s.size; })()", "1:2", "Map/Set");
    test_string(js, "(() => { const o = {a:{b:null}}; return o?.a?.b ?? 'dflt'; })()", "dflt", "optional chaining/nullish");
    test_string(js, "(() => { function* g(){ yield 1; yield 2; } return [...g()].join(''); })()", "12", "generators/spread");
    test_string(js, "typeof globalThis.structuredClone", "function", "structuredClone shim");
    test_string(js, "(() => { const o = {a:[1,{b:2}], d:new Date(5)}; const c = structuredClone(o); return (c !== o && c.a[1].b === 2 && c.d.getTime() === 5) ? 'ok' : 'bad'; })()", "ok", "structuredClone deep");
    test_string(js, "(() => { try { structuredClone({f(){}}); return 'no'; } catch (e) { return 'threw'; } })()", "threw", "structuredClone rejects function");
    test_string(js, "(() => { const n = new Intl.NumberFormat('en-US').format(1234567); return n; })()", "1,234,567", "Intl.NumberFormat shim");
    test_string(js, "(() => { const d = new Date(2024, 0, 15); return new Intl.DateTimeFormat('zh-CN').format(d); })()", "2024\xe5\xb9\xb4" "1" "\xe6\x9c\x88" "15" "\xe6\x97\xa5", "Intl.DateTimeFormat zh-CN");
    test_string(js, "typeof Intl.Collator + ':' + (new Intl.Collator('en').compare('a','b') < 0)", "function:true", "Intl.Collator");

    /* async / await + Promises */
    test_eval_ok(js, "globalThis.__async = 0; (async () => { const v = await Promise.resolve(41); globalThis.__async = v + 1; })();", "async IIFE");
    neko_js_run_microtasks(js);
    test_string(js, "globalThis.__async", "42", "async/await microtasks");
    test_eval_ok(js, "globalThis.__p = 0; Promise.reject(new Error('nope')).catch(e => { globalThis.__p = e.message; });", "promise reject");
    neko_js_run_microtasks(js);
    test_string(js, "globalThis.__p", "nope", "promise rejection handled");

    /* console ring + error capture */
    test_eval_ok(js, "console.log('hello', 42, {a:1});", "console.log");
    CHECK(neko_js_console_count(js) >= 1, "console entry recorded");
    {
        const char *txt = NULL;
        int level = 0;
        CHECK(neko_js_console_at(js, neko_js_console_count(js) - 1, &level, &txt) == 0, "console_at");
        CHECK(strstr(txt, "hello") != NULL, "console text contains hello");
    }
    CHECK(neko_js_eval(js, "throw new Error('boom')", strlen("throw new Error('boom')"), "err.js") < 0, "eval throws");
    CHECK(strstr(neko_js_last_error(js), "boom") != NULL, "last_error has message");
    CHECK(strstr(neko_js_last_error(js), "err.js") != NULL, "last_error has filename");
    neko_js_clear_error(js);
    CHECK(!neko_js_has_exception(js), "clear error");

    /* scripts disabled */
    neko_js_set_scripts_enabled(js, 0);
    CHECK(neko_js_eval(js, "1+1", 3, "x") < 0, "eval refused when disabled");
    neko_js_set_scripts_enabled(js, 1);
    test_bool(js, "2+2 === 4", 1, "eval after re-enable");

    /* memory stats + GC */
    neko_js_gc(js);
    {
        neko_js_stats_t st;
        neko_js_get_stats(js, &st);
        CHECK(st.memory_used > 0, "memory_used");
        CHECK(st.memory_limit == NEKO_JS_DEFAULT_MEMORY_LIMIT, "default memory limit 512MiB");
        CHECK(st.gc_count >= 1, "gc_count");
        CHECK(neko_js_set_memory_limit(js, 64u * 1024u * 1024u) == 0, "set memory limit");
        neko_js_get_stats(js, &st);
        CHECK(st.memory_limit == 64u * 1024u * 1024u, "memory limit applied");
    }

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

static void test_modules(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    test_host_init(&h, &host, &cfg);
    doc = test_parse_html("<!DOCTYPE html><html><body></body></html>");
    js = neko_js_create(doc, "https://example.com/app/index.html", &host, &cfg);
    h.js = js;

    test_host_add_file(&h, "https://example.com/app/dep.js",
                       "export const base = 40; export default 'D';", 200);
    test_host_add_file(&h, "https://example.com/app/mod.js",
                       "import def, { base } from './dep.js';\n"
                       "import.meta.data = (import.meta.url || '') + '|' + def;\n"
                       "export const answer = base + 2;\n"
                       "export function getMeta(){ return import.meta; }", 200);
    CHECK(neko_js_register_module_source(js, "https://example.com/app/reg.js",
                                         "export const fromReg = 7;", 24) == 0, "register module source");
    {
    const char *mod_main =
        "import { answer, getMeta } from './mod.js';\n"
        "import { fromReg } from './reg.js';\n"
        "globalThis.__mod_answer = answer;\n"
        "globalThis.__mod_meta = getMeta().data;\n"
        "globalThis.__mod_url = getMeta().url;\n"
        "globalThis.__entry_meta = import.meta.url;\n"
        "globalThis.__mod_reg = fromReg;\n";
    int mr = neko_js_eval_module(js, mod_main, strlen(mod_main), "https://example.com/app/main.js");
    g_test_checks++;
    if (mr < 0) {
        g_test_failures++;
        printf("FAIL eval static module graph: %s\n", neko_js_last_error(js));
    }
    }
    test_string(js, "globalThis.__mod_answer", "42", "static import value");
    test_string(js, "globalThis.__mod_meta", "https://example.com/app/mod.js|D", "import.meta.url in imported module");
    test_string(js, "globalThis.__mod_url", "https://example.com/app/mod.js", "import.meta.url of defining module");
    test_string(js, "globalThis.__entry_meta", "https://example.com/app/main.js", "import.meta.url of entry");
    test_string(js, "globalThis.__mod_reg", "7", "registered module source used");

    /* dynamic import() from a classic script */
    test_eval_ok(js, "globalThis.__dyn = 'pending'; import('./reg.js').then(m => { globalThis.__dyn = 'value:' + m.fromReg; }, e => { globalThis.__dyn = 'error:' + e; });", "dynamic import");
    neko_js_run_microtasks(js);
    test_string(js, "globalThis.__dyn", "value:7", "dynamic import resolved");

    /* module syntax error is reported */
    CHECK(neko_js_eval_module(js, "export const = ;", 17, "https://example.com/app/bad.js") < 0,
          "bad module rejected");
    CHECK(strstr(neko_js_last_error(js), "SyntaxError") != NULL || strlen(neko_js_last_error(js)) > 0, "module error reported");

    /* missing module produces an error */
    CHECK(neko_js_load_module(js, "https://example.com/app/missing.js") < 0, "missing module fails");
    CHECK(strstr(neko_js_last_error(js), "missing.js") != NULL, "missing module named in error");

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

static void test_bytecode(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    uint8_t *bc = NULL;
    size_t bclen = 0;
    int hit = 0;
    test_host_init(&h, &host, &cfg);
    doc = test_parse_html("<!DOCTYPE html><html><body></body></html>");
    js = neko_js_create(doc, "https://example.com/bc.html", &host, &cfg);
    h.js = js;

    CHECK(neko_js_bytecode_compile(js, "globalThis.__bc = 6 * 7;", strlen("globalThis.__bc = 6 * 7;"), "bc.js", 0, &bc, &bclen) == 0, "compile bytecode");
    CHECK(bc != NULL && bclen > 0, "bytecode produced");
    CHECK(neko_js_bytecode_run(js, bc, bclen, "bc.js", 0) == 0, "run bytecode");
    test_string(js, "globalThis.__bc", "42", "bytecode result");
    CHECK(neko_js_bytecode_compile(js, "let = ;", 7, "bad.js", 0, &bc, &bclen) < 0, "compile syntax error");
    neko_js_bytecode_free(js, bc);

    /* module bytecode roundtrip */
    bc = NULL;
    CHECK(neko_js_bytecode_compile(js, "globalThis.__mbc = 'm';", strlen("globalThis.__mbc = 'm';"), "m.mjs", 1, &bc, &bclen) == 0, "compile module bytecode");
    CHECK(bc != NULL, "module bytecode produced");
    CHECK(neko_js_bytecode_run(js, bc, bclen, "m.mjs", 1) == 0, "run module bytecode");
    test_string(js, "globalThis.__mbc", "m", "module bytecode result");
    neko_js_bytecode_free(js, bc);

    /* eval_cached: miss then hit (host cache callbacks store bytes in h.files) */
    CHECK(neko_js_eval_cached(js, "globalThis.__c1 = 1;", strlen("globalThis.__c1 = 1;"), "https://example.com/a.js", "etag1", 0, &hit) == 0, "eval_cached miss");
    CHECK(hit == 0, "first eval_cached is a miss");
    test_string(js, "globalThis.__c1", "1", "cached script executed (miss)");
    CHECK(neko_js_eval_cached(js, "globalThis.__c1 = 1;", strlen("globalThis.__c1 = 1;"), "https://example.com/a.js", "etag1", 0, &hit) == 0, "eval_cached hit");
    CHECK(hit == 1, "second eval_cached is a hit");
    {
        neko_js_stats_t st;
        neko_js_get_stats(js, &st);
        CHECK(st.cache_hits == 1, "cache_hits stat");
        CHECK(st.cache_misses == 1, "cache_misses stat");
    }
    /* changed content without etag -> different key -> miss */
    CHECK(neko_js_eval_cached(js, "globalThis.__c1 = 2;", strlen("globalThis.__c1 = 2;"), "https://example.com/a.js", NULL, 0, &hit) == 0, "eval_cached new content");
    CHECK(hit == 0, "content hash key misses old entry");
    test_string(js, "globalThis.__c1", "2", "new content executed");

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

static void test_memory_limit(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    test_host_init(&h, &host, &cfg);
    cfg.memory_limit = 8u * 1024u * 1024u;
    cfg.slow_script_ms = 100000;
    doc = test_parse_html("<!DOCTYPE html><html><body></body></html>");
    js = neko_js_create(doc, "https://example.com/mem.html", &host, &cfg);
    CHECK(js != NULL, "create small-limit realm");
    test_bool(js, "1+1 === 2", 1, "works before allocation pressure");
    {
    const char *memloop = "let a = []; while (true) { a.push(new Array(4096).fill(1)); }";
    CHECK(neko_js_eval(js, memloop, strlen(memloop), "mem.js") < 0,
          "memory limit aborts allocation loop");
    }
    printf("  memory-limit error: %s\n", neko_js_last_error(js));
    CHECK(strstr(neko_js_last_error(js), "out of memory") != NULL ||
          strstr(neko_js_last_error(js), "Out of memory") != NULL ||
          strstr(neko_js_last_error(js), "memory") != NULL,
          "error mentions memory");
    /* runtime remains usable for bookkeeping after OOM stop */
    neko_js_gc(js);
    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

static void test_interrupt(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    test_host_init(&h, &host, &cfg);
    host.now_ms = intr_now_ms;
    host.script_interrupt = intr_stop_after_wait;
    g_intr_now_calls = 0;
    g_intr_calls = 0;
    cfg.slow_script_ms = 100; /* simulated clock advances 20ms per now_ms call */
    g_intr_wait_once = 0;
    doc = test_parse_html("<!DOCTYPE html><html><body></body></html>");
    js = neko_js_create(doc, "https://example.com/intr.html", &host, &cfg);
    CHECK(js != NULL, "create interrupt realm");
    CHECK(neko_js_eval(js, "while (true) {}", strlen("while (true) {}"), "loop.js") < 0, "infinite loop stopped by interrupt");
    CHECK(g_intr_calls >= 1, "script_interrupt callback invoked");
    CHECK(strstr(neko_js_last_error(js), "timed out") != NULL || strstr(neko_js_last_error(js), "interrupted") != NULL,
          "timeout reported in error");
    printf("  interrupt error: %s\n", neko_js_last_error(js));
    test_bool(js, "1+1 === 2", 1, "runtime usable after timeout");

    /* wait once, then stop */
    g_intr_calls = 0;
    g_intr_wait_once = 1;
    CHECK(neko_js_eval(js, "for (;;) {}", strlen("for (;;) {}"), "loop2.js") < 0, "second infinite loop stopped");
    CHECK(g_intr_calls >= 2, "interrupt callback asked again after wait");
    test_bool(js, "3*3 === 9", 1, "runtime usable after wait/stop");

    /* request_stop from a host callback: simulate via script_interrupt returning stop is
     * already covered; also check JS side cannot swallow the uncatchable timeout. */
    CHECK(neko_js_eval(js, "try { while (true) {} } catch (e) { globalThis.__caught = true; }", strlen("try { while (true) {} } catch (e) { globalThis.__caught = true; }"), "loop3.js") < 0,
          "uncatchable timeout");
    test_string(js, "typeof globalThis.__caught", "undefined", "timeout not catchable by page script");

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

static void test_realms(void)
{
    test_host_t h1, h2;
    neko_js_host_t host1, host2;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *a, *b;
    test_host_init(&h1, &host1, &cfg);
    test_host_init(&h2, &host2, &cfg);
    doc = test_parse_html("<!DOCTYPE html><html><body><p id=\"p\">x</p></body></html>");
    a = neko_js_create(doc, "https://example.com/a.html", &host1, &cfg);
    b = neko_js_create(doc, "https://example.com/b.html", &host2, &cfg);
    CHECK(a && b, "two realms");
    test_eval_ok(a, "globalThis.__iso = 'A';", "realm A var");
    test_eval_ok(b, "globalThis.__iso = 'B';", "realm B var");
    test_string(a, "globalThis.__iso", "A", "realm A isolated");
    test_string(b, "globalThis.__iso", "B", "realm B isolated");
    test_string(b, "typeof globalThis.__onlyA", "undefined", "realm B cannot see A-only (unset)");
    test_eval_ok(a, "globalThis.__onlyA = 1;", "realm A marker");
    test_string(b, "typeof globalThis.__onlyA", "undefined", "realm B does not see A global");
    neko_js_destroy(a);
    test_string(b, "globalThis.__iso", "B", "realm B alive after A destroyed");
    neko_js_destroy(b);
    lxb_html_document_destroy(doc);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    test_modern_js();
    test_modules();
    test_bytecode();
    test_memory_limit();
    test_interrupt();
    test_realms();
    return test_summary("test_quickjs");
}
