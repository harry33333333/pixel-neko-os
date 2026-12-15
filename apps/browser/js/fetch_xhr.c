/* ==========================================================================
 * Neko Browse v3 - fetch()/Headers/Request/Response/AbortController and
 * XMLHttpRequest.  Network I/O always goes through neko_js_host_t:
 *   fetch_start() ... neko_js_fetch_complete() (async, settled from a task)
 *   fetch_sync()  ... fallback for hosts without async transport / sync XHR
 * ==========================================================================
 */
#include "neko_js_internal.h"

/* ------------------------------------------------------------------------- */
/* headers                                                                   */
/* ------------------------------------------------------------------------- */

int neko_headers_add(neko_headers_t *h, const char *name, const char *value)
{
    char *lname;
    size_t i, nlen;
    if (!h || !name || !*name)
        return -1;
    nlen = strlen(name);
    lname = (char *)malloc(nlen + 1);
    if (!lname)
        return -1;
    for (i = 0; i < nlen; i++) {
        unsigned char c = (unsigned char)name[i];
        lname[i] = (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    }
    lname[nlen] = 0;
    if (h->count >= h->cap) {
        size_t cap = h->cap ? h->cap * 2 : 8;
        char **nn = (char **)realloc(h->names, cap * sizeof(*nn));
        char **nv = (char **)realloc(h->values, cap * sizeof(*nv));
        if (!nn || !nv) {
            free(nn); free(nv); free(lname);
            return -1;
        }
        h->names = nn;
        h->values = nv;
        h->cap = cap;
    }
    h->names[h->count] = lname;
    h->values[h->count] = neko_strdup(value ? value : "");
    if (!h->values[h->count]) {
        free(lname);
        return -1;
    }
    h->count++;
    return 0;
}

void neko_headers_free(neko_headers_t *h)
{
    size_t i;
    if (!h)
        return;
    for (i = 0; i < h->count; i++) {
        free(h->names[i]);
        free(h->values[i]);
    }
    free(h->names);
    free(h->values);
    memset(h, 0, sizeof(*h));
}

static void neko_headers_copy(neko_headers_t *dst, const neko_headers_t *src)
{
    size_t i;
    memset(dst, 0, sizeof(*dst));
    for (i = 0; i < src->count; i++)
        neko_headers_add(dst, src->names[i], src->values[i]);
}

const char *neko_headers_get(const neko_headers_t *h, const char *name)
{
    size_t i, nlen = strlen(name);
    for (i = 0; i < h->count; i++) {
        if (strlen(h->names[i]) == nlen && neko_strncasecmp(h->names[i], name, nlen) == 0)
            return h->values[i];
    }
    return NULL;
}

static void neko_headers_remove(neko_headers_t *h, const char *name)
{
    size_t i = 0, nlen = strlen(name);
    while (i < h->count) {
        if (strlen(h->names[i]) == nlen && neko_strncasecmp(h->names[i], name, nlen) == 0) {
            free(h->names[i]);
            free(h->values[i]);
            memmove(&h->names[i], &h->names[i + 1], (h->count - i - 1) * sizeof(char *));
            memmove(&h->values[i], &h->values[i + 1], (h->count - i - 1) * sizeof(char *));
            h->count--;
        } else {
            i++;
        }
    }
}

static void neko_headers_set(neko_headers_t *h, const char *name, const char *value)
{
    neko_headers_remove(h, name);
    neko_headers_add(h, name, value);
}

char *neko_headers_serialize(const neko_headers_t *h)
{
    size_t cap = 32, len = 0, i;
    char *out = (char *)malloc(cap);
    if (!out)
        return NULL;
    out[0] = 0;
    for (i = 0; i < h->count; i++) {
        size_t need = strlen(h->names[i]) + strlen(h->values[i]) + 4;
        if (len + need + 1 > cap) {
            char *p;
            while (cap < len + need + 1) cap *= 2;
            p = (char *)realloc(out, cap);
            if (!p) { free(out); return NULL; }
            out = p;
        }
        memcpy(out + len, h->names[i], strlen(h->names[i])); len += strlen(h->names[i]);
        memcpy(out + len, ": ", 2); len += 2;
        memcpy(out + len, h->values[i], strlen(h->values[i])); len += strlen(h->values[i]);
        memcpy(out + len, "\r\n", 2); len += 2;
        out[len] = 0;
    }
    return out;
}

neko_headers_t *neko_headers_of(neko_js_t *js, JSValueConst v, int iface)
{
    void *op = neko_get_opaque(js, v, NULL);
    if (!op)
        return NULL;
    if (iface == NEKO_IF_Headers)
        return (neko_headers_t *)op;
    if (iface == NEKO_IF_Request)
        return &((neko_request_t *)op)->headers;
    if (iface == NEKO_IF_Response)
        return &((neko_response_t *)op)->headers;
    return NULL;
}

static int neko_headers_init_from(neko_js_t *js, neko_headers_t *h, JSValueConst init)
{
    JSContext *ctx = js->ctx;
    int iface = -1;
    void *op;
    if (neko_is_nullish(init))
        return 0;
    op = neko_get_opaque(js, init, &iface);
    if (op && iface == NEKO_IF_Headers) {
        neko_headers_copy(h, (neko_headers_t *)op);
        return 0;
    }
    if (JS_IsArray(init)) {
        JSValue lv = JS_GetPropertyStr(ctx, init, "length");
        int32_t len = 0, i;
        JS_ToInt32(ctx, &len, lv);
        JS_FreeValue(ctx, lv);
        for (i = 0; i < len; i++) {
            JSValue pair = JS_GetPropertyUint32(ctx, init, (uint32_t)i);
            JSValue k, v;
            char *ks = NULL, *vs = NULL;
            if (!JS_IsArray(pair)) {
                JS_FreeValue(ctx, pair);
                return -1;
            }
            k = JS_GetPropertyUint32(ctx, pair, 0);
            v = JS_GetPropertyUint32(ctx, pair, 1);
            ks = neko_value_to_utf8(ctx, k, NULL);
            vs = neko_value_to_utf8(ctx, v, NULL);
            JS_FreeValue(ctx, k);
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, pair);
            if (!ks || !vs) { free(ks); free(vs); return -1; }
            neko_headers_add(h, ks, vs);
            free(ks); free(vs);
        }
        return 0;
    }
    if (JS_IsObject(init)) {
        JSPropertyEnum *props = NULL;
        uint32_t nprops = 0, i;
        if (JS_GetOwnPropertyNames(ctx, &props, &nprops, init,
                                   JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
            return -1;
        for (i = 0; i < nprops; i++) {
            const char *key = JS_AtomToCString(ctx, props[i].atom);
            JSValue val = JS_GetProperty(ctx, init, props[i].atom);
            char *vs = neko_value_to_utf8(ctx, val, NULL);
            JS_FreeValue(ctx, val);
            if (key && vs) {
                neko_headers_add(h, key, vs);
            }
            if (key) JS_FreeCString(ctx, key);
            free(vs);
        }
        JS_FreePropertyEnum(ctx, props, nprops);
        return 0;
    }
    return -1;
}

/* ------------------------------------------------------------------------- */
/* pending requests / completion tasks                                       */
/* ------------------------------------------------------------------------- */

static JSValue neko_promise_resolve_value(JSContext *ctx, JSValueConst value)
{
    JSValue funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, funcs);
    JSValue r;
    if (JS_IsException(promise))
        return promise;
    r = JS_Call(ctx, funcs[0], JS_UNDEFINED, 1, &value);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, promise);
        JS_FreeValue(ctx, funcs[0]);
        JS_FreeValue(ctx, funcs[1]);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

static JSValue neko_promise_reject_with(JSContext *ctx, JSValueConst reason)
{
    JSValue funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, funcs);
    JSValue r;
    if (JS_IsException(promise))
        return promise;
    r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, &reason);
    if (!JS_IsException(r))
        JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

static neko_pending_fetch_t *neko_pending_find(neko_js_t *js, int request_id)
{
    neko_pending_fetch_t *p;
    for (p = js->pending_fetches; p; p = p->next)
        if (p->request_id == request_id)
            return p;
    return NULL;
}

static neko_pending_fetch_t *neko_pending_add(neko_js_t *js, int request_id, int kind)
{
    neko_pending_fetch_t *p = (neko_pending_fetch_t *)calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    p->request_id = request_id;
    p->kind = kind;
    p->resolve_idx = -1;
    p->reject_idx = -1;
    p->xhr_obj_idx = -1;
    p->signal_obj_idx = -1;
    p->next = js->pending_fetches;
    js->pending_fetches = p;
    js->pending_fetch_count++;
    return p;
}

static void neko_pending_unlink(neko_js_t *js, neko_pending_fetch_t *p)
{
    neko_pending_fetch_t **pp = &js->pending_fetches;
    while (*pp && *pp != p)
        pp = &(*pp)->next;
    if (!*pp)
        return;
    *pp = p->next;
    js->pending_fetch_count--;
    if (p->resolve_idx >= 0) neko_unhold(js, "fetches", p->resolve_idx);
    if (p->reject_idx >= 0) neko_unhold(js, "fetches", p->reject_idx);
    if (p->xhr_obj_idx >= 0) neko_unhold(js, "fetches", p->xhr_obj_idx);
    if (p->signal_obj_idx >= 0) neko_unhold(js, "misc", p->signal_obj_idx);
    free(p);
}

