/* ==========================================================================
 * Neko Browse v3 - Window globals and Web APIs backed by host callbacks:
 * Location, History (pushState/replaceState/popstate), Navigator, Screen,
 * Storage, Console, Performance, Crypto, timers/rAF/idle, postMessage,
 * matchMedia, getComputedStyle, getSelection, base64, and the webapi
 * dispatch router (URL/fetch/observer ranges are forwarded to their files).
 * ==========================================================================
 */
#include "neko_js_internal.h"

JSValue neko_make_method_function(neko_js_t *js, int method_id, const char *name, int length);
JSValue neko_history_get(neko_js_t *js);
int neko_js_dispatch_window_event(neko_js_t *js, const char *type);

/* ------------------------------------------------------------------------- */
/* helpers                                                                   */
/* ------------------------------------------------------------------------- */

static void neko_register_win_accessor(neko_js_t *js, const char *name, int get_magic, int set_magic);
static JSValue neko_win_getter(JSContext *ctx, JSValueConst this_val, int magic);
static JSValue neko_win_setter(JSContext *ctx, JSValueConst this_val, JSValueConst val, int magic);

static void neko_navigate(neko_js_t *js, const char *url)
{
    if (!js || !url)
        return;
    if (js->host.navigate)
        js->host.navigate(js->host.user, url);
    else
        neko_js_set_url(js, url);
}

static void neko_url_changed(neko_js_t *js)
{
    if (js && js->host.url_changed)
        js->host.url_changed(js->host.user, js->url ? js->url : "about:blank");
}

/* ------------------------------------------------------------------------- */
/* Window accessor properties                                                */
/* ------------------------------------------------------------------------- */

enum {
    WIN_innerWidth = 1, WIN_innerHeight, WIN_outerWidth, WIN_outerHeight,
    WIN_devicePixelRatio, WIN_scrollX, WIN_scrollY, WIN_pageXOffset, WIN_pageYOffset,
    WIN_screenX, WIN_screenY, WIN_name, WIN_status, WIN_closed, WIN_length,
    WIN_origin, WIN_isSecureContext, WIN_navigator, WIN_location, WIN_history,
    WIN_screen, WIN_localStorage, WIN_sessionStorage, WIN_performance, WIN_crypto,
    WIN_console, WIN_document, WIN_self, WIN_window, WIN_top, WIN_parent, WIN_frames,
    WIN_customElements, WIN_visualViewport, WIN_clientInformation, WIN_external
};

static JSValue neko_win_getter(JSContext *ctx, JSValueConst this_val, int magic)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int w = 0, h = 0;
    double dpr = 1.0;
    (void)this_val;
    neko_viewport_metrics(js, &w, &h, &dpr);
    switch (magic) {
    case WIN_innerWidth: return JS_NewInt32(ctx, w);
    case WIN_innerHeight: return JS_NewInt32(ctx, h);
    case WIN_outerWidth: return JS_NewInt32(ctx, w);
    case WIN_outerHeight: return JS_NewInt32(ctx, h);
    case WIN_devicePixelRatio: return JS_NewFloat64(ctx, dpr);
    case WIN_scrollX:
    case WIN_pageXOffset:
    case WIN_screenX: return JS_NewInt32(ctx, 0);
    case WIN_scrollY:
    case WIN_pageYOffset:
    case WIN_screenY: return JS_NewInt32(ctx, 0);
    case WIN_name: return JS_NewString(ctx, js->window_name ? js->window_name : "");
    case WIN_status: return JS_NewString(ctx, js->window_status ? js->window_status : "");
    case WIN_closed: return JS_FALSE;
    case WIN_length: return JS_NewUint32(ctx, 0);
    case WIN_origin: return JS_NewString(ctx, js->origin[0] ? js->origin : "null");
    case WIN_isSecureContext: return JS_NewBool(ctx, strncmp(js->url ? js->url : "", "https:", 6) == 0);
    case WIN_navigator: return neko_navigator_get(js);
    case WIN_location: return neko_location_get(js);
    case WIN_history: return neko_history_get(js);
    case WIN_screen: return neko_screen_get(js);
    case WIN_localStorage: return neko_storage_get(js, 0);
    case WIN_sessionStorage: return neko_storage_get(js, 1);
    case WIN_performance: return neko_performance_get(js);
    case WIN_crypto: return neko_crypto_get(js);
    case WIN_console: return neko_console_get(js);
    case WIN_document:
        return JS_IsUndefined(js->document_obj) ? JS_NULL : JS_DupValue(ctx, js->document_obj);
    case WIN_self:
    case WIN_window:
    case WIN_top:
    case WIN_parent:
    case WIN_frames:
    case WIN_clientInformation:
    case WIN_external:
        return JS_DupValue(ctx, js->global);
    case WIN_visualViewport: {
        JSValue o = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, o, "width", JS_NewInt32(ctx, w));
        JS_SetPropertyStr(ctx, o, "height", JS_NewInt32(ctx, h));
        JS_SetPropertyStr(ctx, o, "scale", JS_NewFloat64(ctx, 1.0));
        JS_SetPropertyStr(ctx, o, "offsetLeft", JS_NewInt32(ctx, 0));
        JS_SetPropertyStr(ctx, o, "offsetTop", JS_NewInt32(ctx, 0));
        return o;
    }
    default:
        return JS_UNDEFINED;
    }
}

static JSValue neko_win_setter(JSContext *ctx, JSValueConst this_val, JSValueConst val, int magic)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    const char *s;
    size_t len = 0;
    (void)this_val;
    switch (magic) {
    case WIN_name:
        if (neko_arg_string(ctx, val, &s, &len) < 0) return JS_EXCEPTION;
        free(js->window_name);
        js->window_name = neko_strndup(s, len);
        JS_FreeCString(ctx, s);
        return JS_UNDEFINED;
    case WIN_status:
        if (neko_arg_string(ctx, val, &s, &len) < 0) return JS_EXCEPTION;
        free(js->window_status);
        js->window_status = neko_strndup(s, len);
        JS_FreeCString(ctx, s);
        return JS_UNDEFINED;
    case WIN_location: {
        char *url, *resolved;
        if (neko_arg_string(ctx, val, &s, &len) < 0) return JS_EXCEPTION;
        url = neko_strndup(s, len);
        JS_FreeCString(ctx, s);
        resolved = neko_url_resolve(js, js->url, url ? url : "");
        free(url);
        if (resolved) {
            neko_navigate(js, resolved);
            free(resolved);
        }
        return JS_UNDEFINED;
    }
    default:
        return JS_UNDEFINED;
    }
}

static void neko_register_win_accessor(neko_js_t *js, const char *name, int get_magic, int set_magic)
{
    JSContext *ctx = js->ctx;
    JSAtom atom = JS_NewAtom(ctx, name);
    JSValue getter = JS_NewCFunctionMagic(ctx, (JSCFunctionMagic *)neko_win_getter, name, 0,
                                          JS_CFUNC_getter_magic, get_magic);
    JSValue setter = JS_UNDEFINED;
    if (set_magic > 0) {
        setter = JS_NewCFunctionMagic(ctx, (JSCFunctionMagic *)neko_win_setter, name, 1,
                                      JS_CFUNC_setter_magic, set_magic);
    }
    if (JS_DefinePropertyGetSet(ctx, js->global, atom, getter, setter,
                                JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE) < 0)
        JS_FreeAtom(ctx, atom);
    else
        JS_FreeAtom(ctx, atom);
}

/* window on* handler properties */
static const char *const neko_win_event_names[] = {
    "load", "error", "resize", "scroll", "popstate", "hashchange", "message",
    "pageshow", "pagehide", "beforeunload", "unload", "focus", "blur",
    "online", "offline", "storage", "visibilitychange", "rejectionhandled",
    "unhandledrejection", "click", "keydown", "keyup", "mousedown", "mouseup",
    "mousemove", "touchstart", "touchend", "wheel", "DOMContentLoaded"
};
#define NEKO_WIN_EVENT_COUNT ((int)(sizeof(neko_win_event_names) / sizeof(neko_win_event_names[0])))

static JSValue neko_win_event_getter(JSContext *ctx, JSValueConst this_val, int magic)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    (void)this_val;
    if (magic < 0 || magic >= NEKO_WIN_EVENT_COUNT)
        return JS_NULL;
    return neko_event_handler_get(js, js->global, NULL, neko_win_event_names[magic]);
}

static JSValue neko_win_event_setter(JSContext *ctx, JSValueConst this_val, JSValueConst val, int magic)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    (void)this_val;
    if (magic >= 0 && magic < NEKO_WIN_EVENT_COUNT)
        neko_event_handler_set(js, js->global, NULL, neko_win_event_names[magic], val);
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------------- */
/* timers / rAF / idle / microtasks                                          */
/* ------------------------------------------------------------------------- */

static JSValue neko_win_set_timer(JSContext *ctx, JSValueConst this_val, int argc,
                                  JSValueConst *argv, int is_interval)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    double delay = 0;
    int id;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "setTimeout/setInterval: callback required");
    if (!JS_IsFunction(ctx, argv[0]) && !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "setTimeout/setInterval: callback is not a function");
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (JS_ToFloat64(ctx, &delay, argv[1]) < 0)
            return JS_EXCEPTION;
    }
    if (delay < 0 || delay != delay)
        delay = 0;
    if (delay > 0x7fffffff)
        delay = 0x7fffffff;
    id = neko_timer_add(js, (uint32_t)delay, is_interval, argv[0],
                        argc > 2 ? argc - 2 : 0, argc > 2 ? argv + 2 : NULL);
    if (id < 0)
        return JS_ThrowInternalError(ctx, "timer allocation failed");
    return JS_NewInt32(ctx, id);
}

static JSValue neko_win_set_timeout(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    return neko_win_set_timer(ctx, this_val, argc, argv, 0);
}

static JSValue neko_win_set_interval(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    return neko_win_set_timer(ctx, this_val, argc, argv, 1);
}

static JSValue neko_win_clear_timer(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int32_t id = 0;
    (void)this_val;
    if (argc > 0 && JS_ToInt32(ctx, &id, argv[0]) == 0)
        neko_timer_clear(js, id);
    return JS_UNDEFINED;
}

static JSValue neko_win_raf(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int id;
    (void)this_val;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "requestAnimationFrame: callback is not a function");
    id = neko_raf_add(js, argv[0]);
    if (id < 0)
        return JS_ThrowInternalError(ctx, "rAF allocation failed");
    return JS_NewInt32(ctx, id);
}

static JSValue neko_win_cancel_raf(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int32_t id = 0;
    (void)this_val;
    if (argc > 0 && JS_ToInt32(ctx, &id, argv[0]) == 0)
        neko_raf_cancel(js, id);
    return JS_UNDEFINED;
}

static JSValue neko_win_idle(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    double timeout = 0;
    int id;
    (void)this_val;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "requestIdleCallback: callback is not a function");
    if (argc > 1 && JS_IsObject(argv[1])) {
        JSValue tv = JS_GetPropertyStr(ctx, argv[1], "timeout");
        if (!JS_IsException(tv) && !JS_IsUndefined(tv))
            JS_ToFloat64(ctx, &timeout, tv);
        JS_FreeValue(ctx, tv);
    }
    id = neko_idle_add(js, argv[0], timeout);
    if (id < 0)
        return JS_ThrowInternalError(ctx, "idle allocation failed");
    return JS_NewInt32(ctx, id);
}

static JSValue neko_win_cancel_idle(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int32_t id = 0;
    (void)this_val;
    if (argc > 0 && JS_ToInt32(ctx, &id, argv[0]) == 0)
        neko_idle_cancel(js, id);
    return JS_UNDEFINED;
}

static JSValue neko_win_queue_microtask(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    JSValue global, promise_c, resolve, promise, then, args[1], r;
    (void)this_val;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "queueMicrotask: callback is not a function");
    global = JS_GetGlobalObject(ctx);
    promise_c = JS_GetPropertyStr(ctx, global, "Promise");
    resolve = JS_GetPropertyStr(ctx, promise_c, "resolve");
    promise = JS_Call(ctx, resolve, promise_c, 0, NULL);
    if (JS_IsException(promise)) {
        JS_FreeValue(ctx, promise_c);
        JS_FreeValue(ctx, resolve);
        JS_FreeValue(ctx, global);
        return promise;
    }
    then = JS_GetPropertyStr(ctx, promise, "then");
    args[0] = argv[0];
    r = JS_Call(ctx, then, promise, 1, args);
    JS_FreeValue(ctx, then);
    JS_FreeValue(ctx, promise);
    JS_FreeValue(ctx, resolve);
    JS_FreeValue(ctx, promise_c);
    JS_FreeValue(ctx, global);
    if (JS_IsException(r))
        return JS_EXCEPTION;
    JS_FreeValue(ctx, r);
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------------- */
/* Location                                                                  */
/* ------------------------------------------------------------------------- */

