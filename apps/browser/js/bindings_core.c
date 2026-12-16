/* ==========================================================================
 * Neko Browse v3 - QuickJS class/wrapper core, NIDL-driven registration.
 * ==========================================================================
 */
#include "neko_js_internal.h"

/* forward decls from other modules */
void neko_class_finalizer(JSRuntime *rt, JSValueConst val);
void neko_class_gc_mark(JSRuntime *rt, JSValueConst val, JS_MarkFunc *mark_func);
JSValue neko_event_construct(neko_js_t *js, JSValueConst new_target, int iface,
                             int argc, JSValueConst *argv);
JSValue neko_other_construct(neko_js_t *js, JSValueConst new_target, int iface,
                             int argc, JSValueConst *argv, int *handled);
JSValue neko_url_construct(neko_js_t *js, JSValueConst new_target, int iface,
                           int argc, JSValueConst *argv);
JSValue neko_fetch_construct2(neko_js_t *js, JSValueConst new_target, int iface,
                              int argc, JSValueConst *argv, JSValue *out);
JSValue neko_observers_construct(neko_js_t *js, JSValueConst new_target, int iface,
                                 int argc, JSValueConst *argv);
void neko_media_list_mark(neko_js_t *js, int iface, void *opaque, JS_MarkFunc *mark_func);
int neko_media_list_finalize(neko_js_t *js, int iface, void *opaque);

static int neko_is_observer_iface(int iface)
{
    return iface == NEKO_IF_MutationObserver || iface == NEKO_IF_IntersectionObserver ||
           iface == NEKO_IF_ResizeObserver;
}

static int neko_is_fetch_iface(int iface)
{
    return iface >= NEKO_IF_Headers && iface <= NEKO_IF_XMLHttpRequest;
}

static int neko_is_url_iface(int iface)
{
    return iface >= NEKO_IF_URL && iface <= NEKO_IF_TextDecoder;
}

/* ------------------------------------------------------------------------- */
/* root bag                                                                  */
/* ------------------------------------------------------------------------- */

int neko_hold(neko_js_t *js, const char *slot, JSValueConst v)
{
    JSContext *ctx = js->ctx;
    JSValue arr = JS_GetPropertyStr(ctx, js->root, slot);
    int32_t len;
    JSValue lv;
    if (!JS_IsObject(arr)) {
        JS_FreeValue(ctx, arr);
        arr = JS_NewArray(ctx);
        if (JS_IsException(arr))
            return -1;
        JS_SetPropertyStr(ctx, js->root, slot, JS_DupValue(ctx, arr));
    }
    lv = JS_GetPropertyStr(ctx, arr, "length");
    len = 0;
    JS_ToInt32(ctx, &len, lv);
    JS_FreeValue(ctx, lv);
    if (len < 0)
        len = 0;
    JS_SetPropertyUint32(ctx, arr, (uint32_t)len, JS_DupValue(ctx, v));
    JS_FreeValue(ctx, arr);
    return len;
}

JSValue neko_held(neko_js_t *js, const char *slot, int idx)
{
    JSContext *ctx = js->ctx;
    JSValue arr, r;
    if (idx < 0)
        return JS_UNDEFINED;
    arr = JS_GetPropertyStr(ctx, js->root, slot);
    if (!JS_IsObject(arr)) {
        JS_FreeValue(ctx, arr);
        return JS_UNDEFINED;
    }
    r = JS_GetPropertyUint32(ctx, arr, (uint32_t)idx);
    JS_FreeValue(ctx, arr);
    return r;
}

void neko_unhold(neko_js_t *js, const char *slot, int idx)
{
    JSContext *ctx = js->ctx;
    JSValue arr;
    if (idx < 0)
        return;
    arr = JS_GetPropertyStr(ctx, js->root, slot);
    if (JS_IsObject(arr))
        JS_SetPropertyUint32(ctx, arr, (uint32_t)idx, JS_UNDEFINED);
    JS_FreeValue(ctx, arr);
}

int neko_protect(neko_js_t *js, JSValueConst v)
{
    return neko_hold(js, "protected", v);
}

neko_js_t *neko_js_from_ctx(JSContext *ctx)
{
    return (neko_js_t *)JS_GetContextOpaque(ctx);
}