static neko_fetch_done_t *neko_done_copy(const neko_js_http_response_t *res)
{
    neko_fetch_done_t *d = (neko_fetch_done_t *)calloc(1, sizeof(*d));
    size_t i;
    if (!d)
        return NULL;
    d->request_id = res->request_id;
    d->status = res->status;
    if (res->status_text)
        d->status_text = neko_strdup(res->status_text);
    if (res->url)
        d->url = neko_strdup(res->url);
    if (res->error)
        d->error = neko_strdup(res->error);
    if (res->header_count && res->headers) {
        d->header_names = (char **)calloc(res->header_count, sizeof(char *));
        d->header_values = (char **)calloc(res->header_count, sizeof(char *));
        if (d->header_names && d->header_values) {
            for (i = 0; i < res->header_count; i++) {
                if (!res->headers[i].name)
                    continue;
                d->header_names[d->header_count] = neko_strdup(res->headers[i].name);
                d->header_values[d->header_count] = neko_strdup(res->headers[i].value ? res->headers[i].value : "");
                d->header_count++;
            }
        }
    }
    if (res->body && res->body_len) {
        d->body = (char *)malloc(res->body_len + 1);
        if (d->body) {
            memcpy(d->body, res->body, res->body_len);
            d->body[res->body_len] = 0;
            d->body_len = res->body_len;
        }
    }
    return d;
}

static void neko_done_free(neko_fetch_done_t *d)
{
    size_t i;
    if (!d)
        return;
    free(d->status_text);
    free(d->url);
    free(d->error);
    for (i = 0; i < d->header_count; i++) {
        free(d->header_names[i]);
        free(d->header_values[i]);
    }
    free(d->header_names);
    free(d->header_values);
    free(d->body);
    free(d);
}

/* forward decls */
static void neko_xhr_apply_done(neko_js_t *js, JSValueConst xhr_obj, neko_xhr_t *x, neko_fetch_done_t *d);
static void neko_xhr_event(neko_js_t *js, JSValueConst xhr_obj, const char *type);
static void neko_xhr_reset_for_reuse(neko_xhr_t *x);

static void neko_fetch_settle_inline(neko_js_t *js, neko_pending_fetch_t *p, neko_fetch_done_t *d)
{
    JSContext *ctx = js->ctx;
    if (p->kind == 0) {
        JSValue result;
        JSValue r;
        if (d->error) {
        const char *name = (strstr(d->error, "Abort") || strstr(d->error, "aborted")) ? "AbortError" : "TypeError";
            result = neko_make_error(js, name, d->error);
            if (p->reject_idx >= 0) {
                JSValue fn = neko_held(js, "fetches", p->reject_idx);
                if (JS_IsFunction(ctx, fn)) {
                    r = JS_Call(ctx, fn, JS_UNDEFINED, 1, &result);
                    if (!JS_IsException(r)) JS_FreeValue(ctx, r);
                    else { JSValue e = JS_GetException(ctx); JS_FreeValue(ctx, e); }
                }
                JS_FreeValue(ctx, fn);
            }
        } else {
            neko_response_t *resp = NULL;
            JSValue resp_obj = neko_new_wrapper(js, NEKO_IF_Response, sizeof(neko_response_t),
                                                (void **)&resp);
            if (JS_IsException(resp_obj)) {
                result = JS_GetException(ctx);
                if (p->reject_idx >= 0) {
                    JSValue fn = neko_held(js, "fetches", p->reject_idx);
                    if (JS_IsFunction(ctx, fn)) {
                        r = JS_Call(ctx, fn, JS_UNDEFINED, 1, &result);
                        if (!JS_IsException(r)) JS_FreeValue(ctx, r);
                    }
                    JS_FreeValue(ctx, fn);
                }
                JS_FreeValue(ctx, result);
                return;
            }
            resp->status = d->status;
            resp->status_text = neko_strdup(d->status_text ? d->status_text : "");
            resp->url = neko_strdup(d->url ? d->url : "");
            resp->type = neko_strdup("basic");
            resp->redirected = 0;
            resp->body = d->body ? (char *)malloc(d->body_len + 1) : neko_strdup("");
            if (resp->body && d->body) {
                memcpy(resp->body, d->body, d->body_len);
                resp->body[d->body_len] = 0;
            }
            resp->body_len = d->body_len;
            resp->body_held = -1;
            {
                size_t i;
                for (i = 0; i < d->header_count; i++)
                    neko_headers_add(&resp->headers, d->header_names[i], d->header_values[i]);
            }
            if (p->resolve_idx >= 0) {
                JSValue fn = neko_held(js, "fetches", p->resolve_idx);
                if (JS_IsFunction(ctx, fn)) {
                    r = JS_Call(ctx, fn, JS_UNDEFINED, 1, &resp_obj);
                    if (!JS_IsException(r)) JS_FreeValue(ctx, r);
                    else { JSValue e = JS_GetException(ctx); JS_FreeValue(ctx, e); }
                }
                JS_FreeValue(ctx, fn);
            }
            JS_FreeValue(ctx, resp_obj);
        }
        JS_FreeValue(ctx, result);
    } else if (p->kind == 1) {
        if (p->xhr_obj_idx >= 0 && p->xhr) {
            JSValue obj = neko_held(js, "fetches", p->xhr_obj_idx);
            if (JS_IsObject(obj))
                neko_xhr_apply_done(js, obj, (neko_xhr_t *)p->xhr, d);
            JS_FreeValue(ctx, obj);
        }
    }
}

static void neko_fetch_done_task_run(neko_js_t *js, void *opaque)
{
    neko_fetch_done_t *d = (neko_fetch_done_t *)opaque;
    neko_pending_fetch_t *p = neko_pending_find(js, d->request_id);
    if (p) {
        neko_fetch_settle_inline(js, p, d);
        neko_pending_unlink(js, p);
    }
    neko_run_jobs(js);
}

static void neko_fetch_done_task_free(void *opaque)
{
    neko_done_free((neko_fetch_done_t *)opaque);
}

void neko_js_fetch_complete(neko_js_t *js, const neko_js_http_response_t *res)
{
    neko_fetch_done_t *d;
    void *handle;
    if (!js || !res)
        return;
    handle = res->free_handle;
    d = neko_done_copy(res);
    if (js->host.fetch_free && handle)
        js->host.fetch_free(js->host.user, handle);
    if (!d)
        return;
    if (neko_task_post(js, neko_fetch_done_task_run, neko_fetch_done_task_free, d, "fetch") < 0)
        neko_done_free(d);
}

void neko_js_fetch_fail(neko_js_t *js, int request_id, const char *error)
{
    neko_js_http_response_t res;
    if (!js)
        return;
    memset(&res, 0, sizeof(res));
    res.request_id = request_id;
    res.error = error ? error : "Network error";
    neko_js_fetch_complete(js, &res);
}

/* transfer a completed response into a pending entry synchronously (used by
 * sync XHR, no task posting) */
static void neko_fetch_settle_now(neko_js_t *js, neko_pending_fetch_t *p, neko_fetch_done_t *d)
{
    neko_fetch_settle_inline(js, p, d);
    neko_pending_unlink(js, p);
}

void neko_fetch_abort_signal(neko_js_t *js, void *signal)
{
    neko_pending_fetch_t *p = js->pending_fetches;
    while (p) {
        neko_pending_fetch_t *next = p->next;
        if (p->signal == (neko_abort_signal_t *)signal) {
            neko_fetch_done_t d;
            memset(&d, 0, sizeof(d));
            d.request_id = p->request_id;
            d.error = "The operation was aborted.";
            if (js->host.fetch_abort)
                js->host.fetch_abort(js->host.user, p->request_id);
            neko_fetch_settle_now(js, p, &d);
        }
        p = next;
    }
}

void neko_pending_fetch_remove(neko_js_t *js, int request_id)
{
    neko_pending_fetch_t *p = neko_pending_find(js, request_id);
    if (p)
        neko_pending_unlink(js, p);
}

void neko_fetch_init(neko_js_t *js)
{
    js->pending_fetches = NULL;
    js->pending_fetch_count = 0;
}

void neko_fetch_clear(neko_js_t *js)
{
    neko_pending_fetch_t *p;
    if (!js)
        return;
    p = js->pending_fetches;
    while (p) {
        neko_pending_fetch_t *next = p->next;
        if (js->host.fetch_abort)
            js->host.fetch_abort(js->host.user, p->request_id);
        neko_pending_unlink(js, p);
        p = next;
    }
    js->pending_fetches = NULL;
    js->pending_fetch_count = 0;
}

void neko_fetch_free_all(neko_js_t *js)
{
    neko_fetch_clear(js);
}

