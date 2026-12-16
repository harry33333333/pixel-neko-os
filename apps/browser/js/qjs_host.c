/* ==========================================================================
 * Neko Browse v3 - QuickJS-NG host integration.
 * ==========================================================================
 * One JSRuntime + JSContext per tab, JS heap limit (default 512 MiB), slow
 * script watchdog (10 s + host wait/stop callback), GC control, teardown,
 * console ring, error capture and runtime shim bootstrap.
 */
#include "neko_js_internal.h"
#include "runtime/neko_runtime_bytecode.h"
#include "miniz.h"

#define NEKO_DEFAULT_UA \
    "Mozilla/5.0 (Pixel Neko OS; NekoBrowse/3.0) AppleWebKit/537.36 (KHTML, like Gecko) NekoBrowse/3.0"

/* ------------------------------------------------------------------------- */
/* config                                                                    */
/* ------------------------------------------------------------------------- */

void neko_js_config_init(neko_js_config_t *cfg)
{
    if (!cfg)
        return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->memory_limit = NEKO_JS_DEFAULT_MEMORY_LIMIT;
    cfg->slow_script_ms = NEKO_JS_DEFAULT_SLOW_SCRIPT_MS;
    cfg->hard_script_ms = 0;
    cfg->gc_threshold_kb = 8192;
    cfg->background = 0;
}

uint64_t neko_now_ms(neko_js_t *js)
{
    if (js->host.now_ms)
        return js->host.now_ms(js->host.user);
    return (js->fallback_clock_ms += 1);
}

double neko_perf_now(neko_js_t *js)
{
    uint64_t now = neko_now_ms(js);
    if (now >= js->start_monotonic_ms)
        return (double)(now - js->start_monotonic_ms);
    return 0.0;
}

/* ------------------------------------------------------------------------- */
/* error / console                                                           */
/* ------------------------------------------------------------------------- */

void neko_clear_error(neko_js_t *js)
{
    if (!js)
        return;
    js->has_exception = 0;
    js->error[0] = 0;
}

void neko_set_error(neko_js_t *js, const char *fmt, ...)
{
    va_list ap;
    if (!js)
        return;
    va_start(ap, fmt);
    vsnprintf(js->error, sizeof(js->error), fmt, ap);
    va_end(ap);
    js->has_exception = 1;
}

void neko_console_write(neko_js_t *js, int level, const char *text, size_t len)
{
    neko_console_entry_t *e;
    if (!js)
        return;
    if (!text)
        text = "";
    if (js->console_count >= NEKO_CONSOLE_RING) {
        size_t i;
        free(js->console[0].text);
        for (i = 1; i < NEKO_CONSOLE_RING; i++)
            js->console[i - 1] = js->console[i];
        js->console_count = NEKO_CONSOLE_RING - 1;
    }
    e = &js->console[js->console_count];
    e->level = level;
    e->text = neko_strndup(text, len);
    if (!e->text)
        return;
    js->console_count++;
    if (js->host.console)
        js->host.console(js->host.user, level, e->text);
}

void neko_console_logf(neko_js_t *js, int level, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    neko_console_write(js, level, buf, strlen(buf));
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} neko_sbuf_t;

static int sbuf_append(neko_sbuf_t *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 128;
        char *p;
        while (cap < b->len + n + 1)
            cap *= 2;
        p = (char *)realloc(b->data, cap);
        if (!p)
            return -1;
        b->data = p;
        b->cap = cap;
    }
    if (n)
        memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
    return 0;
}

static int sbuf_str(neko_sbuf_t *b, const char *s)
{
    return sbuf_append(b, s, s ? strlen(s) : 0);
}

/* Format one console/inspection argument like a browser console would
 * approximate: strings verbatim, objects as JSON when possible, everything
 * else through String(). */
static char *neko_inspect_value(JSContext *ctx, JSValueConst v)
{
    size_t len = 0;
    const char *s;
    char *out = NULL;
    if (JS_IsString(v)) {
        s = JS_ToCStringLen(ctx, &len, v);
        if (!s)
            return neko_strdup("");
        out = neko_strndup(s, len);
        JS_FreeCString(ctx, s);
        return out;
    }
    if (JS_IsObject(v) && !JS_IsFunction(ctx, v) && !JS_IsError(v)) {
        JSValue global = JS_GetGlobalObject(ctx);
        JSValue json = JS_GetPropertyStr(ctx, global, "JSON");
        if (JS_IsObject(json)) {
            JSValue stringify = JS_GetPropertyStr(ctx, json, "stringify");
            if (JS_IsFunction(ctx, stringify)) {
                JSValue r = JS_Call(ctx, stringify, json, 1, &v);
                if (!JS_IsException(r)) {
                    if (JS_IsString(r)) {
                        s = JS_ToCStringLen(ctx, &len, r);
                        if (s) {
                            out = neko_strndup(s, len);
                            JS_FreeCString(ctx, s);
                        }
                    }
                    JS_FreeValue(ctx, r);
                } else {
                    JSValue exc = JS_GetException(ctx);
                    JS_FreeValue(ctx, exc);
                }
            }
            JS_FreeValue(ctx, stringify);
        }
        JS_FreeValue(ctx, json);
        JS_FreeValue(ctx, global);
        if (out)
            return out;
    } else if (JS_IsUndefined(v)) {
        return neko_strdup("undefined");
    } else if (JS_IsNull(v)) {
        return neko_strdup("null");
    }
    s = JS_ToCStringLen(ctx, &len, v);
    if (!s) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
        return neko_strdup("[unprintable]");
    }
    out = neko_strndup(s, len);
    JS_FreeCString(ctx, s);
    return out;
}