int neko_iface_ancestor(int iface, int ancestor)
{
    int guard = 0;
    while (iface >= 0 && iface < NEKO_IF_COUNT && guard++ < NEKO_IF_COUNT) {
        if (iface == ancestor)
            return 1;
        iface = neko_iface_defs[iface].parent;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* class registration                                                        */
/* ------------------------------------------------------------------------- */

static JSValue neko_class_ctor_fn(JSContext *ctx, JSValueConst new_target,
                                  int argc, JSValueConst *argv, int iface)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    if (!neko_iface_defs[iface].constructible) {
        return JS_ThrowTypeError(ctx, "Illegal constructor: %s",
                                 neko_iface_defs[iface].name);
    }
    if (!JS_IsObject(new_target)) {
        return JS_ThrowTypeError(ctx, "Class constructor %s cannot be invoked without 'new'",
                                 neko_iface_defs[iface].name);
    }
    return neko_construct(js, new_target, iface, argc, argv);
}

static JSValue neko_method_fn(JSContext *ctx, JSValueConst this_val, int argc,
                              JSValueConst *argv, int method_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
#ifdef NEKO_M_FIRST_events
    if (method_id >= NEKO_M_FIRST_events && method_id <= NEKO_M_LAST_events)
        return neko_method_events(ctx, this_val, method_id, argc, argv);
#endif
#ifdef NEKO_M_FIRST_dom
    if (method_id >= NEKO_M_FIRST_dom && method_id <= NEKO_M_LAST_dom)
        return neko_method_dom(ctx, this_val, method_id, argc, argv);
#endif
#ifdef NEKO_M_FIRST_html
    if (method_id >= NEKO_M_FIRST_html && method_id <= NEKO_M_LAST_html)
        return neko_method_html(ctx, this_val, method_id, argc, argv);
#endif
#ifdef NEKO_M_FIRST_document
    if (method_id >= NEKO_M_FIRST_document && method_id <= NEKO_M_LAST_document)
        return neko_method_document(ctx, this_val, method_id, argc, argv);
#endif
#ifdef NEKO_M_FIRST_webapi
    if (method_id >= NEKO_M_FIRST_webapi && method_id <= NEKO_M_LAST_webapi)
        return neko_method_webapi(ctx, this_val, method_id, argc, argv);
#endif
    (void)js;
    return JS_ThrowTypeError(ctx, "Unknown binding method id %d", method_id);
}

JSValue neko_make_method_function(neko_js_t *js, int method_id, const char *name, int length)
{
    return JS_NewCFunctionMagic(js->ctx, (JSCFunctionMagic *)neko_method_fn, name, length,
                                JS_CFUNC_generic_magic, method_id);
}

static JSValue neko_attr_getter_fn(JSContext *ctx, JSValueConst this_val, int attr_id)
{
#ifdef NEKO_ATTR_FIRST_events
    if (attr_id >= NEKO_ATTR_FIRST_events && attr_id <= NEKO_ATTR_LAST_events)
        return neko_attr_get_events(ctx, this_val, attr_id);
#endif
#ifdef NEKO_ATTR_FIRST_dom
    if (attr_id >= NEKO_ATTR_FIRST_dom && attr_id <= NEKO_ATTR_LAST_dom)
        return neko_attr_get_dom(ctx, this_val, attr_id);
#endif
#ifdef NEKO_ATTR_FIRST_html
    if (attr_id >= NEKO_ATTR_FIRST_html && attr_id <= NEKO_ATTR_LAST_html)
        return neko_attr_get_html(ctx, this_val, attr_id);
#endif
#ifdef NEKO_ATTR_FIRST_document
    if (attr_id >= NEKO_ATTR_FIRST_document && attr_id <= NEKO_ATTR_LAST_document)
        return neko_attr_get_document(ctx, this_val, attr_id);
#endif
#ifdef NEKO_ATTR_FIRST_webapi
    if (attr_id >= NEKO_ATTR_FIRST_webapi && attr_id <= NEKO_ATTR_LAST_webapi)
        return neko_attr_get_webapi(ctx, this_val, attr_id);
#endif
    return JS_ThrowTypeError(ctx, "Unknown binding attribute id %d", attr_id);
}

static JSValue neko_attr_setter_fn(JSContext *ctx, JSValueConst this_val, JSValueConst val, int attr_id)
{
#ifdef NEKO_ATTR_FIRST_events
    if (attr_id >= NEKO_ATTR_FIRST_events && attr_id <= NEKO_ATTR_LAST_events)
        return neko_attr_set_events(ctx, this_val, attr_id, val);
#endif
#ifdef NEKO_ATTR_FIRST_dom
    if (attr_id >= NEKO_ATTR_FIRST_dom && attr_id <= NEKO_ATTR_LAST_dom)
        return neko_attr_set_dom(ctx, this_val, attr_id, val);
#endif
#ifdef NEKO_ATTR_FIRST_html
    if (attr_id >= NEKO_ATTR_FIRST_html && attr_id <= NEKO_ATTR_LAST_html)
        return neko_attr_set_html(ctx, this_val, attr_id, val);
#endif
#ifdef NEKO_ATTR_FIRST_document
    if (attr_id >= NEKO_ATTR_FIRST_document && attr_id <= NEKO_ATTR_LAST_document)
        return neko_attr_set_document(ctx, this_val, attr_id, val);
#endif
#ifdef NEKO_ATTR_FIRST_webapi
    if (attr_id >= NEKO_ATTR_FIRST_webapi && attr_id <= NEKO_ATTR_LAST_webapi)
        return neko_attr_set_webapi(ctx, this_val, attr_id, val);
#endif
    return JS_ThrowTypeError(ctx, "Unknown binding attribute id %d", attr_id);
}

static int neko_register_interface(neko_js_t *js, int iface)
{
    JSContext *ctx = js->ctx;
    JSRuntime *rt = js->rt;
    const neko_iface_def_t *def = &neko_iface_defs[iface];
    JSClassID cid = 0;
    JSClassDef cdef;
    JSValue proto, ctor;
    size_t i;

    JS_NewClassID(rt, &cid);
    js->class_ids[iface] = cid;
    if (cid < (JSClassID)(sizeof(js->iface_of_class) / sizeof(js->iface_of_class[0])))
        js->iface_of_class[cid] = iface;

    memset(&cdef, 0, sizeof(cdef));
    cdef.class_name = def->name;
    cdef.finalizer = neko_class_finalizer;
    cdef.gc_mark = neko_class_gc_mark;
    if (JS_NewClass(rt, cid, &cdef) < 0)
        return -1;

    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    js->protos[iface] = proto;
    neko_protect(js, proto);
    if (def->parent >= 0) {
        JSValue parent_proto = js->protos[def->parent];
        if (JS_SetPrototype(ctx, proto, parent_proto) < 0) {
            JS_FreeValue(ctx, proto);
            return -1;
        }
    }

    /* methods */
    for (i = 0; i < def->method_count; i++) {
        const neko_method_def_t *m = &def->methods[i];
        JSValue fn = JS_NewCFunctionMagic(ctx, (JSCFunctionMagic *)neko_method_fn,
                                          m->name, m->length, JS_CFUNC_generic_magic, m->id);
        if (JS_IsException(fn))
            return -1;
        if (JS_SetPropertyStr(ctx, proto, m->name, fn) < 0)
            return -1;
    }

    /* attributes (accessor properties) */
    for (i = 0; i < def->attr_count; i++) {
        const neko_attr_def_t *a = &def->attrs[i];
        JSAtom atom = JS_NewAtom(ctx, a->name);
        JSValue getter = JS_NewCFunctionMagic(ctx, (JSCFunctionMagic *)neko_attr_getter_fn,
                                              a->name, 0, JS_CFUNC_getter_magic, a->id);
        JSValue setter = JS_UNDEFINED;
        if (a->has_setter) {
            setter = JS_NewCFunctionMagic(ctx, (JSCFunctionMagic *)neko_attr_setter_fn,
                                          a->name, 1, JS_CFUNC_setter_magic, a->id);
        }
        if (JS_IsException(getter) || JS_IsException(setter)) {
            JS_FreeAtom(ctx, atom);
            return -1;
        }
        if (JS_DefinePropertyGetSet(ctx, proto, atom, getter, setter,
                                    JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE) < 0)
            return -1;
        JS_FreeAtom(ctx, atom);
    }

    /* constructor */
    ctor = JS_NewCFunctionMagic(ctx, (JSCFunctionMagic *)neko_class_ctor_fn,
                                def->name, def->ctor_length,
                                JS_CFUNC_constructor_or_func_magic, iface);
    if (JS_IsException(ctor))
        return -1;
    JS_SetConstructorBit(ctx, ctor, true);
    js->ctors[iface] = ctor;
    neko_protect(js, ctor);
    JS_SetPropertyStr(ctx, ctor, "prototype", JS_DupValue(ctx, proto));
    JS_DefinePropertyValueStr(ctx, proto, "constructor", JS_DupValue(ctx, ctor),
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    if (def->parent >= 0) {
        JSValue parent_ctor = js->ctors[def->parent];
        JS_SetPrototype(ctx, ctor, parent_ctor);
    }
    JS_SetPropertyStr(ctx, js->global, def->name, JS_DupValue(ctx, ctor));

    /* constants (interface object + prototype) */
    for (i = 0; i < def->const_count; i++) {
        const neko_const_def_t *c = &def->consts[i];
        JSValue v = JS_NewNumber(ctx, c->value);
        JS_DefinePropertyValueStr(ctx, ctor, c->name, JS_DupValue(ctx, v),
                                  JS_PROP_ENUMERABLE);
        JS_DefinePropertyValueStr(ctx, proto, c->name, v, 0);
    }
    /* the raw js->protos/js->ctors entries are kept alive through the protected
     * root bag; release the local references taken at creation time. */
    JS_FreeValue(ctx, proto);
    JS_FreeValue(ctx, ctor);
    return 0;
}

int neko_bindings_init(neko_js_t *js)
{
    int i;
    for (i = 0; i < (int)(sizeof(js->iface_of_class) / sizeof(js->iface_of_class[0])); i++)
        js->iface_of_class[i] = -1;
    for (i = 0; i < NEKO_IF_COUNT; i++)
        js->class_ids[i] = 0;
    for (i = 0; i < NEKO_IF_COUNT; i++) {
        const neko_iface_def_t *def = &neko_iface_defs[i];
        if (def->parent >= 0 && js->class_ids[def->parent] == 0) {
            neko_set_error(js, "internal: interface %s registered before parent %s",
                           def->name, neko_iface_defs[def->parent].name);
            return -1;
        }
        if (neko_register_interface(js, i) < 0) {
            neko_set_error(js, "failed to register interface %s", def->name);
            return -1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* finalization / GC marking                                                 */
/* ------------------------------------------------------------------------- */

static void neko_node_finalizer(JSRuntime *rt, neko_node_wrap_t *w)
{
    neko_node_cache_t *c = w->cache;
    if (c) {
        if (c->wrap == w) {
            if (w->node && w->node->user == c)
                w->node->user = NULL;
            c->wrap = NULL;
            w->cache = NULL;
            free(c);
        }
        /* if cache->wrap != w the cache belongs to a newer wrapper: leave it */
    }
    if (!JS_IsUndefined(w->style_cache))
        JS_FreeValueRT(rt, w->style_cache);
    if (!JS_IsUndefined(w->classlist_cache))
        JS_FreeValueRT(rt, w->classlist_cache);
    if (!JS_IsUndefined(w->dataset_cache))
        JS_FreeValueRT(rt, w->dataset_cache);
    free(w);
}

void neko_class_finalizer(JSRuntime *rt, JSValueConst val)
{
    neko_js_t *js = (neko_js_t *)JS_GetRuntimeOpaque(rt);
    JSClassID cid = JS_GetClassID(val);
    void *op;
    int iface;
    if (!js || cid == 0 || cid >= (JSClassID)(sizeof(js->iface_of_class) / sizeof(js->iface_of_class[0])))
        return;
    iface = js->iface_of_class[cid];
    if (iface < 0 || iface >= NEKO_IF_COUNT)
        return;
    op = JS_GetOpaque(val, cid);
    if (!op)
        return;
    if (neko_iface_defs[iface].kind == NEKO_KIND_NODE) {
        neko_node_finalizer(rt, (neko_node_wrap_t *)op);
    } else if (neko_iface_defs[iface].kind == NEKO_KIND_EVENT) {
        neko_event_free_wrapper(js, (neko_event_t *)op);
    } else if (neko_is_observer_iface(iface)) {
        (void)neko_finalize_observers(js, iface, op);
    } else if (neko_is_fetch_iface(iface)) {
        (void)neko_fetch_finalize(js, iface, op);
    } else if (neko_is_url_iface(iface)) {
        (void)neko_url_finalize(js, iface, op);
    } else if (iface == NEKO_IF_MediaQueryList) {
        (void)neko_media_list_finalize(js, iface, op);
    } else {
        (void)neko_finalize_other(js, iface, op);
    }
}

void neko_class_gc_mark(JSRuntime *rt, JSValueConst val, JS_MarkFunc *mark_func)
{
    neko_js_t *js = (neko_js_t *)JS_GetRuntimeOpaque(rt);
    JSClassID cid = JS_GetClassID(val);
    void *op;
    int iface;
    if (!js || cid == 0 || cid >= (JSClassID)(sizeof(js->iface_of_class) / sizeof(js->iface_of_class[0])))
        return;
    iface = js->iface_of_class[cid];
    if (iface < 0 || iface >= NEKO_IF_COUNT)
        return;
    op = JS_GetOpaque(val, cid);
    if (!op)
        return;
    if (neko_iface_defs[iface].kind == NEKO_KIND_NODE) {
        neko_node_wrap_t *w = (neko_node_wrap_t *)op;
        if (!JS_IsUndefined(w->style_cache))
            JS_MarkValue(rt, w->style_cache, mark_func);
        if (!JS_IsUndefined(w->classlist_cache))
            JS_MarkValue(rt, w->classlist_cache, mark_func);
        if (!JS_IsUndefined(w->dataset_cache))
            JS_MarkValue(rt, w->dataset_cache, mark_func);
    } else if (neko_iface_defs[iface].kind == NEKO_KIND_EVENT) {
        neko_event_mark(js, (neko_event_t *)op, mark_func);
    } else if (neko_is_observer_iface(iface)) {
        neko_mark_observers(js, iface, op, mark_func);
    } else if (neko_is_fetch_iface(iface)) {
        neko_fetch_mark(js, iface, op, mark_func);
    } else if (neko_is_url_iface(iface)) {
        neko_url_mark(js, iface, op, mark_func);
    } else if (iface == NEKO_IF_MediaQueryList) {
        neko_media_list_mark(js, iface, op, mark_func);
    } else {
        neko_mark_other(js, iface, op, mark_func);
    }
}

/* ------------------------------------------------------------------------- */
/* object creation / unwrapping                                              */
/* ------------------------------------------------------------------------- */

JSValue neko_new_wrapper(neko_js_t *js, int iface, size_t size, void **out)
{
    JSValue obj;
    void *op;
    obj = JS_NewObjectProtoClass(js->ctx, js->protos[iface], js->class_ids[iface]);
    if (JS_IsException(obj))
        return obj;
    op = calloc(1, size ? size : 1);
    if (!op) {
        JS_FreeValue(js->ctx, obj);
        return JS_ThrowInternalError(js->ctx, "out of memory");
    }
    if (JS_SetOpaque(obj, op) < 0) {
        free(op);
        JS_FreeValue(js->ctx, obj);
        return JS_ThrowInternalError(js->ctx, "cannot set opaque");
    }
    if (out)
        *out = op;
    return obj;
}

JSValue neko_new_wrapper_proto(neko_js_t *js, JSValueConst new_target, int iface,
                               size_t size, void **out)
{
    JSContext *ctx = js->ctx;
    JSValue proto = JS_UNDEFINED;
    JSValue obj;
    void *op;
    if (JS_IsObject(new_target)) {
        proto = JS_GetPropertyStr(ctx, new_target, "prototype");
        if (JS_IsException(proto))
            return JS_EXCEPTION;
        if (!JS_IsObject(proto)) {
            JS_FreeValue(ctx, proto);
            proto = JS_UNDEFINED;
        }
    }
    obj = JS_NewObjectProtoClass(ctx, JS_IsUndefined(proto) ? js->protos[iface] : proto,
                                 js->class_ids[iface]);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj))
        return obj;
    op = calloc(1, size ? size : 1);
    if (!op) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowInternalError(ctx, "out of memory");
    }
    if (JS_SetOpaque(obj, op) < 0) {
        free(op);
        JS_FreeValue(ctx, obj);
        return JS_ThrowInternalError(ctx, "cannot set opaque");
    }
    if (out)
        *out = op;
    return obj;
}

JSValue neko_wrap_opaque_proto(neko_js_t *js, JSValueConst new_target, int iface,
                               void *opaque)
{
    JSContext *ctx = js->ctx;
    JSValue proto = JS_UNDEFINED;
    JSValue obj;
    if (JS_IsObject(new_target)) {
        proto = JS_GetPropertyStr(ctx, new_target, "prototype");
        if (JS_IsException(proto))
            return JS_EXCEPTION;
        if (!JS_IsObject(proto)) {
            JS_FreeValue(ctx, proto);
            proto = JS_UNDEFINED;
        }
    }
    obj = JS_NewObjectProtoClass(ctx, JS_IsUndefined(proto) ? js->protos[iface] : proto,
                                 js->class_ids[iface]);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj))
        return obj;
    if (JS_SetOpaque(obj, opaque) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowInternalError(ctx, "cannot set opaque");
    }
    return obj;
}