/* ------------------------------------------------------------------------- */
/* fetch transport                                                           */
/* ------------------------------------------------------------------------- */

static int neko_transport_start(neko_js_t *js, neko_js_http_request_t *req)
{
    if (js->host.fetch_start) {
        if (js->host.fetch_start(js->host.user, req) != 0) {
            neko_js_fetch_fail(js, req->request_id, "Network request failed to start");
            return -1;
        }
        return 0;
    }
    if (js->host.fetch_sync) {
        neko_js_http_response_t res;
        int r;
        memset(&res, 0, sizeof(res));
        r = js->host.fetch_sync(js->host.user, req, &res);
        if (r != 0) {
            if (js->host.fetch_free && res.free_handle)
                js->host.fetch_free(js->host.user, res.free_handle);
            neko_js_fetch_fail(js, req->request_id, "Network request failed");
            return -1;
        }
        if (res.request_id == 0)
            res.request_id = req->request_id;
        neko_js_fetch_complete(js, &res);
        return 0;
    }
    neko_js_fetch_fail(js, req->request_id, "No network transport configured");
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Request / Response construction                                           */
/* ------------------------------------------------------------------------- */

static void neko_request_free_fields(neko_request_t *r)
{
    free(r->method);
    free(r->url);
    neko_headers_free(&r->headers);
    free(r->body);
    free(r->credentials);
    free(r->mode);
    free(r->cache);
    free(r->redirect);
    free(r->referrer);
    free(r->destination);
    memset(r, 0, sizeof(*r));
    r->signal_hold = -1;
}

static int neko_request_fill(neko_js_t *js, neko_request_t *r, JSValueConst input, JSValueConst init)
{
    JSContext *ctx = js->ctx;
    int iface = -1;
    void *op;
    memset(r, 0, sizeof(*r));
    r->signal_hold = -1;
    if (JS_IsObject(input)) {
        op = neko_get_opaque(js, input, &iface);
        if (op && iface == NEKO_IF_Request) {
            neko_request_t *src = (neko_request_t *)op;
            r->method = neko_strdup(src->method ? src->method : "GET");
            r->url = neko_strdup(src->url ? src->url : "");
            neko_headers_copy(&r->headers, &src->headers);
            if (src->body) {
                r->body = (char *)malloc(src->body_len + 1);
                if (r->body) { memcpy(r->body, src->body, src->body_len); r->body[src->body_len] = 0; r->body_len = src->body_len; }
            }
            r->credentials = neko_strdup(src->credentials ? src->credentials : "same-origin");
            r->mode = neko_strdup(src->mode ? src->mode : "cors");
            r->cache = neko_strdup(src->cache ? src->cache : "default");
            r->redirect = neko_strdup(src->redirect ? src->redirect : "follow");
            r->referrer = neko_strdup(src->referrer ? src->referrer : "about:client");
            r->destination = neko_strdup("");
            r->keepalive = src->keepalive;
            if (src->signal_hold >= 0) {
                JSValue sig = neko_held(js, "misc", src->signal_hold);
                r->signal_hold = neko_hold(js, "misc", sig);
                JS_FreeValue(ctx, sig);
            }
        } else {
            char *u = neko_value_to_utf8(ctx, input, NULL);
            r->method = neko_strdup("GET");
            r->url = u ? neko_url_resolve(js, js->url, u) : neko_strdup("about:blank");
            free(u);
            r->credentials = neko_strdup("same-origin");
            r->mode = neko_strdup("cors");
            r->cache = neko_strdup("default");
            r->redirect = neko_strdup("follow");
            r->referrer = neko_strdup("about:client");
            r->destination = neko_strdup("");
        }
    } else {
        char *u = neko_value_to_utf8(ctx, input, NULL);
        r->method = neko_strdup("GET");
        r->url = u ? neko_url_resolve(js, js->url, u) : neko_strdup("about:blank");
        free(u);
        r->credentials = neko_strdup("same-origin");
        r->mode = neko_strdup("cors");
        r->cache = neko_strdup("default");
        r->redirect = neko_strdup("follow");
        r->referrer = neko_strdup("about:client");
        r->destination = neko_strdup("");
    }
    if (!r->method || !r->url)
        return -1;
    if (JS_IsObject(init)) {
        JSValue v;
        v = JS_GetPropertyStr(ctx, init, "method");
        if (!JS_IsException(v) && !JS_IsUndefined(v)) {
            char *m = neko_value_to_utf8(ctx, v, NULL);
            if (m) {
                size_t i;
                for (i = 0; m[i]; i++)
                    if (m[i] >= 'a' && m[i] <= 'z') m[i] = (char)(m[i] - 'a' + 'A');
                free(r->method);
                r->method = m;
            }
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, init, "headers");
        if (!JS_IsException(v) && !JS_IsUndefined(v) && !JS_IsNull(v)) {
            neko_headers_free(&r->headers);
            if (neko_headers_init_from(js, &r->headers, v) < 0) {
                JS_FreeValue(ctx, v);
                return -1;
            }
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, init, "body");
        if (!JS_IsException(v) && !JS_IsUndefined(v) && !JS_IsNull(v)) {
            size_t blen = 0;
            char *b = neko_value_to_utf8(ctx, v, &blen);
            if (b) {
                free(r->body);
                r->body = b;
                r->body_len = blen;
            }
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, init, "credentials");
        if (!JS_IsException(v) && !JS_IsUndefined(v)) {
            char *s = neko_value_to_utf8(ctx, v, NULL);
            if (s) { free(r->credentials); r->credentials = s; }
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, init, "mode");
        if (!JS_IsException(v) && !JS_IsUndefined(v)) {
            char *s = neko_value_to_utf8(ctx, v, NULL);
            if (s) { free(r->mode); r->mode = s; }
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, init, "cache");
        if (!JS_IsException(v) && !JS_IsUndefined(v)) {
            char *s = neko_value_to_utf8(ctx, v, NULL);
            if (s) { free(r->cache); r->cache = s; }
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, init, "redirect");
        if (!JS_IsException(v) && !JS_IsUndefined(v)) {
            char *s = neko_value_to_utf8(ctx, v, NULL);
            if (s) { free(r->redirect); r->redirect = s; }
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, init, "referrer");
        if (!JS_IsException(v) && !JS_IsUndefined(v)) {
            char *s = neko_value_to_utf8(ctx, v, NULL);
            if (s) { free(r->referrer); r->referrer = s; }
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, init, "keepalive");
        if (!JS_IsException(v) && !JS_IsUndefined(v))
            r->keepalive = JS_ToBool(ctx, v) > 0;
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, init, "signal");
        if (!JS_IsException(v) && !JS_IsUndefined(v) && !JS_IsNull(v)) {
            int si = -1;
            void *sop = neko_get_opaque(js, v, &si);
            if (sop && si == NEKO_IF_AbortSignal) {
                if (r->signal_hold >= 0) neko_unhold(js, "misc", r->signal_hold);
                r->signal_hold = neko_hold(js, "misc", v);
            }
        }
        JS_FreeValue(ctx, v);
    }
    return 0;
}

JSValue neko_fetch_window_call(neko_js_t *js, int argc, JSValueConst *argv)
{
    JSContext *ctx = js->ctx;
    neko_request_t req;
    JSValue funcs[2], promise;
    neko_pending_fetch_t *p;
    neko_js_http_request_t hreq;
    neko_js_http_header_t *hdrs = NULL;
    size_t i;
    int request_id;
    const char *err = NULL;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "fetch: 1 argument required");
    if (neko_request_fill(js, &req, argv[0], argc > 1 ? argv[1] : JS_UNDEFINED) < 0) {
        neko_request_free_fields(&req);
        return JS_ThrowTypeError(ctx, "Failed to construct Request");
    }
    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        neko_request_free_fields(&req);
        return promise;
    }
    /* Already-aborted signal: immediately reject. */
    if (req.signal_hold >= 0) {
        JSValue sig = neko_held(js, "misc", req.signal_hold);
        int si = -1;
        void *sop = neko_get_opaque(js, sig, &si);
        if (sop && si == NEKO_IF_AbortSignal && ((neko_abort_signal_t *)sop)->aborted) {
            JSValue reason = ((neko_abort_signal_t *)sop)->reason_hold >= 0 ?
                neko_held(js, "misc", ((neko_abort_signal_t *)sop)->reason_hold) : JS_UNDEFINED;
            JSValue r;
            if (JS_IsUndefined(reason)) {
                JS_FreeValue(ctx, reason);
                reason = neko_make_error(js, "AbortError", "The operation was aborted.");
            }
            r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, &reason);
            if (!JS_IsException(r)) JS_FreeValue(ctx, r);
            JS_FreeValue(ctx, reason);
            JS_FreeValue(ctx, sig);
            JS_FreeValue(ctx, funcs[0]);
            JS_FreeValue(ctx, funcs[1]);
            neko_request_free_fields(&req);
            return promise;
        }
        JS_FreeValue(ctx, sig);
    }
    request_id = js->next_request_id++;
    p = neko_pending_add(js, request_id, 0);
    if (!p) {
        JS_FreeValue(ctx, funcs[0]);
        JS_FreeValue(ctx, funcs[1]);
        neko_request_free_fields(&req);
        return JS_ThrowInternalError(ctx, "out of memory");
    }
    p->resolve_idx = neko_hold(js, "fetches", funcs[0]);
    p->reject_idx = neko_hold(js, "fetches", funcs[1]);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    if (req.signal_hold >= 0) {
        JSValue sig = neko_held(js, "misc", req.signal_hold);
        int si = -1;
        void *sop = neko_get_opaque(js, sig, &si);
        if (sop && si == NEKO_IF_AbortSignal) {
            p->signal = (neko_abort_signal_t *)sop;
            p->signal_obj_idx = req.signal_hold;
            req.signal_hold = -1; /* ownership moved to pending entry */
        }
        JS_FreeValue(ctx, sig);
    }
    if (req.headers.count) {
        hdrs = (neko_js_http_header_t *)calloc(req.headers.count, sizeof(*hdrs));
        for (i = 0; hdrs && i < req.headers.count; i++) {
            hdrs[i].name = req.headers.names[i];
            hdrs[i].value = req.headers.values[i];
        }
    }
    memset(&hreq, 0, sizeof(hreq));
    hreq.request_id = request_id;
    hreq.method = req.method;
    hreq.url = req.url;
    hreq.headers = hdrs;
    hreq.header_count = req.headers.count;
    hreq.body = req.body;
    hreq.body_len = req.body_len;
    hreq.credentials = req.credentials;
    js->stats.fetch_count++;
    if (neko_transport_start(js, &hreq) < 0)
        err = "transport";
    (void)err;
    free(hdrs);
    neko_request_free_fields(&req);
    return promise;
}

