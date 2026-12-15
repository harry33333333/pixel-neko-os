/* ==========================================================================
 * Neko Browse v3 - Event / EventTarget bindings and dispatch.
 * ==========================================================================
 * Events are C structs (neko_event_t) wrapped by QuickJS objects with the
 * generated class of their IDL interface; listeners live in a per-realm
 * array keyed by DOM node pointer (or JS object pointer for window / XHR /
 * AbortSignal / MediaQueryList).  Capture/target/bubble dispatch, once,
 * passive, AbortSignal options, on* handler properties and composedPath are
 * implemented here.
 */
#include "neko_js_internal.h"

/* ------------------------------------------------------------------------- */
/* construction / destruction                                                */
/* ------------------------------------------------------------------------- */

neko_event_t *neko_event_alloc(JSContext *ctx, const char *type, int bubbles,
                               int cancelable, int composed)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_event_t *ev = (neko_event_t *)calloc(1, sizeof(*ev));
    if (!ev)
        return NULL;
    ev->type = neko_strdup(type ? type : "");
    ev->key = neko_strdup("");
    ev->code = neko_strdup("");
    ev->input_type = neko_strdup("");
    if (!ev->type || !ev->key || !ev->code || !ev->input_type) {
        free(ev->type);
        free(ev->key);
        free(ev->code);
        free(ev->input_type);
        free(ev);
        return NULL;
    }
    ev->bubbles = bubbles ? 1 : 0;
    ev->cancelable = cancelable ? 1 : 0;
    ev->composed = composed ? 1 : 0;
    ev->is_trusted = 1;
    ev->target = JS_UNDEFINED;
    ev->current_target = JS_UNDEFINED;
    ev->related_target = JS_UNDEFINED;
    ev->detail = JS_UNDEFINED;
    ev->view = JS_UNDEFINED;
    ev->path = JS_UNDEFINED;
    ev->time_stamp = neko_perf_now(js);
    return ev;
}

static void neko_event_destroy(JSContext *ctx, neko_event_t *ev, int free_values)
{
    if (!ev)
        return;
    if (free_values && ctx) {
        JSRuntime *rt = JS_GetRuntime(ctx);
        JS_FreeValueRT(rt, ev->target);
        JS_FreeValueRT(rt, ev->current_target);
        JS_FreeValueRT(rt, ev->related_target);
        JS_FreeValueRT(rt, ev->detail);
        JS_FreeValueRT(rt, ev->view);
        JS_FreeValueRT(rt, ev->path);
    }
    free(ev->type);
    free(ev->key);
    free(ev->code);
    free(ev->data);
    free(ev->input_type);
    free(ev);
}

void neko_event_free(JSContext *ctx, neko_event_t *ev)
{
    neko_event_destroy(ctx, ev, 1);
}

void neko_event_free_wrapper(neko_js_t *js, neko_event_t *ev)
{
    neko_event_destroy(js->ctx, ev, 1);
}

void neko_event_mark(neko_js_t *js, neko_event_t *ev, JS_MarkFunc *mark_func)
{
    if (!JS_IsUndefined(ev->target))
        JS_MarkValue(js->rt, ev->target, mark_func);
    if (!JS_IsUndefined(ev->current_target))
        JS_MarkValue(js->rt, ev->current_target, mark_func);
    if (!JS_IsUndefined(ev->related_target))
        JS_MarkValue(js->rt, ev->related_target, mark_func);
    if (!JS_IsUndefined(ev->detail))
        JS_MarkValue(js->rt, ev->detail, mark_func);
    if (!JS_IsUndefined(ev->view))
        JS_MarkValue(js->rt, ev->view, mark_func);
    if (!JS_IsUndefined(ev->path))
        JS_MarkValue(js->rt, ev->path, mark_func);
}

JSValue neko_event_wrap(neko_js_t *js, neko_event_t *ev, int iface)
{
    JSValue obj;
    ev->iface = iface;
    obj = neko_wrap_opaque_proto(js, JS_UNDEFINED, iface, ev);
    return obj;
}

JSValue neko_event_new(neko_js_t *js, const char *type, int bubbles, int cancelable)
{
    neko_event_t *ev = neko_event_alloc(js->ctx, type, bubbles, cancelable, 0);
    JSValue obj;
    if (!ev)
        return JS_ThrowInternalError(js->ctx, "out of memory");
    obj = neko_event_wrap(js, ev, NEKO_IF_Event);
    if (JS_IsException(obj))
        neko_event_free(js->ctx, ev);
    return obj;
}

static int neko_init_bool(JSContext *ctx, JSValueConst init, const char *key, int def)
{
    JSValue v;
    int r = def;
    if (!JS_IsObject(init))
        return def;
    v = JS_GetPropertyStr(ctx, init, key);
    if (JS_IsException(v)) {
        JSValue e = JS_GetException(ctx);
        JS_FreeValue(ctx, e);
        return def;
    }
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
        int b = JS_ToBool(ctx, v);
        if (b >= 0)
            r = b;
    }
    JS_FreeValue(ctx, v);
    return r;
}

static double neko_init_num(JSContext *ctx, JSValueConst init, const char *key, double def)
{
    JSValue v;
    double r = def;
    if (!JS_IsObject(init))
        return def;
    v = JS_GetPropertyStr(ctx, init, key);
    if (JS_IsException(v)) {
        JSValue e = JS_GetException(ctx);
        JS_FreeValue(ctx, e);
        return def;
    }
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
        double d = 0;
        if (JS_ToFloat64(ctx, &d, v) == 0)
            r = d;
    }
    JS_FreeValue(ctx, v);
    return r;
}

static char *neko_init_str(JSContext *ctx, JSValueConst init, const char *key, const char *def)
{
    JSValue v;
    char *r = NULL;
    if (!JS_IsObject(init))
        return neko_strdup(def ? def : "");
    v = JS_GetPropertyStr(ctx, init, key);
    if (JS_IsException(v)) {
        JSValue e = JS_GetException(ctx);
        JS_FreeValue(ctx, e);
        return neko_strdup(def ? def : "");
    }
    if (!JS_IsUndefined(v) && !JS_IsNull(v))
        r = neko_value_to_utf8(ctx, v, NULL);
    JS_FreeValue(ctx, v);
    return r ? r : neko_strdup(def ? def : "");
}