JSValue neko_location_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->location_obj)) {
        void *dummy = NULL;
        JSValue obj = neko_new_wrapper(js, NEKO_IF_Location, sizeof(int), &dummy);
        if (JS_IsException(obj))
            return obj;
        js->location_obj = obj;
        neko_protect(js, obj);
    }
    return JS_DupValue(js->ctx, js->location_obj);
}

JSValue neko_history_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->history_obj)) {
        void *dummy = NULL;
        JSValue obj = neko_new_wrapper(js, NEKO_IF_History, sizeof(int), &dummy);
        if (JS_IsException(obj))
            return obj;
        js->history_obj = obj;
        neko_protect(js, obj);
    }
    return JS_DupValue(js->ctx, js->history_obj);
}

JSValue neko_navigator_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->navigator_obj)) {
        void *dummy = NULL;
        JSValue obj = neko_new_wrapper(js, NEKO_IF_Navigator, sizeof(int), &dummy);
        if (JS_IsException(obj))
            return obj;
        js->navigator_obj = obj;
        neko_protect(js, obj);
    }
    return JS_DupValue(js->ctx, js->navigator_obj);
}

JSValue neko_screen_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->screen_obj)) {
        void *dummy = NULL;
        JSValue obj = neko_new_wrapper(js, NEKO_IF_Screen, sizeof(int), &dummy);
        if (JS_IsException(obj))
            return obj;
        js->screen_obj = obj;
        neko_protect(js, obj);
    }
    return JS_DupValue(js->ctx, js->screen_obj);
}

JSValue neko_console_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->console_obj)) {
        void *dummy = NULL;
        JSValue obj = neko_new_wrapper(js, NEKO_IF_Console, sizeof(int), &dummy);
        if (JS_IsException(obj))
            return obj;
        js->console_obj = obj;
        neko_protect(js, obj);
    }
    return JS_DupValue(js->ctx, js->console_obj);
}

JSValue neko_performance_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->performance_obj)) {
        void *dummy = NULL;
        JSValue obj = neko_new_wrapper(js, NEKO_IF_Performance, sizeof(int), &dummy);
        if (JS_IsException(obj))
            return obj;
        js->performance_obj = obj;
        neko_protect(js, obj);
    }
    return JS_DupValue(js->ctx, js->performance_obj);
}

JSValue neko_crypto_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->crypto_obj)) {
        void *dummy = NULL;
        JSValue obj = neko_new_wrapper(js, NEKO_IF_Crypto, sizeof(int), &dummy);
        if (JS_IsException(obj))
            return obj;
        js->crypto_obj = obj;
        neko_protect(js, obj);
    }
    return JS_DupValue(js->ctx, js->crypto_obj);
}

static JSValue neko_location_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int part;
    if (!neko_this_iface(ctx, this_val, NEKO_IF_Location, "Location"))
        return JS_EXCEPTION;
    switch (attr_id) {
    case NEKO_ATTR_Location_href: part = 0; break;
    case NEKO_ATTR_Location_origin: part = 1; break;
    case NEKO_ATTR_Location_protocol: part = 2; break;
    case NEKO_ATTR_Location_host: part = 5; break;
    case NEKO_ATTR_Location_hostname: part = 6; break;
    case NEKO_ATTR_Location_port: part = 7; break;
    case NEKO_ATTR_Location_pathname: part = 8; break;
    case NEKO_ATTR_Location_search: part = 9; break;
    case NEKO_ATTR_Location_hash: part = 10; break;
    default: return JS_ThrowTypeError(ctx, "Unknown Location attribute");
    }
    {
        char *s = neko_url_component_of(js->url ? js->url : "about:blank", part);
        JSValue r = JS_NewString(ctx, s ? s : "");
        free(s);
        return r;
    }
}

static char *neko_location_compose(neko_js_t *js, int part, const char *value)
{
    char *cur[11];
    char *proto, *user, *pass, *host, *hostname, *port, *path, *search, *hash;
    size_t cap = 512;
    char *out;
    int i;
    for (i = 0; i <= 10; i++)
        cur[i] = neko_url_component_of(js->url ? js->url : "about:blank", i);
    proto = cur[2]; user = cur[3]; pass = cur[4]; host = cur[5];
    hostname = cur[6]; port = cur[7]; path = cur[8]; search = cur[9]; hash = cur[10];
    cap += strlen(proto) + strlen(host) + strlen(hostname) + strlen(port) +
           strlen(path) + strlen(search) + strlen(hash) + strlen(value ? value : "") + strlen(user) + strlen(pass) + 32;
    out = (char *)calloc(1, cap);
    if (!out) {
        for (i = 0; i <= 10; i++) free(cur[i]);
        return NULL;
    }
    if (strcmp(proto, "http:") == 0 || strcmp(proto, "https:") == 0 ||
        strcmp(proto, "ws:") == 0 || strcmp(proto, "wss:") == 0 || strcmp(proto, "ftp:") == 0) {
        if (part == 2) {
            char *np = neko_strdup(value ? value : "");
            size_t l = strlen(np);
            if (l && np[l - 1] != ':') {
                char *t = (char *)malloc(l + 2);
                if (t) { memcpy(t, np, l); t[l] = ':'; t[l + 1] = 0; free(np); np = t; }
            }
            strncat(out, np, cap - strlen(out) - 1);
            free(np);
        } else {
            strncat(out, proto, cap - strlen(out) - 1);
        }
        strncat(out, "//", cap - strlen(out) - 1);
        if (user && *user) {
            strncat(out, user, cap - strlen(out) - 1);
            if (pass && *pass) {
                strncat(out, ":", cap - strlen(out) - 1);
                strncat(out, pass, cap - strlen(out) - 1);
            }
            strncat(out, "@", cap - strlen(out) - 1);
        }
        if (part == 5)
            strncat(out, value ? value : "", cap - strlen(out) - 1);
        else if (part == 6) {
            strncat(out, value ? value : "", cap - strlen(out) - 1);
            if (port && *port) { strncat(out, ":", cap - strlen(out) - 1); strncat(out, port, cap - strlen(out) - 1); }
        } else if (part == 7) {
            strncat(out, hostname, cap - strlen(out) - 1);
            if (value && *value) { strncat(out, ":", cap - strlen(out) - 1); strncat(out, value, cap - strlen(out) - 1); }
        } else {
            strncat(out, host, cap - strlen(out) - 1);
        }
    } else {
        strncat(out, part == 2 ? (value ? value : "") : proto, cap - strlen(out) - 1);
    }
    if (part == 8) {
        if (value && value[0] != '/') {
            strncat(out, "/", cap - strlen(out) - 1);
            strncat(out, value, cap - strlen(out) - 1);
        } else {
            strncat(out, value ? value : "", cap - strlen(out) - 1);
        }
    } else {
        strncat(out, path, cap - strlen(out) - 1);
    }
    if (part == 9) {
        if (value && *value) {
            if (value[0] != '?') strncat(out, "?", cap - strlen(out) - 1);
            strncat(out, value, cap - strlen(out) - 1);
        }
    } else {
        strncat(out, search, cap - strlen(out) - 1);
    }
    if (part == 10) {
        if (value && *value) {
            if (value[0] != '#') strncat(out, "#", cap - strlen(out) - 1);
            strncat(out, value, cap - strlen(out) - 1);
        }
    } else {
        strncat(out, hash, cap - strlen(out) - 1);
    }
    for (i = 0; i <= 10; i++) free(cur[i]);
    return out;
}

static JSValue neko_location_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    const char *s;
    size_t len = 0;
    if (!neko_this_iface(ctx, this_val, NEKO_IF_Location, "Location"))
        return JS_EXCEPTION;
    if (neko_arg_string(ctx, val, &s, &len) < 0)
        return JS_EXCEPTION;
    if (attr_id == NEKO_ATTR_Location_href) {
        char *url = neko_strndup(s, len);
        char *resolved;
        JS_FreeCString(ctx, s);
        resolved = neko_url_resolve(js, js->url, url ? url : "");
        free(url);
        if (resolved) {
            neko_navigate(js, resolved);
            free(resolved);
        }
        return JS_UNDEFINED;
    }
    {
        int part = attr_id == NEKO_ATTR_Location_protocol ? 2 :
                   attr_id == NEKO_ATTR_Location_host ? 5 :
                   attr_id == NEKO_ATTR_Location_hostname ? 6 :
                   attr_id == NEKO_ATTR_Location_port ? 7 :
                   attr_id == NEKO_ATTR_Location_pathname ? 8 :
                   attr_id == NEKO_ATTR_Location_search ? 9 : 10;
        char *composed = neko_location_compose(js, part, s);
        char *resolved;
        JS_FreeCString(ctx, s);
        if (!composed)
            return JS_UNDEFINED;
        resolved = neko_url_resolve(js, js->url, composed);
        free(composed);
        if (resolved) {
            neko_navigate(js, resolved);
            free(resolved);
        }
    }
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------------- */
/* History                                                                   */
/* ------------------------------------------------------------------------- */

static void neko_history_free_entries(neko_js_t *js)
{
    int i;
    for (i = 0; i < js->history_count; i++) {
        free(js->history[i].url);
        if (js->history[i].state_idx >= 0)
            neko_unhold(js, "misc", js->history[i].state_idx);
    }
    js->history_count = 0;
    js->history_index = -1;
}

void neko_history_reset(neko_js_t *js)
{
    neko_history_entry_t *e;
    if (!js)
        return;
    neko_history_free_entries(js);
    if (!js->history) {
        js->history_cap = 8;
        js->history = (neko_history_entry_t *)calloc((size_t)js->history_cap, sizeof(*js->history));
        if (!js->history)
            return;
    }
    e = &js->history[0];
    e->url = neko_strdup(js->url ? js->url : "about:blank");
    e->state_idx = neko_hold(js, "misc", JS_UNDEFINED);
    js->history_count = 1;
    js->history_index = 0;
}

static int neko_history_ensure_cap(neko_js_t *js, int need)
{
    if (need <= js->history_cap)
        return 0;
    {
        int cap = js->history_cap ? js->history_cap * 2 : 8;
        neko_history_entry_t *p;
        while (cap < need) cap *= 2;
        p = (neko_history_entry_t *)realloc(js->history, (size_t)cap * sizeof(*p));
        if (!p)
            return -1;
        js->history = p;
        js->history_cap = cap;
    }
    return 0;
}

int neko_history_push(neko_js_t *js, JSValueConst state, const char *url, int replace)
{
    char *new_url = NULL;
    char *origin = NULL, *new_origin = NULL;
    int state_idx;
    if (js->history_count == 0 || js->history_index < 0)
        neko_history_reset(js);
    if (js->history_count == 0)
        return -1;
    if (url && *url) {
        new_url = neko_url_resolve(js, js->url, url);
        if (!new_url)
            return -1;
        origin = neko_url_origin_of(js->url ? js->url : "");
        new_origin = neko_url_origin_of(new_url);
        if (!origin || !new_origin || strcmp(origin, new_origin) != 0) {
            free(new_url);
            free(origin);
            free(new_origin);
            JS_ThrowDOMException(js->ctx, "SecurityError",
                                 "A history state object with URL '%s' cannot be created in a document with origin '%s'",
                                 url, js->origin);
            return -1;
        }
        free(origin);
        free(new_origin);
    } else {
        new_url = neko_strdup(js->url ? js->url : "about:blank");
    }
    state_idx = neko_hold(js, "misc", state);
    if (replace) {
        neko_history_entry_t *e = &js->history[js->history_index];
        free(e->url);
        e->url = new_url;
        if (e->state_idx >= 0)
            neko_unhold(js, "misc", e->state_idx);
        e->state_idx = state_idx;
    } else {
        int i;
        for (i = js->history_index + 1; i < js->history_count; i++) {
            free(js->history[i].url);
            if (js->history[i].state_idx >= 0)
                neko_unhold(js, "misc", js->history[i].state_idx);
        }
        js->history_count = js->history_index + 1;
        if (neko_history_ensure_cap(js, js->history_count + 1) < 0) {
            free(new_url);
            return -1;
        }
        js->history[js->history_count].url = new_url;
        js->history[js->history_count].state_idx = state_idx;
        js->history_count++;
        js->history_index = js->history_count - 1;
    }
    free(js->url);
    js->url = neko_strdup(new_url);
    /* new_url ownership was transferred to the history entry above; do not
     * free it here (that left the entry URL dangling and broke replaceState). */
    neko_update_origin(js);
    neko_url_changed(js);
    return 0;
}

int neko_history_length(neko_js_t *js)
{
    return js ? js->history_count : 0;
}

JSValue neko_history_state(neko_js_t *js)
{
    JSValue v;
    if (!js || js->history_count == 0 || js->history_index < 0)
        return JS_NULL;
    v = neko_held(js, "misc", js->history[js->history_index].state_idx);
    if (JS_IsUndefined(v))
        return JS_NULL;
    return v;
}

const char *neko_history_url_at(neko_js_t *js, int index)
{
    if (!js || index < 0 || index >= js->history_count)
        return NULL;
    return js->history[index].url;
}