static JSValue neko_headers_wrap_new(neko_js_t *js, JSValueConst new_target, JSValueConst init, int iface)
{
    JSContext *ctx = js->ctx;
    neko_headers_t *h = NULL;
    JSValue obj;
    obj = neko_new_wrapper_proto(js, new_target, iface == NEKO_IF_Headers ? NEKO_IF_Headers : iface,
                                 sizeof(neko_headers_t), (void **)&h);
    if (JS_IsException(obj))
        return obj;
    memset(h, 0, sizeof(*h));
    if (iface == NEKO_IF_Headers) {
        if (neko_headers_init_from(js, h, init) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_ThrowTypeError(ctx, "Failed to construct 'Headers': invalid initializer");
        }
    }
    return obj;
}

static JSValue neko_headers_obj_from_copy(neko_js_t *js, const neko_headers_t *src)
{
    JSContext *ctx = js->ctx;
    neko_headers_t *h = NULL;
    JSValue obj = neko_new_wrapper(js, NEKO_IF_Headers, sizeof(neko_headers_t), (void **)&h);
    if (JS_IsException(obj))
        return obj;
    memset(h, 0, sizeof(*h));
    neko_headers_copy(h, src);
    return obj;
}

/* Construct Headers/Request/Response/AbortController/XMLHttpRequest */
static JSValue neko_abort_signal_new(neko_js_t *js, JSValueConst new_target);
static JSValue neko_abort_controller_new(neko_js_t *js, JSValueConst new_target);

static JSValue neko_request_build(neko_js_t *js, JSValueConst new_target, JSValueConst input, JSValueConst init)
{
    neko_request_t *r = NULL;
    JSValue obj = neko_new_wrapper_proto(js, new_target, NEKO_IF_Request, sizeof(neko_request_t), (void **)&r);
    if (JS_IsException(obj))
        return obj;
    if (neko_request_fill(js, r, input, init) < 0) {
        JSValue exc = JS_GetException(js->ctx);
        JS_FreeValue(js->ctx, exc);
        JS_FreeValue(js->ctx, obj);
        return JS_ThrowTypeError(js->ctx, "Failed to construct 'Request'");
    }
    return obj;
}

static JSValue neko_response_build(neko_js_t *js, JSValueConst new_target, JSValueConst body, JSValueConst init)
{
    JSContext *ctx = js->ctx;
    neko_response_t *r = NULL;
    JSValue obj = neko_new_wrapper_proto(js, new_target, NEKO_IF_Response, sizeof(neko_response_t), (void **)&r);
    if (JS_IsException(obj))
        return obj;
    r->status = 200;
    r->status_text = neko_strdup("");
    r->url = neko_strdup("");
    r->type = neko_strdup("default");
    r->body_held = -1;
    if (!neko_is_nullish(body)) {
        if (JS_IsArrayBuffer(body) || JS_IsObject(body)) {
            size_t ab_size = 0;
            uint8_t *p = JS_IsArrayBuffer(body) ? JS_GetArrayBuffer(ctx, &ab_size, body) : NULL;
            if (p) {
                r->body = (char *)malloc(ab_size + 1);
                if (r->body) { memcpy(r->body, p, ab_size); r->body[ab_size] = 0; r->body_len = ab_size; }
            } else {
                r->body = neko_value_to_utf8(ctx, body, &r->body_len);
            }
        } else {
            r->body = neko_value_to_utf8(ctx, body, &r->body_len);
        }
    }
    if (JS_IsObject(init)) {
        JSValue v = JS_GetPropertyStr(ctx, init, "status");
        if (!JS_IsException(v) && !JS_IsUndefined(v)) {
            int32_t st = 200;
            JS_ToInt32(ctx, &st, v);
            r->status = st;
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, init, "statusText");
        if (!JS_IsException(v) && !JS_IsUndefined(v)) {
            char *s = neko_value_to_utf8(ctx, v, NULL);
            if (s) { free(r->status_text); r->status_text = s; }
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, init, "headers");
        if (!JS_IsException(v) && !JS_IsUndefined(v) && !JS_IsNull(v))
            neko_headers_init_from(js, &r->headers, v);
        JS_FreeValue(ctx, v);
    }
    if (!r->status_text) r->status_text = neko_strdup("");
    if (!r->url) r->url = neko_strdup("");
    if (!r->type) r->type = neko_strdup("default");
    return obj;
}

static JSValue neko_abort_signal_new(neko_js_t *js, JSValueConst new_target)
{
    neko_abort_signal_t *s = NULL;
    JSValue obj = neko_new_wrapper_proto(js, new_target, NEKO_IF_AbortSignal,
                                         sizeof(neko_abort_signal_t), (void **)&s);
    if (JS_IsException(obj))
        return obj;
    s->aborted = 0;
    s->reason_hold = -1;
    return obj;
}

static JSValue neko_abort_controller_new(neko_js_t *js, JSValueConst new_target)
{
    JSContext *ctx = js->ctx;
    neko_abort_controller_t *c = NULL;
    JSValue obj, sig_obj;
    obj = neko_new_wrapper_proto(js, new_target, NEKO_IF_AbortController,
                                 sizeof(neko_abort_controller_t), (void **)&c);
    if (JS_IsException(obj))
        return obj;
    sig_obj = neko_abort_signal_new(js, JS_UNDEFINED);
    if (JS_IsException(sig_obj)) {
        JS_FreeValue(ctx, obj);
        return sig_obj;
    }
    c->signal = (neko_abort_signal_t *)JS_GetOpaque(sig_obj, js->class_ids[NEKO_IF_AbortSignal]);
    c->signal_obj_hold = neko_hold(js, "misc", sig_obj);
    JS_FreeValue(ctx, sig_obj);
    return obj;
}

static JSValue neko_xhr_new(neko_js_t *js, JSValueConst new_target)
{
    neko_xhr_t *x = NULL;
    JSValue obj = neko_new_wrapper_proto(js, new_target, NEKO_IF_XMLHttpRequest,
                                         sizeof(neko_xhr_t), (void **)&x);
    if (JS_IsException(obj))
        return obj;
    x->js = js;
    x->ready_state = 0;
    x->status = 0;
    x->pending = 0;
    x->async = 1;
    x->response_type = neko_strdup("");
    x->response_text = neko_strdup("");
    x->status_text = neko_strdup("");
    x->response_url = neko_strdup("");
    return obj;
}

JSValue neko_fetch_construct2(neko_js_t *js, JSValueConst new_target, int iface,
                              int argc, JSValueConst *argv, JSValue *out)
{
    JSValue r = JS_UNDEFINED;
    if (out)
        *out = JS_UNDEFINED;
    switch (iface) {
    case NEKO_IF_Headers:
        r = neko_headers_wrap_new(js, new_target, argc > 0 ? argv[0] : JS_UNDEFINED, NEKO_IF_Headers);
        break;
    case NEKO_IF_Request:
        if (argc < 1)
            return JS_ThrowTypeError(js->ctx, "Failed to construct 'Request': 1 argument required");
        r = neko_request_build(js, new_target, argv[0], argc > 1 ? argv[1] : JS_UNDEFINED);
        break;
    case NEKO_IF_Response:
        r = neko_response_build(js, new_target, argc > 0 ? argv[0] : JS_NULL,
                                argc > 1 ? argv[1] : JS_UNDEFINED);
        break;
    case NEKO_IF_AbortController:
        r = neko_abort_controller_new(js, new_target);
        break;
    case NEKO_IF_XMLHttpRequest:
        r = neko_xhr_new(js, new_target);
        break;
    default:
        return JS_ThrowTypeError(js->ctx, "Illegal constructor");
    }
    if (out)
        *out = r;
    return r;
}