static JSValue neko_init_value(JSContext *ctx, JSValueConst init, const char *key)
{
    JSValue v;
    if (!JS_IsObject(init))
        return JS_UNDEFINED;
    v = JS_GetPropertyStr(ctx, init, key);
    if (JS_IsException(v)) {
        JSValue e = JS_GetException(ctx);
        JS_FreeValue(ctx, e);
        return JS_UNDEFINED;
    }
    return v;
}

static int neko_event_is(neko_event_t *ev, int iface)
{
    return neko_iface_ancestor(ev->iface, iface);
}

JSValue neko_event_construct(neko_js_t *js, JSValueConst new_target, int iface,
                             int argc, JSValueConst *argv)
{
    JSContext *ctx = js->ctx;
    const char *type_str;
    size_t type_len = 0;
    char *type_copy;
    neko_event_t *ev;
    JSValue init = JS_UNDEFINED;
    JSValue obj;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Failed to construct '%s': 1 argument required, but only 0 present",
                                 neko_iface_defs[iface].name);
    if (neko_arg_string(ctx, argv[0], &type_str, &type_len) < 0)
        return JS_EXCEPTION;
    type_copy = neko_strndup(type_str, type_len);
    JS_FreeCString(ctx, type_str);
    if (!type_copy)
        return JS_ThrowInternalError(ctx, "out of memory");
    if (argc > 1)
        init = argv[1];

    ev = neko_event_alloc(ctx, type_copy, 0, 0, 0);
    free(type_copy);
    if (!ev)
        return JS_ThrowInternalError(ctx, "out of memory");
    ev->iface = iface;
    ev->is_trusted = 0;
    ev->initialized = 1;

    if (JS_IsObject(init)) {
        ev->bubbles = neko_init_bool(ctx, init, "bubbles", 0);
        ev->cancelable = neko_init_bool(ctx, init, "cancelable", 0);
        ev->composed = neko_init_bool(ctx, init, "composed", 0);
    }
    if (neko_event_is(ev, NEKO_IF_CustomEvent)) {
        JSValue d = JS_IsObject(init) ? neko_init_value(ctx, init, "detail") : JS_NULL;
        ev->detail = d;
        ev->has_detail = 1;
    }
    if (neko_event_is(ev, NEKO_IF_UIEvent)) {
        if (neko_event_is(ev, NEKO_IF_MouseEvent) || neko_event_is(ev, NEKO_IF_KeyboardEvent) ||
            neko_event_is(ev, NEKO_IF_FocusEvent) || neko_event_is(ev, NEKO_IF_InputEvent)) {
            JSValue d = JS_IsObject(init) ? neko_init_value(ctx, init, "detail") : JS_UNDEFINED;
            if (JS_IsUndefined(d))
                d = JS_NewInt32(ctx, 0);
            ev->detail = d;
        } else if (neko_event_is(ev, NEKO_IF_UIEvent)) {
            JSValue d = JS_IsObject(init) ? neko_init_value(ctx, init, "detail") : JS_UNDEFINED;
            if (JS_IsUndefined(d))
                d = JS_NewInt32(ctx, 0);
            ev->detail = d;
        }
        ev->has_detail = 1;
        {
            JSValue v = JS_IsObject(init) ? neko_init_value(ctx, init, "view") : JS_UNDEFINED;
            ev->view = JS_IsUndefined(v) ? JS_NULL : v;
            ev->has_view = 1;
        }
    }
    if (neko_event_is(ev, NEKO_IF_MouseEvent)) {
        JSValue rt;
        ev->client_x = neko_init_num(ctx, init, "clientX", 0);
        ev->client_y = neko_init_num(ctx, init, "clientY", 0);
        ev->screen_x = neko_init_num(ctx, init, "screenX", 0);
        ev->screen_y = neko_init_num(ctx, init, "screenY", 0);
        ev->page_x = neko_init_num(ctx, init, "pageX", ev->client_x);
        ev->page_y = neko_init_num(ctx, init, "pageY", ev->client_y);
        ev->offset_x = neko_init_num(ctx, init, "offsetX", 0);
        ev->offset_y = neko_init_num(ctx, init, "offsetY", 0);
        ev->button = (int)neko_init_num(ctx, init, "button", 0);
        ev->buttons = (int)neko_init_num(ctx, init, "buttons", 0);
        ev->ctrl_key = neko_init_bool(ctx, init, "ctrlKey", 0);
        ev->shift_key = neko_init_bool(ctx, init, "shiftKey", 0);
        ev->alt_key = neko_init_bool(ctx, init, "altKey", 0);
        ev->meta_key = neko_init_bool(ctx, init, "metaKey", 0);
        rt = JS_IsObject(init) ? neko_init_value(ctx, init, "relatedTarget") : JS_NULL;
        ev->related_target = JS_IsUndefined(rt) ? JS_NULL : rt;
        ev->has_related_target = 1;
    }
    if (neko_event_is(ev, NEKO_IF_KeyboardEvent)) {
        char *s = neko_init_str(ctx, init, "key", "");
        free(ev->key);
        ev->key = s;
        s = neko_init_str(ctx, init, "code", "");
        free(ev->code);
        ev->code = s;
        ev->key_code = (int)neko_init_num(ctx, init, "keyCode", 0);
        ev->which = (int)neko_init_num(ctx, init, "which", 0);
        ev->ctrl_key = neko_init_bool(ctx, init, "ctrlKey", 0);
        ev->shift_key = neko_init_bool(ctx, init, "shiftKey", 0);
        ev->alt_key = neko_init_bool(ctx, init, "altKey", 0);
        ev->meta_key = neko_init_bool(ctx, init, "metaKey", 0);
        ev->repeat = neko_init_bool(ctx, init, "repeat", 0);
        ev->is_composing = neko_init_bool(ctx, init, "isComposing", 0);
        ev->location = neko_init_num(ctx, init, "location", 0);
    }
    if (neko_event_is(ev, NEKO_IF_FocusEvent)) {
        if (!ev->has_related_target) {
            JSValue rt = JS_IsObject(init) ? neko_init_value(ctx, init, "relatedTarget") : JS_NULL;
            ev->related_target = JS_IsUndefined(rt) ? JS_NULL : rt;
            ev->has_related_target = 1;
        }
    }
    if (neko_event_is(ev, NEKO_IF_InputEvent)) {
        JSValue d = JS_IsObject(init) ? neko_init_value(ctx, init, "data") : JS_NULL;
        char *s = NULL;
        if (!JS_IsNull(d) && !JS_IsUndefined(d))
            s = neko_value_to_utf8(ctx, d, NULL);
        free(ev->data);
        ev->data = s;
        JS_FreeValue(ctx, d);
        s = neko_init_str(ctx, init, "inputType", "");
        free(ev->input_type);
        ev->input_type = s;
        ev->is_composing = neko_init_bool(ctx, init, "isComposing", 0);
    }

    obj = neko_wrap_opaque_proto(js, new_target, iface, ev);
    if (JS_IsException(obj))
        neko_event_free(ctx, ev);
    return obj;
}

