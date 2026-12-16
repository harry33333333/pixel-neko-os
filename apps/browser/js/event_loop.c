/* ==========================================================================
 * Neko Browse v3 - JS event loop glue: tasks, microtasks, timers, rAF, idle.
 * ==========================================================================
 * The renderer/UI owns the real loop and drives this module:
 *   - neko_js_tick(js, now)         run tasks + due timers + microtasks + idle
 *   - neko_js_begin_frame(js, now)  run rAF callbacks then layout observers
 *   - neko_js_next_timeout(js, now) how long the host may sleep
 *   - neko_js_run_microtasks(js)    JS_ExecutePendingJob driven checkpoints
 * Network completions are posted as tasks by neko_js_fetch_complete().
 */
#include "neko_js_internal.h"

/* ------------------------------------------------------------------------- */
/* task queue                                                                */
/* ------------------------------------------------------------------------- */

int neko_task_post(neko_js_t *js, void (*run)(neko_js_t *, void *),
                   void (*freefn)(void *), void *opaque, const char *label)
{
    neko_task_t *t;
    if (!js || !run)
        return -1;
    t = (neko_task_t *)calloc(1, sizeof(*t));
    if (!t)
        return -1;
    t->run = run;
    t->freefn = freefn;
    t->opaque = opaque;
    t->label = label;
    if (js->task_tail)
        js->task_tail->next = t;
    else
        js->task_head = t;
    js->task_tail = t;
    js->pending_tasks++;
    return 0;
}

static void neko_free_task(neko_task_t *t)
{
    if (t->freefn && t->opaque)
        t->freefn(t->opaque);
    free(t);
}

static void neko_tasks_clear(neko_js_t *js)
{
    neko_task_t *t = js->task_head;
    while (t) {
        neko_task_t *next = t->next;
        neko_free_task(t);
        t = next;
    }
    js->task_head = js->task_tail = NULL;
    js->pending_tasks = 0;
}

int neko_js_run_tasks(neko_js_t *js, int max_tasks)
{
    int count = 0;
    if (!js)
        return -1;
    while (js->task_head && (max_tasks <= 0 || count < max_tasks)) {
        neko_task_t *t = js->task_head;
        js->task_head = t->next;
        if (!js->task_head)
            js->task_tail = NULL;
        js->pending_tasks--;
        js->stats.task_count++;
        t->run(js, t->opaque);
        neko_free_task(t);
        neko_run_jobs(js);
        count++;
    }
    return count;
}

/* ------------------------------------------------------------------------- */
/* timers                                                                    */
/* ------------------------------------------------------------------------- */

static uint32_t neko_timer_clamp(neko_js_t *js, uint32_t delay, uint32_t nesting)
{
    if (js->background && delay < 1000)
        delay = 1000;
    if (nesting > 5 && delay < 4)
        delay = 4;
    return delay;
}

static void neko_timer_release(neko_js_t *js, neko_timer_t *t)
{
    if (t->fn_idx >= 0) {
        neko_unhold(js, "timers", t->fn_idx);
        t->fn_idx = -1;
    }
    if (t->args_idx >= 0) {
        neko_unhold(js, "timerargs", t->args_idx);
        t->args_idx = -1;
    }
}

static neko_timer_t *neko_timer_alloc(neko_js_t *js)
{
    if (js->timer_count >= js->timer_cap) {
        int cap = js->timer_cap ? js->timer_cap * 2 : 16;
        neko_timer_t *p = (neko_timer_t *)realloc(js->timers, (size_t)cap * sizeof(*p));
        if (!p)
            return NULL;
        js->timers = p;
        js->timer_cap = cap;
    }
    {
        neko_timer_t *t = &js->timers[js->timer_count++];
        memset(t, 0, sizeof(*t));
        t->fn_idx = -1;
        t->args_idx = -1;
        return t;
    }
}