JSValue neko_fetch_construct(neko_js_t *js, JSValueConst new_target, int iface,
                             int argc, JSValueConst *argv, JSValue *out)
{
    return neko_fetch_construct2(js, new_target, iface, argc, argv, out);
}

/* ------------------------------------------------------------------------- */
/* finalizers                                                                */
/* ------------------------------------------------------------------------- */

int neko_fetch_finalize(neko_js_t *js, int iface, void *opaque)
{
    (void)js;
    if (!opaque)
        return 0;
    switch (iface) {
    case NEKO_IF_Headers:
        neko_headers_free((neko_headers_t *)opaque);
        free(opaque);
        break;
    case NEKO_IF_Request:
        neko_request_free_fields((neko_request_t *)opaque);
        free(opaque);
        break;
    case NEKO_IF_Response: {
        neko_response_t *r = (neko_response_t *)opaque;
        free(r->status_text);
        free(r->url);
        free(r->type);
        neko_headers_free(&r->headers);
        free(r->body);
        free(r);
        break;
    }
    case NEKO_IF_AbortSignal:
        free(opaque);
        break;
    case NEKO_IF_AbortController:
        free(opaque);
        break;
    case NEKO_IF_XMLHttpRequest: {
        neko_xhr_t *x = (neko_xhr_t *)opaque;
        size_t i;
        free(x->method);
        free(x->url);
        free(x->status_text);
        free(x->response_url);
        free(x->response_type);
        free(x->response_text);
        free(x->mime_override);
        for (i = 0; i < x->req_count; i++) { free(x->req_names[i]); free(x->req_values[i]); }
        free(x->req_names); free(x->req_values);
        for (i = 0; i < x->resp_count; i++) { free(x->resp_names[i]); free(x->resp_values[i]); }
        free(x->resp_names); free(x->resp_values);
        free(x->response_bytes);
        free(x);
        break;
    }
    default:
        break;
    }
    return 0;
}

void neko_fetch_mark(neko_js_t *js, int iface, void *opaque, JS_MarkFunc *mark_func)
{
    (void)js; (void)iface; (void)opaque; (void)mark_func;
}

/* ------------------------------------------------------------------------- */
/* XMLHttpRequest helpers                                                    */
/* ------------------------------------------------------------------------- */

static void neko_xhr_event(neko_js_t *js, JSValueConst xhr_obj, const char *type)
{
    JSContext *ctx = js->ctx;
    JSValue ev = neko_event_new(js, type, 0, 0);
    if (!JS_IsException(ev)) {
        neko_event_t *e = (neko_event_t *)neko_get_opaque(js, ev, NULL);
        int dp = 0;
        if (e) e->is_trusted = 1;
        (void)neko_event_dispatch(js, xhr_obj, NULL, ev, &dp);
        JS_FreeValue(ctx, ev);
    } else {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
    }
}

static void neko_xhr_clear_response(neko_xhr_t *x)
{
    size_t i;
    free(x->response_bytes);
    x->response_bytes = NULL;
    x->response_len = 0;
    x->has_response_bytes = 0;
    free(x->response_text);
    x->response_text = neko_strdup("");
    for (i = 0; i < x->resp_count; i++) { free(x->resp_names[i]); free(x->resp_values[i]); }
    free(x->resp_names); free(x->resp_values);
    x->resp_names = NULL; x->resp_values = NULL; x->resp_count = 0;
    free(x->status_text); x->status_text = neko_strdup("");
    free(x->response_url); x->response_url = neko_strdup("");
    x->status = 0;
}

static void neko_xhr_apply_done(neko_js_t *js, JSValueConst xhr_obj, neko_xhr_t *x, neko_fetch_done_t *d)
{
    JSContext *ctx = js->ctx;
    x->pending = 0;
    if (d->error) {
        x->status = 0;
        x->ready_state = 4;
        neko_xhr_event(js, xhr_obj, "readystatechange");
        neko_xhr_event(js, xhr_obj, "error");
        neko_xhr_event(js, xhr_obj, "loadend");
        return;
    }
    x->status = d->status;
    free(x->status_text); x->status_text = neko_strdup(d->status_text ? d->status_text : "");
    free(x->response_url); x->response_url = neko_strdup(d->url ? d->url : (x->url ? x->url : ""));
    {
        size_t i;
        for (i = 0; i < d->header_count; i++) {
            char **nn = (char **)realloc(x->resp_names, (x->resp_count + 1) * sizeof(char *));
            char **nv = (char **)realloc(x->resp_values, (x->resp_count + 1) * sizeof(char *));
            if (!nn || !nv) break;
            x->resp_names = nn; x->resp_values = nv;
            x->resp_names[x->resp_count] = neko_strdup(d->header_names[i]);
            x->resp_values[x->resp_count] = neko_strdup(d->header_values[i]);
            x->resp_count++;
        }
    }
    x->ready_state = 2;
    neko_xhr_event(js, xhr_obj, "readystatechange");
    x->ready_state = 3;
    neko_xhr_event(js, xhr_obj, "readystatechange");
    neko_xhr_event(js, xhr_obj, "progress");
    free(x->response_bytes);
    x->response_bytes = NULL;
    x->response_len = d->body_len;
    x->has_response_bytes = 1;
    if (d->body && d->body_len) {
        x->response_bytes = (uint8_t *)malloc(d->body_len + 1);
        if (x->response_bytes) {
            memcpy(x->response_bytes, d->body, d->body_len);
            x->response_bytes[d->body_len] = 0;
        }
    }
    free(x->response_text);
    x->response_text = d->body ? neko_strndup(d->body, d->body_len) : neko_strdup("");
    x->ready_state = 4;
    neko_xhr_event(js, xhr_obj, "readystatechange");
    neko_xhr_event(js, xhr_obj, "load");
    neko_xhr_event(js, xhr_obj, "loadend");
    (void)ctx;
}