/* ------------------------------------------------------------------------- */
/* listener bookkeeping                                                      */
/* ------------------------------------------------------------------------- */

typedef struct {
    int is_node;
    lxb_dom_node_t *node;
    void *obj_ptr;
} neko_target_key_t;

static int neko_target_key_from(JSContext *ctx, JSValueConst target_val,
                                neko_target_key_t *key)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op;
    memset(key, 0, sizeof(*key));
    if (JS_IsObject(target_val) && JS_VALUE_GET_PTR(target_val) == JS_VALUE_GET_PTR(js->global)) {
        key->is_node = 0;
        key->obj_ptr = JS_VALUE_GET_PTR(js->global);
        return 0;
    }
    op = neko_get_opaque(js, target_val, &iface);
    if (!op)
        return -1;
    if (neko_iface_defs[iface].kind == NEKO_KIND_NODE) {
        neko_node_wrap_t *w = (neko_node_wrap_t *)op;
        if (!w->node)
            return -1;
        key->is_node = 1;
        key->node = w->node;
        return 0;
    }
    if (neko_iface_ancestor(iface, NEKO_IF_EventTarget)) {
        key->is_node = 0;
        key->obj_ptr = JS_VALUE_GET_PTR(target_val);
        return 0;
    }
    return -1;
}

static int neko_key_matches(const neko_listener_t *l, const neko_target_key_t *key)
{
    if (l->target_is_node != key->is_node)
        return 0;
    if (key->is_node)
        return l->node == key->node;
    return l->obj_ptr == key->obj_ptr;
}

void neko_event_listener_clear_fn(neko_js_t *js, neko_listener_t *l)
{
    if (l->fn_idx >= 0) {
        neko_unhold(js, "listeners", l->fn_idx);
        l->fn_idx = -1;
    }
    if (l->signal_hold >= 0) {
        neko_unhold(js, "misc", l->signal_hold);
        l->signal_hold = -1;
    }
    l->removed = 1;
}

static neko_listener_t *neko_listener_new(neko_js_t *js)
{
    int i;
    neko_listener_t *l;
    for (i = 0; i < js->listener_count; i++) {
        if (js->listeners[i].removed)
            return &js->listeners[i];
    }
    if (js->listener_count >= js->listener_cap) {
        int cap = js->listener_cap ? js->listener_cap * 2 : 32;
        neko_listener_t *p = (neko_listener_t *)realloc(js->listeners, (size_t)cap * sizeof(*p));
        if (!p)
            return NULL;
        js->listeners = p;
        js->listener_cap = cap;
    }
    l = &js->listeners[js->listener_count++];
    memset(l, 0, sizeof(*l));
    return l;
}

/* Real implementation (note the signature in the header is kept in sync). */
int neko_event_listener_add(neko_js_t *js, JSValueConst target_obj,
                                 lxb_dom_node_t *node, const char *type,
                                 JSValueConst fn, int capture, int once, int passive,
                                 int is_handler, JSValueConst signal)
{
    neko_target_key_t key;
    neko_listener_t *l;
    int signal_aborted = 0;
    int signal_hold = -1;
    JSContext *ctx = js->ctx;
    if (!type)
        return -1;
    if (node) {
        memset(&key, 0, sizeof(key));
        key.is_node = 1;
        key.node = node;
    } else if (JS_IsObject(target_obj) && JS_VALUE_GET_PTR(target_obj) == JS_VALUE_GET_PTR(js->global)) {
        memset(&key, 0, sizeof(key));
        key.is_node = 0;
        key.obj_ptr = JS_VALUE_GET_PTR(js->global);
    } else if (neko_target_key_from(ctx, target_obj, &key) < 0) {
        return -1;
    }
    if (!JS_IsUndefined(signal) && !JS_IsNull(signal)) {
        int si = -1;
        void *op = neko_get_opaque(js, signal, &si);
        if (op && si == NEKO_IF_AbortSignal) {
            neko_abort_signal_t *sig = (neko_abort_signal_t *)op;
            if (sig->aborted)
                signal_aborted = 1;
            else
                signal_hold = neko_hold(js, "misc", signal);
        }
    }
    if (signal_aborted)
        return 0;
    l = neko_listener_new(js);
    if (!l)
        return -1;
    memset(l, 0, sizeof(*l));
    l->target_is_node = key.is_node;
    l->node = key.node;
    l->obj_ptr = key.obj_ptr;
    l->type = neko_strdup(type);
    l->capture = capture ? 1 : 0;
    l->once = once ? 1 : 0;
    l->passive = passive ? 1 : 0;
    l->is_handler = is_handler ? 1 : 0;
    l->removed = 0;
    l->seq = js->next_listener_seq++;
    l->fn_idx = neko_hold(js, "listeners", fn);
    l->signal_hold = signal_hold;
    if (!l->type)
        return -1;
    return 0;
}