int neko_history_index(neko_js_t *js)
{
    return js ? js->history_index : -1;
}

typedef struct {
    int state_idx;
    char *url;
} neko_popstate_task_t;

static void neko_popstate_task_run(neko_js_t *js, void *opaque)
{
    neko_popstate_task_t *t = (neko_popstate_task_t *)opaque;
    JSContext *ctx = js->ctx;
    JSValue ev = neko_event_new(js, "popstate", 0, 0);
    if (!JS_IsException(ev)) {
        JSValue state = neko_held(js, "misc", t->state_idx);
        JS_SetPropertyStr(ctx, ev, "state", JS_IsUndefined(state) ? JS_NULL : state);
        {
            neko_event_t *e = (neko_event_t *)neko_get_opaque(js, ev, NULL);
            int dp = 0;
            if (e) e->is_trusted = 1;
            (void)neko_event_dispatch(js, js->global, NULL, ev, &dp);
        }
        JS_FreeValue(ctx, ev);
    } else {
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    neko_run_jobs(js);
}

static void neko_popstate_task_free(void *opaque)
{
    neko_popstate_task_t *t = (neko_popstate_task_t *)opaque;
    free(t->url);
    free(t);
}

int neko_history_traverse(neko_js_t *js, int delta)
{
    int idx;
    if (!js)
        return -1;
    if (delta == 0) {
        if (js->host.navigate)
            js->host.navigate(js->host.user, js->url);
        return 0;
    }
    if (js->history_count == 0)
        return 0;
    idx = js->history_index + delta;
    if (idx < 0 || idx >= js->history_count)
        return 0;
    js->history_index = idx;
    free(js->url);
    js->url = neko_strdup(js->history[idx].url);
    neko_update_origin(js);
    neko_url_changed(js);
    {
        neko_popstate_task_t *t = (neko_popstate_task_t *)calloc(1, sizeof(*t));
        if (t) {
            JSValue st = neko_held(js, "misc", js->history[idx].state_idx);
            t->state_idx = neko_hold(js, "misc", st);
            JS_FreeValue(js->ctx, st);
            t->url = neko_strdup(js->history[idx].url);
            neko_task_post(js, neko_popstate_task_run, neko_popstate_task_free, t, "popstate");
        }
    }
    return 0;
}

int neko_js_history_traverse(neko_js_t *js, int delta)
{
    return neko_history_traverse(js, delta);
}

static JSValue neko_history_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    if (!neko_this_iface(ctx, this_val, NEKO_IF_History, "History"))
        return JS_EXCEPTION;
    if (attr_id == NEKO_ATTR_History_length)
        return JS_NewUint32(ctx, (uint32_t)js->history_count);
    if (attr_id == NEKO_ATTR_History_state)
        return neko_history_state(js);
    return JS_NewString(ctx, js->history_scroll_restoration ? js->history_scroll_restoration : "auto");
}

static JSValue neko_history_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    if (!neko_this_iface(ctx, this_val, NEKO_IF_History, "History"))
        return JS_EXCEPTION;
    if (attr_id == NEKO_ATTR_History_scrollRestoration) {
        const char *s;
        if (neko_arg_string(ctx, val, &s, NULL) < 0) return JS_EXCEPTION;
        if (strcmp(s, "auto") == 0 || strcmp(s, "manual") == 0) {
            free(js->history_scroll_restoration);
            js->history_scroll_restoration = neko_strdup(s);
        }
        JS_FreeCString(ctx, s);
    }
    return JS_UNDEFINED;
}

static JSValue neko_history_method(JSContext *ctx, JSValueConst this_val, int method_id,
                                   int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    if (!neko_this_iface(ctx, this_val, NEKO_IF_History, "History"))
        return JS_EXCEPTION;
    switch (method_id) {
    case NEKO_M_History_pushState:
    case NEKO_M_History_replaceState: {
        const char *url = NULL;
        size_t len = 0;
        char *url_copy = NULL;
        int r;
        if (argc < 2)
            return JS_ThrowTypeError(ctx, "pushState/replaceState: 2 arguments required");
        if (argc > 2 && !neko_is_nullish(argv[2])) {
            if (neko_arg_string(ctx, argv[2], &url, &len) < 0)
                return JS_EXCEPTION;
            url_copy = neko_strndup(url, len);
            JS_FreeCString(ctx, url);
        }
        r = neko_history_push(js, argv[0], url_copy,
                              method_id == NEKO_M_History_replaceState);
        free(url_copy);
        return r < 0 ? JS_EXCEPTION : JS_UNDEFINED;
    }
    case NEKO_M_History_back:
        return neko_history_traverse(js, -1) < 0 ? JS_EXCEPTION : JS_UNDEFINED;
    case NEKO_M_History_forward:
        return neko_history_traverse(js, 1) < 0 ? JS_EXCEPTION : JS_UNDEFINED;
    case NEKO_M_History_go: {
        int32_t delta = 0;
        if (argc > 0 && JS_ToInt32(ctx, &delta, argv[0]) < 0)
            return JS_EXCEPTION;
        return neko_history_traverse(js, delta) < 0 ? JS_EXCEPTION : JS_UNDEFINED;
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown History method %d", method_id);
}

/* ------------------------------------------------------------------------- */
/* Navigator / Screen                                                        */
/* ------------------------------------------------------------------------- */

static JSValue neko_navigator_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int w = 0, h = 0;
    double dpr = 1.0;
    if (!neko_this_iface(ctx, this_val, NEKO_IF_Navigator, "Navigator"))
        return JS_EXCEPTION;
    neko_viewport_metrics(js, &w, &h, &dpr);
    switch (attr_id) {
    case NEKO_ATTR_Navigator_userAgent: return JS_NewString(ctx, js->user_agent ? js->user_agent : "");
    case NEKO_ATTR_Navigator_appName: return JS_NewString(ctx, "Netscape");
    case NEKO_ATTR_Navigator_appVersion: {
        const char *ua = js->user_agent ? js->user_agent : "";
        const char *p = strstr(ua, "Mozilla/");
        return JS_NewString(ctx, p ? p + 8 : ua);
    }
    case NEKO_ATTR_Navigator_platform: return JS_NewString(ctx, js->platform ? js->platform : "Pixel Neko OS");
    case NEKO_ATTR_Navigator_product: return JS_NewString(ctx, "Gecko");
    case NEKO_ATTR_Navigator_vendor: return JS_NewString(ctx, "NekoBrowse");
    case NEKO_ATTR_Navigator_language: return JS_NewString(ctx, js->language ? js->language : "zh-CN");
    case NEKO_ATTR_Navigator_languages: {
        JSValue arr = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, arr, 0, JS_NewString(ctx, js->language ? js->language : "zh-CN"));
        JS_SetPropertyUint32(ctx, arr, 1, JS_NewString(ctx, "zh"));
        JS_SetPropertyUint32(ctx, arr, 2, JS_NewString(ctx, "en-US"));
        JS_SetPropertyUint32(ctx, arr, 3, JS_NewString(ctx, "en"));
        return arr;
    }
    case NEKO_ATTR_Navigator_onLine: return JS_NewBool(ctx, js->online);
    case NEKO_ATTR_Navigator_cookieEnabled: return JS_TRUE;
    case NEKO_ATTR_Navigator_hardwareConcurrency: return JS_NewUint32(ctx, 4);
    case NEKO_ATTR_Navigator_maxTouchPoints: return JS_NewInt32(ctx, 0);
    case NEKO_ATTR_Navigator_webdriver: return JS_FALSE;
    case NEKO_ATTR_Navigator_doNotTrack: return JS_NULL;
    default: break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Navigator attribute %d", attr_id);
}

static JSValue neko_screen_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int w = 0, h = 0;
    double dpr = 1.0;
    if (!neko_this_iface(ctx, this_val, NEKO_IF_Screen, "Screen"))
        return JS_EXCEPTION;
    neko_viewport_metrics(js, &w, &h, &dpr);
    switch (attr_id) {
    case NEKO_ATTR_Screen_width:
    case NEKO_ATTR_Screen_availWidth: return JS_NewUint32(ctx, (uint32_t)w);
    case NEKO_ATTR_Screen_height:
    case NEKO_ATTR_Screen_availHeight: return JS_NewUint32(ctx, (uint32_t)h);
    case NEKO_ATTR_Screen_colorDepth:
    case NEKO_ATTR_Screen_pixelDepth: return JS_NewUint32(ctx, 24);
    default: break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Screen attribute %d", attr_id);
}

static JSValue neko_navigator_send_beacon(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    const char *url;
    char *abs;
    char *body = NULL;
    size_t body_len = 0;
    int ok = 0;
    if (!neko_this_iface(ctx, this_val, NEKO_IF_Navigator, "Navigator.sendBeacon"))
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "sendBeacon: 1 argument required");
    if (neko_arg_string(ctx, argv[0], &url, NULL) < 0)
        return JS_EXCEPTION;
    abs = neko_url_resolve(js, js->url, url);
    JS_FreeCString(ctx, url);
    if (!abs)
        return JS_FALSE;
    if (argc > 1 && !neko_is_nullish(argv[1]))
        body = neko_value_to_utf8(ctx, argv[1], &body_len);
    {
        neko_js_http_request_t req;
        neko_js_http_header_t hdr;
        memset(&req, 0, sizeof(req));
        hdr.name = "Content-Type";
        hdr.value = "text/plain;charset=UTF-8";
        req.request_id = js->next_request_id++;
        req.method = "POST";
        req.url = abs;
        req.headers = body ? &hdr : NULL;
        req.header_count = body ? 1 : 0;
        req.body = body;
        req.body_len = body_len;
        req.credentials = "include";
        js->stats.fetch_count++;
        if (js->host.fetch_start) {
            ok = js->host.fetch_start(js->host.user, &req) == 0;
        } else if (js->host.fetch_sync) {
            neko_js_http_response_t res;
            memset(&res, 0, sizeof(res));
            ok = js->host.fetch_sync(js->host.user, &req, &res) == 0 && !res.error;
            if (js->host.fetch_free)
                js->host.fetch_free(js->host.user, res.free_handle);
        }
    }
    free(body);
    free(abs);
    return JS_NewBool(ctx, ok);
}

/* ------------------------------------------------------------------------- */
/* Storage                                                                   */
/* ------------------------------------------------------------------------- */

static const char *neko_storage_origin(neko_js_t *js)
{
    return js->origin[0] ? js->origin : "null";
}

static char *neko_storage_get_value(neko_js_t *js, int area, const char *key)
{
    const char *origin = neko_storage_origin(js);
    if (js->host.storage_get) {
        char buf[4096];
        int n = js->host.storage_get(js->host.user, area, origin, key, buf, sizeof(buf));
        if (n < 0)
            return NULL;
        if ((size_t)n >= sizeof(buf)) {
            char *big = (char *)malloc((size_t)n + 1);
            if (!big)
                return NULL;
            if (js->host.storage_get(js->host.user, area, origin, key, big, (size_t)n + 1) < 0) {
                free(big);
                return NULL;
            }
            return big;
        }
        return neko_strndup(buf, (size_t)n);
    }
    {
        neko_storage_kv_t *kv;
        for (kv = js->storage_head; kv; kv = kv->next) {
            if (kv->area == area && kv->origin && strcmp(kv->origin, origin) == 0 &&
                strcmp(kv->key, key) == 0)
                return neko_strdup(kv->value ? kv->value : "");
        }
    }
    return NULL;
}

static void neko_storage_set_value(neko_js_t *js, int area, const char *key, const char *value, size_t len)
{
    const char *origin = neko_storage_origin(js);
    if (js->host.storage_set) {
        js->host.storage_set(js->host.user, area, origin, key, value, len);
        return;
    }
    {
        neko_storage_kv_t *kv;
        for (kv = js->storage_head; kv; kv = kv->next) {
            if (kv->area == area && kv->origin && strcmp(kv->origin, origin) == 0 &&
                strcmp(kv->key, key) == 0) {
                if (!value) {
                    /* remove: unlink */
                    neko_storage_kv_t **pp = &js->storage_head;
                    while (*pp && *pp != kv) pp = &(*pp)->next;
                    if (*pp) *pp = kv->next;
                    free(kv->origin); free(kv->key); free(kv->value); free(kv);
                    return;
                }
                free(kv->value);
                kv->value = neko_strndup(value, len);
                return;
            }
        }
        if (!value)
            return;
        kv = (neko_storage_kv_t *)calloc(1, sizeof(*kv));
        if (!kv)
            return;
        kv->area = area;
        kv->origin = neko_strdup(origin);
        kv->key = neko_strdup(key);
        kv->value = neko_strndup(value, len);
        if (!kv->origin || !kv->key || !kv->value) {
            free(kv->origin); free(kv->key); free(kv->value); free(kv);
            return;
        }
        kv->next = js->storage_head;
        js->storage_head = kv;
    }
}

typedef struct {
    char **keys;
    size_t count, cap;
} neko_keyvec_t;