int neko_timer_add(neko_js_t *js, uint32_t delay_ms, int is_interval,
                   JSValueConst fn, int argc, JSValueConst *argv)
{
    neko_timer_t *t;
    uint64_t now;
    int i;
    uint32_t nesting;
    if (!js)
        return -1;
    if (!JS_IsFunction(js->ctx, fn) && !JS_IsString(fn))
        return -1;
    t = neko_timer_alloc(js);
    if (!t)
        return -1;
    nesting = (uint32_t)js->running_timer_nesting + 1;
    delay_ms = neko_timer_clamp(js, delay_ms, nesting);
    now = neko_now_ms(js);
    t->id = js->next_timer_id++;
    t->due_ms = now + delay_ms;
    t->interval_ms = is_interval ? (delay_ms ? delay_ms : 4) : 0;
    t->nesting = nesting;
    t->fn_idx = neko_hold(js, "timers", fn);
    if (argc > 0) {
        JSValue arr = JS_NewArray(js->ctx);
        for (i = 0; i < argc; i++)
            JS_SetPropertyUint32(js->ctx, arr, (uint32_t)i, JS_DupValue(js->ctx, argv[i]));
        t->args_idx = neko_hold(js, "timerargs", arr);
        JS_FreeValue(js->ctx, arr);
    }
    return t->id;
}

void neko_timer_clear(neko_js_t *js, int id)
{
    int i;
    if (!js || id <= 0)
        return;
    for (i = 0; i < js->timer_count; i++) {
        neko_timer_t *t = &js->timers[i];
        if (t->id == id && !t->cleared) {
            t->cleared = 1;
            if (!t->running)
                neko_timer_release(js, t);
        }
    }
}

int neko_timers_pending(neko_js_t *js)
{
    int i;
    for (i = 0; i < js->timer_count; i++)
        if (!js->timers[i].cleared)
            return 1;
    return 0;
}

static void neko_timer_call(neko_js_t *js, neko_timer_t *t)
{
    JSContext *ctx = js->ctx;
    JSValue fn = neko_held(js, "timers", t->fn_idx);
    JSValue arr = t->args_idx >= 0 ? neko_held(js, "timerargs", t->args_idx) : JS_UNDEFINED;
    int argc = 0;
    JSValue *argv = NULL;
    int i;
    if (JS_IsUndefined(fn)) {
        JS_FreeValue(ctx, arr);
        return;
    }
    if (!JS_IsUndefined(arr) && JS_IsObject(arr)) {
        JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
        JS_ToInt32(ctx, &argc, lv);
        JS_FreeValue(ctx, lv);
        if (argc < 0)
            argc = 0;
        if (argc > 0) {
            argv = (JSValue *)calloc((size_t)argc, sizeof(JSValue));
            for (i = 0; i < argc; i++)
                argv[i] = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        }
    }
    js->stats.timer_fired++;
    if (JS_IsString(fn)) {
        size_t len = 0;
        const char *code = JS_ToCStringLen(ctx, &len, fn);
        if (code) {
            char *copy = neko_strndup(code, len);
            JS_FreeCString(ctx, code);
            if (copy) {
                (void)neko_eval_source(js, copy, len, "<timer>", 0, 0, NULL);
                free(copy);
            }
        }
    } else {
        JSValue r = neko_call_js(js, fn, js->global, argc, argv, "timer");
        if (!JS_IsException(r))
            JS_FreeValue(ctx, r);
    }
    for (i = 0; i < argc; i++)
        JS_FreeValue(ctx, argv[i]);
    free(argv);
    JS_FreeValue(ctx, arr);
    JS_FreeValue(ctx, fn);
}

/* Fire at most max due timers (ordered by due time, then id).  Returns count. */
int neko_run_due_timers(neko_js_t *js, uint64_t now_ms, int max)
{
    int fired = 0;
    int guard = 0;
    if (!js)
        return 0;
    for (;;) {
        int i, best = -1;
        neko_timer_t *t;
        if (max > 0 && fired >= max)
            break;
        for (i = 0; i < js->timer_count; i++) {
            neko_timer_t *c = &js->timers[i];
            if (c->cleared || c->running || c->due_ms > now_ms)
                continue;
            if (best < 0 || c->due_ms < js->timers[best].due_ms ||
                (c->due_ms == js->timers[best].due_ms && c->id < js->timers[best].id))
                best = i;
        }
        if (best < 0)
            break;
        if (++guard > 10000)
            break;
        t = &js->timers[best];
        t->running = 1;
        js->running_timer_nesting = (int)t->nesting;
        neko_timer_call(js, t);
        js->running_timer_nesting = 0;
        t->running = 0;
        if (t->interval_ms && !t->cleared) {
            uint64_t base = neko_now_ms(js);
            t->due_ms = base + t->interval_ms;
        } else {
            t->cleared = 1;
            neko_timer_release(js, t);
        }
        fired++;
    }
    return fired;
}