void neko_event_listener_remove(neko_js_t *js, JSValueConst target_obj,
                                lxb_dom_node_t *node, const char *type,
                                JSValueConst fn, int capture, int is_handler)
{
    neko_target_key_t key;
    int i;
    int fn_is_obj = JS_IsObject(fn);
    if (!js || !type)
        return;
    if (node) {
        memset(&key, 0, sizeof(key));
        key.is_node = 1;
        key.node = node;
    } else if (neko_target_key_from(js->ctx, target_obj, &key) < 0) {
        return;
    }
    for (i = 0; i < js->listener_count; i++) {
        neko_listener_t *l = &js->listeners[i];
        JSValue held;
        if (l->removed || l->is_handler != (is_handler ? 1 : 0))
            continue;
        if (!neko_key_matches(l, &key))
            continue;
        if (strcmp(l->type ? l->type : "", type) != 0)
            continue;
        if (!is_handler && l->capture != (capture ? 1 : 0))
            continue;
        held = neko_held(js, "listeners", l->fn_idx);
        if (fn_is_obj) {
            int same = JS_IsObject(held) && JS_VALUE_GET_PTR(held) == JS_VALUE_GET_PTR(fn);
            JS_FreeValue(js->ctx, held);
            if (!same)
                continue;
        } else {
            JS_FreeValue(js->ctx, held);
            continue;
        }
        neko_event_listener_clear_fn(js, l);
        return;
    }
}

void neko_event_listeners_clear(neko_js_t *js)
{
    int i;
    if (!js)
        return;
    for (i = 0; i < js->listener_count; i++) {
        neko_listener_t *l = &js->listeners[i];
        if (!l->removed) {
            neko_unhold(js, "listeners", l->fn_idx);
            neko_unhold(js, "misc", l->signal_hold);
        }
        free(l->type);
        l->type = NULL;
        l->removed = 1;
    }
    js->listener_count = 0;
}

void neko_event_listeners_abort_signal(neko_js_t *js, JSValueConst signal_obj)
{
    int i;
    if (!js)
        return;
    for (i = 0; i < js->listener_count; i++) {
        neko_listener_t *l = &js->listeners[i];
        JSValue sig;
        int si = -1;
        if (l->removed || l->signal_hold < 0)
            continue;
        sig = neko_held(js, "misc", l->signal_hold);
        if (JS_IsObject(sig) && JS_IsObject(signal_obj) &&
            JS_VALUE_GET_PTR(sig) == JS_VALUE_GET_PTR(signal_obj)) {
            neko_unhold(js, "misc", l->signal_hold);
            l->signal_hold = -1;
            neko_unhold(js, "listeners", l->fn_idx);
            l->fn_idx = -1;
            l->removed = 1;
        }
        JS_FreeValue(js->ctx, sig);
        (void)si;
    }
}

JSValue neko_event_handler_get(neko_js_t *js, JSValueConst target_obj,
                               lxb_dom_node_t *node, const char *type)
{
    neko_target_key_t key;
    int i;
    if (!js || !type)
        return JS_NULL;
    if (node) {
        memset(&key, 0, sizeof(key));
        key.is_node = 1;
        key.node = node;
    } else if (neko_target_key_from(js->ctx, target_obj, &key) < 0) {
        return JS_NULL;
    }
    for (i = 0; i < js->listener_count; i++) {
        neko_listener_t *l = &js->listeners[i];
        if (l->removed || !l->is_handler)
            continue;
        if (!neko_key_matches(l, &key))
            continue;
        if (strcmp(l->type ? l->type : "", type) != 0)
            continue;
        return neko_held(js, "listeners", l->fn_idx);
    }
    return JS_NULL;
}

void neko_event_handler_set(neko_js_t *js, JSValueConst target_obj,
                            lxb_dom_node_t *node, const char *type, JSValueConst fn)
{
    int i;
    int is_callable;
    if (!js || !type)
        return;
    is_callable = JS_IsFunction(js->ctx, fn);
    /* remove the existing handler for this target/type */
    {
        neko_target_key_t key;
        if (node) {
            memset(&key, 0, sizeof(key));
            key.is_node = 1;
            key.node = node;
        } else if (neko_target_key_from(js->ctx, target_obj, &key) < 0) {
            return;
        }
        for (i = 0; i < js->listener_count; i++) {
            neko_listener_t *l = &js->listeners[i];
            if (l->removed || !l->is_handler)
                continue;
            if (!neko_key_matches(l, &key))
                continue;
            if (strcmp(l->type ? l->type : "", type) != 0)
                continue;
            neko_event_listener_clear_fn(js, l);
        }
    }
    if (!is_callable)
        return;
    (void)neko_event_listener_add(js, target_obj, node, type, fn, 0, 0, 0, 1, JS_UNDEFINED);
}

/* ------------------------------------------------------------------------- */
/* dispatch                                                                  */
/* ------------------------------------------------------------------------- */

typedef struct {
    int is_node;
    lxb_dom_node_t *node;
    JSValue obj; /* owned duplicate */
} neko_path_item_t;

static void neko_path_free(JSContext *ctx, neko_path_item_t *path, int n)
{
    int i;
    for (i = 0; i < n; i++)
        JS_FreeValue(ctx, path[i].obj);
    free(path);
}