JSValue neko_console_format_args(neko_js_t *js, int argc, JSValueConst *argv)
{
    JSContext *ctx = js->ctx;
    neko_sbuf_t b;
    int i;
    char *first = NULL;
    memset(&b, 0, sizeof(b));
    if (argc <= 0)
        return JS_NewString(ctx, "");
    if (JS_IsString(argv[0]))
        first = neko_inspect_value(ctx, argv[0]);
    i = 0;
    if (first && strchr(first, '%')) {
        /* lightweight printf-style substitution, consumed arguments follow */
        int argi = 1;
        const char *p = first;
        while (*p) {
            if (*p == '%' && p[1]) {
                char spec = p[1];
                if (spec == '%') {
                    sbuf_append(&b, "%", 1);
                    p += 2;
                    continue;
                }
                if (argi < argc) {
                    char *sub = NULL;
                    if (spec == 's' || spec == 'o' || spec == 'O' || spec == 'd' || spec == 'i' || spec == 'f') {
                        if (spec == 'd' || spec == 'i') {
                            int32_t iv = 0;
                            if (JS_ToInt32(ctx, &iv, argv[argi]) == 0) {
                                char tmp[32];
                                snprintf(tmp, sizeof(tmp), "%d", iv);
                                sub = neko_strdup(tmp);
                            }
                        } else if (spec == 'f') {
                            double dv = 0;
                            if (JS_ToFloat64(ctx, &dv, argv[argi]) == 0) {
                                char tmp[64];
                                snprintf(tmp, sizeof(tmp), "%g", dv);
                                sub = neko_strdup(tmp);
                            }
                        }
                        if (!sub)
                            sub = neko_inspect_value(ctx, argv[argi]);
                    } else if (spec == 'c') {
                        sub = neko_strdup("");
                    }
                    if (sub) {
                        sbuf_str(&b, sub);
                        free(sub);
                    }
                    argi++;
                    p += 2;
                    continue;
                }
            }
            sbuf_append(&b, p, 1);
            p++;
        }
        i = argi;
        free(first);
        first = NULL;
    } else if (first) {
        sbuf_str(&b, first);
        free(first);
        first = NULL;
        i = 1;
    }
    for (; i < argc; i++) {
        char *sub = neko_inspect_value(ctx, argv[i]);
        if (b.len)
            sbuf_append(&b, " ", 1);
        if (sub) {
            sbuf_str(&b, sub);
            free(sub);
        }
    }
    {
        JSValue r = JS_NewStringLen(ctx, b.data ? b.data : "", b.len);
        free(b.data);
        return r;
    }
}

int neko_capture_exception(neko_js_t *js, const char *where)
{
    JSContext *ctx = js->ctx;
    JSValue exc = JS_GetException(ctx);
    neko_sbuf_t b;
    char *msg = NULL;
    memset(&b, 0, sizeof(b));
    if (js->script_timed_out) {
        sbuf_str(&b, "Script timed out: page unresponsive");
        js->script_timed_out = 0;
    } else {
        msg = neko_inspect_value(ctx, exc);
        sbuf_str(&b, msg ? msg : "Uncaught exception");
        free(msg);
    }
    if (where && *where) {
        sbuf_str(&b, " (");
        sbuf_str(&b, where);
        sbuf_str(&b, ")");
    }
    /* append a stack trace when available */
    if (JS_IsObject(exc)) {
        JSValue stack = JS_GetPropertyStr(ctx, exc, "stack");
        if (!JS_IsException(stack) && !JS_IsUndefined(stack) && !JS_IsNull(stack)) {
            size_t slen = 0;
            const char *s = JS_ToCStringLen(ctx, &slen, stack);
            if (s) {
                sbuf_str(&b, "\n");
                sbuf_append(&b, s, slen);
                JS_FreeCString(ctx, s);
            }
        } else if (JS_IsException(stack)) {
            JSValue e2 = JS_GetException(ctx);
            JS_FreeValue(ctx, e2);
        }
        JS_FreeValue(ctx, stack);
    }
    JS_FreeValue(ctx, exc);
    {
        size_t n = b.len;
        char *text = b.data ? b.data : neko_strdup("");
        if (n > 900)
            n = 900;
        {
            char buf[NEKO_ERROR_MAX];
            size_t copy = n < sizeof(buf) - 1 ? n : sizeof(buf) - 1;
            memcpy(buf, text, copy);
            buf[copy] = 0;
            js->has_exception = 1;
            memcpy(js->error, buf, copy + 1);
        }
        neko_console_write(js, NEKO_JS_CONSOLE_ERROR, text, b.len);
        free(text);
    }
    if (js->eval_depth == 0)
        js->script_stop_requested = 0;
    return -1;
}