JSValue neko_make_proxy_handler(neko_js_t *js, JSCFunction *get, JSCFunction *set,
                                JSCFunction *del, JSCFunction *own_keys,
                                JSCFunction *get_own_desc, JSCFunction *has)
{
    JSContext *ctx = js->ctx;
    JSValue h = JS_NewObject(ctx);
    if (JS_IsException(h))
        return h;
    if (get)
        JS_SetPropertyStr(ctx, h, "get", JS_NewCFunction(ctx, get, "get", 3));
    if (set)
        JS_SetPropertyStr(ctx, h, "set", JS_NewCFunction(ctx, set, "set", 4));
    if (del)
        JS_SetPropertyStr(ctx, h, "deleteProperty", JS_NewCFunction(ctx, del, "deleteProperty", 2));
    if (own_keys)
        JS_SetPropertyStr(ctx, h, "ownKeys", JS_NewCFunction(ctx, own_keys, "ownKeys", 1));
    if (get_own_desc)
        JS_SetPropertyStr(ctx, h, "getOwnPropertyDescriptor",
                          JS_NewCFunction(ctx, get_own_desc, "getOwnPropertyDescriptor", 2));
    if (has)
        JS_SetPropertyStr(ctx, h, "has", JS_NewCFunction(ctx, has, "has", 2));
    return h;
}