static void neko_keyvec_add(neko_keyvec_t *v, const char *key, size_t len)
{
    if (v->count >= v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 8;
        char **p = (char **)realloc(v->keys, cap * sizeof(*p));
        if (!p)
            return;
        v->keys = p;
        v->cap = cap;
    }
    v->keys[v->count++] = neko_strndup(key, len);
}

static void neko_storage_keys_cb(void *cb_user, const char *key, size_t len)
{
    neko_keyvec_add((neko_keyvec_t *)cb_user, key, len);
}

static void neko_storage_collect_keys(neko_js_t *js, int area, neko_keyvec_t *out)
{
    const char *origin = neko_storage_origin(js);
    memset(out, 0, sizeof(*out));
    if (js->host.storage_keys) {
        js->host.storage_keys(js->host.user, area, origin, neko_storage_keys_cb, out);
        return;
    }
    {
        neko_storage_kv_t *kv;
        for (kv = js->storage_head; kv; kv = kv->next) {
            if (kv->area == area && kv->origin && strcmp(kv->origin, origin) == 0)
                neko_keyvec_add(out, kv->key, strlen(kv->key));
        }
    }
}

static void neko_keyvec_free(neko_keyvec_t *v)
{
    size_t i;
    for (i = 0; i < v->count; i++)
        free(v->keys[i]);
    free(v->keys);
    memset(v, 0, sizeof(*v));
}

static JSValue neko_storage_proxy_get(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    JSAtom atom;
    JSValue v;
    char *key;
    int iface = -1;
    void *op;
    if (!JS_IsString(prop)) {
        atom = JS_ValueToAtom(ctx, prop);
        v = JS_GetProperty(ctx, target, atom);
        JS_FreeAtom(ctx, atom);
        return v;
    }
    atom = JS_ValueToAtom(ctx, prop);
    v = JS_GetProperty(ctx, target, atom);
    JS_FreeAtom(ctx, atom);
    if (!JS_IsUndefined(v))
        return v;
    JS_FreeValue(ctx, v);
    op = neko_get_opaque(js, target, &iface);
    if (!op || iface != NEKO_IF_Storage) {
        return JS_UNDEFINED;
    }
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    {
        neko_storage_t *st = (neko_storage_t *)op;
        char *val = neko_storage_get_value(js, st->area, key);
        free(key);
        if (!val)
            return JS_UNDEFINED;
        v = JS_NewString(ctx, val);
        free(val);
        return v;
    }
}

static JSValue neko_storage_proxy_set(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue val = argc > 2 ? argv[2] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op;
    char *key, *s;
    size_t len = 0;
    if (!JS_IsString(prop))
        return JS_TRUE;
    op = neko_get_opaque(js, target, &iface);
    if (!op || iface != NEKO_IF_Storage)
        return JS_TRUE;
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    if (strcmp(key, "length") == 0) {
        free(key);
        return JS_TRUE;
    }
    s = neko_value_to_utf8(ctx, val, &len);
    if (!s) {
        free(key);
        return JS_EXCEPTION;
    }
    {
        neko_storage_t *st = (neko_storage_t *)op;
        neko_storage_set_value(js, st->area, key, s, len);
    }
    free(key);
    free(s);
    return JS_TRUE;
}

static JSValue neko_storage_proxy_delete(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op;
    char *key;
    if (!JS_IsString(prop))
        return JS_TRUE;
    op = neko_get_opaque(js, target, &iface);
    if (!op || iface != NEKO_IF_Storage)
        return JS_TRUE;
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    {
        neko_storage_t *st = (neko_storage_t *)op;
        neko_storage_set_value(js, st->area, key, NULL, 0);
    }
    free(key);
    return JS_TRUE;
}

static JSValue neko_storage_proxy_own_keys(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op = neko_get_opaque(js, target, &iface);
    JSValue arr = JS_NewArray(ctx);
    uint32_t n = 0;
    if (op && iface == NEKO_IF_Storage) {
        neko_keyvec_t keys;
        size_t i;
        neko_storage_collect_keys(js, ((neko_storage_t *)op)->area, &keys);
        for (i = 0; i < keys.count; i++) {
            JS_SetPropertyUint32(ctx, arr, n++, JS_NewString(ctx, keys.keys[i]));
        }
        neko_keyvec_free(&keys);
    }
    return arr;
}

static JSValue neko_storage_proxy_desc(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op = neko_get_opaque(js, target, &iface);
    char *key, *val;
    JSValue obj;
    if (!op || iface != NEKO_IF_Storage || !JS_IsString(prop))
        return JS_UNDEFINED;
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    val = neko_storage_get_value(js, ((neko_storage_t *)op)->area, key);
    free(key);
    if (!val)
        return JS_UNDEFINED;
    obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "value", JS_NewString(ctx, val));
    free(val);
    JS_SetPropertyStr(ctx, obj, "writable", JS_TRUE);
    JS_SetPropertyStr(ctx, obj, "enumerable", JS_TRUE);
    JS_SetPropertyStr(ctx, obj, "configurable", JS_TRUE);
    return obj;
}

static JSValue neko_storage_proxy_has(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op = neko_get_opaque(js, target, &iface);
    JSAtom atom;
    int has;
    char *key, *val;
    if (!op || iface != NEKO_IF_Storage || !JS_IsString(prop))
        return JS_FALSE;
    atom = JS_ValueToAtom(ctx, prop);
    has = JS_HasProperty(ctx, target, atom);
    JS_FreeAtom(ctx, atom);
    if (has > 0)
        return JS_TRUE;
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    val = neko_storage_get_value(js, ((neko_storage_t *)op)->area, key);
    free(key);
    if (val) {
        free(val);
        return JS_TRUE;
    }
    return JS_FALSE;
}

static JSValue neko_storage_handler_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->storage_handler)) {
        js->storage_handler = neko_make_proxy_handler(js, neko_storage_proxy_get,
            neko_storage_proxy_set, neko_storage_proxy_delete,
            neko_storage_proxy_own_keys, neko_storage_proxy_desc, neko_storage_proxy_has);
        neko_protect(js, js->storage_handler);
    }
    return js->storage_handler;
}

static JSValue neko_storage_create(neko_js_t *js, int area)
{
    JSContext *ctx = js->ctx;
    neko_storage_t *st = NULL;
    JSValue raw, proxy;
    raw = neko_new_wrapper(js, NEKO_IF_Storage, sizeof(neko_storage_t), (void **)&st);
    if (JS_IsException(raw))
        return raw;
    st->js = js;
    st->area = area;
    proxy = neko_new_proxy(js, raw, neko_storage_handler_get(js));
    JS_FreeValue(ctx, raw);
    if (JS_IsException(proxy))
        return proxy;
    if (area == 0)
        js->storage_local_obj = proxy;
    else
        js->storage_session_obj = proxy;
    neko_protect(js, proxy);
    return JS_DupValue(ctx, proxy);
}

JSValue neko_storage_get(neko_js_t *js, int area)
{
    JSValue *slot = area == 0 ? &js->storage_local_obj : &js->storage_session_obj;
    if (JS_IsUndefined(*slot))
        return neko_storage_create(js, area);
    return JS_DupValue(js->ctx, *slot);
}

static JSValue neko_storage_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_storage_t *st = (neko_storage_t *)neko_this_iface(ctx, this_val, NEKO_IF_Storage, "Storage");
    neko_keyvec_t keys;
    if (!st)
        return JS_EXCEPTION;
    if (attr_id != NEKO_ATTR_Storage_length)
        return JS_ThrowTypeError(ctx, "Unknown Storage attribute");
    neko_storage_collect_keys(js, st->area, &keys);
    {
        JSValue r = JS_NewUint32(ctx, (uint32_t)keys.count);
        neko_keyvec_free(&keys);
        return r;
    }
}