/* ------------------------------------------------------------------------- */
/* requestAnimationFrame                                                     */
/* ------------------------------------------------------------------------- */

int neko_raf_add(neko_js_t *js, JSValueConst fn)
{
    neko_raf_t *r;
    if (!js || !JS_IsFunction(js->ctx, fn))
        return -1;
    if (js->raf_count >= js->raf_cap) {
        int cap = js->raf_cap ? js->raf_cap * 2 : 8;
        neko_raf_t *p = (neko_raf_t *)realloc(js->rafs, (size_t)cap * sizeof(*p));
        if (!p)
            return -1;
        js->rafs = p;
        js->raf_cap = cap;
    }
    r = &js->rafs[js->raf_count++];
    memset(r, 0, sizeof(*r));
    r->id = js->next_raf_id++;
    r->fn_idx = neko_hold(js, "raf", fn);
    return r->id;
}

void neko_raf_cancel(neko_js_t *js, int id)
{
    int i;
    if (!js || id <= 0)
        return;
    for (i = 0; i < js->raf_count; i++) {
        if (js->rafs[i].id == id && !js->rafs[i].canceled) {
            js->rafs[i].canceled = 1;
            neko_unhold(js, "raf", js->rafs[i].fn_idx);
            js->rafs[i].fn_idx = -1;
        }
    }
}

int neko_raf_pending(const neko_js_t *js)
{
    int i;
    if (!js)
        return 0;
    for (i = 0; i < js->raf_count; i++)
        if (!js->rafs[i].canceled)
            return 1;
    return 0;
}

static int neko_raf_run(neko_js_t *js, uint64_t now_ms)
{
    int i, ran = 0, ret = 0;
    int count = js->raf_count;
    double ts = neko_perf_now(js);
    (void)now_ms;
    if (!js->visible)
        return 0;
    for (i = 0; i < count; i++) {
        neko_raf_t *r = &js->rafs[i];
        JSValue fn;
        if (r->canceled || r->fn_idx < 0)
            continue;
        fn = neko_held(js, "raf", r->fn_idx);
        neko_unhold(js, "raf", r->fn_idx);
        r->fn_idx = -1;
        r->canceled = 1;
        if (JS_IsFunction(js->ctx, fn)) {
            JSValue arg = JS_NewFloat64(js->ctx, ts);
            JSValue res = neko_call_js(js, fn, js->global, 1, &arg, "requestAnimationFrame");
            if (JS_IsException(res))
                ret = -1;
            else
                JS_FreeValue(js->ctx, res);
            JS_FreeValue(js->ctx, arg);
            ran++;
        }
        JS_FreeValue(js->ctx, fn);
        neko_run_jobs(js);
    }
    /* compact */
    {
        int w = 0;
        for (i = 0; i < js->raf_count; i++) {
            if (!js->rafs[i].canceled && js->rafs[i].fn_idx >= 0)
                js->rafs[w++] = js->rafs[i];
        }
        js->raf_count = w;
    }
    return ret < 0 ? -1 : ran;
}

/* ------------------------------------------------------------------------- */
/* requestIdleCallback                                                       */
/* ------------------------------------------------------------------------- */

int neko_idle_add(neko_js_t *js, JSValueConst fn, double timeout_ms)
{
    neko_idle_t *d;
    if (!js || !JS_IsFunction(js->ctx, fn))
        return -1;
    if (js->idle_count >= js->idle_cap) {
        int cap = js->idle_cap ? js->idle_cap * 2 : 4;
        neko_idle_t *p = (neko_idle_t *)realloc(js->idles, (size_t)cap * sizeof(*p));
        if (!p)
            return -1;
        js->idles = p;
        js->idle_cap = cap;
    }
    d = &js->idles[js->idle_count++];
    memset(d, 0, sizeof(*d));
    d->id = js->next_idle_id++;
    d->fn_idx = neko_hold(js, "idle", fn);
    if (timeout_ms > 0)
        d->timeout_at = neko_now_ms(js) + (uint64_t)timeout_ms;
    return d->id;
}

void neko_idle_cancel(neko_js_t *js, int id)
{
    int i;
    if (!js || id <= 0)
        return;
    for (i = 0; i < js->idle_count; i++) {
        if (js->idles[i].id == id && !js->idles[i].canceled) {
            js->idles[i].canceled = 1;
            neko_unhold(js, "idle", js->idles[i].fn_idx);
            js->idles[i].fn_idx = -1;
        }
    }
}