static int neko_xhr_send_headers(neko_xhr_t *x, neko_js_http_request_t *req,
                                 neko_js_http_header_t **out_hdrs, size_t *out_count)
{
    size_t i;
    neko_js_http_header_t *hdrs = NULL;
    if (x->req_count) {
        hdrs = (neko_js_http_header_t *)calloc(x->req_count, sizeof(*hdrs));
        if (!hdrs)
            return -1;
        for (i = 0; i < x->req_count; i++) {
            hdrs[i].name = x->req_names[i];
            hdrs[i].value = x->req_values[i];
        }
    }
    req->headers = hdrs;
    req->header_count = x->req_count;
    *out_hdrs = hdrs;
    *out_count = x->req_count;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* dispatch                                                                  */
/* ------------------------------------------------------------------------- */

static JSValue neko_headers_dispatch(JSContext *ctx, JSValueConst this_val, int method_id,
                                     int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_headers_t *h = (neko_headers_t *)neko_this_iface(ctx, this_val, NEKO_IF_Headers, "Headers");
    if (!h)
        return JS_EXCEPTION;
    switch (method_id) {
    case NEKO_M_Headers_append:
    case NEKO_M_Headers_set: {
        const char *n, *v;
        size_t nl = 0, vl = 0;
        if (argc < 2)
            return JS_ThrowTypeError(ctx, "Headers.%s: 2 arguments required", method_id == NEKO_M_Headers_append ? "append" : "set");
        if (neko_arg_string(ctx, argv[0], &n, &nl) < 0)
            return JS_EXCEPTION;
        if (neko_arg_string(ctx, argv[1], &v, &vl) < 0) {
            JS_FreeCString(ctx, n);
            return JS_EXCEPTION;
        }
        if (method_id == NEKO_M_Headers_append) {
            char *nv = neko_strndup(v, vl);
            neko_headers_add(h, n, nv ? nv : "");
            free(nv);
        } else {
            char *nv = neko_strndup(v, vl);
            neko_headers_set(h, n, nv ? nv : "");
            free(nv);
        }
        JS_FreeCString(ctx, n);
        JS_FreeCString(ctx, v);
        return JS_UNDEFINED;
    }
    case NEKO_M_Headers_delete: {
        const char *n;
        size_t nl = 0;
        if (argc < 1) return JS_UNDEFINED;
        if (neko_arg_string(ctx, argv[0], &n, &nl) < 0) return JS_EXCEPTION;
        neko_headers_remove(h, n);
        JS_FreeCString(ctx, n);
        return JS_UNDEFINED;
    }
    case NEKO_M_Headers_get:
    case NEKO_M_Headers_has: {
        const char *n;
        size_t nl = 0;
        const char *v;
        if (argc < 1) return method_id == NEKO_M_Headers_has ? JS_FALSE : JS_NULL;
        if (neko_arg_string(ctx, argv[0], &n, &nl) < 0) return JS_EXCEPTION;
        v = neko_headers_get(h, n);
        JS_FreeCString(ctx, n);
        if (method_id == NEKO_M_Headers_has)
            return JS_NewBool(ctx, v != NULL);
        return v ? JS_NewString(ctx, v) : JS_NULL;
    }
    case NEKO_M_Headers_forEach: {
        size_t i;
        JSValue cb, this_arg;
        if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
            return JS_ThrowTypeError(ctx, "Headers.forEach: callback is not a function");
        cb = argv[0];
        this_arg = argc > 1 ? argv[1] : JS_UNDEFINED;
        for (i = 0; i < h->count; i++) {
            JSValue av[3], r;
            av[0] = JS_NewString(ctx, h->values[i]);
            av[1] = JS_NewString(ctx, h->names[i]);
            av[2] = JS_DupValue(ctx, this_val);
            neko_exec_begin(js);
            r = JS_Call(ctx, cb, this_arg, 3, av);
            neko_exec_end(js);
            JS_FreeValue(ctx, av[0]); JS_FreeValue(ctx, av[1]); JS_FreeValue(ctx, av[2]);
            if (JS_IsException(r)) {
                neko_capture_exception(js, "Headers.forEach");
                return JS_EXCEPTION;
            }
            JS_FreeValue(ctx, r);
        }
        return JS_UNDEFINED;
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Headers method %d", method_id);
}

static JSValue neko_request_dispatch(JSContext *ctx, JSValueConst this_val, int attr_id, int method_id,
                                     int argc, JSValueConst *argv)
{
    neko_request_t *r = (neko_request_t *)neko_this_iface(ctx, this_val, NEKO_IF_Request, "Request");
    if (!r)
        return JS_EXCEPTION;
    if (method_id == NEKO_M_Request_clone) {
        JSValue out = JS_UNDEFINED;
        JSValue rv = neko_request_build(neko_js_from_ctx(ctx), JS_UNDEFINED, this_val, JS_UNDEFINED);
        if (!JS_IsException(rv))
            out = rv;
        return out;
    }
    switch (attr_id) {
    case NEKO_ATTR_Request_method: return JS_NewString(ctx, r->method ? r->method : "");
    case NEKO_ATTR_Request_url: return JS_NewString(ctx, r->url ? r->url : "");
    case NEKO_ATTR_Request_headers: return neko_headers_obj_from_copy(neko_js_from_ctx(ctx), &r->headers);
    case NEKO_ATTR_Request_destination: return JS_NewString(ctx, r->destination ? r->destination : "");
    case NEKO_ATTR_Request_credentials: return JS_NewString(ctx, r->credentials ? r->credentials : "same-origin");
    case NEKO_ATTR_Request_mode: return JS_NewString(ctx, r->mode ? r->mode : "cors");
    case NEKO_ATTR_Request_cache: return JS_NewString(ctx, r->cache ? r->cache : "default");
    case NEKO_ATTR_Request_redirect: return JS_NewString(ctx, r->redirect ? r->redirect : "follow");
    case NEKO_ATTR_Request_referrer: return JS_NewString(ctx, r->referrer ? r->referrer : "about:client");
    case NEKO_ATTR_Request_keepalive: return JS_NewBool(ctx, r->keepalive);
    case NEKO_ATTR_Request_signal: {
        if (r->signal_hold < 0)
            return JS_NULL;
        {
            neko_js_t *js = neko_js_from_ctx(ctx);
            JSValue sig = neko_held(js, "misc", r->signal_hold);
            if (JS_IsUndefined(sig)) { JS_FreeValue(ctx, sig); return JS_NULL; }
            return sig;
        }
    }
    default:
        break;
    }
    (void)argc; (void)argv;
    return JS_ThrowTypeError(ctx, "Unknown Request member");
}

static JSValue neko_response_dispatch(JSContext *ctx, JSValueConst this_val, int attr_id, int method_id,
                                      int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_response_t *r = (neko_response_t *)neko_this_iface(ctx, this_val, NEKO_IF_Response, "Response");
    if (!r)
        return JS_EXCEPTION;
    if (method_id == NEKO_M_Response_clone) {
        neko_response_t *c = NULL;
        JSValue obj = neko_new_wrapper(js, NEKO_IF_Response, sizeof(neko_response_t), (void **)&c);
        if (JS_IsException(obj))
            return obj;
        c->status = r->status;
        c->status_text = neko_strdup(r->status_text ? r->status_text : "");
        c->url = neko_strdup(r->url ? r->url : "");
        c->type = neko_strdup(r->type ? r->type : "default");
        c->redirected = r->redirected;
        neko_headers_copy(&c->headers, &r->headers);
        if (r->body) {
            c->body = (char *)malloc(r->body_len + 1);
            if (c->body) { memcpy(c->body, r->body, r->body_len); c->body[r->body_len] = 0; c->body_len = r->body_len; }
        }
        c->body_held = -1;
        return obj;
    }
    if (method_id == NEKO_M_Response_text) {
        JSValue s;
        if (r->body_used)
            return JS_ThrowTypeError(ctx, "Failed to execute 'text' on 'Response': body stream already read");
        r->body_used = 1;
        s = JS_NewStringLen(ctx, r->body ? r->body : "", r->body_len);
        return neko_promise_resolve_value(ctx, s);
    }
    if (method_id == NEKO_M_Response_json) {
        JSValue parsed;
        if (r->body_used)
            return JS_ThrowTypeError(ctx, "Failed to execute 'json' on 'Response': body stream already read");
        r->body_used = 1;
        parsed = JS_ParseJSON(ctx, r->body ? r->body : "", r->body_len, "<response>");
        if (JS_IsException(parsed)) {
            JSValue exc = JS_GetException(ctx);
            JSValue p = neko_promise_reject_with(ctx, exc);
            JS_FreeValue(ctx, exc);
            return p;
        }
        {
            JSValue p = neko_promise_resolve_value(ctx, parsed);
            JS_FreeValue(ctx, parsed);
            return p;
        }
    }
    if (method_id == NEKO_M_Response_arrayBuffer) {
        JSValue ab;
        if (r->body_used)
            return JS_ThrowTypeError(ctx, "Failed to execute 'arrayBuffer' on 'Response': body stream already read");
        r->body_used = 1;
        ab = JS_NewArrayBufferCopy(ctx, (const uint8_t *)(r->body ? r->body : ""), r->body_len);
        if (JS_IsException(ab))
            return ab;
        {
            JSValue p = neko_promise_resolve_value(ctx, ab);
            JS_FreeValue(ctx, ab);
            return p;
        }
    }
    switch (attr_id) {
    case NEKO_ATTR_Response_type: return JS_NewString(ctx, r->type ? r->type : "default");
    case NEKO_ATTR_Response_url: return JS_NewString(ctx, r->url ? r->url : "");
    case NEKO_ATTR_Response_redirected: return JS_NewBool(ctx, r->redirected);
    case NEKO_ATTR_Response_status: return JS_NewUint32(ctx, (uint32_t)r->status);
    case NEKO_ATTR_Response_ok: return JS_NewBool(ctx, r->status >= 200 && r->status < 300);
    case NEKO_ATTR_Response_statusText: return JS_NewString(ctx, r->status_text ? r->status_text : "");
    case NEKO_ATTR_Response_headers: return neko_headers_obj_from_copy(js, &r->headers);
    default: break;
    }
    (void)argc; (void)argv;
    return JS_ThrowTypeError(ctx, "Unknown Response member");
}

static JSValue neko_abort_dispatch(JSContext *ctx, JSValueConst this_val, int attr_id,
                                   int method_id, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op = neko_get_opaque(js, this_val, &iface);
    if (!op || iface < 0)
        return JS_ThrowTypeError(ctx, "Illegal invocation");
    if (iface == NEKO_IF_AbortSignal) {
        neko_abort_signal_t *s = (neko_abort_signal_t *)op;
        if (method_id == NEKO_M_AbortSignal_throwIfAborted) {
            if (!s->aborted)
                return JS_UNDEFINED;
            {
                JSValue reason = s->reason_hold >= 0 ? neko_held(js, "misc", s->reason_hold) : JS_UNDEFINED;
                if (JS_IsUndefined(reason)) {
                    JS_FreeValue(ctx, reason);
                    reason = neko_make_error(js, "AbortError", "The operation was aborted.");
                }
                return JS_Throw(ctx, reason);
            }
        }
        if (attr_id == NEKO_ATTR_AbortSignal_aborted)
            return JS_NewBool(ctx, s->aborted);
        if (attr_id == NEKO_ATTR_AbortSignal_reason) {
            if (s->reason_hold < 0)
                return JS_UNDEFINED;
            return neko_held(js, "misc", s->reason_hold);
        }
        return JS_ThrowTypeError(ctx, "Unknown AbortSignal member");
    }
    if (iface == NEKO_IF_AbortController) {
        neko_abort_controller_t *c = (neko_abort_controller_t *)op;
        if (attr_id == NEKO_ATTR_AbortController_signal) {
            if (c->signal_obj_hold < 0)
                return JS_NULL;
            return neko_held(js, "misc", c->signal_obj_hold);
        }
        if (method_id == NEKO_M_AbortController_abort) {
            neko_abort_signal_t *s = c->signal;
            JSValue sig_obj, reason;
            if (!s || s->aborted)
                return JS_UNDEFINED;
            s->aborted = 1;
            if (argc > 0 && !JS_IsUndefined(argv[0])) {
                reason = JS_DupValue(ctx, argv[0]);
            } else {
                reason = neko_make_error(js, "AbortError", "The operation was aborted.");
            }
            if (s->reason_hold >= 0)
                neko_unhold(js, "misc", s->reason_hold);
            s->reason_hold = neko_hold(js, "misc", reason);
            JS_FreeValue(ctx, reason);
            sig_obj = c->signal_obj_hold >= 0 ? neko_held(js, "misc", c->signal_obj_hold) : JS_UNDEFINED;
            if (JS_IsObject(sig_obj)) {
                neko_event_t *ev = neko_event_alloc(ctx, "abort", 0, 0, 0);
                if (ev) {
                    JSValue ev_obj = neko_event_wrap(js, ev, NEKO_IF_Event);
                    int dp = 0;
                    if (!JS_IsException(ev_obj)) {
                        (void)neko_event_dispatch(js, sig_obj, NULL, ev_obj, &dp);
                        JS_FreeValue(ctx, ev_obj);
                    } else {
                        neko_event_free(ctx, ev);
                    }
                }
                neko_event_listeners_abort_signal(js, sig_obj);
            }
            neko_fetch_abort_signal(js, s);
            JS_FreeValue(ctx, sig_obj);
            neko_run_jobs(js);
            return JS_UNDEFINED;
        }
        return JS_ThrowTypeError(ctx, "Unknown AbortController member");
    }
    return JS_ThrowTypeError(ctx, "Illegal invocation");
}

/* ---- XHR ---- */
static const char *neko_xhr_handler_type(int attr_id)
{
    switch (attr_id) {
    case NEKO_ATTR_XMLHttpRequest_onreadystatechange: return "readystatechange";
    case NEKO_ATTR_XMLHttpRequest_onload: return "load";
    case NEKO_ATTR_XMLHttpRequest_onerror: return "error";
    case NEKO_ATTR_XMLHttpRequest_onabort: return "abort";
    case NEKO_ATTR_XMLHttpRequest_ontimeout: return "timeout";
    case NEKO_ATTR_XMLHttpRequest_onprogress: return "progress";
    case NEKO_ATTR_XMLHttpRequest_onloadstart: return "loadstart";
    case NEKO_ATTR_XMLHttpRequest_onloadend: return "loadend";
    default: return NULL;
    }
}

static JSValue neko_xhr_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_xhr_t *x = (neko_xhr_t *)neko_this_iface(ctx, this_val, NEKO_IF_XMLHttpRequest, "XMLHttpRequest");
    const char *ht;
    if (!x)
        return JS_EXCEPTION;
    ht = neko_xhr_handler_type(attr_id);
    if (ht)
        return neko_event_handler_get(js, this_val, NULL, ht);
    switch (attr_id) {
    case NEKO_ATTR_XMLHttpRequest_readyState: return JS_NewUint32(ctx, (uint32_t)x->ready_state);
    case NEKO_ATTR_XMLHttpRequest_status: return JS_NewUint32(ctx, (uint32_t)x->status);
    case NEKO_ATTR_XMLHttpRequest_statusText: return JS_NewString(ctx, x->status_text ? x->status_text : "");
    case NEKO_ATTR_XMLHttpRequest_responseURL: return JS_NewString(ctx, x->response_url ? x->response_url : "");
    case NEKO_ATTR_XMLHttpRequest_responseText: {
        const char *rt = x->response_type ? x->response_type : "";
        if (*rt && strcmp(rt, "text") != 0)
            return JS_ThrowDOMException(ctx, "InvalidStateError",
                                        "The value is only accessible if the object's 'responseType' is '' or 'text'");
        return JS_NewString(ctx, x->response_text ? x->response_text : "");
    }
    case NEKO_ATTR_XMLHttpRequest_responseType: return JS_NewString(ctx, x->response_type ? x->response_type : "");
    case NEKO_ATTR_XMLHttpRequest_response: {
        const char *rt = x->response_type ? x->response_type : "";
        if (*rt == 0 || strcmp(rt, "text") == 0)
            return JS_NewString(ctx, x->response_text ? x->response_text : "");
        if (strcmp(rt, "json") == 0) {
            return JS_ParseJSON(ctx, x->response_text ? x->response_text : "", 
                                x->response_text ? strlen(x->response_text) : 0, "<xhr>");
        }
        if (strcmp(rt, "arraybuffer") == 0) {
            if (!x->has_response_bytes)
                return JS_NULL;
            return JS_NewArrayBufferCopy(ctx, x->response_bytes ? x->response_bytes : (const uint8_t *)"",
                                         x->response_len);
        }
        return JS_NULL;
    }
    case NEKO_ATTR_XMLHttpRequest_responseXML: return JS_NULL;
    case NEKO_ATTR_XMLHttpRequest_timeout: return JS_NewUint32(ctx, (uint32_t)x->timeout_ms);
    case NEKO_ATTR_XMLHttpRequest_withCredentials: return JS_NewBool(ctx, x->with_credentials);
    default: break;
    }
    return JS_ThrowTypeError(ctx, "Unknown XMLHttpRequest attribute");
}

static JSValue neko_xhr_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_xhr_t *x = (neko_xhr_t *)neko_this_iface(ctx, this_val, NEKO_IF_XMLHttpRequest, "XMLHttpRequest");
    const char *ht;
    if (!x)
        return JS_EXCEPTION;
    ht = neko_xhr_handler_type(attr_id);
    if (ht) {
        neko_event_handler_set(js, this_val, NULL, ht, val);
        return JS_UNDEFINED;
    }
    switch (attr_id) {
    case NEKO_ATTR_XMLHttpRequest_responseType: {
        const char *s;
        if (neko_arg_string(ctx, val, &s, NULL) < 0) return JS_EXCEPTION;
        if (strcmp(s, "") != 0 && strcmp(s, "text") != 0 && strcmp(s, "json") != 0 &&
            strcmp(s, "arraybuffer") != 0 && strcmp(s, "blob") != 0) {
            JS_FreeCString(ctx, s);
            return JS_UNDEFINED;
        }
        free(x->response_type);
        x->response_type = neko_strdup(s);
        JS_FreeCString(ctx, s);
        return JS_UNDEFINED;
    }
    case NEKO_ATTR_XMLHttpRequest_timeout: {
        uint32_t t = 0;
        if (neko_arg_u32(ctx, val, &t) < 0) return JS_EXCEPTION;
        x->timeout_ms = (int)t;
        return JS_UNDEFINED;
    }
    case NEKO_ATTR_XMLHttpRequest_withCredentials: {
        int b = 0;
        if (neko_arg_bool(ctx, val, &b) < 0) return JS_EXCEPTION;
        x->with_credentials = b;
        return JS_UNDEFINED;
    }
    default:
        break;
    }
    return JS_UNDEFINED;
}

static JSValue neko_xhr_dispatch(JSContext *ctx, JSValueConst this_val, int attr_id, int is_set,
                                 JSValueConst val, int method_id, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_xhr_t *x;
    if (method_id < 0)
        return is_set ? neko_xhr_attr_set(ctx, this_val, attr_id, val) : neko_xhr_attr_get(ctx, this_val, attr_id);
    x = (neko_xhr_t *)neko_this_iface(ctx, this_val, NEKO_IF_XMLHttpRequest, "XMLHttpRequest");
    if (!x)
        return JS_EXCEPTION;
    switch (method_id) {
    case NEKO_M_XMLHttpRequest_open: {
        const char *method, *url;
        size_t ml = 0, ul = 0;
        int async = 1;
        if (argc < 2)
            return JS_ThrowTypeError(ctx, "XMLHttpRequest.open: 2 arguments required");
        if (neko_arg_string(ctx, argv[0], &method, &ml) < 0) return JS_EXCEPTION;
        if (neko_arg_string(ctx, argv[1], &url, &ul) < 0) { JS_FreeCString(ctx, method); return JS_EXCEPTION; }
        if (argc > 2 && !JS_IsUndefined(argv[2]))
            async = JS_ToBool(ctx, argv[2]) > 0;
        free(x->method);
        x->method = neko_strndup(method, ml);
        free(x->url);
        {
            char *u = neko_strndup(url, ul);
            x->url = neko_url_resolve(js, js->url, u ? u : "");
            free(u);
        }
        {
            size_t i;
            for (i = 0; i < ml; i++)
                if (x->method[i] >= 'a' && x->method[i] <= 'z')
                    x->method[i] = (char)(x->method[i] - 'a' + 'A');
        }
        JS_FreeCString(ctx, method);
        JS_FreeCString(ctx, url);
        x->async = async;
        x->sent = 0;
        x->aborted = 0;
        x->pending = 0;
        neko_xhr_clear_response(x);
        {
            size_t i;
            for (i = 0; i < x->req_count; i++) { free(x->req_names[i]); free(x->req_values[i]); }
            free(x->req_names); free(x->req_values);
            x->req_names = NULL; x->req_values = NULL; x->req_count = 0;
        }
        x->ready_state = 1;
        neko_xhr_event(js, this_val, "readystatechange");
        return JS_UNDEFINED;
    }
    case NEKO_M_XMLHttpRequest_setRequestHeader: {
        const char *n, *v;
        size_t nl = 0, vl = 0;
        char **nn, **nv;
        if (argc < 2) return JS_ThrowTypeError(ctx, "setRequestHeader: 2 arguments required");
        if (x->ready_state != 1 || x->sent)
            return neko_dom_error(ctx, "InvalidStateError", "The object's state must be OPENED.");
        if (neko_arg_string(ctx, argv[0], &n, &nl) < 0) return JS_EXCEPTION;
        if (neko_arg_string(ctx, argv[1], &v, &vl) < 0) { JS_FreeCString(ctx, n); return JS_EXCEPTION; }
        nn = (char **)realloc(x->req_names, (x->req_count + 1) * sizeof(char *));
        nv = (char **)realloc(x->req_values, (x->req_count + 1) * sizeof(char *));
        if (nn) x->req_names = nn;
        if (nv) x->req_values = nv;
        if (nn && nv) {
            x->req_names[x->req_count] = neko_strndup(n, nl);
            x->req_values[x->req_count] = neko_strndup(v, vl);
            x->req_count++;
        }
        JS_FreeCString(ctx, n);
        JS_FreeCString(ctx, v);
        return JS_UNDEFINED;
    }
    case NEKO_M_XMLHttpRequest_send: {
        char *body = NULL;
        size_t body_len = 0;
        neko_js_http_request_t req;
        neko_js_http_header_t *hdrs = NULL;
        size_t hcount = 0;
        int request_id;
        neko_fetch_done_t *done = NULL;
        if (x->ready_state != 1 || x->sent)
            return neko_dom_error(ctx, "InvalidStateError", "The object's state must be OPENED.");
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            body = neko_value_to_utf8(ctx, argv[0], &body_len);
        }
        x->sent = 1;
        x->aborted = 0;
        memset(&req, 0, sizeof(req));
        request_id = js->next_request_id++;
        neko_xhr_send_headers(x, &req, &hdrs, &hcount);
        req.request_id = request_id;
        req.method = x->method ? x->method : "GET";
        req.url = x->url ? x->url : "about:blank";
        req.body = body;
        req.body_len = body_len;
        req.credentials = x->with_credentials ? "include" : "same-origin";
        js->stats.fetch_count++;
        if (!x->async) {
            neko_js_http_response_t res;
            memset(&res, 0, sizeof(res));
            if (js->host.fetch_sync) {
                if (js->host.fetch_sync(js->host.user, &req, &res) != 0) {
                    if (js->host.fetch_free && res.free_handle)
                        js->host.fetch_free(js->host.user, res.free_handle);
                    res.free_handle = NULL;
                    res.error = "Network request failed";
                }
            } else {
                res.error = "No synchronous transport configured";
            }
            if (res.request_id == 0) res.request_id = request_id;
            done = neko_done_copy(&res);
            if (js->host.fetch_free && res.free_handle)
                js->host.fetch_free(js->host.user, res.free_handle);
            if (done) {
                neko_xhr_apply_done(js, this_val, x, done);
                neko_done_free(done);
            }
            free(hdrs);
            free(body);
            return JS_UNDEFINED;
        }
        {
            neko_pending_fetch_t *p = neko_pending_add(js, request_id, 1);
            if (!p) {
                free(hdrs); free(body);
                return JS_ThrowInternalError(ctx, "out of memory");
            }
            p->xhr = x;
            p->xhr_obj_idx = neko_hold(js, "fetches", this_val);
            x->pending = request_id;
            neko_xhr_event(js, this_val, "loadstart");
            if (neko_transport_start(js, &req) < 0)
                ; /* failure completion was queued by transport helper */
        }
        free(hdrs);
        free(body);
        return JS_UNDEFINED;
    }
    case NEKO_M_XMLHttpRequest_abort: {
        if (x->pending) {
            neko_pending_fetch_t *p = neko_pending_find(js, x->pending);
            if (js->host.fetch_abort)
                js->host.fetch_abort(js->host.user, x->pending);
            if (p)
                neko_pending_unlink(js, p);
            x->pending = 0;
            x->aborted = 1;
            x->status = 0;
            x->ready_state = 4;
            neko_xhr_event(js, this_val, "readystatechange");
            neko_xhr_event(js, this_val, "abort");
            neko_xhr_event(js, this_val, "loadend");
        } else if (x->ready_state != 0 && x->ready_state != 4) {
            x->ready_state = 4;
            neko_xhr_event(js, this_val, "readystatechange");
            neko_xhr_event(js, this_val, "abort");
            neko_xhr_event(js, this_val, "loadend");
        }
        return JS_UNDEFINED;
    }
    case NEKO_M_XMLHttpRequest_getResponseHeader: {
        const char *n;
        size_t nl = 0, i;
        if (argc < 1) return JS_NULL;
        if (neko_arg_string(ctx, argv[0], &n, &nl) < 0) return JS_EXCEPTION;
        for (i = 0; i < x->resp_count; i++) {
            if (strlen(x->resp_names[i]) == nl && neko_strncasecmp(x->resp_names[i], n, nl) == 0) {
                JSValue r = JS_NewString(ctx, x->resp_values[i]);
                JS_FreeCString(ctx, n);
                return r;
            }
        }
        JS_FreeCString(ctx, n);
        return JS_NULL;
    }
    case NEKO_M_XMLHttpRequest_getAllResponseHeaders: {
        size_t cap = 64, len = 0, i;
        char *out = (char *)malloc(cap);
        if (!out) return JS_ThrowInternalError(ctx, "out of memory");
        out[0] = 0;
        for (i = 0; i < x->resp_count; i++) {
            size_t need = strlen(x->resp_names[i]) + strlen(x->resp_values[i]) + 4;
            if (len + need + 1 > cap) {
                char *p;
                while (cap < len + need + 1) cap *= 2;
                p = (char *)realloc(out, cap);
                if (!p) { free(out); return JS_ThrowInternalError(ctx, "out of memory"); }
                out = p;
            }
            len += (size_t)snprintf(out + len, cap - len, "%s: %s\r\n", x->resp_names[i], x->resp_values[i]);
        }
        {
            JSValue r = JS_NewString(ctx, out);
            free(out);
            return r;
        }
    }
    case NEKO_M_XMLHttpRequest_overrideMimeType: {
        const char *s;
        size_t len = 0;
        if (argc > 0 && neko_arg_string(ctx, argv[0], &s, &len) == 0) {
            free(x->mime_override);
            x->mime_override = neko_strndup(s, len);
            JS_FreeCString(ctx, s);
        }
        return JS_UNDEFINED;
    }
    default:
        break;
    }
    (void)argc; (void)argv;
    return JS_ThrowTypeError(ctx, "Unknown XMLHttpRequest method %d", method_id);
}