JSValue neko_new_proxy(neko_js_t *js, JSValueConst target, JSValueConst handler)
{
    return JS_NewProxy(js->ctx, target, handler);
}

void *neko_get_opaque(neko_js_t *js, JSValueConst v, int *iface_out)
{
    JSContext *ctx = js->ctx;
    JSValueConst t = v;
    JSValue target = JS_UNDEFINED;
    JSClassID cid;
    int iface;
    void *op;
    if (iface_out)
        *iface_out = -1;
    if (!JS_IsObject(v))
        return NULL;
    if (JS_IsProxy(v)) {
        target = JS_GetProxyTarget(ctx, v);
        if (JS_IsException(target))
            return NULL;
        t = target;
    }
    cid = JS_GetClassID(t);
    if (cid == 0 || cid >= (JSClassID)(sizeof(js->iface_of_class) / sizeof(js->iface_of_class[0]))) {
        JS_FreeValue(ctx, target);
        return NULL;
    }
    iface = js->iface_of_class[cid];
    if (iface < 0 || iface >= NEKO_IF_COUNT) {
        JS_FreeValue(ctx, target);
        return NULL;
    }
    op = JS_GetOpaque(t, cid);
    if (iface_out)
        *iface_out = iface;
    JS_FreeValue(ctx, target);
    return op;
}