static JSValue neko_storage_method(JSContext *ctx, JSValueConst this_val, int method_id,
                                   int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_storage_t *st = (neko_storage_t *)neko_this_iface(ctx, this_val, NEKO_IF_Storage, "Storage");
    if (!st)
        return JS_EXCEPTION;
    switch (method_id) {
    case NEKO_M_Storage_key: {
        uint32_t idx = 0;
        neko_keyvec_t keys;
        JSValue r = JS_NULL;
        if (argc < 1) return JS_NULL;
        if (neko_arg_u32(ctx, argv[0], &idx) < 0) return JS_EXCEPTION;
        neko_storage_collect_keys(js, st->area, &keys);
        if (idx < keys.count)
            r = JS_NewString(ctx, keys.keys[idx]);
        neko_keyvec_free(&keys);
        return r;
    }
    case NEKO_M_Storage_getItem:
    case NEKO_M_Storage_removeItem: {
        const char *key;
        size_t len = 0;
        char tmp[512];
        if (argc < 1) return JS_NULL;
        if (neko_arg_string(ctx, argv[0], &key, &len) < 0) return JS_EXCEPTION;
        if (len >= sizeof(tmp))
            len = sizeof(tmp) - 1;
        memcpy(tmp, key, len);
        tmp[len] = 0;
        JS_FreeCString(ctx, key);
        if (method_id == NEKO_M_Storage_removeItem) {
            neko_storage_set_value(js, st->area, tmp, NULL, 0);
            return JS_UNDEFINED;
        }
        {
            char *val = neko_storage_get_value(js, st->area, tmp);
            JSValue r;
            if (!val)
                return JS_NULL;
            r = JS_NewString(ctx, val);
            free(val);
            return r;
        }
    }
    case NEKO_M_Storage_setItem: {
        const char *key, *val;
        size_t klen = 0, vlen = 0;
        char *k, *v;
        if (argc < 2)
            return JS_ThrowTypeError(ctx, "setItem: 2 arguments required");
        if (neko_arg_string(ctx, argv[0], &key, &klen) < 0)
            return JS_EXCEPTION;
        if (neko_arg_string(ctx, argv[1], &val, &vlen) < 0) {
            JS_FreeCString(ctx, key);
            return JS_EXCEPTION;
        }
        k = neko_strndup(key, klen);
        v = neko_strndup(val, vlen);
        JS_FreeCString(ctx, key);
        JS_FreeCString(ctx, val);
        if (k && v)
            neko_storage_set_value(js, st->area, k, v, vlen);
        free(k); free(v);
        return JS_UNDEFINED;
    }
    case NEKO_M_Storage_clear: {
        neko_keyvec_t keys;
        size_t i;
        neko_storage_collect_keys(js, st->area, &keys);
        for (i = 0; i < keys.count; i++)
            neko_storage_set_value(js, st->area, keys.keys[i], NULL, 0);
        neko_keyvec_free(&keys);
        return JS_UNDEFINED;
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Storage method %d", method_id);
}

/* ------------------------------------------------------------------------- */
/* Console                                                                   */
/* ------------------------------------------------------------------------- */

static JSValue neko_console_root_object(neko_js_t *js, const char *slot)
{
    JSContext *ctx = js->ctx;
    JSValue o = JS_GetPropertyStr(ctx, js->root, slot);
    if (!JS_IsObject(o)) {
        JS_FreeValue(ctx, o);
        o = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, js->root, slot, JS_DupValue(ctx, o));
    }
    return o;
}

static JSValue neko_console_method(JSContext *ctx, JSValueConst this_val, int method_id,
                                   int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int level = NEKO_JS_CONSOLE_LOG;
    if (!neko_this_iface(ctx, this_val, NEKO_IF_Console, "Console"))
        return JS_EXCEPTION;
    switch (method_id) {
    case NEKO_M_Console_log:
    case NEKO_M_Console_dir:
    case NEKO_M_Console_dirxml:
    case NEKO_M_Console_table:
    case NEKO_M_Console_group:
    case NEKO_M_Console_groupCollapsed:
    case NEKO_M_Console_trace:
        level = NEKO_JS_CONSOLE_LOG;
        break;
    case NEKO_M_Console_info:
        level = NEKO_JS_CONSOLE_INFO;
        break;
    case NEKO_M_Console_warn:
        level = NEKO_JS_CONSOLE_WARN;
        break;
    case NEKO_M_Console_error:
        level = NEKO_JS_CONSOLE_ERROR;
        break;
    case NEKO_M_Console_debug:
        level = NEKO_JS_CONSOLE_DEBUG;
        break;
    case NEKO_M_Console_groupEnd:
        return JS_UNDEFINED;
    case NEKO_M_Console_clear:
        neko_js_console_clear(js);
        return JS_UNDEFINED;
    case NEKO_M_Console_assert: {
        int cond = 0;
        if (argc < 1 || JS_ToBool(ctx, argv[0]) <= 0) {
            JSValue msg = argc > 1 ? neko_console_format_args(js, argc - 1, argv + 1) : JS_NewString(ctx, "");
            const char *text = JS_ToCString(ctx, msg);
            neko_console_logf(js, NEKO_JS_CONSOLE_ERROR, "Assertion failed: %s", text ? text : "");
            if (text) JS_FreeCString(ctx, text);
            JS_FreeValue(ctx, msg);
        }
        (void)cond;
        return JS_UNDEFINED;
    }
    case NEKO_M_Console_count:
    case NEKO_M_Console_countReset:
    case NEKO_M_Console_time:
    case NEKO_M_Console_timeEnd: {
        const char *label = "default";
        char *lcopy = NULL;
        JSValue obj, cur;
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            size_t len = 0;
            if (neko_arg_string(ctx, argv[0], &label, &len) < 0)
                return JS_EXCEPTION;
            lcopy = neko_strndup(label, len);
            JS_FreeCString(ctx, label);
            label = lcopy ? lcopy : "default";
        }
        if (method_id == NEKO_M_Console_count || method_id == NEKO_M_Console_countReset) {
            int32_t n = 0;
            obj = neko_console_root_object(js, "console_counts");
            cur = JS_GetPropertyStr(ctx, obj, label);
            if (!JS_IsUndefined(cur))
                JS_ToInt32(ctx, &n, cur);
            JS_FreeValue(ctx, cur);
            n = method_id == NEKO_M_Console_countReset ? 0 : n + 1;
            JS_SetPropertyStr(ctx, obj, label, JS_NewInt32(ctx, n));
            JS_FreeValue(ctx, obj);
            if (method_id == NEKO_M_Console_count)
                neko_console_logf(js, NEKO_JS_CONSOLE_LOG, "%s: %d", label, n);
        } else {
            double t = (double)neko_now_ms(js);
            obj = neko_console_root_object(js, "console_times");
            if (method_id == NEKO_M_Console_time) {
                JS_SetPropertyStr(ctx, obj, label, JS_NewFloat64(ctx, t));
            } else {
                cur = JS_GetPropertyStr(ctx, obj, label);
                if (!JS_IsUndefined(cur)) {
                    double start = 0;
                    JS_ToFloat64(ctx, &start, cur);
                    neko_console_logf(js, NEKO_JS_CONSOLE_LOG, "%s: %.2f ms", label, t - start);
                }
                JS_FreeValue(ctx, cur);
            }
            JS_FreeValue(ctx, obj);
        }
        free(lcopy);
        return JS_UNDEFINED;
    }
    default:
        return JS_ThrowTypeError(ctx, "Unknown Console method %d", method_id);
    }
    {
        JSValue msg = neko_console_format_args(js, argc, argv);
        const char *text;
        size_t len = 0;
        if (JS_IsException(msg))
            return JS_EXCEPTION;
        text = JS_ToCStringLen(ctx, &len, msg);
        if (text) {
            neko_console_write(js, level, text, len);
            JS_FreeCString(ctx, text);
        }
        JS_FreeValue(ctx, msg);
    }
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------------- */
/* Performance                                                               */
/* ------------------------------------------------------------------------- */

static JSValue neko_perf_entries_arr(neko_js_t *js, int create)
{
    JSContext *ctx = js->ctx;
    JSValue arr = JS_GetPropertyStr(ctx, js->root, "perf_entries");
    if (!JS_IsArray(arr)) {
        JS_FreeValue(ctx, arr);
        if (!create)
            return JS_UNDEFINED;
        arr = JS_NewArray(ctx);
        JS_SetPropertyStr(ctx, js->root, "perf_entries", JS_DupValue(ctx, arr));
    }
    return arr;
}

static void neko_perf_push(neko_js_t *js, JSValueConst entry)
{
    JSValue arr = neko_perf_entries_arr(js, 1);
    int32_t len = 0;
    JSValue lv = JS_GetPropertyStr(js->ctx, arr, "length");
    JS_ToInt32(js->ctx, &len, lv);
    JS_FreeValue(js->ctx, lv);
    JS_SetPropertyUint32(js->ctx, arr, (uint32_t)len, JS_DupValue(js->ctx, entry));
    JS_FreeValue(js->ctx, arr);
}

static double neko_perf_find_mark(neko_js_t *js, const char *name, int *found)
{
    JSContext *ctx = js->ctx;
    JSValue arr = neko_perf_entries_arr(js, 0);
    double start = 0;
    int32_t len = 0, i;
    *found = 0;
    if (JS_IsUndefined(arr))
        return 0;
    {
        JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
        JS_ToInt32(ctx, &len, lv);
        JS_FreeValue(ctx, lv);
    }
    for (i = 0; i < len; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        JSValue et = JS_GetPropertyStr(ctx, e, "entryType");
        JSValue nm = JS_GetPropertyStr(ctx, e, "name");
        const char *ets = JS_ToCString(ctx, et);
        const char *nms = JS_ToCString(ctx, nm);
        if (ets && nms && strcmp(ets, "mark") == 0 && strcmp(nms, name) == 0) {
            JSValue st = JS_GetPropertyStr(ctx, e, "startTime");
            JS_ToFloat64(ctx, &start, st);
            JS_FreeValue(ctx, st);
            *found = 1;
        }
        if (ets) JS_FreeCString(ctx, ets);
        if (nms) JS_FreeCString(ctx, nms);
        JS_FreeValue(ctx, et);
        JS_FreeValue(ctx, nm);
        JS_FreeValue(ctx, e);
        if (*found) break;
    }
    JS_FreeValue(ctx, arr);
    return start;
}

static JSValue neko_perf_entries_filter(neko_js_t *js, const char *name, const char *type)
{
    JSContext *ctx = js->ctx;
    JSValue src = neko_perf_entries_arr(js, 0);
    JSValue out = JS_NewArray(ctx);
    int32_t len = 0, i;
    uint32_t n = 0;
    if (JS_IsUndefined(src))
        return out;
    {
        JSValue lv = JS_GetPropertyStr(ctx, src, "length");
        JS_ToInt32(ctx, &len, lv);
        JS_FreeValue(ctx, lv);
    }
    for (i = 0; i < len; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, src, (uint32_t)i);
        int match = 1;
        if (name && *name) {
            JSValue nm = JS_GetPropertyStr(ctx, e, "name");
            const char *nms = JS_ToCString(ctx, nm);
            match = nms && strcmp(nms, name) == 0;
            if (nms) JS_FreeCString(ctx, nms);
            JS_FreeValue(ctx, nm);
        }
        if (match && type && *type) {
            JSValue et = JS_GetPropertyStr(ctx, e, "entryType");
            const char *ets = JS_ToCString(ctx, et);
            match = ets && strcmp(ets, type) == 0;
            if (ets) JS_FreeCString(ctx, ets);
            JS_FreeValue(ctx, et);
        }
        if (match)
            JS_SetPropertyUint32(ctx, out, n++, e);
        else
            JS_FreeValue(ctx, e);
    }
    JS_FreeValue(ctx, src);
    return out;
}

static JSValue neko_perf_make_entry(JSContext *ctx, const char *type, const char *name,
                                    double start, double duration)
{
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "name", JS_NewString(ctx, name ? name : ""));
    JS_SetPropertyStr(ctx, obj, "entryType", JS_NewString(ctx, type));
    JS_SetPropertyStr(ctx, obj, "startTime", JS_NewFloat64(ctx, start));
    JS_SetPropertyStr(ctx, obj, "duration", JS_NewFloat64(ctx, duration));
    return obj;
}

static JSValue neko_performance_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    if (!neko_this_iface(ctx, this_val, NEKO_IF_Performance, "Performance"))
        return JS_EXCEPTION;
    if (attr_id == NEKO_ATTR_Performance_timeOrigin)
        return JS_NewFloat64(ctx, js->time_origin_ms);
    return JS_ThrowTypeError(ctx, "Unknown Performance attribute");
}

static JSValue neko_performance_method(JSContext *ctx, JSValueConst this_val, int method_id,
                                       int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    if (!neko_this_iface(ctx, this_val, NEKO_IF_Performance, "Performance"))
        return JS_EXCEPTION;
    switch (method_id) {
    case NEKO_M_Performance_now:
        return JS_NewFloat64(ctx, neko_perf_now(js));
    case NEKO_M_Performance_mark: {
        const char *name;
        double start = neko_perf_now(js);
        JSValue entry;
        size_t len = 0;
        if (argc < 1) return JS_ThrowTypeError(ctx, "mark: 1 argument required");
        if (neko_arg_string(ctx, argv[0], &name, &len) < 0) return JS_EXCEPTION;
        if (argc > 1 && JS_IsObject(argv[1])) {
            JSValue v = JS_GetPropertyStr(ctx, argv[1], "startTime");
            if (!JS_IsException(v) && !JS_IsUndefined(v))
                JS_ToFloat64(ctx, &start, v);
            JS_FreeValue(ctx, v);
        }
        {
            char *n = neko_strndup(name, len);
            entry = neko_perf_make_entry(ctx, "mark", n ? n : "", start, 0);
            free(n);
        }
        JS_FreeCString(ctx, name);
        neko_perf_push(js, entry);
        JS_FreeValue(ctx, entry);
        return JS_UNDEFINED;
    }
    case NEKO_M_Performance_measure: {
        const char *name;
        size_t len = 0;
        double start = 0, end = neko_perf_now(js);
        int found = 0;
        JSValue entry;
        if (argc < 1) return JS_ThrowTypeError(ctx, "measure: 1 argument required");
        if (neko_arg_string(ctx, argv[0], &name, &len) < 0) return JS_EXCEPTION;
        if (argc > 1 && !neko_is_nullish(argv[1])) {
            const char *sm;
            if (neko_arg_string(ctx, argv[1], &sm, NULL) == 0) {
                start = neko_perf_find_mark(js, sm, &found);
                JS_FreeCString(ctx, sm);
                if (!found) start = 0;
            } else {
                JSValue e = JS_GetException(ctx);
                JS_FreeValue(ctx, e);
            }
        } else {
            found = 1;
        }
        if (argc > 2 && !neko_is_nullish(argv[2])) {
            const char *em;
            if (neko_arg_string(ctx, argv[2], &em, NULL) == 0) {
                int ef = 0;
                end = neko_perf_find_mark(js, em, &ef);
                JS_FreeCString(ctx, em);
                if (!ef) end = neko_perf_now(js);
            } else {
                JSValue e = JS_GetException(ctx);
                JS_FreeValue(ctx, e);
            }
        }
        {
            char *n = neko_strndup(name, len);
            entry = neko_perf_make_entry(ctx, "measure", n ? n : "", start, end - start);
            free(n);
        }
        JS_FreeCString(ctx, name);
        neko_perf_push(js, entry);
        JS_FreeValue(ctx, entry);
        return JS_UNDEFINED;
    }
    case NEKO_M_Performance_getEntries:
        return neko_perf_entries_filter(js, NULL, NULL);
    case NEKO_M_Performance_getEntriesByName: {
        const char *name = "";
        const char *type = "";
        size_t nl = 0, tl = 0;
        JSValue r;
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            if (neko_arg_string(ctx, argv[0], &name, &nl) < 0) return JS_EXCEPTION;
        }
        if (argc > 1 && !neko_is_nullish(argv[1])) {
            if (neko_arg_string(ctx, argv[1], &type, &tl) < 0) {
                if (argc > 0 && !neko_is_nullish(argv[0])) JS_FreeCString(ctx, name);
                return JS_EXCEPTION;
            }
        }
        {
            char *n = neko_strndup(name, nl), *t = neko_strndup(type, tl);
            r = neko_perf_entries_filter(js, n, t);
            free(n); free(t);
        }
        if (argc > 0 && !neko_is_nullish(argv[0])) JS_FreeCString(ctx, name);
        if (argc > 1 && !neko_is_nullish(argv[1])) JS_FreeCString(ctx, type);
        return r;
    }
    case NEKO_M_Performance_getEntriesByType: {
        const char *type = "";
        size_t tl = 0;
        JSValue r;
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            if (neko_arg_string(ctx, argv[0], &type, &tl) < 0) return JS_EXCEPTION;
        }
        {
            char *t = neko_strndup(type, tl);
            r = neko_perf_entries_filter(js, NULL, t);
            free(t);
        }
        if (argc > 0 && !neko_is_nullish(argv[0])) JS_FreeCString(ctx, type);
        return r;
    }
    case NEKO_M_Performance_clearMarks:
    case NEKO_M_Performance_clearMeasures: {
        const char *name = "";
        size_t nl = 0;
        JSContext *c = ctx;
        JSValue src, out;
        int32_t len = 0, i;
        uint32_t n = 0;
        int want_type = method_id == NEKO_M_Performance_clearMarks ? 0 : 1;
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            if (neko_arg_string(ctx, argv[0], &name, &nl) < 0) return JS_EXCEPTION;
        }
        src = neko_perf_entries_arr(js, 0);
        out = JS_NewArray(c);
        if (!JS_IsUndefined(src)) {
            JSValue lv = JS_GetPropertyStr(c, src, "length");
            JS_ToInt32(c, &len, lv);
            JS_FreeValue(c, lv);
            for (i = 0; i < len; i++) {
                JSValue e = JS_GetPropertyUint32(c, src, (uint32_t)i);
                JSValue et = JS_GetPropertyStr(c, e, "entryType");
                JSValue nm = JS_GetPropertyStr(c, e, "name");
                const char *ets = JS_ToCString(c, et);
                const char *nms = JS_ToCString(c, nm);
                int is_mark = ets && strcmp(ets, "mark") == 0;
                int is_measure = ets && strcmp(ets, "measure") == 0;
                int match_type = (want_type == 0) ? is_mark : is_measure;
                int match_name = (nl == 0) || (nms && strlen(nms) == nl && memcmp(nms, name, nl) == 0);
                if (match_type && match_name)
                    JS_FreeValue(c, e);
                else
                    JS_SetPropertyUint32(c, out, n++, e);
                if (ets) JS_FreeCString(c, ets);
                if (nms) JS_FreeCString(c, nms);
                JS_FreeValue(c, et);
                JS_FreeValue(c, nm);
            }
            JS_FreeValue(c, src);
        }
        JS_SetPropertyStr(c, js->root, "perf_entries", out);
        if (argc > 0 && !neko_is_nullish(argv[0])) JS_FreeCString(ctx, name);
        return JS_UNDEFINED;
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Performance method %d", method_id);
}