static int neko_invoke_listeners(neko_js_t *js, const neko_target_key_t *key, int phase,
                                 neko_event_t *ev, JSValueConst this_obj, JSValueConst ev_obj)
{
    JSContext *ctx = js->ctx;
    int i, count = js->listener_count;
    for (i = 0; i < count; i++) {
        neko_listener_t *l;
        JSValue fn;
        int once, is_handler, passive;
        JSValue r;
        if (i >= js->listener_count)
            break;
        l = &js->listeners[i];
        if (l->removed || !neko_key_matches(l, key))
            continue;
        if (strcmp(l->type ? l->type : "", ev->type ? ev->type : "") != 0)
            continue;
        if (phase == 0 && !l->capture)
            continue;
        if (phase == 2 && l->capture)
            continue;
        if (l->signal_hold >= 0) {
            JSValue sig = neko_held(js, "misc", l->signal_hold);
            int si = -1;
            void *sop = JS_IsObject(sig) ? neko_get_opaque(js, sig, &si) : NULL;
            JS_FreeValue(ctx, sig);
            if (sop && si == NEKO_IF_AbortSignal && ((neko_abort_signal_t *)sop)->aborted) {
                neko_event_listener_clear_fn(js, l);
                continue;
            }
        }
        fn = neko_held(js, "listeners", l->fn_idx);
        once = l->once;
        is_handler = l->is_handler;
        passive = l->passive;
        if (once) {
            neko_unhold(js, "listeners", l->fn_idx);
            l->fn_idx = -1;
            l->removed = 1;
        }
        ev->passive = passive;
        r = JS_UNDEFINED;
        if (JS_IsFunction(ctx, fn)) {
            r = neko_call_js(js, fn, this_obj, 1, &ev_obj, "event listener");
        } else if (JS_IsObject(fn)) {
            JSValue he = JS_GetPropertyStr(ctx, fn, "handleEvent");
            if (JS_IsFunction(ctx, he)) {
                r = neko_call_js(js, he, fn, 1, &ev_obj, "event listener");
            }
            JS_FreeValue(ctx, he);
        }
        ev->passive = 0;
        if (!JS_IsException(r)) {
            if (is_handler && ev->cancelable && JS_IsBool(r) && JS_ToBool(ctx, r) == 0)
                ev->default_prevented = 1;
            JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, fn);
        if (once) {
            if (l->signal_hold >= 0) {
                neko_unhold(js, "misc", l->signal_hold);
                l->signal_hold = -1;
            }
        }
        if (ev->stop_immediate)
            break;
    }
    return ev->default_prevented;
}

/* The real dispatch implementation, with the event JS object provided. */
int neko_event_dispatch(neko_js_t *js, JSValueConst target_obj, lxb_dom_node_t *node,
                           JSValueConst ev_obj, int *default_prevented)
{
    JSContext *ctx = js->ctx;
    neko_event_t *ev = NULL;
    neko_path_item_t *path = NULL;
    int n = 0, cap = 8, i;
    int iface = -1;
    void *op;
    int result = 0;
    neko_target_key_t key;
    static uint64_t dispatch_counter = 0;

    if (default_prevented)
        *default_prevented = 0;
    if (!js)
        return -1;
    op = neko_get_opaque(js, ev_obj, &iface);
    if (!op || iface < 0 || neko_iface_defs[iface].kind != NEKO_KIND_EVENT)
        return -1;
    ev = (neko_event_t *)op;
    if (ev->dispatch_id != 0) {
        JS_ThrowDOMException(ctx, "InvalidStateError", "The event is already being dispatched");
        return -1;
    }
    ev->dispatch_id = ++dispatch_counter;

    path = (neko_path_item_t *)calloc((size_t)cap, sizeof(*path));
    if (!path) {
        ev->dispatch_id = 0;
        return -1;
    }
    if (node) {
        lxb_dom_node_t *cur = node;
        while (cur) {
            JSValue w;
            if (n == 0) {
                w = JS_DupValue(ctx, target_obj);
            } else {
                w = neko_wrap_node(js, cur);
                if (JS_IsException(w)) {
                    JSValue e = JS_GetException(ctx);
                    JS_FreeValue(ctx, e);
                    break;
                }
            }
            if (n >= cap) {
                cap *= 2;
                path = (neko_path_item_t *)realloc(path, (size_t)cap * sizeof(*path));
                if (!path) {
                    ev->dispatch_id = 0;
                    return -1;
                }
            }
            path[n].is_node = 1;
            path[n].node = cur;
            path[n].obj = w;
            n++;
            cur = cur->parent;
        }
        if (n > 0 && path[n - 1].node && path[n - 1].node->type == LXB_DOM_NODE_TYPE_DOCUMENT) {
            if (n >= cap) {
                cap *= 2;
                path = (neko_path_item_t *)realloc(path, (size_t)cap * sizeof(*path));
            }
            path[n].is_node = 0;
            path[n].node = NULL;
            path[n].obj = JS_DupValue(ctx, js->global);
            n++;
        }
    } else {
        path[0].is_node = 0;
        path[0].node = NULL;
        path[0].obj = JS_DupValue(ctx, target_obj);
        n = 1;
    }

    if (!JS_IsUndefined(ev->target))
        JS_FreeValue(ctx, ev->target);
    ev->target = JS_DupValue(ctx, path[0].obj);
    if (!JS_IsUndefined(ev->path))
        JS_FreeValue(ctx, ev->path);
    ev->path = JS_NewArray(ctx);
    for (i = 0; i < n; i++)
        JS_SetPropertyUint32(ctx, ev->path, (uint32_t)i, JS_DupValue(ctx, path[i].obj));

    /* capture: outermost ancestor .. parent of target */
    for (i = n - 1; i >= 1 && !ev->stop_propagation; i--) {
        memset(&key, 0, sizeof(key));
        key.is_node = path[i].is_node;
        key.node = path[i].node;
        key.obj_ptr = path[i].is_node ? NULL : JS_VALUE_GET_PTR(path[i].obj);
        ev->event_phase = 1;
        JS_FreeValue(ctx, ev->current_target);
        ev->current_target = JS_DupValue(ctx, path[i].obj);
        neko_invoke_listeners(js, &key, 0, ev, path[i].obj, ev_obj);
    }
    /* target */
    if (!ev->stop_propagation) {
        memset(&key, 0, sizeof(key));
        key.is_node = path[0].is_node;
        key.node = path[0].node;
        key.obj_ptr = path[0].is_node ? NULL : JS_VALUE_GET_PTR(path[0].obj);
        ev->event_phase = 2;
        JS_FreeValue(ctx, ev->current_target);
        ev->current_target = JS_DupValue(ctx, path[0].obj);
        neko_invoke_listeners(js, &key, 1, ev, path[0].obj, ev_obj);
    }
    /* bubble */
    if (ev->bubbles) {
        for (i = 1; i < n && !ev->stop_propagation; i++) {
            memset(&key, 0, sizeof(key));
            key.is_node = path[i].is_node;
            key.node = path[i].node;
            key.obj_ptr = path[i].is_node ? NULL : JS_VALUE_GET_PTR(path[i].obj);
            ev->event_phase = 3;
            JS_FreeValue(ctx, ev->current_target);
            ev->current_target = JS_DupValue(ctx, path[i].obj);
            neko_invoke_listeners(js, &key, 2, ev, path[i].obj, ev_obj);
        }
    }
    ev->event_phase = 0;
    JS_FreeValue(ctx, ev->current_target);
    ev->current_target = JS_UNDEFINED;
    ev->stop_propagation = 0;
    ev->stop_immediate = 0;
    ev->dispatch_id = 0;
    result = ev->default_prevented;
    if (default_prevented)
        *default_prevented = result;
    neko_path_free(ctx, path, n);
    return result;
}