int neko_this_iface_opt(JSContext *ctx, JSValueConst this_val, int iface,
                        const char *what, void **out)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int got = -1;
    void *op = neko_get_opaque(js, this_val, &got);
    *out = NULL;
    if (op && got >= 0 && neko_iface_defs[got].kind != NEKO_KIND_NODE &&
        neko_iface_ancestor(got, iface)) {
        *out = op;
        return 0;
    }
    JS_ThrowTypeError(ctx, "Illegal invocation: %s requires a %s receiver", what,
                      neko_iface_defs[iface].name);
    return -1;
}

void *neko_this_iface(JSContext *ctx, JSValueConst this_val, int iface, const char *what)
{
    void *out = NULL;
    if (neko_this_iface_opt(ctx, this_val, iface, what, &out) < 0)
        return NULL;
    return out;
}

neko_node_wrap_t *neko_this_node(JSContext *ctx, JSValueConst this_val, const char *what)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int got = -1;
    void *op = neko_get_opaque(js, this_val, &got);
    if (!op || got < 0 || neko_iface_defs[got].kind != NEKO_KIND_NODE) {
        JS_ThrowTypeError(ctx, "Illegal invocation: %s requires a DOM node receiver", what);
        return NULL;
    }
    if (!((neko_node_wrap_t *)op)->node) {
        JS_ThrowTypeError(ctx, "Illegal invocation: %s called on a detached/destroyed node", what);
        return NULL;
    }
    return (neko_node_wrap_t *)op;
}

lxb_dom_node_t *neko_this_node_ptr(JSContext *ctx, JSValueConst this_val, const char *what)
{
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, what);
    return w ? w->node : NULL;
}

/* ------------------------------------------------------------------------- */
/* node wrapping with identity cache in node->user                            */
/* ------------------------------------------------------------------------- */

static const struct { const char *tag; int iface; } neko_tag_map[] = {
    { "html", NEKO_IF_HTMLHtmlElement },
    { "head", NEKO_IF_HTMLHeadElement },
    { "body", NEKO_IF_HTMLBodyElement },
    { "title", NEKO_IF_HTMLTitleElement },
    { "meta", NEKO_IF_HTMLMetaElement },
    { "link", NEKO_IF_HTMLLinkElement },
    { "style", NEKO_IF_HTMLStyleElement },
    { "script", NEKO_IF_HTMLScriptElement },
    { "template", NEKO_IF_HTMLTemplateElement },
    { "iframe", NEKO_IF_HTMLIFrameElement },
    { "a", NEKO_IF_HTMLAnchorElement },
    { "img", NEKO_IF_HTMLImageElement },
    { "input", NEKO_IF_HTMLInputElement },
    { "textarea", NEKO_IF_HTMLTextAreaElement },
    { "select", NEKO_IF_HTMLSelectElement },
    { "option", NEKO_IF_HTMLOptionElement },
    { "form", NEKO_IF_HTMLFormElement },
    { "button", NEKO_IF_HTMLButtonElement },
    { "label", NEKO_IF_HTMLLabelElement },
    { "ul", NEKO_IF_HTMLUListElement },
    { "ol", NEKO_IF_HTMLOListElement },
    { "li", NEKO_IF_HTMLLIElement },
    { "table", NEKO_IF_HTMLTableElement },
    { "canvas", NEKO_IF_HTMLCanvasElement },
    { "video", NEKO_IF_HTMLVideoElement },
    { "audio", NEKO_IF_HTMLAudioElement },
    { "source", NEKO_IF_HTMLSourceElement },
    { "picture", NEKO_IF_HTMLPictureElement },
    { "slot", NEKO_IF_HTMLSlotElement },
    { "div", NEKO_IF_HTMLDivElement },
    { "span", NEKO_IF_HTMLSpanElement },
    { "p", NEKO_IF_HTMLParagraphElement },
};

int neko_iface_for_node(lxb_dom_node_t *node)
{
    size_t i;
    if (!node)
        return NEKO_IF_Node;
    switch (node->type) {
    case LXB_DOM_NODE_TYPE_ELEMENT:
        if (node->ns == LXB_NS_HTML) {
            lxb_dom_node_t *n = node;
            size_t len = 0;
            const lxb_char_t *name = lxb_dom_element_local_name(lxb_dom_interface_element(n), &len);
            if (name) {
                for (i = 0; i < sizeof(neko_tag_map) / sizeof(neko_tag_map[0]); i++) {
                    if (strlen(neko_tag_map[i].tag) == len &&
                        memcmp(neko_tag_map[i].tag, name, len) == 0)
                        return neko_tag_map[i].iface;
                }
            }
            return NEKO_IF_HTMLElement;
        }
        return NEKO_IF_Element;
    case LXB_DOM_NODE_TYPE_TEXT:
        return NEKO_IF_Text;
    case LXB_DOM_NODE_TYPE_CDATA_SECTION:
        return NEKO_IF_Text;
    case LXB_DOM_NODE_TYPE_COMMENT:
        return NEKO_IF_Comment;
    case LXB_DOM_NODE_TYPE_DOCUMENT:
        return NEKO_IF_Document;
    case LXB_DOM_NODE_TYPE_DOCUMENT_TYPE:
        return NEKO_IF_DocumentType;
    case LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT:
        return NEKO_IF_DocumentFragment;
    case LXB_DOM_NODE_TYPE_ATTRIBUTE:
        return NEKO_IF_Attr;
    case LXB_DOM_NODE_TYPE_SHADOW_ROOT:
        return NEKO_IF_ShadowRoot;
    default:
        return NEKO_IF_Node;
    }
}