/* ------------------------------------------------------------------------- */
/* Crypto                                                                    */
/* ------------------------------------------------------------------------- */

static void neko_random_bytes(neko_js_t *js, uint8_t *out, size_t len)
{
    size_t i;
    if (js->host.random_bytes && js->host.random_bytes(js->host.user, out, len) == 0)
        return;
    {
        static uint64_t state = 0;
        if (state == 0)
            state = 0x9e3779b97f4a7c15ULL ^ (neko_now_ms(js) * 0xbf58476d1ce4e5b9ULL) ^ 0x1234567;
        for (i = 0; i < len; i++) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            out[i] = (uint8_t)(state >> 24);
        }
    }
}

static JSValue neko_crypto_get_random_values(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    size_t byte_offset = 0, byte_length = 0, bytes_per_element = 1, ab_size = 0;
    JSValue ab;
    uint8_t *buf;
    if (!neko_this_iface(ctx, this_val, NEKO_IF_Crypto, "Crypto.getRandomValues"))
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "getRandomValues: 1 argument required");
    if (JS_IsArrayBuffer(argv[0]))
        return JS_ThrowTypeError(ctx, "getRandomValues: argument is an ArrayBuffer, not an integer TypedArray");
    ab = JS_GetTypedArrayBuffer(ctx, argv[0], &byte_offset, &byte_length, &bytes_per_element);
    if (JS_IsException(ab)) {
        JSValue e = JS_GetException(ctx);
        JS_FreeValue(ctx, e);
        return JS_ThrowTypeError(ctx, "getRandomValues: argument is not an integer TypedArray");
    }
    buf = JS_GetArrayBuffer(ctx, &ab_size, ab);
    if (!buf) {
        JS_FreeValue(ctx, ab);
        return JS_ThrowTypeError(ctx, "getRandomValues: invalid buffer");
    }
    if (byte_length > 65536) {
        JS_FreeValue(ctx, ab);
        return JS_ThrowDOMException(ctx, "QuotaExceededError",
                                    "The ArrayBufferView's byte length exceeds 65536 bytes");
    }
    if (byte_offset + byte_length <= ab_size)
        neko_random_bytes(js, buf + byte_offset, byte_length);
    JS_FreeValue(ctx, ab);
    return JS_DupValue(ctx, argv[0]);
}

static JSValue neko_crypto_random_uuid(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    uint8_t b[16];
    char out[37];
    (void)this_val; (void)argc; (void)argv;
    if (!neko_this_iface(ctx, this_val, NEKO_IF_Crypto, "Crypto.randomUUID"))
        return JS_EXCEPTION;
    neko_random_bytes(js, b, sizeof(b));
    b[6] = (uint8_t)((b[6] & 0x0f) | 0x40);
    b[8] = (uint8_t)((b[8] & 0x3f) | 0x80);
    snprintf(out, sizeof(out),
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11],
             b[12], b[13], b[14], b[15]);
    return JS_NewString(ctx, out);
}

/* ------------------------------------------------------------------------- */
/* misc Window functions                                                     */
/* ------------------------------------------------------------------------- */

static JSValue neko_win_alert(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    char *s = argc > 0 ? neko_value_to_utf8(ctx, argv[0], NULL) : neko_strdup("");
    (void)this_val;
    if (js->host.alert)
        js->host.alert(js->host.user, s ? s : "");
    else
        neko_console_write(js, NEKO_JS_CONSOLE_WARN, s ? s : "", s ? strlen(s) : 0);
    free(s);
    return JS_UNDEFINED;
}

static JSValue neko_win_confirm(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    char *s = argc > 0 ? neko_value_to_utf8(ctx, argv[0], NULL) : neko_strdup("");
    int r = 0;
    (void)this_val;
    if (js->host.confirm)
        r = js->host.confirm(js->host.user, s ? s : "");
    free(s);
    return JS_NewBool(ctx, r);
}

static JSValue neko_win_prompt(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    char *s = argc > 0 ? neko_value_to_utf8(ctx, argv[0], NULL) : neko_strdup("");
    char *def = argc > 1 ? neko_value_to_utf8(ctx, argv[1], NULL) : NULL;
    char *res = NULL;
    JSValue r = JS_NULL;
    (void)this_val;
    if (js->host.prompt)
        res = js->host.prompt(js->host.user, s ? s : "", def ? def : "");
    if (res) {
        r = JS_NewString(ctx, res);
        free(res);
    }
    free(s);
    free(def);
    return r;
}

static JSValue neko_win_atob(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    const char *s;
    size_t len = 0, out_len = 0, i, o = 0;
    uint8_t *data, *utf8;
    JSValue r;
    (void)this_val;
    if (argc < 1) return JS_ThrowTypeError(ctx, "atob: 1 argument required");
    if (neko_arg_string(ctx, argv[0], &s, &len) < 0) return JS_EXCEPTION;
    data = neko_b64_decode(s, len, &out_len);
    JS_FreeCString(ctx, s);
    if (!data)
        return neko_dom_error(ctx, "InvalidCharacterError", "The string to be decoded is not correctly encoded.");
    utf8 = (uint8_t *)malloc(out_len * 2 + 1);
    if (!utf8) { free(data); return JS_ThrowInternalError(ctx, "out of memory"); }
    for (i = 0; i < out_len; i++) {
        uint8_t c = data[i];
        if (c < 0x80) utf8[o++] = c;
        else { utf8[o++] = (uint8_t)(0xc0 | (c >> 6)); utf8[o++] = (uint8_t)(0x80 | (c & 0x3f)); }
    }
    r = JS_NewStringLen(ctx, (const char *)utf8, o);
    free(utf8);
    free(data);
    return r;
}

static JSValue neko_win_btoa(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    const char *s;
    size_t len = 0, i, o = 0;
    uint8_t *bytes;
    char *b64;
    JSValue r;
    (void)this_val;
    if (argc < 1) return JS_ThrowTypeError(ctx, "btoa: 1 argument required");
    if (neko_arg_string(ctx, argv[0], &s, &len) < 0) return JS_EXCEPTION;
    bytes = (uint8_t *)malloc(len + 1);
    if (!bytes) { JS_FreeCString(ctx, s); return JS_ThrowInternalError(ctx, "out of memory"); }
    for (i = 0; i < len; ) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp;
        if (c < 0x80) { cp = c; i += 1; }
        else if ((c & 0xe0) == 0xc0 && i + 1 < len) {
            cp = ((uint32_t)(c & 0x1f) << 6) | (s[i + 1] & 0x3f); i += 2;
        } else if ((c & 0xf0) == 0xe0 && i + 2 < len) {
            cp = ((uint32_t)(c & 0x0f) << 12) | ((uint32_t)(s[i + 1] & 0x3f) << 6) | (s[i + 2] & 0x3f); i += 3;
        } else { cp = c; i += 1; }
        if (cp > 0xff) {
            free(bytes);
            JS_FreeCString(ctx, s);
            return neko_dom_error(ctx, "InvalidCharacterError",
                                  "The string to be encoded contains characters outside of the Latin1 range.");
        }
        bytes[o++] = (uint8_t)cp;
    }
    JS_FreeCString(ctx, s);
    b64 = neko_b64_encode(bytes, o);
    free(bytes);
    if (!b64)
        return JS_ThrowInternalError(ctx, "out of memory");
    r = JS_NewString(ctx, b64);
    free(b64);
    return r;
}

typedef struct {
    int data_hold;
    char *origin;
} neko_message_task_t;

static void neko_message_task_run(neko_js_t *js, void *opaque)
{
    neko_message_task_t *t = (neko_message_task_t *)opaque;
    JSContext *ctx = js->ctx;
    JSValue ev = neko_event_new(js, "message", 0, 0);
    if (!JS_IsException(ev)) {
        JSValue data = neko_held(js, "misc", t->data_hold);
        JSValue ports = JS_NewArray(ctx);
        int dp = 0;
        JS_SetPropertyStr(ctx, ev, "data", data);
        JS_SetPropertyStr(ctx, ev, "origin", JS_NewString(ctx, t->origin ? t->origin : ""));
        JS_SetPropertyStr(ctx, ev, "source", JS_NULL);
        JS_SetPropertyStr(ctx, ev, "ports", ports);
        (void)neko_event_dispatch(js, js->global, NULL, ev, &dp);
        JS_FreeValue(ctx, ev);
    } else {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
    }
    neko_run_jobs(js);
}

static void neko_message_task_free(void *opaque)
{
    neko_message_task_t *t = (neko_message_task_t *)opaque;
    free(t->origin);
    free(t);
}

static JSValue neko_win_post_message(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_message_task_t *t;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "postMessage: 1 argument required");
    t = (neko_message_task_t *)calloc(1, sizeof(*t));
    if (!t)
        return JS_ThrowInternalError(ctx, "out of memory");
    t->data_hold = neko_hold(js, "misc", argv[0]);
    t->origin = neko_strdup(js->origin[0] ? js->origin : "null");
    if (neko_task_post(js, neko_message_task_run, neko_message_task_free, t, "message") < 0) {
        neko_message_task_free(t);
        return JS_ThrowInternalError(ctx, "cannot queue message task");
    }
    return JS_UNDEFINED;
}

static int neko_media_query_match(neko_js_t *js, const char *query)
{
    int w = 0, h = 0;
    const char *p = query ? query : "";
    neko_viewport_metrics(js, &w, &h, NULL);
    if (!*p || strcmp(p, "all") == 0 || strcmp(p, "screen") == 0)
        return 1;
    while (*p) {
        if (strncmp(p, "min-width", 9) == 0) {
            const char *q = strchr(p, ':');
            double val;
            if (!q) break;
            val = strtod(q + 1, NULL);
            if ((double)w < val) return 0;
            p = q + 1;
        } else if (strncmp(p, "max-width", 9) == 0) {
            const char *q = strchr(p, ':');
            double val;
            if (!q) break;
            val = strtod(q + 1, NULL);
            if ((double)w > val) return 0;
            p = q + 1;
        } else if (strncmp(p, "min-height", 10) == 0) {
            const char *q = strchr(p, ':');
            double val;
            if (!q) break;
            val = strtod(q + 1, NULL);
            if ((double)h < val) return 0;
            p = q + 1;
        } else if (strncmp(p, "max-height", 10) == 0) {
            const char *q = strchr(p, ':');
            double val;
            if (!q) break;
            val = strtod(q + 1, NULL);
            if ((double)h > val) return 0;
            p = q + 1;
        } else if (strncmp(p, "prefers-color-scheme", 20) == 0) {
            if (strstr(p, "dark") && !strstr(p, "light")) return 0;
            p += 20;
        } else if (strncmp(p, "orientation", 11) == 0) {
            if (strstr(p, "portrait") && w > h) return 0;
            if (strstr(p, "landscape") && h > w) return 0;
            p += 11;
        } else if (strncmp(p, "min-resolution", 14) == 0 || strncmp(p, "prefers-reduced-motion", 22) == 0) {
            p += 14;
        } else {
            p++;
            continue;
        }
        while (*p && *p != ')') p++;
        if (*p == ')') p++;
    }
    return 1;
}

int neko_media_list_finalize(neko_js_t *js, int iface, void *opaque)
{
    neko_media_list_t *ml = (neko_media_list_t *)opaque;
    (void)js; (void)iface;
    free(ml->media);
    if (ml->listener_idx >= 0)
        neko_unhold(js, "misc", ml->listener_idx);
    return 0;
}

void neko_media_list_mark(neko_js_t *js, int iface, void *opaque, JS_MarkFunc *mark_func)
{
    (void)js; (void)iface; (void)opaque; (void)mark_func;
}

