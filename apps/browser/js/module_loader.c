/* ==========================================================================
 * Neko Browse v3 - ES module loader (static/dynamic import, import.meta.url).
 * ==========================================================================
 * QuickJS calls the normalizer/loader synchronously.  Module sources come
 * from, in order:
 *   1. neko_js_register_module_source() (renderer prefetches the async
 *      module graph and registers each response)
 *   2. host->module_fetch()
 *   3. host->fetch_sync() (GET url)
 */
#include "neko_js_internal.h"

static char *neko_module_normalize(JSContext *ctx, const char *base_name,
                                   const char *module_name, void *opaque)
{
    neko_js_t *js = (neko_js_t *)opaque;
    char *resolved = NULL;
    const char *p;
    if (!module_name)
        return NULL;
    /* absolute specifier? */
    for (p = module_name; *p; p++) {
        if (*p == ':') {
            if (p > module_name && p[1] == '/' && p[2] == '/') {
                resolved = neko_strdup(module_name);
                goto done;
            }
            break;
        }
        if (*p == '/' || *p == '?' || *p == '#')
            break;
    }
    if (module_name[0] == '/') {
        /* root-relative: keep origin of base */
        if (base_name) {
            char *origin = neko_url_origin_of(base_name);
            if (origin) {
                size_t n = strlen(origin) + strlen(module_name) + 1;
                resolved = (char *)malloc(n);
                if (resolved)
                    snprintf(resolved, n, "%s%s", origin, module_name);
                free(origin);
                goto done;
            }
        }
    }
    if (base_name && (module_name[0] == '.' || module_name[0] == '/' ||
                      strchr(module_name, ':') != NULL || 1)) {
        resolved = neko_url_resolve(js, base_name, module_name);
    }
done:
    if (!resolved)
        resolved = neko_strdup(module_name);
    if (getenv("NEKO_DEBUG_MODULE")) fprintf(stderr, "[module] normalize base=%s in=%s out=%s\n", base_name ? base_name : "(null)", module_name ? module_name : "(null)", resolved ? resolved : "(null)");
    if (getenv("NEKO_DEBUG_MODULE") && JS_HasException(ctx)) {
        JSValue exc = JS_GetException(ctx);
        const char *es = JS_ToCString(ctx, exc);
        JSValue st = JS_GetPropertyStr(ctx, exc, "stack");
        const char *ss = JS_ToCString(ctx, st);
        fprintf(stderr, "[module] PENDING EXCEPTION during normalize: %s\nSTACK: %s\n", es ? es : "?", ss ? ss : "?");
        if (es) JS_FreeCString(ctx, es);
        if (ss) JS_FreeCString(ctx, ss);
        JS_FreeValue(ctx, st);
        JS_Throw(ctx, exc);
    }
    {
        char *ret = js_strdup(ctx, resolved ? resolved : module_name);
        free(resolved);
        return ret;
    }
}

char *neko_module_fetch_source(neko_js_t *js, const char *url, size_t *out_len)
{
    neko_module_source_t *m;
    if (out_len)
        *out_len = 0;
    if (!js || !url)
        return NULL;
    for (m = js->module_sources; m; m = m->next) {
        if (strcmp(m->url, url) == 0) {
            char *copy = neko_strndup(m->source, m->len);
            if (out_len)
                *out_len = m->len;
            return copy;
        }
    }
    if (js->host.module_fetch) {
        char *src = js->host.module_fetch(js->host.user, url, out_len);
        if (src && out_len && *out_len == 0)
            *out_len = strlen(src);
        if (src)
            return src;
    }
    if (js->host.fetch_sync) {
        neko_js_http_request_t req;
        neko_js_http_response_t res;
        memset(&req, 0, sizeof(req));
        memset(&res, 0, sizeof(res));
        req.method = "GET";
        req.url = url;
        req.credentials = "same-origin";
        req.request_id = js->next_request_id++;
        if (js->host.fetch_sync(js->host.user, &req, &res) == 0 &&
            !res.error && res.status >= 200 && res.status < 300 && res.body) {
            char *copy = neko_strndup(res.body, res.body_len);
            if (out_len)
                *out_len = res.body_len;
            if (js->host.fetch_free)
                js->host.fetch_free(js->host.user, res.free_handle);
            return copy;
        }
        if (js->host.fetch_free)
            js->host.fetch_free(js->host.user, res.free_handle);
    }
    return NULL;
}