static JSValue neko_idle_time_remaining(JSContext *ctx, JSValueConst this_val,
                                        int argc, JSValueConst *argv, int magic)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    double left = (double)((int64_t)js->idle_deadline_ms - (int64_t)neko_now_ms(js));
    (void)this_val; (void)argc; (void)argv; (void)magic;
    if (left < 0)
        left = 0;
    return JS_NewFloat64(ctx, left);
}

static int neko_idle_run(neko_js_t *js, uint64_t now_ms)
{
    int i, ran = 0;
    int count;
    uint64_t saved_deadline;
    if (!js || js->idle_count == 0 || !js->visible)
        return 0;
    saved_deadline = js->idle_deadline_ms;
    count = js->idle_count;
    for (i = 0; i < count; i++) {
        neko_idle_t *d = &js->idles[i];
        JSValue fn, obj, tr;
        int did_timeout;
        if (d->canceled || d->fn_idx < 0)
            continue;
        did_timeout = d->timeout_at && d->timeout_at <= now_ms;
        fn = neko_held(js, "idle", d->fn_idx);
        neko_unhold(js, "idle", d->fn_idx);
        d->fn_idx = -1;
        d->canceled = 1;
        if (!JS_IsFunction(js->ctx, fn)) {
            JS_FreeValue(js->ctx, fn);
            continue;
        }
        js->idle_deadline_ms = now_ms + 5; /* 5 ms idle budget per callback */
        obj = JS_NewObject(js->ctx);
        JS_SetPropertyStr(js->ctx, obj, "didTimeout", JS_NewBool(js->ctx, did_timeout));
        tr = JS_NewCFunctionMagic(js->ctx, (JSCFunctionMagic *)neko_idle_time_remaining,
                                  "timeRemaining", 0, JS_CFUNC_generic_magic, 0);
        JS_SetPropertyStr(js->ctx, obj, "timeRemaining", tr);
        {
            JSValue r = neko_call_js(js, fn, js->global, 1, &obj, "requestIdleCallback");
            if (!JS_IsException(r))
                JS_FreeValue(js->ctx, r);
        }
        JS_FreeValue(js->ctx, obj);
        JS_FreeValue(js->ctx, fn);
        ran++;
        neko_run_jobs(js);
    }
    js->idle_deadline_ms = saved_deadline;
    {
        int w = 0;
        for (i = 0; i < js->idle_count; i++) {
            if (!js->idles[i].canceled && js->idles[i].fn_idx >= 0)
                js->idles[w++] = js->idles[i];
        }
        js->idle_count = w;
    }
    return ran;
}