static JSValue neko_win_match_media(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    const char *query = "";
    size_t len = 0;
    neko_media_list_t *ml = NULL;
    JSValue obj;
    (void)this_val;
    if (argc > 0 && neko_arg_string(ctx, argv[0], &query, &len) < 0)
        return JS_EXCEPTION;
    obj = neko_new_wrapper(js, NEKO_IF_MediaQueryList, sizeof(neko_media_list_t), (void **)&ml);
    if (JS_IsException(obj))
        return obj;
    ml->media = neko_strndup(query, len);
    if (argc > 0)
        JS_FreeCString(ctx, query);
    ml->matches = neko_media_query_match(js, ml->media);
    ml->listener_idx = -1;
    ml->obj = JS_UNDEFINED;
    if (!ml->media) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowInternalError(ctx, "out of memory");
    }
    return obj;
}

static JSValue neko_win_get_computed_style(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *node = NULL;
    (void)this_val;
    if (argc < 1 || neko_arg_node(ctx, argv[0], &node, 0) < 0)
        return JS_ThrowTypeError(ctx, "getComputedStyle: argument is not an Element");
    return neko_style_get(js, node, 1);
}

static JSValue neko_selection_noop(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    return JS_UNDEFINED;
}

static JSValue neko_selection_tostring(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    return JS_NewString(ctx, "");
}

static JSValue neko_selection_contains(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    return JS_FALSE;
}

static JSValue neko_win_get_selection(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    JSValue o = JS_NewObject(ctx);
    (void)this_val; (void)argc; (void)argv;
    JS_SetPropertyStr(ctx, o, "rangeCount", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, o, "isCollapsed", JS_TRUE);
    JS_SetPropertyStr(ctx, o, "type", JS_NewString(ctx, "None"));
    JS_SetPropertyStr(ctx, o, "anchorNode", JS_NULL);
    JS_SetPropertyStr(ctx, o, "focusNode", JS_NULL);
    JS_SetPropertyStr(ctx, o, "anchorOffset", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, o, "focusOffset", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, o, "toString", JS_NewCFunction(ctx, neko_selection_tostring, "toString", 0));
    JS_SetPropertyStr(ctx, o, "removeAllRanges", JS_NewCFunction(ctx, neko_selection_noop, "removeAllRanges", 0));
    JS_SetPropertyStr(ctx, o, "addRange", JS_NewCFunction(ctx, neko_selection_noop, "addRange", 1));
    JS_SetPropertyStr(ctx, o, "collapse", JS_NewCFunction(ctx, neko_selection_noop, "collapse", 2));
    JS_SetPropertyStr(ctx, o, "selectAllChildren", JS_NewCFunction(ctx, neko_selection_noop, "selectAllChildren", 1));
    JS_SetPropertyStr(ctx, o, "containsNode", JS_NewCFunction(ctx, neko_selection_contains, "containsNode", 2));
    JS_SetPropertyStr(ctx, o, "getRangeAt", JS_NewCFunction(ctx, neko_selection_noop, "getRangeAt", 1));
    return o;
}

static JSValue neko_win_scroll(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    double x = 0, y = 0;
    (void)this_val;
    if (argc > 0 && JS_IsObject(argv[0])) {
        JSValue lv = JS_GetPropertyStr(ctx, argv[0], "left");
        JSValue tv = JS_GetPropertyStr(ctx, argv[0], "top");
        if (!JS_IsUndefined(lv) && !JS_IsException(lv)) JS_ToFloat64(ctx, &x, lv);
        if (!JS_IsUndefined(tv) && !JS_IsException(tv)) JS_ToFloat64(ctx, &y, tv);
        JS_FreeValue(ctx, lv);
        JS_FreeValue(ctx, tv);
    } else {
        if (argc > 0 && !neko_is_nullish(argv[0]))
            JS_ToFloat64(ctx, &x, argv[0]);
        if (argc > 1 && !neko_is_nullish(argv[1]))
            JS_ToFloat64(ctx, &y, argv[1]);
    }
    if (js->host.scroll)
        js->host.scroll(js->host.user, NULL, x, y);
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------------- */
/* dispatch routers                                                          */
/* ------------------------------------------------------------------------- */

JSValue neko_attr_get_webapi(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    if (attr_id <= NEKO_ATTR_Location_hash)
        return neko_location_attr_get(ctx, this_val, attr_id);
    if (attr_id <= NEKO_ATTR_History_scrollRestoration)
        return neko_history_attr_get(ctx, this_val, attr_id);
    if (attr_id <= NEKO_ATTR_Navigator_doNotTrack)
        return neko_navigator_attr_get(ctx, this_val, attr_id);
    if (attr_id <= NEKO_ATTR_Screen_pixelDepth)
        return neko_screen_attr_get(ctx, this_val, attr_id);
    if (attr_id <= NEKO_ATTR_Storage_length)
        return neko_storage_attr_get(ctx, this_val, attr_id);
    if (attr_id == NEKO_ATTR_Performance_timeOrigin)
        return neko_performance_attr_get(ctx, this_val, attr_id);
    if (attr_id <= NEKO_ATTR_URL_searchParams) {
        return neko_url_dispatch(ctx, this_val, attr_id, 0, JS_UNDEFINED, -1, 0, NULL);
    }
    if (attr_id == NEKO_ATTR_URLSearchParams_size)
        return neko_urlparams_dispatch(ctx, this_val, attr_id, 0, JS_UNDEFINED, -1, 0, NULL);
    if (attr_id == NEKO_ATTR_TextEncoder_encoding)
        return neko_textcodec_dispatch(ctx, this_val, NEKO_IF_TextEncoder, attr_id, 0,
                                       JS_UNDEFINED, -1, 0, NULL);
    if (attr_id <= NEKO_ATTR_TextDecoder_ignoreBOM)
        return neko_textcodec_dispatch(ctx, this_val, NEKO_IF_TextDecoder, attr_id, 0,
                                       JS_UNDEFINED, -1, 0, NULL);
    if (attr_id <= NEKO_ATTR_Response_headers)
        return neko_fetch_dispatch(ctx, this_val, attr_id, 0, JS_UNDEFINED, -1, 0, NULL);
    if (attr_id <= NEKO_ATTR_AbortController_signal)
        return neko_fetch_dispatch(ctx, this_val, attr_id, 0, JS_UNDEFINED, -1, 0, NULL);
    if (attr_id <= NEKO_ATTR_XMLHttpRequest_onloadend)
        return neko_fetch_dispatch(ctx, this_val, attr_id, 0, JS_UNDEFINED, -1, 0, NULL);
    if (attr_id >= NEKO_ATTR_IntersectionObserver_root && attr_id <= NEKO_ATTR_IntersectionObserver_thresholds)
        return neko_observers_dispatch(ctx, this_val, attr_id, 0, JS_UNDEFINED, -1, 0, NULL);
    return JS_ThrowTypeError(ctx, "Unknown web API attribute %d", attr_id);
}

JSValue neko_attr_set_webapi(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    if (attr_id <= NEKO_ATTR_Location_hash && attr_id != NEKO_ATTR_Location_origin)
        return neko_location_attr_set(ctx, this_val, attr_id, val);
    if (attr_id == NEKO_ATTR_History_scrollRestoration)
        return neko_history_attr_set(ctx, this_val, attr_id, val);
    if (attr_id <= NEKO_ATTR_Navigator_doNotTrack || attr_id <= NEKO_ATTR_Screen_pixelDepth ||
        attr_id <= NEKO_ATTR_Storage_length || attr_id == NEKO_ATTR_Performance_timeOrigin)
        return JS_UNDEFINED;
    if (attr_id >= NEKO_ATTR_URL_href && attr_id <= NEKO_ATTR_URL_searchParams) {
        if (attr_id == NEKO_ATTR_URL_searchParams)
            return JS_UNDEFINED;
        return neko_url_dispatch(ctx, this_val, attr_id, 1, val, -1, 0, NULL);
    }
    if (attr_id == NEKO_ATTR_URLSearchParams_size)
        return JS_UNDEFINED;
    if (attr_id <= NEKO_ATTR_TextDecoder_ignoreBOM)
        return JS_UNDEFINED;
    if (attr_id <= NEKO_ATTR_XMLHttpRequest_onloadend)
        return neko_fetch_dispatch(ctx, this_val, attr_id, 1, val, -1, 0, NULL);
    if (attr_id >= NEKO_ATTR_IntersectionObserver_root && attr_id <= NEKO_ATTR_IntersectionObserver_thresholds)
        return JS_UNDEFINED;
    return JS_UNDEFINED;
}

JSValue neko_method_webapi(JSContext *ctx, JSValueConst this_val, int method_id,
                           int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    if (method_id >= NEKO_M_Location_assign && method_id <= NEKO_M_Location_toString) {
        const char *url;
        char *abs;
        if (!neko_this_iface(ctx, this_val, NEKO_IF_Location, "Location"))
            return JS_EXCEPTION;
        if (method_id == NEKO_M_Location_reload) {
            if (js->host.navigate)
                js->host.navigate(js->host.user, js->url);
            return JS_UNDEFINED;
        }
        if (method_id == NEKO_M_Location_toString) {
            char *href = neko_url_component_of(js->url ? js->url : "about:blank", 0);
            JSValue r = JS_NewString(ctx, href ? href : "");
            free(href);
            return r;
        }
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "Location.assign: 1 argument required");
        if (neko_arg_string(ctx, argv[0], &url, NULL) < 0)
            return JS_EXCEPTION;
        abs = neko_url_resolve(js, js->url, url);
        JS_FreeCString(ctx, url);
        if (abs) {
            neko_navigate(js, abs);
            free(abs);
        }
        return JS_UNDEFINED;
    }
    if (method_id >= NEKO_M_History_pushState && method_id <= NEKO_M_History_go)
        return neko_history_method(ctx, this_val, method_id, argc, argv);
    if (method_id == NEKO_M_Navigator_sendBeacon)
        return neko_navigator_send_beacon(ctx, this_val, argc, argv);
    if (method_id >= NEKO_M_Storage_key && method_id <= NEKO_M_Storage_clear)
        return neko_storage_method(ctx, this_val, method_id, argc, argv);
    if (method_id >= NEKO_M_Console_log && method_id <= NEKO_M_Console_clear)
        return neko_console_method(ctx, this_val, method_id, argc, argv);
    if (method_id >= NEKO_M_Performance_now && method_id <= NEKO_M_Performance_clearMeasures)
        return neko_performance_method(ctx, this_val, method_id, argc, argv);
    if (method_id == NEKO_M_Crypto_getRandomValues)
        return neko_crypto_get_random_values(ctx, this_val, argc, argv);
    if (method_id == NEKO_M_Crypto_randomUUID)
        return neko_crypto_random_uuid(ctx, this_val, argc, argv);
    if (method_id == NEKO_M_URL_toString || method_id == NEKO_M_URL_toJSON)
        return neko_url_dispatch(ctx, this_val, -1, 0, JS_UNDEFINED, method_id, argc, argv);
    if (method_id >= NEKO_M_URLSearchParams_append && method_id <= NEKO_M_URLSearchParams_toString)
        return neko_urlparams_dispatch(ctx, this_val, -1, 0, JS_UNDEFINED, method_id, argc, argv);
    if (method_id >= NEKO_M_TextEncoder_encode && method_id <= NEKO_M_TextEncoder_encodeInto)
        return neko_textcodec_dispatch(ctx, this_val, NEKO_IF_TextEncoder, -1, 0, JS_UNDEFINED,
                                       method_id, argc, argv);
    if (method_id == NEKO_M_TextDecoder_decode)
        return neko_textcodec_dispatch(ctx, this_val, NEKO_IF_TextDecoder, -1, 0, JS_UNDEFINED,
                                       method_id, argc, argv);
    if (method_id >= NEKO_M_Headers_append && method_id <= NEKO_M_XMLHttpRequest_overrideMimeType)
        return neko_fetch_dispatch(ctx, this_val, -1, 0, JS_UNDEFINED, method_id, argc, argv);
    if (method_id >= NEKO_M_MutationObserver_observe && method_id <= NEKO_M_ResizeObserver_disconnect)
        return neko_observers_dispatch(ctx, this_val, -1, 0, JS_UNDEFINED, method_id, argc, argv);
    return JS_ThrowTypeError(ctx, "Unknown web API method %d", method_id);
}

/* ------------------------------------------------------------------------- */
/* window installation                                                       */
/* ------------------------------------------------------------------------- */

static void neko_win_def_func(neko_js_t *js, const char *name, JSCFunction *fn, int length)
{
    JS_SetPropertyStr(js->ctx, js->global, name, JS_NewCFunction(js->ctx, fn, name, length));
}

static JSValue neko_win_fetch(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    return neko_fetch_window_call(neko_js_from_ctx(ctx), argc, argv);
}

