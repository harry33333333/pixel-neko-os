/* ==========================================================================
 * Neko Browse v3 - QuickJS bytecode cache (JS_WriteObject / JS_ReadObject).
 * ==========================================================================
 * Cache key: "njs1:<url>#<etag>" when the network layer supplies an ETag,
 * otherwise "njs1:<url>#<content-hash>" (FNV-1a 64 of the script text).
 * Persistence is delegated to host->cache_get/cache_put (the browser stores
 * entries in the HTTP cache directory); without host callbacks an in-memory
 * cache is used for the lifetime of the realm.
 */
#include "neko_js_internal.h"

void neko_hash_hex(const uint8_t *data, size_t len, char *out, size_t out_cap)
{
    uint64_t h = 1469598103934665603ULL;
    size_t i;
    for (i = 0; i < len; i++) {
        h ^= data[i];
        h *= 1099511628211ULL;
    }
    snprintf(out, out_cap, "%016llx", (unsigned long long)h);
}

int neko_bytecode_compile(neko_js_t *js, const char *code, size_t len,
                          const char *filename, int is_module,
                          uint8_t **out, size_t *out_len)
{
    JSContext *ctx = js->ctx;
    JSValue func;
    uint8_t *buf = NULL;
    size_t size = 0;
    int flags;
    if (out)
        *out = NULL;
    if (out_len)
        *out_len = 0;
    if (!js || (!code && len))
        return -1;
    flags = (is_module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL) |
            JS_EVAL_FLAG_COMPILE_ONLY;
    neko_clear_error(js);
    neko_exec_begin(js);
    func = JS_Eval(ctx, code, len, filename ? filename : "<bytecode>", flags);
    if (JS_IsException(func)) {
        neko_capture_exception(js, "compile");
        neko_exec_end(js);
        return -1;
    }
    buf = JS_WriteObject(ctx, &size, func, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, func);
    neko_exec_end(js);
    if (!buf) {
        neko_capture_exception(js, "bytecode write");
        return -1;
    }
    if (size == 0) {
        js_free(ctx, buf);
        neko_set_error(js, "Bytecode serialization produced no data");
        return -1;
    }
    {
        uint8_t *copy = (uint8_t *)malloc(size);
        if (!copy) {
            js_free(ctx, buf);
            neko_set_error(js, "Out of memory copying bytecode");
            return -1;
        }
        memcpy(copy, buf, size);
        js_free(ctx, buf);
        if (out)
            *out = copy;
        else
            free(copy);
        if (out_len)
            *out_len = size;
    }
    return 0;
}