static void neko_cache_node_finish(neko_js_t *js, lxb_dom_node_t *node, int iface,
                                   JSValue obj)
{
    neko_node_wrap_t *w = (neko_node_wrap_t *)JS_GetOpaque(obj, js->class_ids[iface]);
    neko_node_cache_t *c;
    if (!w)
        return;
    c = (neko_node_cache_t *)calloc(1, sizeof(*c));
    if (!c)
        return;
    c->wrap = w;
    c->ctx = js->ctx;
    c->obj = obj;
    w->node = node;
    w->cache = c;
    w->iface = iface;
    node->user = c;
}

JSValue neko_wrap_node(neko_js_t *js, lxb_dom_node_t *node)
{
    JSContext *ctx = js->ctx;
    neko_node_cache_t *c;
    int iface;
    JSValue obj;
    void *op;
    if (!node)
        return JS_NULL;
    c = (neko_node_cache_t *)node->user;
    if (c && c->ctx == ctx && c->wrap && c->wrap->node == node)
        return JS_DupValue(ctx, c->obj);
    iface = neko_iface_for_node(node);
    obj = JS_NewObjectProtoClass(ctx, js->protos[iface], js->class_ids[iface]);
    if (JS_IsException(obj))
        return obj;
    op = calloc(1, sizeof(neko_node_wrap_t));
    if (!op) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowInternalError(ctx, "out of memory");
    }
    if (JS_SetOpaque(obj, op) < 0) {
        free(op);
        JS_FreeValue(ctx, obj);
        return JS_ThrowInternalError(ctx, "cannot set opaque");
    }
    {
        neko_node_wrap_t *w = (neko_node_wrap_t *)op;
        w->style_cache = JS_UNDEFINED;
        w->classlist_cache = JS_UNDEFINED;
        w->dataset_cache = JS_UNDEFINED;
    }
    neko_cache_node_finish(js, node, iface, obj);
    return obj;
}

/* Wrap a freshly created node with new_target.prototype (JS subclassing of
 * DOM constructors such as new Text(), Image()...).  node must have no cache. */
static JSValue neko_wrap_node_proto(neko_js_t *js, lxb_dom_node_t *node,
                                    int iface, JSValueConst new_target)
{
    JSContext *ctx = js->ctx;
    JSValue proto = JS_UNDEFINED;
    JSValue obj;
    void *op;
    if (JS_IsObject(new_target)) {
        proto = JS_GetPropertyStr(ctx, new_target, "prototype");
        if (JS_IsException(proto))
            return JS_EXCEPTION;
        if (!JS_IsObject(proto)) {
            JS_FreeValue(ctx, proto);
            proto = JS_UNDEFINED;
        }
    }
    obj = JS_NewObjectProtoClass(ctx, JS_IsUndefined(proto) ? js->protos[iface] : proto,
                                 js->class_ids[iface]);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj))
        return obj;
    op = calloc(1, sizeof(neko_node_wrap_t));
    if (!op) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowInternalError(ctx, "out of memory");
    }
    if (JS_SetOpaque(obj, op) < 0) {
        free(op);
        JS_FreeValue(ctx, obj);
        return JS_ThrowInternalError(ctx, "cannot set opaque");
    }
    {
        neko_node_wrap_t *w = (neko_node_wrap_t *)op;
        w->style_cache = JS_UNDEFINED;
        w->classlist_cache = JS_UNDEFINED;
        w->dataset_cache = JS_UNDEFINED;
    }
    neko_cache_node_finish(js, node, iface, obj);
    return obj;
}

void neko_invalidate_subtree(neko_js_t *js, lxb_dom_node_t *node)
{
    neko_node_cache_t *c;
    lxb_dom_node_t *child;
    if (!node || !js)
        return;
    c = (neko_node_cache_t *)node->user;
    if (c && c->ctx == js->ctx) {
        if (c->wrap && c->wrap->node == node) {
            c->wrap->node = NULL;
            c->wrap->cache = NULL;
            c->wrap = NULL;
        }
        if (c->wrap == NULL)
            free(c);
        node->user = NULL;
    }
    /* template content fragment lives outside the child list */
    if (node->type == LXB_DOM_NODE_TYPE_ELEMENT && neko_tag_is(node, "template")) {
        lxb_html_template_element_t *tpl = lxb_html_interface_template(node);
        if (tpl && tpl->content) {
            lxb_dom_node_t *frag = lxb_dom_interface_node(tpl->content);
            if (frag != node)
                neko_invalidate_subtree(js, frag);
        }
    }
    for (child = node->first_child; child; child = child->next)
        neko_invalidate_subtree(js, child);
}

void neko_invalidate_all_nodes(neko_js_t *js)
{
    if (js && js->doc) {
        lxb_dom_node_t *root = lxb_dom_interface_node(js->doc);
        if (root->user) {
            neko_invalidate_subtree(js, root);
        } else {
            lxb_dom_node_t *child;
            for (child = root->first_child; child; child = child->next)
                neko_invalidate_subtree(js, child);
        }
    }
}

int neko_node_equal(JSValueConst a, JSValueConst b)
{
    return JS_VALUE_GET_TAG(a) == JS_VALUE_GET_TAG(b) &&
           JS_VALUE_GET_PTR(a) == JS_VALUE_GET_PTR(b);
}

/* ------------------------------------------------------------------------- */
/* argument conversion helpers                                               */
/* ------------------------------------------------------------------------- */

int neko_is_nullish(JSValueConst v)
{
    return JS_IsNull(v) || JS_IsUndefined(v);
}

int neko_arg_string(JSContext *ctx, JSValueConst v, const char **out, size_t *len)
{
    size_t l = 0;
    const char *s = JS_ToCStringLen(ctx, &l, v);
    if (!s)
        return -1;
    *out = s;
    if (len)
        *len = l;
    return 0;
}

int neko_arg_i32(JSContext *ctx, JSValueConst v, int32_t *out)
{
    return JS_ToInt32(ctx, out, v);
}

int neko_arg_u32(JSContext *ctx, JSValueConst v, uint32_t *out)
{
    return JS_ToUint32(ctx, out, v);
}