int neko_idle_pending(neko_js_t *js)
{
    int i;
    if (!js)
        return 0;
    for (i = 0; i < js->idle_count; i++)
        if (!js->idles[i].canceled)
            return 1;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* tick / frame / next timeout                                               */
/* ------------------------------------------------------------------------- */

void neko_js_tick(neko_js_t *js, uint64_t now_ms)
{
    int guard;
    if (!js || js->in_tick)
        return;
    if (!js->host.now_ms && now_ms > js->fallback_clock_ms)
        js->fallback_clock_ms = now_ms;
    js->in_tick = 1;
    /* tasks posted before this tick, each followed by a microtask checkpoint */
    guard = 0;
    while (js->task_head && guard++ < 1000) {
        neko_task_t *t = js->task_head;
        js->task_head = t->next;
        if (!js->task_head)
            js->task_tail = NULL;
        js->pending_tasks--;
        js->stats.task_count++;
        t->run(js, t->opaque);
        neko_free_task(t);
        neko_run_jobs(js);
    }
    /* due timers, microtask checkpoint after each */
    guard = 0;
    while (guard++ < 1000) {
        int n = neko_run_due_timers(js, now_ms, 1);
        if (n <= 0)
            break;
        neko_run_jobs(js);
    }
    /* idle callbacks when nothing else is waiting */
    if (js->idle_count > 0 && !js->task_head)
        neko_idle_run(js, now_ms);
    /* final microtask/observer checkpoint: MutationObserver records queued by
     * page script must be delivered even when no task/timer was due. */
    neko_run_jobs(js);
    js->in_tick = 0;
}

int neko_js_begin_frame(neko_js_t *js, uint64_t now_ms)
{
    int ran;
    if (!js)
        return -1;
    if (!js->visible)
        return 0;
    ran = neko_raf_run(js, now_ms);
    if (ran < 0)
        return -1;
    neko_run_jobs(js);
    (void)neko_observers_frame(js, now_ms);
    neko_run_jobs(js);
    return ran;
}

uint64_t neko_event_loop_next_due(neko_js_t *js)
{
    int i;
    uint64_t best = 0;
    for (i = 0; i < js->timer_count; i++) {
        neko_timer_t *t = &js->timers[i];
        if (t->cleared || t->running)
            continue;
        if (best == 0 || t->due_ms < best)
            best = t->due_ms;
    }
    return best;
}

int neko_js_next_timeout(neko_js_t *js, uint64_t now_ms)
{
    uint64_t due;
    int64_t diff;
    if (!js)
        return -1;
    if (js->task_head)
        return 0;
    if (neko_raf_pending(js))
        return 16;
    if (js->idle_count > 0)
        return 0;
    due = neko_event_loop_next_due(js);
    if (due == 0)
        return -1;
    diff = due > now_ms ? (int64_t)(due - now_ms) : 0;
    if (diff > 0x7fffffff)
        diff = 0x7fffffff;
    return (int)diff;
}

int neko_js_has_pending_work(const neko_js_t *js)
{
    if (!js)
        return 0;
    if (js->task_head || js->pending_tasks > 0)
        return 1;
    if (js->pending_fetch_count > 0)
        return 1;
    if (js->pending_scripts && js->pending_script_pos < js->pending_script_count)
        return 1;
    if (neko_timers_pending((neko_js_t *)js))
        return 1;
    if (neko_raf_pending(js))
        return 1;
    if (js->idle_count > 0)
        return 1;
    if (neko_observers_has_intersection_or_resize((neko_js_t *)js))
        return 1;
    return 0;
}

void neko_js_set_background(neko_js_t *js, int background)
{
    if (js)
        js->background = background ? 1 : 0;
}

int neko_js_background(const neko_js_t *js)
{
    return js ? js->background : 0;
}

void neko_js_set_visibility(neko_js_t *js, int visible)
{
    int v = visible ? 1 : 0;
    if (!js)
        return;
    if (js->visible == v)
        return;
    js->visible = v;
    if (!JS_IsUndefined(js->document_obj)) {
        neko_event_t *ev = neko_event_alloc(js->ctx, "visibilitychange", 0, 0, 0);
        int dp = 0;
        if (ev) {
            JSValue ev_obj = neko_event_wrap(js, ev, NEKO_IF_Event);
            if (!JS_IsException(ev_obj)) {
                JSValue doc = js->document_obj;
                (void)neko_event_dispatch(js, doc, js->doc ? lxb_dom_interface_node(js->doc) : NULL,
                                          ev_obj, &dp);
                JS_FreeValue(js->ctx, ev_obj);
            } else {
                JSValue exc = JS_GetException(js->ctx);
                JS_FreeValue(js->ctx, exc);
                neko_event_free(js->ctx, ev);
            }
        }
    }
    neko_run_jobs(js);
}

/* ------------------------------------------------------------------------- */
/* reset / free                                                              */
/* ------------------------------------------------------------------------- */

void neko_event_loop_reset(neko_js_t *js)
{
    int i;
    if (!js)
        return;
    for (i = 0; i < js->timer_count; i++)
        neko_timer_release(js, &js->timers[i]);
    js->timer_count = 0;
    for (i = 0; i < js->raf_count; i++) {
        if (js->rafs[i].fn_idx >= 0)
            neko_unhold(js, "raf", js->rafs[i].fn_idx);
        js->rafs[i].fn_idx = -1;
        js->rafs[i].canceled = 1;
    }
    js->raf_count = 0;
    for (i = 0; i < js->idle_count; i++) {
        if (js->idles[i].fn_idx >= 0)
            neko_unhold(js, "idle", js->idles[i].fn_idx);
        js->idles[i].fn_idx = -1;
        js->idles[i].canceled = 1;
    }
    js->idle_count = 0;
    neko_tasks_clear(js);
}

void neko_event_loop_free(neko_js_t *js)
{
    if (!js)
        return;
    neko_event_loop_reset(js);
    free(js->timers);
    js->timers = NULL;
    js->timer_cap = 0;
    free(js->rafs);
    js->rafs = NULL;
    js->raf_cap = 0;
    free(js->idles);
    js->idles = NULL;
    js->idle_cap = 0;
}
