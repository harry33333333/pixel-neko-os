/* ==========================================================================
 * Neko Browse v3 - MutationObserver / IntersectionObserver / ResizeObserver.
 * ==========================================================================
 * Mutation records are queued from DOM mutations and delivered as a microtask
 * checkpoint (neko_run_jobs -> neko_observers_flush_mutations).  Intersection
 * and Resize observers are evaluated during neko_js_begin_frame() using the
 * host layout_metrics callback.
 * ==========================================================================
 */
#include "neko_js_internal.h"

/* ------------------------------------------------------------------------- */
/* MutationObserver                                                          */
/* ------------------------------------------------------------------------- */

typedef struct neko_mut_observe {
    lxb_dom_node_t *node;
    int subtree, child_list, attributes, character_data;
    int attribute_old_value, character_data_old_value;
    char **filter;
    size_t filter_count;
    struct neko_mut_observe *next;
} neko_mut_observe_t;

struct neko_mutation_observer {
    neko_js_t *js;
    int callback_hold;
    int records_hold;
    int self_hold;
    int record_count;
    int in_list;
    neko_mut_observe_t *targets;
    struct neko_mutation_observer *next;
};

typedef struct neko_intersect_target {
    lxb_dom_node_t *node;
    int initialized;
    double last_ratio;
    int last_intersecting;
    struct neko_intersect_target *next;
} neko_intersect_target_t;

struct neko_intersection_observer {
    neko_js_t *js;
    int callback_hold;
    int self_hold;
    lxb_dom_node_t *root;
    char *root_margin;
    double *thresholds;
    size_t threshold_count;
    int in_list;
    neko_intersect_target_t *targets;
    struct neko_intersection_observer *next;
};

typedef struct neko_resize_target {
    lxb_dom_node_t *node;
    double last_w, last_h;
    int has_last;
    struct neko_resize_target *next;
} neko_resize_target_t;

struct neko_resize_observer {
    neko_js_t *js;
    int callback_hold;
    int self_hold;
    int in_list;
    neko_resize_target_t *targets;
    struct neko_resize_observer *next;
};

typedef struct {
    lxb_dom_node_t *node;
    double ratio;
    int intersecting;
} neko_intersect_record_t;

void neko_observers_init(neko_js_t *js)
{
    js->mutation_observers = NULL;
    js->intersection_observers = NULL;
    js->resize_observers = NULL;
    js->observers_flushing = 0;
}

static JSValue neko_obs_rect(JSContext *ctx, double x, double y, double w, double h)
{
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "x", JS_NewFloat64(ctx, x));
    JS_SetPropertyStr(ctx, o, "y", JS_NewFloat64(ctx, y));
    JS_SetPropertyStr(ctx, o, "width", JS_NewFloat64(ctx, w));
    JS_SetPropertyStr(ctx, o, "height", JS_NewFloat64(ctx, h));
    JS_SetPropertyStr(ctx, o, "top", JS_NewFloat64(ctx, y));
    JS_SetPropertyStr(ctx, o, "right", JS_NewFloat64(ctx, x + w));
    JS_SetPropertyStr(ctx, o, "bottom", JS_NewFloat64(ctx, y + h));
    JS_SetPropertyStr(ctx, o, "left", JS_NewFloat64(ctx, x));
    return o;
}

static JSValue neko_obs_entries_array(neko_js_t *js, int records_hold)
{
    JSValue arr = neko_held(js, "observers", records_hold);
    if (!JS_IsArray(arr)) {
        JS_FreeValue(js->ctx, arr);
        arr = JS_NewArray(js->ctx);
    }
    return arr;
}

static void neko_obs_records_reset(neko_js_t *js, int records_hold)
{
    if (records_hold < 0)
        return;
    {
        JSValue arr = neko_obs_entries_array(js, records_hold);
        JS_SetPropertyStr(js->ctx, arr, "length", JS_NewInt32(js->ctx, 0));
        JS_FreeValue(js->ctx, arr);
    }
}