int neko_module_register_source(neko_js_t *js, const char *url,
                                const char *source, size_t len)
{
    neko_module_source_t *m;
    if (!js || !url || (!source && len))
        return -1;
    m = (neko_module_source_t *)calloc(1, sizeof(*m));
    if (!m)
        return -1;
    m->url = neko_strdup(url);
    m->source = neko_strndup(source ? source : "", len);
    m->len = len;
    if (!m->url || !m->source) {
        free(m->url);
        free(m->source);
        free(m);
        return -1;
    }
    /* replace an existing entry with the same URL */
    {
        neko_module_source_t **pp = &js->module_sources;
        while (*pp) {
            if (strcmp((*pp)->url, url) == 0) {
                neko_module_source_t *old = *pp;
                m->next = old->next;
                *pp = m;
                free(old->url);
                free(old->source);
                free(old);
                return 0;
            }
            pp = &(*pp)->next;
        }
    }
    m->next = js->module_sources;
    js->module_sources = m;
    return 0;
}

static JSModuleDef *neko_module_loader(JSContext *ctx, const char *module_name,
                                       void *opaque)
{
    neko_js_t *js = (neko_js_t *)opaque;
    size_t len = 0;
    char *src;
    JSValue func_val;
    JSModuleDef *m;
    JSValue meta;

    src = neko_module_fetch_source(js, module_name, &len);
    if (getenv("NEKO_DEBUG_MODULE")) fprintf(stderr, "[module] load %s -> %s (%zu bytes)\n", module_name, src ? "found" : "missing", len);
    if (!src) {
        JS_ThrowReferenceError(ctx, "Could not load module '%s'", module_name);
        return NULL;
    }
    func_val = JS_Eval(ctx, src, len, module_name,
                       JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    free(src);
    if (JS_IsException(func_val))
        return NULL;
    m = (JSModuleDef *)JS_VALUE_GET_PTR(func_val);
    meta = getenv("NEKO_NO_META") ? JS_UNDEFINED : JS_GetImportMeta(ctx, m);
    if (!JS_IsException(meta) && !JS_IsUndefined(meta)) {
        JS_DefinePropertyValueStr(ctx, meta, "url", JS_NewString(ctx, module_name),
                                  JS_PROP_C_W_E);
        JS_FreeValue(ctx, meta);
    } else if (!JS_IsUndefined(meta)) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
    }
    JS_FreeValue(ctx, func_val);
    return m;
}

void neko_module_init(neko_js_t *js)
{
    JS_SetModuleLoaderFunc(js->rt, neko_module_normalize, neko_module_loader, js);
}

void neko_module_free(neko_js_t *js)
{
    neko_module_source_t *m = js ? js->module_sources : NULL;
    while (m) {
        neko_module_source_t *next = m->next;
        free(m->url);
        free(m->source);
        free(m);
        m = next;
    }
    if (js)
        js->module_sources = NULL;
}

int neko_module_eval_entry(neko_js_t *js, const char *source, size_t len,
                           const char *url)
{
    return neko_eval_source(js, source, len, url, 1, 0, NULL);
}

int neko_module_load_entry(neko_js_t *js, const char *url)
{
    size_t len = 0;
    char *src;
    int r;
    if (!js || !url)
        return -1;
    src = neko_module_fetch_source(js, url, &len);
    if (!src) {
        neko_set_error(js, "Failed to load module '%s'", url);
        return -1;
    }
    r = neko_eval_source(js, src, len, url, 1, 0, NULL);
    free(src);
    return r;
}

int neko_js_register_module_source(neko_js_t *js, const char *url,
                                   const char *source, size_t len)
{
    return neko_module_register_source(js, url, source, len);
}

int neko_js_load_module(neko_js_t *js, const char *url)
{
    return neko_module_load_entry(js, url);
}