int neko_bytecode_run(neko_js_t *js, const uint8_t *data, size_t len,
                      const char *filename, int is_module)
{
    JSContext *ctx;
    JSValue obj, val;
    if (!js || !data || len == 0)
        return -1;
    if (!js->scripts_enabled) {
        neko_set_error(js, "JavaScript is disabled for this tab");
        return -1;
    }
    ctx = js->ctx;
    neko_clear_error(js);
    if (getenv("NEKO_DEBUG_BC")) fprintf(stderr, "[bc] read len=%zu\n", len);
    obj = JS_ReadObject(ctx, data, len, JS_READ_OBJ_BYTECODE);
    if (getenv("NEKO_DEBUG_BC")) fprintf(stderr, "[bc] read done exc=%d\n", JS_IsException(obj));
    if (JS_IsException(obj)) {
        neko_capture_exception(js, filename ? filename : "bytecode");
        return -1;
    }
    js->stats.eval_count++;
    neko_exec_begin(js);
    if (getenv("NEKO_DEBUG_BC")) fprintf(stderr, "[bc] eval function\n");
    val = JS_EvalFunction(ctx, obj);
    if (getenv("NEKO_DEBUG_BC")) fprintf(stderr, "[bc] eval done exc=%d\n", JS_IsException(val));
    if (JS_IsException(val)) {
        neko_capture_exception(js, filename ? filename : "bytecode");
        neko_exec_end(js);
        return -1;
    }
    if (is_module && JS_IsObject(val)) {
        JSPromiseStateEnum st = JS_PromiseState(ctx, val);
        if (st != JS_PROMISE_NOT_A_PROMISE) {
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
    JS_FreeValue(ctx, val);
    neko_exec_end(js);
    if (getenv("NEKO_DEBUG_BC")) fprintf(stderr, "[bc] run returning 0\n");
    return 0;
}

/* ------------------------------------------------------------------------- */
/* cache storage                                                             */
/* ------------------------------------------------------------------------- */

int neko_cache_get(neko_js_t *js, const char *key, uint8_t **data, size_t *len)
{
    neko_cache_entry_t *e;
    *data = NULL;
    *len = 0;
    if (js->host.cache_get) {
        uint8_t *d = NULL;
        size_t l = 0;
        if (js->host.cache_get(js->host.user, key, &d, &l) == 0 && d && l > 0) {
            *data = d;
            *len = l;
            return 0;
        }
        if (d)
            free(d);
        return -1;
    }
    for (e = js->cache_head; e; e = e->next) {
        if (strcmp(e->key, key) == 0) {
            uint8_t *copy = (uint8_t *)malloc(e->len);
            if (!copy)
                return -1;
            memcpy(copy, e->data, e->len);
            *data = copy;
            *len = e->len;
            return 0;
        }
    }
    return -1;
}

void neko_cache_put(neko_js_t *js, const char *key, const uint8_t *data, size_t len)
{
    neko_cache_entry_t *e;
    if (js->host.cache_put) {
        js->host.cache_put(js->host.user, key, data, len);
        return;
    }
    for (e = js->cache_head; e; e = e->next) {
        if (strcmp(e->key, key) == 0) {
            uint8_t *copy = (uint8_t *)malloc(len);
            if (!copy)
                return;
            memcpy(copy, data, len);
            free(e->data);
            e->data = copy;
            e->len = len;
            return;
        }
    }
    e = (neko_cache_entry_t *)calloc(1, sizeof(*e));
    if (!e)
        return;
    e->key = neko_strdup(key);
    e->data = (uint8_t *)malloc(len);
    if (!e->key || !e->data) {
        free(e->key);
        free(e->data);
        free(e);
        return;
    }
    memcpy(e->data, data, len);
    e->len = len;
    e->next = js->cache_head;
    js->cache_head = e;
}

void neko_cache_clear(neko_js_t *js)
{
    neko_cache_entry_t *e = js ? js->cache_head : NULL;
    while (e) {
        neko_cache_entry_t *next = e->next;
        free(e->key);
        free(e->data);
        free(e);
        e = next;
    }
    if (js)
        js->cache_head = NULL;
}

int neko_js_eval_cached(neko_js_t *js, const char *code, size_t len,
                        const char *url, const char *etag, int is_module,
                        int *cache_hit)
{
    char key[NEKO_URL_MAX + 128];
    char hash[32];
    uint8_t *bc = NULL;
    size_t bclen = 0;
    int hit = 0;
    const char *tail;
    if (!js)
        return -1;
    if (cache_hit)
        *cache_hit = 0;
    if (!js->scripts_enabled) {
        neko_set_error(js, "JavaScript is disabled for this tab");
        return -1;
    }
    if (etag && *etag) {
        tail = etag;
    } else {
        neko_hash_hex((const uint8_t *)(code ? code : ""), len, hash, sizeof(hash));
        tail = hash;
    }
    snprintf(key, sizeof(key), "njs1:%s#%s", url ? url : "", tail);
    if (neko_cache_get(js, key, &bc, &bclen) == 0) {
        if (getenv("NEKO_DEBUG_BC")) fprintf(stderr, "[bc] cache hit candidate len=%zu\n", bclen);
        if (neko_bytecode_run(js, bc, bclen, url, is_module) == 0) {
            hit = 1;
            js->stats.cache_hits++;
            free(bc);
            if (cache_hit)
                *cache_hit = 1;
            if (getenv("NEKO_DEBUG_BC")) fprintf(stderr, "[bc] cache hit done\n");
            return 0;
        }
        /* stale/corrupt cache entry: drop it and compile from source */
        free(bc);
        bc = NULL;
        neko_clear_error(js);
    }
    js->stats.cache_misses++;
    if (neko_bytecode_compile(js, code, len, url, is_module, &bc, &bclen) < 0)
        return -1;
    neko_cache_put(js, key, bc, bclen);
    {
        int r = neko_bytecode_run(js, bc, bclen, url, is_module);
        free(bc);
        return r;
    }
}

int neko_js_bytecode_compile(neko_js_t *js, const char *code, size_t len,
                             const char *filename, int is_module,
                             uint8_t **out, size_t *out_len)
{
    return neko_bytecode_compile(js, code, len, filename, is_module, out, out_len);
}

int neko_js_bytecode_run(neko_js_t *js, const uint8_t *data, size_t len,
                         const char *filename, int is_module)
{
    return neko_bytecode_run(js, data, len, filename, is_module);
}

void neko_js_bytecode_free(neko_js_t *js, uint8_t *data)
{
    (void)js;
    free(data);
}