/* ------------------------------------------------------------------------- */
/* helpers used by dispatch                                                  */
/* ------------------------------------------------------------------------- */

static neko_event_t *neko_this_event(JSContext *ctx, JSValueConst this_val, const char *what)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op = neko_get_opaque(js, this_val, &iface);
    if (!op || iface < 0 || neko_iface_defs[iface].kind != NEKO_KIND_EVENT) {
        JS_ThrowTypeError(ctx, "Illegal invocation: %s requires an Event", what);
        return NULL;
    }
    return (neko_event_t *)op;
}

static JSValue neko_opt_value(JSContext *ctx, JSValueConst v)
{
    if (JS_IsUndefined(v))
        return JS_NULL;
    return JS_DupValue(ctx, v);
}

static JSValue neko_event_getter(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_event_t *ev;
    switch (attr_id) {
    case NEKO_ATTR_Event_type:
        ev = neko_this_event(ctx, this_val, "Event.type");
        return ev ? JS_NewString(ctx, ev->type ? ev->type : "") : JS_EXCEPTION;
    default:
        break;
    }
    ev = neko_this_event(ctx, this_val, "Event");
    if (!ev)
        return JS_EXCEPTION;
    switch (attr_id) {
    case NEKO_ATTR_Event_target:
        return neko_opt_value(ctx, ev->target);
    case NEKO_ATTR_Event_currentTarget:
        return neko_opt_value(ctx, ev->current_target);
    case NEKO_ATTR_Event_srcElement:
        return neko_opt_value(ctx, ev->target);
    case NEKO_ATTR_Event_eventPhase:
        return JS_NewUint32(ctx, (uint32_t)ev->event_phase);
    case NEKO_ATTR_Event_bubbles:
        return JS_NewBool(ctx, ev->bubbles);
    case NEKO_ATTR_Event_cancelable:
        return JS_NewBool(ctx, ev->cancelable);
    case NEKO_ATTR_Event_composed:
        return JS_NewBool(ctx, ev->composed);
    case NEKO_ATTR_Event_defaultPrevented:
        return JS_NewBool(ctx, ev->default_prevented);
    case NEKO_ATTR_Event_isTrusted:
        return JS_NewBool(ctx, ev->is_trusted);
    case NEKO_ATTR_Event_timeStamp:
        return JS_NewFloat64(ctx, ev->time_stamp);
    case NEKO_ATTR_Event_cancelBubble:
        return JS_NewBool(ctx, ev->stop_propagation);
    case NEKO_ATTR_Event_returnValue:
        return JS_NewBool(ctx, !ev->default_prevented);
    case NEKO_ATTR_CustomEvent_detail:
        return ev->has_detail ? neko_opt_value(ctx, ev->detail) : JS_NULL;
    case NEKO_ATTR_UIEvent_view:
        return !JS_IsUndefined(ev->view) ? neko_opt_value(ctx, ev->view) : JS_NULL;
    case NEKO_ATTR_UIEvent_detail:
    {
        int32_t n = 0;
        if (ev->has_detail)
            JS_ToInt32(ctx, &n, ev->detail);
        return JS_NewInt32(ctx, n);
    }
    case NEKO_ATTR_MouseEvent_clientX: return JS_NewFloat64(ctx, ev->client_x);
    case NEKO_ATTR_MouseEvent_clientY: return JS_NewFloat64(ctx, ev->client_y);
    case NEKO_ATTR_MouseEvent_screenX: return JS_NewFloat64(ctx, ev->screen_x);
    case NEKO_ATTR_MouseEvent_screenY: return JS_NewFloat64(ctx, ev->screen_y);
    case NEKO_ATTR_MouseEvent_pageX: return JS_NewFloat64(ctx, ev->page_x);
    case NEKO_ATTR_MouseEvent_pageY: return JS_NewFloat64(ctx, ev->page_y);
    case NEKO_ATTR_MouseEvent_offsetX: return JS_NewFloat64(ctx, ev->offset_x);
    case NEKO_ATTR_MouseEvent_offsetY: return JS_NewFloat64(ctx, ev->offset_y);
    case NEKO_ATTR_MouseEvent_button: return JS_NewInt32(ctx, ev->button);
    case NEKO_ATTR_MouseEvent_buttons: return JS_NewInt32(ctx, ev->buttons);
    case NEKO_ATTR_MouseEvent_ctrlKey:
    case NEKO_ATTR_KeyboardEvent_ctrlKey: return JS_NewBool(ctx, ev->ctrl_key);
    case NEKO_ATTR_MouseEvent_shiftKey:
    case NEKO_ATTR_KeyboardEvent_shiftKey: return JS_NewBool(ctx, ev->shift_key);
    case NEKO_ATTR_MouseEvent_altKey:
    case NEKO_ATTR_KeyboardEvent_altKey: return JS_NewBool(ctx, ev->alt_key);
    case NEKO_ATTR_MouseEvent_metaKey:
    case NEKO_ATTR_KeyboardEvent_metaKey: return JS_NewBool(ctx, ev->meta_key);
    case NEKO_ATTR_MouseEvent_relatedTarget:
    case NEKO_ATTR_FocusEvent_relatedTarget:
        return neko_opt_value(ctx, ev->related_target);
    case NEKO_ATTR_KeyboardEvent_key: return JS_NewString(ctx, ev->key ? ev->key : "");
    case NEKO_ATTR_KeyboardEvent_code: return JS_NewString(ctx, ev->code ? ev->code : "");
    case NEKO_ATTR_KeyboardEvent_keyCode: return JS_NewInt32(ctx, ev->key_code);
    case NEKO_ATTR_KeyboardEvent_which: return JS_NewInt32(ctx, ev->which);
    case NEKO_ATTR_KeyboardEvent_repeat: return JS_NewBool(ctx, ev->repeat);
    case NEKO_ATTR_KeyboardEvent_isComposing:
    case NEKO_ATTR_InputEvent_isComposing: return JS_NewBool(ctx, ev->is_composing);
    case NEKO_ATTR_KeyboardEvent_location: return JS_NewUint32(ctx, (uint32_t)ev->location);
    case NEKO_ATTR_InputEvent_data:
        return ev->data ? JS_NewString(ctx, ev->data) : JS_NULL;
    case NEKO_ATTR_InputEvent_inputType:
        return JS_NewString(ctx, ev->input_type ? ev->input_type : "");
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Event attribute");
}

static JSValue neko_event_setter(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_event_t *ev = neko_this_event(ctx, this_val, "Event");
    int b;
    if (!ev)
        return JS_EXCEPTION;
    if (neko_arg_bool(ctx, val, &b) < 0)
        return JS_EXCEPTION;
    if (attr_id == NEKO_ATTR_Event_cancelBubble) {
        if (b)
            ev->stop_propagation = 1;
    } else if (attr_id == NEKO_ATTR_Event_returnValue) {
        if (!b && ev->cancelable)
            ev->default_prevented = 1;
    }
    return JS_UNDEFINED;
}

static JSValue neko_mql_getter(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_media_list_t *ml = (neko_media_list_t *)neko_this_iface(ctx, this_val, NEKO_IF_MediaQueryList, "MediaQueryList");
    if (!ml)
        return JS_EXCEPTION;
    if (attr_id == NEKO_ATTR_MediaQueryList_media)
        return JS_NewString(ctx, ml->media ? ml->media : "");
    if (attr_id == NEKO_ATTR_MediaQueryList_matches)
        return JS_NewBool(ctx, ml->matches);
    return JS_ThrowTypeError(ctx, "Unknown MediaQueryList attribute");
}

void neko_media_list_fire(neko_js_t *js, neko_media_list_t *ml, JSValueConst wrapper_obj)
{
    JSContext *ctx = js->ctx;
    neko_event_t *ev;
    int dp = 0;
    JSValue callback;
    if (!ml)
        return;
    ev = neko_event_alloc(ctx, "change", 0, 0, 0);
    if (ev) {
        JSValue ev_obj = neko_event_wrap(js, ev, NEKO_IF_Event);
        if (!JS_IsException(ev_obj)) {
            (void)neko_event_dispatch(js, wrapper_obj, NULL, ev_obj, &dp);
            JS_FreeValue(ctx, ev_obj);
        } else {
            neko_event_free(ctx, ev);
        }
    }
    if (ml->listener_idx >= 0) {
        callback = neko_held(js, "misc", ml->listener_idx);
        if (JS_IsFunction(ctx, callback)) {
            JSValue argv[1];
            JSValue r;
            argv[0] = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, argv[0], "matches", JS_NewBool(ctx, ml->matches));
            JS_SetPropertyStr(ctx, argv[0], "media", JS_NewString(ctx, ml->media ? ml->media : ""));
            r = neko_call_js(js, callback, wrapper_obj, 1, argv, "MediaQueryList listener");
            if (!JS_IsException(r))
                JS_FreeValue(ctx, r);
            JS_FreeValue(ctx, argv[0]);
        }
        JS_FreeValue(ctx, callback);
    }
}