const char *neko_js_last_error(const neko_js_t *js)
{
    return js ? js->error : "";
}

int neko_js_has_exception(const neko_js_t *js)
{
    return js ? js->has_exception : 0;
}

void neko_js_clear_error(neko_js_t *js)
{
    neko_clear_error(js);
}

size_t neko_js_console_count(const neko_js_t *js)
{
    return js ? js->console_count : 0;
}

int neko_js_console_at(const neko_js_t *js, size_t index, int *level, const char **text)
{
    if (!js || index >= js->console_count)
        return -1;
    if (level)
        *level = js->console[index].level;
    if (text)
        *text = js->console[index].text ? js->console[index].text : "";
    return 0;
}

void neko_js_console_clear(neko_js_t *js)
{
    size_t i;
    if (!js)
        return;
    for (i = 0; i < js->console_count; i++)
        free(js->console[i].text);
    js->console_count = 0;
}

int neko_js_request_stop(neko_js_t *js)
{
    if (!js)
        return -1;
    js->script_stop_requested = 1;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* execution guard / slow script watchdog                                    */
/* ------------------------------------------------------------------------- */

void neko_exec_begin(neko_js_t *js)
{
    if (js->eval_depth++ == 0) {
        uint32_t slow = js->cfg.slow_script_ms ? js->cfg.slow_script_ms : NEKO_JS_DEFAULT_SLOW_SCRIPT_MS;
        js->script_start_ms = neko_now_ms(js);
        js->next_slow_check_ms = js->script_start_ms + slow;
        js->script_stop_requested = 0;
        js->script_timed_out = 0;
        js->slow_reported = 0;
    }
}

void neko_exec_end(neko_js_t *js)
{
    if (js->eval_depth > 0)
        js->eval_depth--;
}

static int neko_interrupt_handler(JSContext *ctx, void *opaque)
{
    neko_js_t *js = (neko_js_t *)opaque;
    uint64_t now, elapsed;
    uint32_t slow;
    (void)ctx;
    if (js->script_stop_requested)
        return 1;
    if (js->eval_depth <= 0)
        return 0;
    if (js->script_timed_out)
        return 1;
    slow = js->cfg.slow_script_ms ? js->cfg.slow_script_ms : NEKO_JS_DEFAULT_SLOW_SCRIPT_MS;
    now = neko_now_ms(js);
    elapsed = now > js->script_start_ms ? now - js->script_start_ms : 0;
    if (js->cfg.hard_script_ms && elapsed >= js->cfg.hard_script_ms) {
        js->script_timed_out = 1;
        js->script_stop_requested = 1;
        return 1;
    }
    if (elapsed >= slow && (!js->slow_reported || now >= js->next_slow_check_ms)) {
        js->slow_reported = 1;
        js->next_slow_check_ms = now + (slow > 0 ? slow : 1000);
        if (js->host.script_interrupt) {
            if (js->host.script_interrupt(js->host.user, elapsed)) {
                js->script_timed_out = 1;
                js->script_stop_requested = 1;
                return 1;
            }
        } else {
            js->script_timed_out = 1;
            js->script_stop_requested = 1;
            return 1;
        }
    }
    return 0;
}

static void neko_promise_rejection_tracker(JSContext *ctx, JSValueConst promise,
                                           JSValueConst reason, bool is_handled,
                                           void *opaque)
{
    neko_js_t *js = (neko_js_t *)opaque;
    char *msg;
    (void)ctx;
    (void)promise;
    if (is_handled)
        return;
    msg = neko_inspect_value(ctx, reason);
    neko_console_logf(js, NEKO_JS_CONSOLE_ERROR, "Uncaught (in promise) %s", msg ? msg : "(unknown)");
    free(msg);
}

int neko_js_set_memory_limit(neko_js_t *js, size_t limit)
{
    if (!js || limit < 1024 * 1024)
        return -1;
    JS_SetMemoryLimit(js->rt, limit);
    js->cfg.memory_limit = limit;
    return 0;
}

void neko_js_gc(neko_js_t *js)
{
    if (!js)
        return;
    JS_RunGC(js->rt);
    js->stats.gc_count++;
}

void neko_js_set_host(neko_js_t *js, const neko_js_host_t *host)
{
    neko_js_host_t copy;
    if (!js)
        return;
    if (host)
        copy = *host;
    else
        memset(&copy, 0, sizeof(copy));
    copy.user = host ? host->user : NULL;
    js->host = copy;
}

void neko_js_set_user_agent(neko_js_t *js, const char *ua)
{
    if (!js)
        return;
    free(js->user_agent);
    js->user_agent = neko_strdup(ua ? ua : NEKO_DEFAULT_UA);
}

/* ------------------------------------------------------------------------- */
/* jobs (microtasks + MutationObserver delivery)                             */
/* ------------------------------------------------------------------------- */

int neko_run_jobs(neko_js_t *js)
{
    int ret = 0;
    int guard = 0;
    neko_exec_begin(js);
    for (;;) {
        JSContext *jctx = NULL;
        int r;
        while ((r = JS_ExecutePendingJob(js->rt, &jctx)) != 0) {
            if (r < 0) {
                ret = neko_capture_exception(js, "microtask");
                break;
            }
            if (++guard > 100000)
                break;
        }
        if (ret < 0)
            break;
        if (!neko_observers_pending(js))
            break;
        neko_observers_flush_mutations(js);
        if (++guard > 100000)
            break;
    }
    neko_exec_end(js);
    return ret;
}

int neko_js_run_microtasks(neko_js_t *js)
{
    if (!js)
        return -1;
    return neko_run_jobs(js);
}

/* ------------------------------------------------------------------------- */
/* eval                                                                      */
/* ------------------------------------------------------------------------- */

void neko_exec_begin(neko_js_t *js);
void neko_exec_end(neko_js_t *js);

JSValue neko_call_js(neko_js_t *js, JSValueConst fn, JSValueConst this_val,
                     int argc, JSValueConst *argv, const char *where)
{
    JSValue r;
    neko_exec_begin(js);
    r = JS_Call(js->ctx, fn, this_val, argc, argv);
    if (JS_IsException(r))
        neko_capture_exception(js, where);
    neko_exec_end(js);
    return r;
}

int neko_eval_source(neko_js_t *js, const char *code, size_t len,
                     const char *filename, int is_module, int compile_only,
                     JSValue *out)
{
    JSContext *ctx;
    JSValue val;
    int flags;
    if (!js)
        return -1;
    if (out)
        *out = JS_UNDEFINED;
    if (!js->scripts_enabled) {
        neko_set_error(js, "JavaScript is disabled for this tab");
        return -1;
    }
    ctx = js->ctx;
    flags = (is_module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL) |
            (compile_only ? JS_EVAL_FLAG_COMPILE_ONLY : 0);
    neko_clear_error(js);
    neko_exec_begin(js);
    if (is_module && !compile_only) {
        /* Compile first so the entry module's import.meta.url can be set the
         * same way the module loader sets it for imported modules. */
        JSValue func = JS_Eval(ctx, code, len, filename ? filename : "<eval>",
                               JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(func)) {
            neko_capture_exception(js, filename ? filename : "module");
            neko_exec_end(js);
            return -1;
        }
        {
            JSModuleDef *m = JS_VALUE_GET_PTR(func);
            JSValue meta = JS_GetImportMeta(ctx, m);
            if (JS_IsException(meta)) {
                JS_FreeValue(ctx, func);
                neko_capture_exception(js, filename ? filename : "module");
                neko_exec_end(js);
                return -1;
            }
            JS_DefinePropertyValueStr(ctx, meta, "url",
                                      JS_NewString(ctx, filename ? filename : "<eval>"),
                                      JS_PROP_C_W_E);
            JS_FreeValue(ctx, meta);
        }
        val = JS_EvalFunction(ctx, func);
    } else {
        val = JS_Eval(ctx, code, len, filename ? filename : "<eval>", flags);
    }
    if (JS_IsException(val)) {
        neko_capture_exception(js, filename ? filename : "script");
        neko_exec_end(js);
        return -1;
    }
    if (compile_only) {
        if (out)
            *out = val;
        else
            JS_FreeValue(ctx, val);
        neko_exec_end(js);
        return 0;
    }
    if (is_module) {
        JSPromiseStateEnum st;
        /* Module evaluation returns a promise (top-level await/async errors). */
        if (JS_IsObject(val) && (st = JS_PromiseState(ctx, val)) != JS_PROMISE_NOT_A_PROMISE) {
            int jr = neko_run_jobs(js);
            st = JS_PromiseState(ctx, val);
            if (st == JS_PROMISE_REJECTED) {
                JSValue reason = JS_PromiseResult(ctx, val);
                JS_Throw(ctx, reason);
                neko_capture_exception(js, filename ? filename : "module");
                JS_FreeValue(ctx, val);
                neko_exec_end(js);
                return -1;
            }
            if (jr < 0) {
                JS_FreeValue(ctx, val);
                neko_exec_end(js);
                return -1;
            }
        }
    }
    neko_exec_end(js);
    /* WebIDL "clean up after running script": drain microtasks (and queued
     * MutationObserver records) before control returns to the event loop. */
    neko_run_jobs(js);
    if (out)
        *out = val;
    else
        JS_FreeValue(ctx, val);
    return 0;
}

int neko_js_eval(neko_js_t *js, const char *code, size_t len, const char *filename)
{
    if (!js || (!code && len))
        return -1;
    return neko_eval_source(js, code ? code : "", len, filename ? filename : "<eval>",
                            0, 0, NULL);
}

int neko_js_eval_module(neko_js_t *js, const char *code, size_t len, const char *url)
{
    if (!js || (!code && len))
        return -1;
    return neko_eval_source(js, code ? code : "", len, url ? url : "<module>",
                            1, 0, NULL);
}

int neko_js_eval_string(neko_js_t *js, const char *code, size_t len,
                        const char *filename, char **out)
{
    JSValue val = JS_UNDEFINED;
    int r;
    if (out)
        *out = NULL;
    if (!js)
        return -1;
    r = neko_eval_source(js, code ? code : "", len, filename, 0, 0, &val);
    if (r < 0)
        return r;
    if (out) {
        if (JS_IsUndefined(val)) {
            *out = neko_strdup("undefined");
        } else if (JS_IsNull(val)) {
            *out = neko_strdup("null");
        } else {
            *out = neko_inspect_value(js->ctx, val);
        }
        if (!*out)
            *out = neko_strdup("");
    }
    JS_FreeValue(js->ctx, val);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* runtime shims                                                             */
/* ------------------------------------------------------------------------- */

int neko_js_install_runtime_shims(neko_js_t *js)
{
    size_t i;
    JSContext *ctx = js->ctx;
    if (getenv("NEKO_DEBUG_SHIMS") && JS_HasException(ctx)) {
        JSValue exc = JS_GetException(ctx);
        const char *es = JS_ToCString(ctx, exc);
        fprintf(stderr, "[shims] pending exception BEFORE shims: %s\n", es ? es : "?");
        if (es) JS_FreeCString(ctx, es);
        JS_FreeValue(ctx, exc);
    }
    for (i = 0; i < neko_runtime_scripts_count; i++) {
        const neko_runtime_script_t *s = &neko_runtime_scripts[i];
        JSValue obj, r;
        char *zsrc = NULL;
        const char *src = s->source;
        size_t srclen = 0;
        if (!src && s->source_deflate && s->source_deflate_len && s->source_len) {
            zsrc = (char *)malloc((size_t)s->source_len + 1);
            if (zsrc) {
                mz_ulong outlen = (mz_ulong)s->source_len;
                if (mz_uncompress((unsigned char *)zsrc, &outlen,
                                  s->source_deflate, (mz_ulong)s->source_deflate_len) == MZ_OK &&
                    outlen == (mz_ulong)s->source_len) {
                    zsrc[outlen] = 0;
                    src = zsrc;
                    srclen = (size_t)outlen;
                } else {
                    free(zsrc);
                    zsrc = NULL;
                }
            }
            if (!src) {
                neko_set_error(js, "runtime shim decompression failed");
                continue;
            }
        }
        if (src && src[0]) {
            neko_exec_begin(js);
            r = JS_Eval(ctx, src, srclen ? srclen : strlen(src), s->name,
                        JS_EVAL_TYPE_GLOBAL);
            free(zsrc);
            zsrc = NULL;
        } else {
            free(zsrc);
            if (!s->bytecode || s->bytecode_len == 0)
                continue;
            obj = JS_ReadObject(ctx, s->bytecode, s->bytecode_len, JS_READ_OBJ_BYTECODE);
            if (JS_IsException(obj)) {
                neko_capture_exception(js, s->name);
                continue;
            }
            neko_exec_begin(js);
            r = JS_EvalFunction(ctx, obj);
        }
        if (JS_IsException(r)) {
            neko_capture_exception(js, s->name);
            neko_exec_end(js);
            continue;
        }
        JS_FreeValue(ctx, r);
        neko_exec_end(js);
        if (getenv("NEKO_DEBUG_SHIMS") && JS_HasException(ctx)) {
            JSValue exc = JS_GetException(ctx);
            const char *es = JS_ToCString(ctx, exc);
            JSValue stv = JS_GetPropertyStr(ctx, exc, "stack");
            const char *ss = JS_ToCString(ctx, stv);
            fprintf(stderr, "[shims] pending exception right after eval %s: %s\nSTACK: %s\n", s->name, es ? es : "?", ss ? ss : "?");
            if (es) JS_FreeCString(ctx, es);
            if (ss) JS_FreeCString(ctx, ss);
            JS_FreeValue(ctx, stv);
            JS_FreeValue(ctx, exc);
        }
        neko_run_jobs(js);
        if (getenv("NEKO_DEBUG_SHIMS") && JS_HasException(ctx)) {
            JSValue exc = JS_GetException(ctx);
            const char *es = JS_ToCString(ctx, exc);
            fprintf(stderr, "[shims] pending exception after %s: %s\n", s->name, es ? es : "?");
            if (es) JS_FreeCString(ctx, es);
            JS_FreeValue(ctx, exc);
        }
    }
    neko_clear_error(js);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* runtime lifecycle                                                         */
/* ------------------------------------------------------------------------- */

static int neko_root_init(neko_js_t *js)
{
    JSContext *ctx = js->ctx;
    JSValue root, sym;
    JSAtom atom;
    js->global = JS_GetGlobalObject(ctx);
    root = JS_NewObject(ctx);
    if (JS_IsException(root))
        return -1;
    js->root = root;
    sym = JS_NewSymbol(ctx, "neko.internal", false);
    if (JS_IsException(sym)) {
        JS_FreeValue(ctx, root);
        return -1;
    }
    atom = JS_ValueToAtom(ctx, sym);
    JS_FreeValue(ctx, sym);
    if (atom == JS_ATOM_NULL)
        return -1;
    JS_DefinePropertyValue(ctx, js->global, atom, JS_DupValue(ctx, root),
                           JS_PROP_HAS_VALUE | JS_PROP_HAS_WRITABLE |
                           JS_PROP_HAS_ENUMERABLE | JS_PROP_HAS_CONFIGURABLE |
                           JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeAtom(ctx, atom);
    return 0;
}

void neko_update_origin(neko_js_t *js);

void neko_js_set_url(neko_js_t *js, const char *url)
{
    if (!js)
        return;
    free(js->url);
    js->url = neko_strdup(url ? url : "about:blank");
    neko_update_origin(js);
}

void neko_js_set_cookie(neko_js_t *js, const char *cookie)
{
    if (!js)
        return;
    free(js->cookie);
    js->cookie = neko_strdup(cookie ? cookie : "");
}

const char *neko_js_get_cookie(const neko_js_t *js)
{
    return (js && js->cookie) ? js->cookie : "";
}

void neko_js_set_referrer(neko_js_t *js, const char *referrer)
{
    if (!js)
        return;
    free(js->referrer);
    js->referrer = neko_strdup(referrer ? referrer : "");
}

void neko_js_set_online(neko_js_t *js, int online)
{
    if (!js)
        return;
    online = online ? 1 : 0;
    if (js->online != online) {
        js->online = online;
        if (js->online_events)
            (void)neko_js_dispatch_window_event(js, online ? "online" : "offline");
    }
}

static void neko_document_reset_realm(neko_js_t *js)
{
    size_t i;
    neko_event_loop_reset(js);
    neko_event_listeners_clear(js);
    neko_observers_clear(js);
    neko_fetch_clear(js);
    neko_history_reset(js);
    neko_web_clear(js);
    neko_script_reset(js);
    if (!JS_IsUndefined(js->document_obj)) {
        /* Drop the old document object's reference; old nodes have been invalidated. */
        JS_FreeValue(js->ctx, js->document_obj);
        js->document_obj = JS_UNDEFINED;
    }
    for (i = 0; i < js->console_count; i++) {
        /* keep console ring across navigations for neko://console */
    }
}

static int neko_bind_document(neko_js_t *js)
{
    JSValue docobj;
    if (!js->doc)
        return 0;
    docobj = neko_wrap_node(js, lxb_dom_interface_node(js->doc));
    if (JS_IsException(docobj))
        return -1;
    js->document_obj = docobj;
    neko_protect(js, docobj);
    JS_SetPropertyStr(js->ctx, js->global, "document", JS_DupValue(js->ctx, docobj));
    neko_window_rebuild_document(js);
    return 0;
}

neko_js_t *neko_js_create(struct lxb_html_document *doc, const char *url,
                          const neko_js_host_t *host, const neko_js_config_t *cfg)
{
    neko_js_t *js;
    JSContext *ctx;
    JSRuntime *rt;
    neko_js_config_t c;
    uint64_t now;

    neko_js_config_init(&c);
    if (cfg)
        c = *cfg;
    if (c.memory_limit == 0)
        c.memory_limit = NEKO_JS_DEFAULT_MEMORY_LIMIT;
    if (c.slow_script_ms == 0)
        c.slow_script_ms = NEKO_JS_DEFAULT_SLOW_SCRIPT_MS;
    if (c.gc_threshold_kb == 0)
        c.gc_threshold_kb = 8192;

    js = (neko_js_t *)calloc(1, sizeof(*js));
    if (!js)
        return NULL;
    js->cfg = c;
    js->background = c.background ? 1 : 0;
    js->scripts_enabled = 1;
    js->visible = 1;
    js->online = 1;
    js->viewport_w = 1024;
    js->viewport_h = 768;
    js->dpr = 1.0;
    js->document_obj = JS_UNDEFINED;
    js->dataset_handler = JS_UNDEFINED;
    js->style_handler = JS_UNDEFINED;
    js->collection_handler = JS_UNDEFINED;
    js->storage_handler = JS_UNDEFINED;
    js->tokenlist_handler = JS_UNDEFINED;
    js->map_handler = JS_UNDEFINED;
    js->location_obj = JS_UNDEFINED;
    js->history_obj = JS_UNDEFINED;
    js->navigator_obj = JS_UNDEFINED;
    js->screen_obj = JS_UNDEFINED;
    js->console_obj = JS_UNDEFINED;
    js->performance_obj = JS_UNDEFINED;
    js->crypto_obj = JS_UNDEFINED;
    js->storage_local_obj = JS_UNDEFINED;
    js->storage_session_obj = JS_UNDEFINED;
    js->user_agent = neko_strdup(c.user_agent ? c.user_agent : NEKO_DEFAULT_UA);
    js->language = neko_strdup(c.language ? c.language : "zh-CN");
    js->platform = neko_strdup(c.platform ? c.platform : "Pixel Neko OS");
    js->cookie = neko_strdup("");
    js->referrer = neko_strdup("");
    js->url = neko_strdup(url ? url : "about:blank");
    js->next_timer_id = 1;
    js->next_raf_id = 1;
    js->next_idle_id = 1;
    js->next_request_id = 1;
    js->history_scroll_restoration = neko_strdup("auto");
    js->media_list_cap = 0;
    js->media_list_count = 0;
    js->media_lists = NULL;
    js->root = JS_UNDEFINED;
    js->global = JS_UNDEFINED;
    js->doc = NULL;
    if (host)
        js->host = *host;

    rt = JS_NewRuntime();
    if (!rt) {
        free(js);
        return NULL;
    }
    js->rt = rt;
    JS_SetRuntimeOpaque(rt, js);
    JS_SetMemoryLimit(rt, c.memory_limit);
    JS_SetGCThreshold(rt, (size_t)c.gc_threshold_kb * 1024);
    JS_SetInterruptHandler(rt, neko_interrupt_handler, js);
    JS_SetHostPromiseRejectionTracker(rt, neko_promise_rejection_tracker, js);

    ctx = JS_NewContext(rt);
    if (!ctx) {
        JS_FreeRuntime(rt);
        free(js->user_agent);
        free(js);
        return NULL;
    }
    js->ctx = ctx;
    JS_SetContextOpaque(ctx, js);
    JS_AddIntrinsicDOMException(ctx);

    now = neko_now_ms(js);
    js->start_monotonic_ms = now;
    js->time_origin_ms = js->host.time_origin_ms ? js->host.time_origin_ms(js->host.user) : 0.0;

    if (neko_root_init(js) < 0)
        goto fail;
    if (neko_bindings_init(js) < 0)
        goto fail;
    js->doc = doc;
    if (doc) {
        js->doc = doc;
        neko_update_origin(js);
    }
    if (neko_window_install(js) < 0)
        goto fail;
    neko_module_init(js);
    neko_fetch_init(js);
    neko_observers_init(js);
    if (neko_bind_document(js) < 0)
        goto fail;
    if (neko_js_install_runtime_shims(js) < 0)
        goto fail;
    if (js->host.viewport) {
        int w = 0, h = 0;
        double d = 1.0;
        if (js->host.viewport(js->host.user, &w, &h, &d) && w > 0 && h > 0) {
            js->viewport_w = w;
            js->viewport_h = h;
            js->dpr = d > 0 ? d : 1.0;
        }
    }
    neko_clear_error(js);
    return js;

fail:
    neko_set_error(js, "JavaScript runtime bootstrap failed");
    neko_js_destroy(js);
    return NULL;
}

void neko_js_set_document(neko_js_t *js, struct lxb_html_document *doc, const char *url)
{
    if (!js)
        return;
    if (js->doc)
        neko_invalidate_all_nodes(js);
    neko_document_reset_realm(js);
    js->doc = doc;
    neko_js_set_url(js, url);
    if (doc) {
        if (neko_bind_document(js) < 0)
            neko_capture_exception(js, "set_document");
    }
    if (js->module_sources)
        ; /* module sources are kept: renderer may preload the next graph */
    neko_clear_error(js);
}

struct lxb_html_document *neko_js_document(neko_js_t *js)
{
    return js ? js->doc : NULL;
}

const char *neko_js_url(neko_js_t *js)
{
    return js && js->url ? js->url : "about:blank";
}

void neko_js_set_scripts_enabled(neko_js_t *js, int enabled)
{
    if (js)
        js->scripts_enabled = enabled ? 1 : 0;
}

int neko_js_scripts_enabled(const neko_js_t *js)
{
    return js ? js->scripts_enabled : 0;
}

void neko_js_get_stats(neko_js_t *js, neko_js_stats_t *out)
{
    JSMemoryUsage mu;
    if (!js || !out)
        return;
    memset(out, 0, sizeof(*out));
    memset(&mu, 0, sizeof(mu));
    JS_ComputeMemoryUsage(js->rt, &mu);
    out->memory_used = (size_t)mu.memory_used_size;
    out->memory_limit = js->cfg.memory_limit;
    out->malloc_size = (size_t)mu.malloc_size;
    out->malloc_count = (size_t)mu.malloc_count;
    out->gc_threshold = JS_GetGCThreshold(js->rt);
    out->eval_count = js->stats.eval_count;
    out->task_count = js->stats.task_count;
    out->timer_fired = js->stats.timer_fired;
    out->gc_count = js->stats.gc_count;
    out->fetch_count = js->stats.fetch_count;
    out->cache_hits = js->stats.cache_hits;
    out->cache_misses = js->stats.cache_misses;
}

void neko_js_destroy(neko_js_t *js)
{
    size_t i;
    if (!js)
        return;
    if (getenv("NEKO_DEBUG_DESTROY")) fprintf(stderr, "[destroy] start\n");
    neko_event_loop_free(js);
    if (getenv("NEKO_DEBUG_DESTROY")) fprintf(stderr, "[destroy] loop freed\n");
    neko_event_listeners_clear(js);
    neko_observers_clear(js);
    if (getenv("NEKO_DEBUG_DESTROY")) fprintf(stderr, "[destroy] observers cleared\n");
    neko_fetch_free_all(js);
    neko_module_free(js);
    neko_cache_clear(js);
    neko_history_reset(js);
    neko_web_clear(js);
    neko_script_reset(js);
    if (getenv("NEKO_DEBUG_DESTROY")) fprintf(stderr, "[destroy] state cleared\n");

    /* free in-memory storage */
    while (js->storage_head) {
        neko_storage_kv_t *kv = js->storage_head;
        js->storage_head = kv->next;
        free(kv->origin);
        free(kv->key);
        free(kv->value);
        free(kv);
    }

    for (i = 0; i < js->console_count; i++)
        free(js->console[i].text);
    js->console_count = 0;
    js->console_head = 0;

    /* Invalidate DOM wrappers so no finalizer touches nodes after their arena dies. */
    if (js->doc)
        neko_invalidate_all_nodes(js);

    if (js->ctx) {
        JSValue *singletons[] = {
            &js->location_obj, &js->history_obj, &js->navigator_obj, &js->screen_obj,
            &js->console_obj, &js->performance_obj, &js->crypto_obj,
            &js->storage_local_obj, &js->storage_session_obj,
            &js->dataset_handler, &js->style_handler, &js->collection_handler,
            &js->storage_handler, &js->tokenlist_handler, &js->map_handler
        };
        size_t si;
        for (si = 0; si < sizeof(singletons) / sizeof(singletons[0]); si++) {
            JSValue *slot = singletons[si];
            if (!JS_IsUndefined(*slot)) {
                if (getenv("NEKO_DEBUG_DESTROY")) fprintf(stderr, "[destroy] free singleton %zu\n", si);
                JS_FreeValue(js->ctx, *slot);
                *slot = JS_UNDEFINED;
            }
        }
        if (!JS_IsUndefined(js->document_obj)) {
            JS_FreeValue(js->ctx, js->document_obj);
            js->document_obj = JS_UNDEFINED;
        }
        if (getenv("NEKO_DEBUG_DESTROY")) fprintf(stderr, "[destroy] freeing root/global\n");
        if (!JS_IsUndefined(js->root)) {
            JS_FreeValue(js->ctx, js->root);
            js->root = JS_UNDEFINED;
        }
        if (!JS_IsUndefined(js->global)) {
            JS_FreeValue(js->ctx, js->global);
            js->global = JS_UNDEFINED;
        }
        JS_FreeContext(js->ctx);
        js->ctx = NULL;
    }
    if (getenv("NEKO_DEBUG_DESTROY")) fprintf(stderr, "[destroy] context freed\n");
    if (js->rt) {
        if (getenv("NEKO_DEBUG_LEAKS")) JS_SetDumpFlags(js->rt, JS_DUMP_LEAKS);
        JS_RunGC(js->rt);
        JS_FreeRuntime(js->rt);
        js->rt = NULL;
    }
    if (getenv("NEKO_DEBUG_DESTROY")) fprintf(stderr, "[destroy] runtime freed\n");
    if (js->fragment_parser)
        lxb_html_parser_destroy(js->fragment_parser);

    free(js->url);
    free(js->cookie);
    free(js->referrer);
    free(js->user_agent);
    free(js->language);
    free(js->platform);
    free(js->eval_filename);
    free(js->history_scroll_restoration);
    for (i = 0; i < (size_t)js->media_list_count; i++)
        free(js->media_lists[i].media);
    free(js->media_lists);

    free(js);
}