int neko_arg_double(JSContext *ctx, JSValueConst v, double *out)
{
    return JS_ToFloat64(ctx, out, v);
}

int neko_arg_bool(JSContext *ctx, JSValueConst v, int *out)
{
    int r = JS_ToBool(ctx, v);
    if (r < 0)
        return -1;
    *out = r;
    return 0;
}

int neko_arg_node(JSContext *ctx, JSValueConst v, lxb_dom_node_t **out, int allow_null)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op;
    if (neko_is_nullish(v)) {
        if (!allow_null) {
            JS_ThrowTypeError(ctx, "Argument is not a Node (null/undefined)");
            return -1;
        }
        *out = NULL;
        return 0;
    }
    op = neko_get_opaque(js, v, &iface);
    if (!op || iface < 0 || neko_iface_defs[iface].kind != NEKO_KIND_NODE ||
        !((neko_node_wrap_t *)op)->node) {
        JS_ThrowTypeError(ctx, "Argument is not a Node");
        return -1;
    }
    *out = ((neko_node_wrap_t *)op)->node;
    return 0;
}

int neko_arg_event(JSContext *ctx, JSValueConst v, neko_event_t **out)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op = neko_get_opaque(js, v, &iface);
    if (!op || iface < 0 || neko_iface_defs[iface].kind != NEKO_KIND_EVENT) {
        JS_ThrowTypeError(ctx, "Argument is not an Event");
        return -1;
    }
    *out = (neko_event_t *)op;
    return 0;
}

int neko_throw(JSContext *ctx, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    JS_ThrowTypeError(ctx, "%s", buf);
    return -1;
}

JSValue neko_dom_error(JSContext *ctx, const char *name, const char *message)
{
    return JS_ThrowDOMException(ctx, name, "%s", message);
}

JSValue neko_make_error(neko_js_t *js, const char *name, const char *message)
{
    JSContext *ctx = js->ctx;
    JSValue err = JS_NewError(ctx);
    if (JS_IsException(err))
        return err;
    if (message)
        JS_SetPropertyStr(ctx, err, "message", JS_NewString(ctx, message));
    if (name)
        JS_SetPropertyStr(ctx, err, "name", JS_NewString(ctx, name));
    return err;
}

char *neko_value_to_utf8(JSContext *ctx, JSValueConst v, size_t *out_len)
{
    size_t len = 0;
    const char *s = JS_ToCStringLen(ctx, &len, v);
    char *r;
    if (!s)
        return NULL;
    r = neko_strndup(s, len);
    JS_FreeCString(ctx, s);
    if (out_len)
        *out_len = len;
    return r;
}

JSValue neko_array_from_strings(JSContext *ctx, char *const *items, size_t count)
{
    JSValue arr = JS_NewArray(ctx);
    size_t i;
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < count; i++) {
        JSValue s = JS_NewString(ctx, items[i] ? items[i] : "");
        if (JS_IsException(s) || JS_SetPropertyUint32(ctx, arr, (uint32_t)i, s) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

/* ------------------------------------------------------------------------- */
/* constructors                                                              */
/* ------------------------------------------------------------------------- */

static JSValue neko_construct_dom_node(neko_js_t *js, JSValueConst new_target,
                                       int iface, int argc, JSValueConst *argv)
{
    JSContext *ctx = js->ctx;
    lxb_dom_document_t *doc = neko_js_doc_dom(js);
    lxb_dom_node_t *node = NULL;
    JSValue obj;

    if (!doc)
        return JS_ThrowTypeError(ctx, "No document for constructor");

    switch (iface) {
    case NEKO_IF_Text: {
        const char *s = "";
        size_t len = 0;
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            if (neko_arg_string(ctx, argv[0], &s, &len) < 0)
                return JS_EXCEPTION;
        } else if (argc > 0) {
            s = "null";
            len = 4;
        }
        node = lxb_dom_interface_node(lxb_dom_document_create_text_node(
            doc, (const lxb_char_t *)(argc > 0 ? s : ""), argc > 0 ? len : 0));
        if (argc > 0 && !neko_is_nullish(argv[0]))
            JS_FreeCString(ctx, s);
        break;
    }
    case NEKO_IF_Comment: {
        const char *s = "";
        size_t len = 0;
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            if (neko_arg_string(ctx, argv[0], &s, &len) < 0)
                return JS_EXCEPTION;
        } else if (argc > 0) {
            s = "null";
            len = 4;
        }
        node = lxb_dom_interface_node(lxb_dom_document_create_comment(
            doc, (const lxb_char_t *)(argc > 0 ? s : ""), argc > 0 ? len : 0));
        if (argc > 0 && !neko_is_nullish(argv[0]))
            JS_FreeCString(ctx, s);
        break;
    }
    case NEKO_IF_DocumentFragment: {
        lxb_dom_document_fragment_t *f = lxb_dom_document_create_document_fragment(doc);
        node = f ? lxb_dom_interface_node(f) : NULL;
        break;
    }
    case NEKO_IF_Attr: {
        const char *name = "";
        const char *value = "";
        size_t nlen = 0, vlen = 0;
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            if (neko_arg_string(ctx, argv[0], &name, &nlen) < 0)
                return JS_EXCEPTION;
        }
        if (argc > 1 && !neko_is_nullish(argv[1])) {
            if (neko_arg_string(ctx, argv[1], &value, &vlen) < 0) {
                if (argc > 0 && !neko_is_nullish(argv[0]))
                    JS_FreeCString(ctx, name);
                return JS_EXCEPTION;
            }
        }
        {
            lxb_dom_attr_t *attr = lxb_dom_attr_interface_create(doc);
            if (attr) {
                lxb_dom_attr_set_name(attr, (const lxb_char_t *)name,
                                      argc > 0 && !neko_is_nullish(argv[0]) ? nlen : 0, true);
                if (argc > 1 && !neko_is_nullish(argv[1]))
                    lxb_dom_attr_set_value(attr, (const lxb_char_t *)value, vlen);
                node = lxb_dom_interface_node(attr);
            }
        }
        if (argc > 0 && !neko_is_nullish(argv[0]))
            JS_FreeCString(ctx, name);
        if (argc > 1 && !neko_is_nullish(argv[1]))
            JS_FreeCString(ctx, value);
        break;
    }
    default:
        return JS_ThrowTypeError(ctx, "Illegal constructor");
    }
    if (!node)
        return JS_ThrowTypeError(ctx, "Cannot construct DOM node");
    obj = neko_wrap_node_proto(js, node, iface, new_target);
    return obj;
}