void neko_observers_mutation(neko_js_t *js, lxb_dom_node_t *target, int type,
                             const char *attr_name, const char *old_value)
{
    struct neko_mutation_observer *obs;
    if (!js || !target)
        return;
    for (obs = js->mutation_observers; obs; obs = obs->next) {
        neko_mut_observe_t *o;
        int matched = 0;
        for (o = obs->targets; o; o = o->next) {
            int ok = 0;
            if (o->node == target) {
                ok = 1;
            } else if (o->subtree && o->node) {
                lxb_dom_node_t *p = target->parent;
                while (p) {
                    if (p == o->node) { ok = 1; break; }
                    p = p->parent;
                }
            }
            if (!ok)
                continue;
            if (type == 0 && o->child_list)
                matched = 1;
            else if (type == 1 && o->attributes) {
                if (o->filter_count == 0) {
                    matched = 1;
                } else if (attr_name) {
                    size_t i;
                    for (i = 0; i < o->filter_count; i++) {
                        if (neko_strcasecmp(o->filter[i], attr_name) == 0) {
                            matched = 1;
                            break;
                        }
                    }
                }
            } else if (type == 2 && o->character_data)
                matched = 1;
            if (matched)
                break;
        }
        if (!matched)
            continue;
        {
            JSContext *ctx = js->ctx;
            JSValue arr = neko_obs_entries_array(js, obs->records_hold);
            int32_t len = 0;
            JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
            JSValue rec, target_obj;
            JS_ToInt32(ctx, &len, lv);
            JS_FreeValue(ctx, lv);
            rec = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, rec, "type",
                JS_NewString(ctx, type == 0 ? "childList" : (type == 1 ? "attributes" : "characterData")));
            target_obj = neko_wrap_node(js, target);
            JS_SetPropertyStr(ctx, rec, "target",
                JS_IsException(target_obj) ? JS_NULL : target_obj);
            JS_SetPropertyStr(ctx, rec, "addedNodes", JS_NewArray(ctx));
            JS_SetPropertyStr(ctx, rec, "removedNodes", JS_NewArray(ctx));
            JS_SetPropertyStr(ctx, rec, "previousSibling", JS_NULL);
            JS_SetPropertyStr(ctx, rec, "nextSibling", JS_NULL);
            if (type == 1) {
                JS_SetPropertyStr(ctx, rec, "attributeName",
                    attr_name ? JS_NewString(ctx, attr_name) : JS_NULL);
                JS_SetPropertyStr(ctx, rec, "attributeNamespace", JS_NULL);
            }
            if ((type == 1 && old_value) || (type == 2 && old_value))
                JS_SetPropertyStr(ctx, rec, "oldValue", JS_NewString(ctx, old_value));
            else
                JS_SetPropertyStr(ctx, rec, "oldValue", JS_NULL);
            JS_SetPropertyUint32(ctx, arr, (uint32_t)len, rec);
            JS_FreeValue(ctx, arr);
            obs->record_count++;
        }
    }
}

int neko_observers_pending(neko_js_t *js)
{
    struct neko_mutation_observer *obs;
    if (!js)
        return 0;
    for (obs = js->mutation_observers; obs; obs = obs->next)
        if (obs->record_count > 0)
            return 1;
    return 0;
}

void neko_observers_flush_mutations(neko_js_t *js)
{
    struct neko_mutation_observer *obs;
    if (!js || js->observers_flushing)
        return;
    js->observers_flushing = 1;
    for (obs = js->mutation_observers; obs; obs = obs->next) {
        JSValue cb, arr, self, argv[2], r;
        if (obs->record_count <= 0)
            continue;
        arr = neko_obs_entries_array(js, obs->records_hold);
        /* swap in a fresh records array so re-entrant mutations queue separately */
        {
            JSValue fresh = JS_NewArray(js->ctx);
            neko_unhold(js, "observers", obs->records_hold);
            obs->records_hold = neko_hold(js, "observers", fresh);
            JS_FreeValue(js->ctx, fresh);
        }
        obs->record_count = 0;
        cb = neko_held(js, "observers", obs->callback_hold);
        self = neko_held(js, "observers", obs->self_hold);
        argv[0] = arr;
        argv[1] = self;
        r = JS_UNDEFINED;
        if (JS_IsFunction(js->ctx, cb)) {
            neko_exec_begin(js);
            r = JS_Call(js->ctx, cb, JS_UNDEFINED, 2, argv);
            neko_exec_end(js);
            if (JS_IsException(r))
                neko_capture_exception(js, "MutationObserver");
            else
                JS_FreeValue(js->ctx, r);
        }
        JS_FreeValue(js->ctx, arr);
        JS_FreeValue(js->ctx, cb);
        JS_FreeValue(js->ctx, self);
    }
    js->observers_flushing = 0;
}

static void neko_mut_observe_free(neko_mut_observe_t *o)
{
    while (o) {
        neko_mut_observe_t *next = o->next;
        size_t i;
        for (i = 0; i < o->filter_count; i++)
            free(o->filter[i]);
        free(o->filter);
        free(o);
        o = next;
    }
}