static JSValue neko_img_decode_fn(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, "HTMLImageElement.decode");
    JSValue global, promise_c, fn, res;
    size_t slen = 0;
    const char *sv;
    int ok;
    (void)argc;
    (void)argv;
    if (!node)
        return JS_EXCEPTION;
    sv = neko_dom_attr(node, "src", &slen);
    ok = (sv && slen > 0 && neko_img_src_supported(sv, slen)) ? 1 : 0;
    global = JS_GetGlobalObject(ctx);
    promise_c = JS_GetPropertyStr(ctx, global, "Promise");
    if (ok) {
        fn = JS_GetPropertyStr(ctx, promise_c, "resolve");
        res = JS_Call(ctx, fn, promise_c, 0, NULL);
    } else {
        JSValue err = JS_ThrowDOMException(ctx, "EncodingError", "The source image cannot be decoded.");
        JSValue exc = JS_GetException(ctx);
        (void)err;
        fn = JS_GetPropertyStr(ctx, promise_c, "reject");
        res = JS_Call(ctx, fn, promise_c, 1, &exc);
        JS_FreeValue(ctx, exc);
    }
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, promise_c);
    JS_FreeValue(ctx, global);
    (void)js;
    return res;
}

int neko_window_install(neko_js_t *js)
{
    JSContext *ctx = js->ctx;
    JSValue global = js->global;
    int i;
    static const struct { const char *name; JSCFunction *fn; int len; } funcs[] = {
        { "setTimeout", neko_win_set_timeout, 2 },
        { "setInterval", neko_win_set_interval, 2 },
        { "clearTimeout", neko_win_clear_timer, 1 },
        { "clearInterval", neko_win_clear_timer, 1 },
        { "requestAnimationFrame", neko_win_raf, 1 },
        { "cancelAnimationFrame", neko_win_cancel_raf, 1 },
        { "requestIdleCallback", neko_win_idle, 1 },
        { "cancelIdleCallback", neko_win_cancel_idle, 1 },
        { "queueMicrotask", neko_win_queue_microtask, 1 },
        { "fetch", neko_win_fetch, 2 },
        { "alert", neko_win_alert, 1 },
        { "confirm", neko_win_confirm, 1 },
        { "prompt", neko_win_prompt, 2 },
        { "atob", neko_win_atob, 1 },
        { "btoa", neko_win_btoa, 1 },
        { "postMessage", neko_win_post_message, 2 },
        { "matchMedia", neko_win_match_media, 1 },
        { "getComputedStyle", neko_win_get_computed_style, 1 },
        { "getSelection", neko_win_get_selection, 0 },
        { "scrollTo", neko_win_scroll, 2 },
        { "scrollBy", neko_win_scroll, 2 },
        { "scroll", neko_win_scroll, 2 },
    };
    /* window aliases */
    JS_SetPropertyStr(ctx, global, "window", JS_DupValue(ctx, global));
    JS_SetPropertyStr(ctx, global, "self", JS_DupValue(ctx, global));
    JS_SetPropertyStr(ctx, global, "top", JS_DupValue(ctx, global));
    JS_SetPropertyStr(ctx, global, "parent", JS_DupValue(ctx, global));
    JS_SetPropertyStr(ctx, global, "frames", JS_DupValue(ctx, global));
    for (i = 0; i < NEKO_WIN_EVENT_COUNT; i++) {
        char name[64];
        JSAtom atom;
        JSValue getter, setter;
        snprintf(name, sizeof(name), "on%s", neko_win_event_names[i]);
        atom = JS_NewAtom(ctx, name);
        getter = JS_NewCFunctionMagic(ctx, (JSCFunctionMagic *)neko_win_event_getter, name, 0,
                                      JS_CFUNC_getter_magic, i);
        setter = JS_NewCFunctionMagic(ctx, (JSCFunctionMagic *)neko_win_event_setter, name, 1,
                                      JS_CFUNC_setter_magic, i);
        JS_DefinePropertyGetSet(ctx, global, atom, getter, setter,
                                JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
        JS_FreeAtom(ctx, atom);
    }
    neko_register_win_accessor(js, "innerWidth", WIN_innerWidth, 0);
    neko_register_win_accessor(js, "innerHeight", WIN_innerHeight, 0);
    neko_register_win_accessor(js, "outerWidth", WIN_outerWidth, 0);
    neko_register_win_accessor(js, "outerHeight", WIN_outerHeight, 0);
    neko_register_win_accessor(js, "devicePixelRatio", WIN_devicePixelRatio, 0);
    neko_register_win_accessor(js, "scrollX", WIN_scrollX, 0);
    neko_register_win_accessor(js, "scrollY", WIN_scrollY, 0);
    neko_register_win_accessor(js, "pageXOffset", WIN_pageXOffset, 0);
    neko_register_win_accessor(js, "pageYOffset", WIN_pageYOffset, 0);
    neko_register_win_accessor(js, "screenX", WIN_screenX, 0);
    neko_register_win_accessor(js, "screenY", WIN_screenY, 0);
    neko_register_win_accessor(js, "screenLeft", WIN_screenX, 0);
    neko_register_win_accessor(js, "screenTop", WIN_screenY, 0);
    neko_register_win_accessor(js, "name", WIN_name, WIN_name);
    neko_register_win_accessor(js, "status", WIN_status, WIN_status);
    neko_register_win_accessor(js, "closed", WIN_closed, 0);
    neko_register_win_accessor(js, "length", WIN_length, 0);
    neko_register_win_accessor(js, "origin", WIN_origin, 0);
    neko_register_win_accessor(js, "isSecureContext", WIN_isSecureContext, 0);
    neko_register_win_accessor(js, "navigator", WIN_navigator, 0);
    neko_register_win_accessor(js, "clientInformation", WIN_navigator, 0);
    neko_register_win_accessor(js, "location", WIN_location, WIN_location);
    neko_register_win_accessor(js, "history", WIN_history, 0);
    neko_register_win_accessor(js, "screen", WIN_screen, 0);
    neko_register_win_accessor(js, "localStorage", WIN_localStorage, 0);
    neko_register_win_accessor(js, "sessionStorage", WIN_sessionStorage, 0);
    neko_register_win_accessor(js, "performance", WIN_performance, 0);
    neko_register_win_accessor(js, "crypto", WIN_crypto, 0);
    neko_register_win_accessor(js, "console", WIN_console, 0);
    /* NOTE: "document" is installed as a plain data property by
     * neko_bind_document()/neko_window_rebuild_document().  Registering it as
     * a getter-only accessor here would make JS_SetPropertyStr() throw
     * "no setter for property" and leave a pending exception. */
    neko_register_win_accessor(js, "visualViewport", WIN_visualViewport, 0);
    neko_register_win_accessor(js, "external", WIN_external, 0);
    /* EventTarget methods on the global object */
    JS_SetPropertyStr(ctx, global, "addEventListener",
        neko_make_method_function(js, NEKO_M_EventTarget_addEventListener, "addEventListener", 2));
    JS_SetPropertyStr(ctx, global, "removeEventListener",
        neko_make_method_function(js, NEKO_M_EventTarget_removeEventListener, "removeEventListener", 2));
    JS_SetPropertyStr(ctx, global, "dispatchEvent",
        neko_make_method_function(js, NEKO_M_EventTarget_dispatchEvent, "dispatchEvent", 1));
    for (i = 0; i < (int)(sizeof(funcs) / sizeof(funcs[0])); i++) {
        neko_win_def_func(js, funcs[i].name, funcs[i].fn, funcs[i].len);
    }
    js->internal_ready = 0;
    /* Image constructor alias + decode() */
    if (js->class_ids[NEKO_IF_HTMLImageElement]) {
        JS_SetPropertyStr(ctx, global, "Image",
                          JS_DupValue(ctx, js->ctors[NEKO_IF_HTMLImageElement]));
        JS_SetPropertyStr(ctx, js->protos[NEKO_IF_HTMLImageElement], "decode",
                          JS_NewCFunction(ctx, neko_img_decode_fn, "decode", 0));
    }
    neko_history_reset(js);
    js->internal_ready = 1;
    return 0;
}

void neko_window_rebuild_document(neko_js_t *js)
{
    if (!js)
        return;
    if (!JS_IsUndefined(js->document_obj)) {
        JS_SetPropertyStr(js->ctx, js->global, "document", JS_DupValue(js->ctx, js->document_obj));
    }
}

void neko_web_clear(neko_js_t *js)
{
    (void)js;
}

int neko_finalize_other(neko_js_t *js, int iface, void *opaque)
{
    (void)js; (void)iface;
    free(opaque);
    return 0;
}

void neko_mark_other(neko_js_t *js, int iface, void *opaque, JS_MarkFunc *mark_func)
{
    (void)js; (void)iface; (void)opaque; (void)mark_func;
}

JSValue neko_other_construct(neko_js_t *js, JSValueConst new_target, int iface,
                             int argc, JSValueConst *argv, int *handled)
{
    *handled = 0;
    (void)js; (void)new_target; (void)iface; (void)argc; (void)argv;
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------------- */
/* public dispatch APIs                                                      */
/* ------------------------------------------------------------------------- */

int neko_js_dispatch_event(neko_js_t *js, struct lxb_dom_node *target,
                           const char *type, int bubbles, int cancelable)
{
    JSContext *ctx;
    JSValue wrapper, ev;
    int dp = 0, r;
    if (!js || !target || !type)
        return -1;
    ctx = js->ctx;
    wrapper = neko_wrap_node(js, target);
    if (JS_IsException(wrapper)) {
        JSValue e = JS_GetException(ctx);
        JS_FreeValue(ctx, e);
        return -1;
    }
    ev = neko_event_new(js, type, bubbles, cancelable);
    if (JS_IsException(ev)) {
        JSValue e = JS_GetException(ctx);
        JS_FreeValue(ctx, e);
        JS_FreeValue(ctx, wrapper);
        return -1;
    }
    r = neko_event_dispatch(js, wrapper, target, ev, &dp);
    JS_FreeValue(ctx, ev);
    JS_FreeValue(ctx, wrapper);
    if (r < 0)
        return -1;
    neko_run_jobs(js);
    return dp;
}

int neko_js_dispatch_key_event(neko_js_t *js, struct lxb_dom_node *target,
                               const char *type, const char *key,
                               const char *code, int key_code, int mods,
                               int bubbles, int cancelable)
{
    JSContext *ctx;
    JSValue wrapper, ev_obj;
    neko_event_t *ev;
    int dp = 0, r;
    if (!js || !target || !type)
        return -1;
    ctx = js->ctx;
    wrapper = neko_wrap_node(js, target);
    if (JS_IsException(wrapper)) {
        JSValue e = JS_GetException(ctx);
        JS_FreeValue(ctx, e);
        return -1;
    }
    ev = neko_event_alloc(ctx, type, bubbles, cancelable, 1);
    if (!ev) {
        JS_FreeValue(ctx, wrapper);
        return -1;
    }
    if (key) {
        char *dk = neko_strdup(key);
        if (dk) { free(ev->key); ev->key = dk; }
    }
    if (code) {
        char *dc = neko_strdup(code);
        if (dc) { free(ev->code); ev->code = dc; }
    }
    ev->key_code = key_code;
    ev->which = key_code;
    ev->ctrl_key = (mods & 1) ? 1 : 0;
    ev->shift_key = (mods & 2) ? 1 : 0;
    ev->alt_key = (mods & 4) ? 1 : 0;
    ev_obj = neko_event_wrap(js, ev, NEKO_IF_KeyboardEvent);
    if (JS_IsException(ev_obj)) {
        JSValue e = JS_GetException(ctx);
        JS_FreeValue(ctx, e);
        neko_event_free(ctx, ev);
        JS_FreeValue(ctx, wrapper);
        return -1;
    }
    r = neko_event_dispatch(js, wrapper, target, ev_obj, &dp);
    JS_FreeValue(ctx, ev_obj);
    JS_FreeValue(ctx, wrapper);
    if (r < 0)
        return -1;
    neko_run_jobs(js);
    return dp;
}

int neko_js_dispatch_window_event(neko_js_t *js, const char *type)
{
    JSContext *ctx;
    JSValue ev;
    int dp = 0, r;
    if (!js || !type)
        return -1;
    ctx = js->ctx;
    ev = neko_event_new(js, type, 0, 0);
    if (JS_IsException(ev)) {
        JSValue e = JS_GetException(ctx);
        JS_FreeValue(ctx, e);
        return -1;
    }
    r = neko_event_dispatch(js, js->global, NULL, ev, &dp);
    JS_FreeValue(ctx, ev);
    if (r < 0)
        return -1;
    neko_run_jobs(js);
    return dp;
}

int neko_js_notify_dom(neko_js_t *js, struct lxb_dom_node *target, int kind)
{
    int type;
    if (!js || !target)
        return -1;
    type = kind == NEKO_JS_MUT_ATTRIBUTES ? 1 :
           kind == NEKO_JS_MUT_CHARACTER_DATA ? 2 : 0;
    neko_observers_mutation(js, target, type, NULL, NULL);
    return 0;
}

void neko_js_set_viewport(neko_js_t *js, int width, int height, double dpr)
{
    if (!js)
        return;
    if (width > 0) js->viewport_w = width;
    if (height > 0) js->viewport_h = height;
    if (dpr > 0) js->dpr = dpr;
    js->viewport_explicit = 1;
    neko_js_dispatch_window_event(js, "resize");
}