JSValue neko_method_events(JSContext *ctx, JSValueConst this_val, int method_id,
                           int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_event_t *ev;
    switch (method_id) {
    case NEKO_M_EventTarget_addEventListener:
    case NEKO_M_EventTarget_removeEventListener: {
        const char *type;
        int capture = 0, once = 0, passive = 0;
        JSValue cb, options = JS_UNDEFINED, signal = JS_UNDEFINED;
        int is_add = method_id == NEKO_M_EventTarget_addEventListener;
        if (argc < 2)
            return JS_ThrowTypeError(ctx, "%s: 2 arguments required",
                                     is_add ? "addEventListener" : "removeEventListener");
        if (neko_arg_string(ctx, argv[0], &type, NULL) < 0)
            return JS_EXCEPTION;
        cb = argv[1];
        if (argc > 2) {
            options = argv[2];
            if (JS_IsBool(options)) {
                capture = JS_ToBool(ctx, options) > 0;
            } else if (JS_IsObject(options)) {
                JSValue v = JS_GetPropertyStr(ctx, options, "capture");
                if (!JS_IsException(v) && !JS_IsUndefined(v) && !JS_IsNull(v))
                    capture = JS_ToBool(ctx, v) > 0;
                JS_FreeValue(ctx, v);
                v = JS_GetPropertyStr(ctx, options, "once");
                if (!JS_IsException(v) && !JS_IsUndefined(v)) once = JS_ToBool(ctx, v) > 0;
                JS_FreeValue(ctx, v);
                v = JS_GetPropertyStr(ctx, options, "passive");
                if (!JS_IsException(v) && !JS_IsUndefined(v)) passive = JS_ToBool(ctx, v) > 0;
                JS_FreeValue(ctx, v);
                v = JS_GetPropertyStr(ctx, options, "signal");
                if (!JS_IsException(v) && !JS_IsUndefined(v) && !JS_IsNull(v))
                    signal = v;
                else
                    JS_FreeValue(ctx, v);
            }
        }
        if (is_add) {
            if (!JS_IsNull(cb) && !JS_IsUndefined(cb)) {
                if (!JS_IsFunction(ctx, cb) && !JS_IsObject(cb)) {
                    JS_FreeCString(ctx, type);
                    JS_FreeValue(ctx, signal);
                    return JS_ThrowTypeError(ctx, "addEventListener: callback is not a function");
                }
                if (neko_event_listener_add(js, this_val, NULL, type, cb, capture, once,
                                                 passive, 0, signal) < 0) {
                    JS_FreeCString(ctx, type);
                    JS_FreeValue(ctx, signal);
                    return JS_ThrowTypeError(ctx, "Illegal invocation: addEventListener");
                }
            }
        } else {
            if (!JS_IsNull(cb) && !JS_IsUndefined(cb))
                neko_event_listener_remove(js, this_val, NULL, type, cb, capture, 0);
        }
        JS_FreeCString(ctx, type);
        JS_FreeValue(ctx, signal);
        return JS_UNDEFINED;
    }
    case NEKO_M_EventTarget_dispatchEvent: {
        neko_event_t *target_ev = NULL;
        int dp = 0;
        int r;
        lxb_dom_node_t *node = NULL;
        if (argc < 1 || neko_arg_event(ctx, argv[0], &target_ev) < 0)
            return JS_ThrowTypeError(ctx, "dispatchEvent: argument is not an Event");
        {
            int iface = -1;
            void *op = neko_get_opaque(js, this_val, &iface);
            if (op && iface >= 0 && neko_iface_defs[iface].kind == NEKO_KIND_NODE)
                node = ((neko_node_wrap_t *)op)->node;
            else if (!JS_IsObject(this_val) ||
                     !(JS_VALUE_GET_PTR(this_val) == JS_VALUE_GET_PTR(js->global) ||
                       (iface >= 0 && neko_iface_ancestor(iface, NEKO_IF_EventTarget))))
                return JS_ThrowTypeError(ctx, "Illegal invocation: dispatchEvent");
        }
        target_ev->is_trusted = 0;
        r = neko_event_dispatch(js, this_val, node, argv[0], &dp);
        if (r < 0)
            return JS_EXCEPTION;
        return JS_NewBool(ctx, !dp);
    }
    case NEKO_M_Event_preventDefault:
        ev = neko_this_event(ctx, this_val, "Event.preventDefault");
        if (!ev)
            return JS_EXCEPTION;
        if (ev->cancelable && !ev->passive)
            ev->default_prevented = 1;
        return JS_UNDEFINED;
    case NEKO_M_Event_stopPropagation:
        ev = neko_this_event(ctx, this_val, "Event.stopPropagation");
        if (!ev)
            return JS_EXCEPTION;
        ev->stop_propagation = 1;
        return JS_UNDEFINED;
    case NEKO_M_Event_stopImmediatePropagation:
        ev = neko_this_event(ctx, this_val, "Event.stopImmediatePropagation");
        if (!ev)
            return JS_EXCEPTION;
        ev->stop_propagation = 1;
        ev->stop_immediate = 1;
        return JS_UNDEFINED;
    case NEKO_M_Event_composedPath:
        ev = neko_this_event(ctx, this_val, "Event.composedPath");
        if (!ev)
            return JS_EXCEPTION;
        if (!JS_IsUndefined(ev->path) && JS_IsArray(ev->path))
            return JS_DupValue(ctx, ev->path);
        return JS_NewArray(ctx);
    case NEKO_M_Event_initEvent: {
        const char *type;
        int b = 0, c = 0;
        ev = neko_this_event(ctx, this_val, "Event.initEvent");
        if (!ev)
            return JS_EXCEPTION;
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "initEvent: type required");
        if (neko_arg_string(ctx, argv[0], &type, NULL) < 0)
            return JS_EXCEPTION;
        if (argc > 1 && neko_arg_bool(ctx, argv[1], &b) < 0) { JS_FreeCString(ctx, type); return JS_EXCEPTION; }
        if (argc > 2 && neko_arg_bool(ctx, argv[2], &c) < 0) { JS_FreeCString(ctx, type); return JS_EXCEPTION; }
        free(ev->type);
        ev->type = neko_strdup(type);
        JS_FreeCString(ctx, type);
        ev->bubbles = b;
        ev->cancelable = c;
        ev->default_prevented = 0;
        ev->stop_propagation = 0;
        ev->stop_immediate = 0;
        ev->initialized = 1;
        return JS_UNDEFINED;
    }
    case NEKO_M_MouseEvent_getModifierState:
    case NEKO_M_KeyboardEvent_getModifierState: {
        const char *key = "";
        ev = neko_this_event(ctx, this_val, "Event.getModifierState");
        if (!ev)
            return JS_EXCEPTION;
        if (argc > 0 && neko_arg_string(ctx, argv[0], &key, NULL) < 0)
            return JS_EXCEPTION;
        {
            int r = 0;
            if (strcmp(key, "Control") == 0) r = ev->ctrl_key;
            else if (strcmp(key, "Shift") == 0) r = ev->shift_key;
            else if (strcmp(key, "Alt") == 0) r = ev->alt_key;
            else if (strcmp(key, "Meta") == 0) r = ev->meta_key;
            if (argc > 0)
                JS_FreeCString(ctx, key);
            return JS_NewBool(ctx, r);
        }
    }
    case NEKO_M_MediaQueryList_addListener: {
        neko_media_list_t *ml = (neko_media_list_t *)neko_this_iface(ctx, this_val, NEKO_IF_MediaQueryList, "MediaQueryList.addListener");
        if (!ml)
            return JS_EXCEPTION;
        if (ml->listener_idx >= 0)
            neko_unhold(js, "misc", ml->listener_idx);
        ml->listener_idx = argc > 0 ? neko_hold(js, "misc", argv[0]) : -1;
        return JS_UNDEFINED;
    }
    case NEKO_M_MediaQueryList_removeListener: {
        neko_media_list_t *ml = (neko_media_list_t *)neko_this_iface(ctx, this_val, NEKO_IF_MediaQueryList, "MediaQueryList.removeListener");
        if (!ml)
            return JS_EXCEPTION;
        if (ml->listener_idx >= 0) {
            neko_unhold(js, "misc", ml->listener_idx);
            ml->listener_idx = -1;
        }
        return JS_UNDEFINED;
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Event method %d", method_id);
}

JSValue neko_attr_get_events(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    if (attr_id == NEKO_ATTR_MediaQueryList_media || attr_id == NEKO_ATTR_MediaQueryList_matches)
        return neko_mql_getter(ctx, this_val, attr_id);
    return neko_event_getter(ctx, this_val, attr_id);
}

JSValue neko_attr_set_events(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    return neko_event_setter(ctx, this_val, attr_id, val);
}