static int neko_observers_construct_mutation(neko_js_t *js, JSValueConst new_target,
                                             int argc, JSValueConst *argv)
{
    JSValue cb = argc > 0 ? argv[0] : JS_UNDEFINED;
    struct neko_mutation_observer *obs = NULL;
    JSValue wrapper, arr;
    if (!JS_IsFunction(js->ctx, cb))
        return -1;
    wrapper = neko_new_wrapper_proto(js, new_target, NEKO_IF_MutationObserver,
                                     sizeof(struct neko_mutation_observer), (void **)&obs);
    if (JS_IsException(wrapper))
        return -1;
    obs->js = js;
    obs->callback_hold = neko_hold(js, "observers", cb);
    arr = JS_NewArray(js->ctx);
    obs->records_hold = neko_hold(js, "observers", arr);
    JS_FreeValue(js->ctx, arr);
    obs->self_hold = neko_hold(js, "observers", wrapper);
    JS_FreeValue(js->ctx, wrapper);
    obs->next = js->mutation_observers;
    js->mutation_observers = obs;
    obs->in_list = 1;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Intersection / Resize                                                     */
/* ------------------------------------------------------------------------- */

static double neko_parse_px(const char *s)
{
    if (!s)
        return 0;
    return strtod(s, NULL);
}

static int neko_observers_construct_intersection(neko_js_t *js, JSValueConst new_target,
                                                 int argc, JSValueConst *argv)
{
    JSContext *ctx = js->ctx;
    struct neko_intersection_observer *io = NULL;
    JSValue wrapper;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return -1;
    wrapper = neko_new_wrapper_proto(js, new_target, NEKO_IF_IntersectionObserver,
                                     sizeof(struct neko_intersection_observer), (void **)&io);
    if (JS_IsException(wrapper))
        return -1;
    io->js = js;
    io->callback_hold = neko_hold(js, "observers", argv[0]);
    io->self_hold = neko_hold(js, "observers", wrapper);
    JS_FreeValue(ctx, wrapper);
    io->root_margin = neko_strdup("0px 0px 0px 0px");
    io->threshold_count = 1;
    io->thresholds = (double *)calloc(1, sizeof(double));
    if (argc > 1 && JS_IsObject(argv[1])) {
        JSValue v;
        v = JS_GetPropertyStr(ctx, argv[1], "root");
        if (!JS_IsException(v) && !JS_IsUndefined(v) && !JS_IsNull(v)) {
            int iface = -1;
            void *op = neko_get_opaque(js, v, &iface);
            if (op && iface >= 0 && neko_iface_defs[iface].kind == NEKO_KIND_NODE)
                io->root = ((neko_node_wrap_t *)op)->node;
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, argv[1], "rootMargin");
        if (!JS_IsException(v) && !JS_IsUndefined(v)) {
            char *s = neko_value_to_utf8(ctx, v, NULL);
            if (s) { free(io->root_margin); io->root_margin = s; }
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, argv[1], "threshold");
        if (!JS_IsException(v) && !JS_IsUndefined(v)) {
            if (JS_IsArray(v)) {
                JSValue lv = JS_GetPropertyStr(ctx, v, "length");
                int32_t len = 0, i;
                JS_ToInt32(ctx, &len, lv);
                JS_FreeValue(ctx, lv);
                if (len > 0) {
                    double *t = (double *)calloc((size_t)len, sizeof(double));
                    if (t) {
                        for (i = 0; i < len; i++) {
                            JSValue e = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
                            JS_ToFloat64(ctx, &t[i], e);
                            JS_FreeValue(ctx, e);
                            if (t[i] < 0) t[i] = 0;
                            if (t[i] > 1) t[i] = 1;
                        }
                        free(io->thresholds);
                        io->thresholds = t;
                        io->threshold_count = (size_t)len;
                    }
                }
            } else {
                double t = 0;
                if (JS_ToFloat64(ctx, &t, v) == 0) {
                    if (t < 0) t = 0;
                    if (t > 1) t = 1;
                    free(io->thresholds);
                    io->thresholds = (double *)calloc(1, sizeof(double));
                    io->thresholds[0] = t;
                    io->threshold_count = 1;
                }
            }
        }
        JS_FreeValue(ctx, v);
    }
    io->next = js->intersection_observers;
    js->intersection_observers = io;
    io->in_list = 1;
    return 0;
}

static int neko_observers_construct_resize(neko_js_t *js, JSValueConst new_target,
                                           int argc, JSValueConst *argv)
{
    struct neko_resize_observer *ro = NULL;
    JSValue wrapper;
    if (argc < 1 || !JS_IsFunction(js->ctx, argv[0]))
        return -1;
    wrapper = neko_new_wrapper_proto(js, new_target, NEKO_IF_ResizeObserver,
                                     sizeof(struct neko_resize_observer), (void **)&ro);
    if (JS_IsException(wrapper))
        return -1;
    ro->js = js;
    ro->callback_hold = neko_hold(js, "observers", argv[0]);
    ro->self_hold = neko_hold(js, "observers", wrapper);
    JS_FreeValue(js->ctx, wrapper);
    ro->next = js->resize_observers;
    js->resize_observers = ro;
    ro->in_list = 1;
    return 0;
}

JSValue neko_observers_construct(neko_js_t *js, JSValueConst new_target, int iface,
                                 int argc, JSValueConst *argv)
{
    int r = -1;
    if (iface == NEKO_IF_MutationObserver)
        r = neko_observers_construct_mutation(js, new_target, argc, argv);
    else if (iface == NEKO_IF_IntersectionObserver)
        r = neko_observers_construct_intersection(js, new_target, argc, argv);
    else if (iface == NEKO_IF_ResizeObserver)
        r = neko_observers_construct_resize(js, new_target, argc, argv);
    if (r < 0)
        return JS_ThrowTypeError(js->ctx, "Failed to construct observer: callback must be a function");
    /* wrapper was already returned into the observer's self_hold; return a dup */
    {
        struct neko_mutation_observer *m = NULL;
        if (iface == NEKO_IF_MutationObserver) {
            m = js->mutation_observers;
            if (m)
                return neko_held(js, "observers", m->self_hold);
        } else if (iface == NEKO_IF_IntersectionObserver) {
            struct neko_intersection_observer *io = js->intersection_observers;
            if (io)
                return neko_held(js, "observers", io->self_hold);
        } else {
            struct neko_resize_observer *ro = js->resize_observers;
            if (ro)
                return neko_held(js, "observers", ro->self_hold);
        }
    }
    return JS_UNDEFINED;
}

int neko_observers_has_intersection_or_resize(neko_js_t *js)
{
    return js && (js->intersection_observers != NULL || js->resize_observers != NULL);
}

static int neko_threshold_crossed(double old_ratio, double new_ratio, double *thresholds,
                                  size_t count, int first)
{
    size_t i;
    if (first)
        return 1;
    if (old_ratio == new_ratio)
        return 0;
    for (i = 0; i < count; i++) {
        double t = thresholds[i];
        if ((old_ratio < t && new_ratio >= t) || (old_ratio >= t && new_ratio < t))
            return 1;
    }
    return 0;
}

int neko_observers_frame(neko_js_t *js, uint64_t now_ms)
{
    struct neko_intersection_observer *io;
    struct neko_resize_observer *ro;
    JSContext *ctx;
    int any = 0;
    if (!js || !js->visible)
        return 0;
    ctx = js->ctx;
    for (io = js->intersection_observers; io; ) {
        struct neko_intersection_observer *next_io = io->next;
        neko_intersect_record_t *recs = NULL;
        size_t nrec = 0, cap = 0;
        neko_intersect_target_t *t;
        for (t = io->targets; t; t = t->next) {
            neko_js_layout_metrics_t m;
            double vw = 1024, vh = 768;
            double nx = 0, ny = 0, nw = 0, nh = 0, ix = 0, iy = 0, iw = 0, ih = 0;
            double ratio = 0;
            int intersecting = 0;
            int vp_w = 0, vp_h = 0;
            neko_viewport_metrics(js, &vp_w, &vp_h, NULL);
            vw = vp_w > 0 ? vp_w : 1;
            vh = vp_h > 0 ? vp_h : 1;
            memset(&m, 0, sizeof(m));
            if (!t->node || !neko_layout_metrics(js, t->node, &m) || !m.rendered) {
                nx = 0; ny = 0; nw = 0; nh = 0;
            } else {
                nx = m.rect_x; ny = m.rect_y; nw = m.rect_width; nh = m.rect_height;
            }
            {
                double left = nx > 0 ? nx : 0;
                double top = ny > 0 ? ny : 0;
                double right = (nx + nw) < vw ? (nx + nw) : vw;
                double bottom = (ny + nh) < vh ? (ny + nh) : vh;
                iw = right - left;
                ih = bottom - top;
                if (iw < 0) iw = 0;
                if (ih < 0) ih = 0;
                ix = left; iy = top;
                if (nw > 0 && nh > 0) {
                    ratio = (iw * ih) / (nw * nh);
                    if (ratio > 1) ratio = 1;
                } else {
                    ratio = 0;
                }
                intersecting = iw > 0 && ih > 0;
            }
            if (!t->initialized || t->last_intersecting != intersecting ||
                neko_threshold_crossed(t->last_ratio, ratio, io->thresholds,
                                       io->threshold_count, !t->initialized)) {
                if (nrec >= cap) {
                    size_t nc = cap ? cap * 2 : 4;
                    neko_intersect_record_t *p = (neko_intersect_record_t *)realloc(recs, nc * sizeof(*p));
                    if (p) { recs = p; cap = nc; }
                }
                if (nrec < cap) {
                    recs[nrec].node = t->node;
                    recs[nrec].ratio = ratio;
                    recs[nrec].intersecting = intersecting;
                    nrec++;
                }
                t->initialized = 1;
                t->last_ratio = ratio;
                t->last_intersecting = intersecting;
            }
        }
        if (nrec > 0) {
            JSValue entries = JS_NewArray(ctx);
            JSValue cb = neko_held(js, "observers", io->callback_hold);
            JSValue self = neko_held(js, "observers", io->self_hold);
            JSValue argv[2], r;
            size_t i;
            for (i = 0; i < nrec; i++) {
                JSValue e = JS_NewObject(ctx);
                JSValue target = recs[i].node ? neko_wrap_node(js, recs[i].node) : JS_NULL;
                neko_js_layout_metrics_t m;
                memset(&m, 0, sizeof(m));
                if (recs[i].node) neko_layout_metrics(js, recs[i].node, &m);
                JS_SetPropertyStr(ctx, e, "target", JS_IsException(target) ? JS_NULL : target);
                JS_SetPropertyStr(ctx, e, "isIntersecting", JS_NewBool(ctx, recs[i].intersecting));
                JS_SetPropertyStr(ctx, e, "intersectionRatio", JS_NewFloat64(ctx, recs[i].ratio));
                JS_SetPropertyStr(ctx, e, "time", JS_NewFloat64(ctx, neko_perf_now(js)));
                JS_SetPropertyStr(ctx, e, "boundingClientRect",
                    neko_obs_rect(ctx, m.rendered ? m.rect_x : 0, m.rendered ? m.rect_y : 0,
                                  m.rendered ? m.rect_width : 0, m.rendered ? m.rect_height : 0));
                JS_SetPropertyStr(ctx, e, "intersectionRect",
                    neko_obs_rect(ctx, recs[i].intersecting ? (m.rendered ? m.rect_x : 0) : 0,
                                  recs[i].intersecting ? (m.rendered ? m.rect_y : 0) : 0,
                                  recs[i].intersecting ? m.rect_width * recs[i].ratio : 0,
                                  recs[i].intersecting ? m.rect_height * recs[i].ratio : 0));
                JS_SetPropertyStr(ctx, e, "rootBounds", neko_obs_rect(ctx, 0, 0, 1024, 768));
                JS_SetPropertyUint32(ctx, entries, (uint32_t)i, e);
            }
            argv[0] = entries;
            argv[1] = self;
            if (JS_IsFunction(ctx, cb)) {
                neko_exec_begin(js);
                r = JS_Call(ctx, cb, JS_UNDEFINED, 2, argv);
                neko_exec_end(js);
                if (JS_IsException(r))
                    neko_capture_exception(js, "IntersectionObserver");
                else
                    JS_FreeValue(ctx, r);
            }
            JS_FreeValue(ctx, entries);
            JS_FreeValue(ctx, cb);
            JS_FreeValue(ctx, self);
            any++;
        }
        free(recs);
        io = next_io;
    }
    for (ro = js->resize_observers; ro; ) {
        struct neko_resize_observer *next_ro = ro->next;
        JSValue entries = JS_UNDEFINED;
        JSValue cb, self, argv[2], r;
        uint32_t n = 0;
        neko_resize_target_t *t;
        for (t = ro->targets; t; t = t->next) {
            neko_js_layout_metrics_t m;
            double w, h;
            memset(&m, 0, sizeof(m));
            if (t->node) neko_layout_metrics(js, t->node, &m);
            w = m.rendered ? m.client_width : 0;
            h = m.rendered ? m.client_height : 0;
            if (!t->has_last || t->last_w != w || t->last_h != h) {
                JSValue e;
                if (JS_IsUndefined(entries))
                    entries = JS_NewArray(ctx);
                e = JS_NewObject(ctx);
                JS_SetPropertyStr(ctx, e, "target", t->node ? neko_wrap_node(js, t->node) : JS_NULL);
                JS_SetPropertyStr(ctx, e, "contentRect", neko_obs_rect(ctx, 0, 0, w, h));
                {
                    JSValue bs = JS_NewObject(ctx);
                    JS_SetPropertyStr(ctx, bs, "inlineSize", JS_NewFloat64(ctx, w));
                    JS_SetPropertyStr(ctx, bs, "blockSize", JS_NewFloat64(ctx, h));
                    {
                        JSValue arr = JS_NewArray(ctx);
                        JS_SetPropertyUint32(ctx, arr, 0, JS_DupValue(ctx, bs));
                        JS_SetPropertyStr(ctx, e, "borderBoxSize", arr);
                        JS_SetPropertyStr(ctx, e, "contentBoxSize", JS_NewArray(ctx));
                    }
                    JS_SetPropertyStr(ctx, e, "devicePixelContentBoxSize", JS_NewArray(ctx));
                    JS_FreeValue(ctx, bs);
                }
                JS_SetPropertyUint32(ctx, entries, n++, e);
                t->has_last = 1;
                t->last_w = w;
                t->last_h = h;
            }
        }
        if (!JS_IsUndefined(entries)) {
            cb = neko_held(js, "observers", ro->callback_hold);
            self = neko_held(js, "observers", ro->self_hold);
            argv[0] = entries;
            argv[1] = self;
            if (JS_IsFunction(ctx, cb)) {
                neko_exec_begin(js);
                r = JS_Call(ctx, cb, JS_UNDEFINED, 2, argv);
                neko_exec_end(js);
                if (JS_IsException(r))
                    neko_capture_exception(js, "ResizeObserver");
                else
                    JS_FreeValue(ctx, r);
            }
            JS_FreeValue(ctx, cb);
            JS_FreeValue(ctx, self);
            JS_FreeValue(ctx, entries);
            any++;
        }
        ro = next_ro;
    }
    (void)now_ms;
    return any;
}

/* ------------------------------------------------------------------------- */
/* observers clear / finalizers                                              */
/* ------------------------------------------------------------------------- */

void neko_observers_clear(neko_js_t *js)
{
    struct neko_mutation_observer *obs;
    struct neko_intersection_observer *io;
    struct neko_resize_observer *ro;
    if (!js)
        return;
    for (obs = js->mutation_observers; obs; obs = obs->next) {
        neko_mut_observe_free(obs->targets);
        obs->targets = NULL;
        obs->record_count = 0;
        obs->in_list = 0;
        if (js->ctx && obs->records_hold >= 0)
            neko_obs_records_reset(js, obs->records_hold);
    }
    for (io = js->intersection_observers; io; io = io->next) {
        neko_intersect_target_t *t = io->targets;
        while (t) { neko_intersect_target_t *n = t->next; free(t); t = n; }
        io->targets = NULL;
        io->in_list = 0;
    }
    for (ro = js->resize_observers; ro; ro = ro->next) {
        neko_resize_target_t *t = ro->targets;
        while (t) { neko_resize_target_t *n = t->next; free(t); t = n; }
        ro->targets = NULL;
        ro->in_list = 0;
    }
    js->mutation_observers = NULL;
    js->intersection_observers = NULL;
    js->resize_observers = NULL;
}

int neko_finalize_observers(neko_js_t *js, int iface, void *opaque)
{
    if (!opaque)
        return 0;
    if (iface == NEKO_IF_MutationObserver) {
        struct neko_mutation_observer *obs = (struct neko_mutation_observer *)opaque;
        neko_mut_observe_free(obs->targets);
        if (obs->in_list) {
            struct neko_mutation_observer **pp = &js->mutation_observers;
            while (*pp && *pp != obs) pp = &(*pp)->next;
            if (*pp) *pp = obs->next;
        }
        free(obs);
    } else if (iface == NEKO_IF_IntersectionObserver) {
        struct neko_intersection_observer *io = (struct neko_intersection_observer *)opaque;
        neko_intersect_target_t *t = io->targets;
        while (t) { neko_intersect_target_t *n = t->next; free(t); t = n; }
        if (io->in_list) {
            struct neko_intersection_observer **pp = &js->intersection_observers;
            while (*pp && *pp != io) pp = &(*pp)->next;
            if (*pp) *pp = io->next;
        }
        free(io->thresholds);
        free(io->root_margin);
        free(io);
    } else if (iface == NEKO_IF_ResizeObserver) {
        struct neko_resize_observer *ro = (struct neko_resize_observer *)opaque;
        neko_resize_target_t *t = ro->targets;
        while (t) { neko_resize_target_t *n = t->next; free(t); t = n; }
        if (ro->in_list) {
            struct neko_resize_observer **pp = &js->resize_observers;
            while (*pp && *pp != ro) pp = &(*pp)->next;
            if (*pp) *pp = ro->next;
        }
        free(ro);
    }
    return 0;
}

void neko_mark_observers(neko_js_t *js, int iface, void *opaque, JS_MarkFunc *mark_func)
{
    (void)js; (void)iface; (void)opaque; (void)mark_func;
}

/* ------------------------------------------------------------------------- */
/* dispatch                                                                  */
/* ------------------------------------------------------------------------- */

static void neko_mut_observe_clear_targets(struct neko_mutation_observer *obs)
{
    neko_mut_observe_free(obs->targets);
    obs->targets = NULL;
}

static int neko_obs_target_list_has(lxb_dom_node_t *node, int *has_child, int *has_attr, int *has_cd)
{
    *has_child = 0; *has_attr = 0; *has_cd = 0;
    (void)node;
    return 0;
}

JSValue neko_observers_dispatch(JSContext *ctx, JSValueConst this_val, int attr_id,
                                int is_set, JSValueConst val, int method_id,
                                int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op = neko_get_opaque(js, this_val, &iface);
    (void)is_set; (void)val;
    if (!op || iface < 0)
        return JS_ThrowTypeError(ctx, "Illegal invocation");
    if (iface == NEKO_IF_MutationObserver) {
        struct neko_mutation_observer *obs = (struct neko_mutation_observer *)op;
        if (method_id == NEKO_M_MutationObserver_observe) {
            lxb_dom_node_t *target = NULL;
            neko_mut_observe_t *o;
            int subtree = 0, child_list = 0, attributes = 0, character_data = 0;
            int attr_old = 0, ch_old = 0;
            if (argc < 1 || neko_arg_node(ctx, argv[0], &target, 0) < 0)
                return JS_ThrowTypeError(ctx, "MutationObserver.observe: target is not a Node");
            if (argc > 1 && JS_IsObject(argv[1])) {
                JSValue v;
                v = JS_GetPropertyStr(ctx, argv[1], "subtree");
                if (!JS_IsException(v) && !JS_IsUndefined(v)) subtree = JS_ToBool(ctx, v) > 0;
                JS_FreeValue(ctx, v);
                v = JS_GetPropertyStr(ctx, argv[1], "childList");
                if (!JS_IsException(v) && !JS_IsUndefined(v)) child_list = JS_ToBool(ctx, v) > 0;
                JS_FreeValue(ctx, v);
                v = JS_GetPropertyStr(ctx, argv[1], "attributes");
                if (!JS_IsException(v) && !JS_IsUndefined(v)) attributes = JS_ToBool(ctx, v) > 0;
                JS_FreeValue(ctx, v);
                v = JS_GetPropertyStr(ctx, argv[1], "characterData");
                if (!JS_IsException(v) && !JS_IsUndefined(v)) character_data = JS_ToBool(ctx, v) > 0;
                JS_FreeValue(ctx, v);
                v = JS_GetPropertyStr(ctx, argv[1], "attributeOldValue");
                if (!JS_IsException(v) && !JS_IsUndefined(v)) attr_old = JS_ToBool(ctx, v) > 0;
                JS_FreeValue(ctx, v);
                v = JS_GetPropertyStr(ctx, argv[1], "characterDataOldValue");
                if (!JS_IsException(v) && !JS_IsUndefined(v)) ch_old = JS_ToBool(ctx, v) > 0;
                JS_FreeValue(ctx, v);
                v = JS_GetPropertyStr(ctx, argv[1], "attributeFilter");
                if (!JS_IsException(v) && JS_IsArray(v)) {
                    JSValue lv = JS_GetPropertyStr(ctx, v, "length");
                    int32_t len = 0, i;
                    JS_ToInt32(ctx, &len, lv);
                    JS_FreeValue(ctx, lv);
                    o = (neko_mut_observe_t *)calloc(1, sizeof(*o));
                    if (o && len > 0) {
                        o->filter = (char **)calloc((size_t)len, sizeof(char *));
                        if (o->filter) {
                            for (i = 0; i < len; i++) {
                                JSValue fe = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
                                char *fs = neko_value_to_utf8(ctx, fe, NULL);
                                JS_FreeValue(ctx, fe);
                                if (fs) o->filter[o->filter_count++] = fs;
                            }
                        }
                    }
                    /* temporary storage: attach after fields set below */
                    if (o) {
                        /* find existing observation for target and replace */
                        neko_mut_observe_t **pp = &obs->targets;
                        while (*pp && (*pp)->node != target) pp = &(*pp)->next;
                        o->node = target;
                        o->subtree = subtree; o->child_list = child_list;
                        o->attributes = attributes; o->character_data = character_data;
                        o->attribute_old_value = attr_old; o->character_data_old_value = ch_old;
                        if (*pp) {
                            o->next = (*pp)->next;
                            { neko_mut_observe_t *old = *pp; neko_mut_observe_free(old); }
                            *pp = o;
                        } else {
                            o->next = NULL;
                            *pp = o;
                        }
                    }
                    JS_FreeValue(ctx, v);
                    if (!obs->in_list) {
                        obs->next = js->mutation_observers;
                        js->mutation_observers = obs;
                        obs->in_list = 1;
                    }
                    return JS_UNDEFINED;
                }
                JS_FreeValue(ctx, v);
            }
            o = (neko_mut_observe_t *)calloc(1, sizeof(*o));
            if (!o)
                return JS_ThrowInternalError(ctx, "out of memory");
            o->node = target;
            o->subtree = subtree; o->child_list = child_list;
            o->attributes = attributes; o->character_data = character_data;
            o->attribute_old_value = attr_old; o->character_data_old_value = ch_old;
            {
                neko_mut_observe_t **pp = &obs->targets;
                while (*pp && (*pp)->node != target) pp = &(*pp)->next;
                if (*pp) {
                    o->next = (*pp)->next;
                    neko_mut_observe_free(*pp);
                    *pp = o;
                } else {
                    *pp = o;
                }
            }
            if (!obs->in_list) {
                obs->next = js->mutation_observers;
                js->mutation_observers = obs;
                obs->in_list = 1;
            }
            return JS_UNDEFINED;
        }
        if (method_id == NEKO_M_MutationObserver_disconnect) {
            neko_mut_observe_clear_targets(obs);
            obs->record_count = 0;
            neko_obs_records_reset(js, obs->records_hold);
            return JS_UNDEFINED;
        }
        if (method_id == NEKO_M_MutationObserver_takeRecords) {
            JSValue arr = neko_obs_entries_array(js, obs->records_hold);
            JSValue fresh = JS_NewArray(ctx);
            neko_unhold(js, "observers", obs->records_hold);
            obs->records_hold = neko_hold(js, "observers", fresh);
            JS_FreeValue(ctx, fresh);
            obs->record_count = 0;
            return arr;
        }
        return JS_ThrowTypeError(ctx, "Unknown MutationObserver method");
    }
    if (iface == NEKO_IF_IntersectionObserver) {
        struct neko_intersection_observer *io = (struct neko_intersection_observer *)op;
        if (method_id == NEKO_M_IntersectionObserver_observe) {
            lxb_dom_node_t *target = NULL;
            neko_intersect_target_t *t;
            if (argc < 1 || neko_arg_node(ctx, argv[0], &target, 0) < 0)
                return JS_ThrowTypeError(ctx, "IntersectionObserver.observe: target is not an Element");
            for (t = io->targets; t; t = t->next)
                if (t->node == target)
                    return JS_UNDEFINED;
            t = (neko_intersect_target_t *)calloc(1, sizeof(*t));
            if (!t)
                return JS_ThrowInternalError(ctx, "out of memory");
            t->node = target;
            t->next = io->targets;
            io->targets = t;
            return JS_UNDEFINED;
        }
        if (method_id == NEKO_M_IntersectionObserver_unobserve) {
            lxb_dom_node_t *target = NULL;
            neko_intersect_target_t **pp = &io->targets;
            if (argc < 1 || neko_arg_node(ctx, argv[0], &target, 0) < 0)
                return JS_ThrowTypeError(ctx, "IntersectionObserver.unobserve: target is not an Element");
            while (*pp) {
                if ((*pp)->node == target) {
                    neko_intersect_target_t *dead = *pp;
                    *pp = dead->next;
                    free(dead);
                    break;
                }
                pp = &(*pp)->next;
            }
            return JS_UNDEFINED;
        }
        if (method_id == NEKO_M_IntersectionObserver_disconnect) {
            neko_intersect_target_t *t = io->targets;
            while (t) { neko_intersect_target_t *n = t->next; free(t); t = n; }
            io->targets = NULL;
            return JS_UNDEFINED;
        }
        if (method_id == NEKO_M_IntersectionObserver_takeRecords)
            return JS_NewArray(ctx);
        if (attr_id == NEKO_ATTR_IntersectionObserver_root)
            return io->root ? neko_wrap_node(js, io->root) : JS_NULL;
        if (attr_id == NEKO_ATTR_IntersectionObserver_rootMargin)
            return JS_NewString(ctx, io->root_margin ? io->root_margin : "0px");
        if (attr_id == NEKO_ATTR_IntersectionObserver_thresholds) {
            JSValue arr = JS_NewArray(ctx);
            size_t i;
            for (i = 0; i < io->threshold_count; i++)
                JS_SetPropertyUint32(ctx, arr, (uint32_t)i, JS_NewFloat64(ctx, io->thresholds[i]));
            return arr;
        }
        return JS_ThrowTypeError(ctx, "Unknown IntersectionObserver member");
    }
    if (iface == NEKO_IF_ResizeObserver) {
        struct neko_resize_observer *ro = (struct neko_resize_observer *)op;
        if (method_id == NEKO_M_ResizeObserver_observe) {
            lxb_dom_node_t *target = NULL;
            neko_resize_target_t *t;
            if (argc < 1 || neko_arg_node(ctx, argv[0], &target, 0) < 0)
                return JS_ThrowTypeError(ctx, "ResizeObserver.observe: target is not an Element");
            for (t = ro->targets; t; t = t->next)
                if (t->node == target)
                    return JS_UNDEFINED;
            t = (neko_resize_target_t *)calloc(1, sizeof(*t));
            if (!t)
                return JS_ThrowInternalError(ctx, "out of memory");
            t->node = target;
            t->next = ro->targets;
            ro->targets = t;
            return JS_UNDEFINED;
        }
        if (method_id == NEKO_M_ResizeObserver_unobserve) {
            lxb_dom_node_t *target = NULL;
            neko_resize_target_t **pp = &ro->targets;
            if (argc < 1 || neko_arg_node(ctx, argv[0], &target, 0) < 0)
                return JS_ThrowTypeError(ctx, "ResizeObserver.unobserve: target is not an Element");
            while (*pp) {
                if ((*pp)->node == target) {
                    neko_resize_target_t *dead = *pp;
                    *pp = dead->next;
                    free(dead);
                    break;
                }
                pp = &(*pp)->next;
            }
            return JS_UNDEFINED;
        }
        if (method_id == NEKO_M_ResizeObserver_disconnect) {
            neko_resize_target_t *t = ro->targets;
            while (t) { neko_resize_target_t *n = t->next; free(t); t = n; }
            ro->targets = NULL;
            return JS_UNDEFINED;
        }
        return JS_ThrowTypeError(ctx, "Unknown ResizeObserver member");
    }
    (void)neko_obs_target_list_has;
    return JS_ThrowTypeError(ctx, "Illegal invocation");
}