static JSValue neko_construct_element(neko_js_t *js, JSValueConst new_target,
                                      int iface, int argc, JSValueConst *argv)
{
    JSContext *ctx = js->ctx;
    lxb_dom_document_t *doc = neko_js_doc_dom(js);
    const char *tag = iface == NEKO_IF_HTMLImageElement ? "img" :
                      iface == NEKO_IF_HTMLOptionElement ? "option" :
                      iface == NEKO_IF_HTMLAudioElement ? "audio" : NULL;
    lxb_dom_node_t *node;
    JSValue obj;
    if (!doc || !tag)
        return JS_ThrowTypeError(ctx, "Illegal constructor");
    node = lxb_dom_interface_node(lxb_dom_document_create_element(
        doc, (const lxb_char_t *)tag, strlen(tag), NULL));
    if (!node)
        return JS_ThrowTypeError(ctx, "Cannot construct element");
    obj = neko_wrap_node_proto(js, node, iface, new_target);
    if (JS_IsException(obj))
        return obj;
    if (iface == NEKO_IF_HTMLImageElement) {
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            const char *s;
            size_t len;
            if (neko_arg_string(ctx, argv[0], &s, &len) == 0) {
                lxb_dom_element_set_attribute(lxb_dom_interface_element(node),
                    (const lxb_char_t *)"width", 5, (const lxb_char_t *)s, len);
                JS_FreeCString(ctx, s);
            }
        }
        if (argc > 1 && !neko_is_nullish(argv[1])) {
            const char *s;
            size_t len;
            if (neko_arg_string(ctx, argv[1], &s, &len) == 0) {
                lxb_dom_element_set_attribute(lxb_dom_interface_element(node),
                    (const lxb_char_t *)"height", 6, (const lxb_char_t *)s, len);
                JS_FreeCString(ctx, s);
            }
        }
    } else if (iface == NEKO_IF_HTMLOptionElement) {
        const char *text = "", *value = "";
        size_t tlen = 0, vlen = 0;
        int have_text = 0, have_value = 0;
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            if (neko_arg_string(ctx, argv[0], &text, &tlen) < 0)
                return JS_EXCEPTION;
            have_text = 1;
        }
        if (argc > 1 && !neko_is_nullish(argv[1])) {
            if (neko_arg_string(ctx, argv[1], &value, &vlen) < 0) {
                if (have_text) JS_FreeCString(ctx, text);
                return JS_EXCEPTION;
            }
            have_value = 1;
        }
        if (have_text) {
            lxb_dom_node_t *tn = lxb_dom_interface_node(lxb_dom_document_create_text_node(
                doc, (const lxb_char_t *)text, tlen));
            if (tn)
                lxb_dom_node_insert_child(node, tn);
            JS_FreeCString(ctx, text);
        }
        if (have_value) {
            lxb_dom_element_set_attribute(lxb_dom_interface_element(node),
                (const lxb_char_t *)"value", 5, (const lxb_char_t *)value, vlen);
            JS_FreeCString(ctx, value);
        }
        if (argc > 2) {
            int b = 0;
            if (neko_arg_bool(ctx, argv[2], &b) == 0 && b)
                lxb_dom_element_set_attribute(lxb_dom_interface_element(node),
                    (const lxb_char_t *)"selected", 8, (const lxb_char_t *)"", 0);
        }
        if (argc > 3) {
            int b = 0;
            if (neko_arg_bool(ctx, argv[3], &b) == 0 && b)
                lxb_dom_element_set_attribute(lxb_dom_interface_element(node),
                    (const lxb_char_t *)"selected", 8, (const lxb_char_t *)"", 0);
        }
    }
    return obj;
}

JSValue neko_construct(neko_js_t *js, JSValueConst new_target, int iface,
                       int argc, JSValueConst *argv)
{
    if (neko_iface_defs[iface].kind == NEKO_KIND_EVENT)
        return neko_event_construct(js, new_target, iface, argc, argv);
    switch (iface) {
    case NEKO_IF_Text:
    case NEKO_IF_Comment:
    case NEKO_IF_DocumentFragment:
    case NEKO_IF_Attr:
        return neko_construct_dom_node(js, new_target, iface, argc, argv);
    case NEKO_IF_HTMLImageElement:
    case NEKO_IF_HTMLOptionElement:
    case NEKO_IF_HTMLAudioElement:
        return neko_construct_element(js, new_target, iface, argc, argv);
    case NEKO_IF_URL:
    case NEKO_IF_URLSearchParams:
    case NEKO_IF_TextEncoder:
    case NEKO_IF_TextDecoder:
        return neko_url_construct(js, new_target, iface, argc, argv);
    case NEKO_IF_Headers:
    case NEKO_IF_Request:
    case NEKO_IF_Response:
    case NEKO_IF_AbortController:
    case NEKO_IF_XMLHttpRequest: {
        JSValue out = JS_UNDEFINED;
        JSValue r = neko_fetch_construct2(js, new_target, iface, argc, argv, &out);
        if (JS_IsException(r))
            return r;
        return r;
    }
    case NEKO_IF_MutationObserver:
    case NEKO_IF_IntersectionObserver:
    case NEKO_IF_ResizeObserver:
        return neko_observers_construct(js, new_target, iface, argc, argv);
    default: {
        int handled = 0;
        JSValue r = neko_other_construct(js, new_target, iface, argc, argv, &handled);
        if (handled)
            return r;
        break;
    }
    }
    return JS_ThrowTypeError(js->ctx, "Illegal constructor: %s",
                             neko_iface_defs[iface].name);
}