JSValue neko_fetch_dispatch(JSContext *ctx, JSValueConst this_val, int attr_id, int is_set,
                            JSValueConst val, int method_id, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op = neko_get_opaque(js, this_val, &iface);
    if (!op || iface < 0)
        return JS_ThrowTypeError(ctx, "Illegal invocation");
    if (iface == NEKO_IF_Headers) {
        if (method_id < 0)
            return JS_ThrowTypeError(ctx, "Headers has no attributes");
        return neko_headers_dispatch(ctx, this_val, method_id, argc, argv);
    }
    if (iface == NEKO_IF_Request) {
        if (method_id >= 0)
            return neko_request_dispatch(ctx, this_val, -1, method_id, argc, argv);
        return neko_request_dispatch(ctx, this_val, attr_id, -1, argc, argv);
    }
    if (iface == NEKO_IF_Response) {
        if (method_id >= 0)
            return neko_response_dispatch(ctx, this_val, -1, method_id, argc, argv);
        return neko_response_dispatch(ctx, this_val, attr_id, -1, argc, argv);
    }
    if (iface == NEKO_IF_AbortSignal || iface == NEKO_IF_AbortController)
        return neko_abort_dispatch(ctx, this_val, attr_id, method_id, argc, argv);
    if (iface == NEKO_IF_XMLHttpRequest)
        return neko_xhr_dispatch(ctx, this_val, attr_id, is_set, val, method_id, argc, argv);
    (void)is_set; (void)val;
    return JS_ThrowTypeError(ctx, "Illegal invocation");
}

int neko_xhr_abort(neko_js_t *js, neko_xhr_t *xhr)
{
    (void)js;
    if (!xhr)
        return -1;
    if (xhr->pending) {
        if (js->host.fetch_abort)
            js->host.fetch_abort(js->host.user, xhr->pending);
        neko_pending_fetch_remove(js, xhr->pending);
        xhr->pending = 0;
    }
    return 0;
}
