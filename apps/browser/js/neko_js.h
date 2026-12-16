/* ==========================================================================
 * Neko Browse v3 - JavaScript platform public API (QuickJS-NG based)
 * ==========================================================================
 *
 * One neko_js_t is one JS realm (one tab / one document): a QuickJS JSRuntime
 * + JSContext with the DOM bindings from js/bindings (generated from
 * js/idl/*.nidl), the Web APIs in js/web_apis.c and the browser event loop
 * glue in js/event_loop.c.
 *
 * Threading: all functions must be called from the thread that owns the
 * runtime.  The network layer is asynchronous through neko_js_host_t:
 * fetch()/async XHR call host->fetch_start() and the host later calls
 * neko_js_fetch_complete()/neko_js_fetch_fail() (which only enqueue a task;
 * the promise is settled when the owner drives the event loop).
 *
 * This header deliberately depends only on <stddef.h>/<stdint.h> plus
 * forward declarations of Lexbor types, so it can be included by the
 * renderer and by the browser shell before Lexbor headers are pulled in.
 */
#ifndef NEKO_JS_H
#define NEKO_JS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NEKO_JS_VERSION "3.0.0"

/* Defaults from next_browser_plan.md Phase E. */
#define NEKO_JS_DEFAULT_MEMORY_LIMIT  (512u * 1024u * 1024u)
#define NEKO_JS_DEFAULT_SLOW_SCRIPT_MS 10000u

struct lxb_dom_node;
struct lxb_html_document;

typedef struct neko_js neko_js_t;

/* Summary of the layout facts the DOM geometry APIs need.  Filled by
 * host->layout_metrics(); all fields are CSS pixels. */
typedef struct neko_js_layout_metrics {
    double offset_top, offset_left, offset_width, offset_height;
    double client_top, client_left, client_width, client_height;
    double scroll_top, scroll_left, scroll_width, scroll_height;
    double rect_x, rect_y, rect_width, rect_height;
    int rendered; /* 0 when the node has no box */
} neko_js_layout_metrics_t;

typedef struct neko_js_http_header {
    const char *name;
    const char *value;
} neko_js_http_header_t;

/* Passed to fetch_sync()/fetch_start().  Pointers are only valid for the
 * duration of the call; the host must copy anything it keeps. */
typedef struct neko_js_http_request {
    int request_id;              /* runtime-assigned, unique per runtime */
    const char *method;          /* uppercase, e.g. "GET" */
    const char *url;             /* absolute URL */
    const neko_js_http_header_t *headers;
    size_t header_count;
    const char *body;            /* may be NULL */
    size_t body_len;
    const char *credentials;     /* "omit" / "same-origin" / "include" */
    void *host_opaque;           /* fetch_start() only: runtime-owned context */
} neko_js_http_request_t;

/* Result of a fetch.  Strings live in host-owned memory that stays valid
 * until the runtime calls host->fetch_free(user, free_handle).  For
 * fetch_start() completions the host passes the same structure to
 * neko_js_fetch_complete(); after that call returns the runtime no longer
 * needs the memory and calls fetch_free() (for the async path fetch_free is
 * invoked immediately inside neko_js_fetch_complete after copying, so the
 * host can also free the completion structures right after the call if it
 * set free_handle = NULL and manages the memory itself). */
typedef struct neko_js_http_response {
    int request_id;
    int status;                  /* HTTP status, or 0 on network error */
    const char *status_text;     /* may be NULL */
    const neko_js_http_header_t *headers;
    size_t header_count;
    const char *body;            /* may be NULL if body_len == 0 */
    size_t body_len;
    const char *url;             /* final URL after redirects, may be NULL */
    const char *error;           /* non-NULL => network/abort error string */
    void *free_handle;
} neko_js_http_response_t;

/* DOM mutation kinds passed to host->dom_mutated() and neko_js_notify_dom() */
enum {
    NEKO_JS_MUT_CHILD_LIST = 1,
    NEKO_JS_MUT_ATTRIBUTES = 2,
    NEKO_JS_MUT_CHARACTER_DATA = 3,
    NEKO_JS_MUT_SUBTREE = 4
};

/* Console levels passed to host->console() */
enum {
    NEKO_JS_CONSOLE_LOG = 0,
    NEKO_JS_CONSOLE_INFO = 1,
    NEKO_JS_CONSOLE_WARN = 2,
    NEKO_JS_CONSOLE_ERROR = 3,
    NEKO_JS_CONSOLE_DEBUG = 4
};

/* Random bytes for crypto.getRandomValues/randomUUID.  Required for crypto
 * (the PXE port backs this with pxe_getrandom).  When NULL the runtime uses
 * a deterministic fallback seeded from the clock (host tests only). */
typedef struct neko_js_host {
    void *user;

    /* Monotonic milliseconds (required).  Used for timers, performance.now()
     * and the slow-script watchdog. */
    uint64_t (*now_ms)(void *user);
    /* Unix epoch milliseconds of navigation start (optional; performance.timeOrigin). */
    double (*time_origin_ms)(void *user);

    /* ---- HTTP ---------------------------------------------------------- */
    /* Synchronous request used for classic external scripts, modules when no
     * module_fetch() source is registered, and XMLHttpRequest with async=false.
     * Fill *res (request_id/error/free_handle included) and return 0 on success
     * (res->error == NULL) or non-zero on transport failure.  The runtime
     * copies the data and then calls fetch_free(user, res->free_handle). */
    int (*fetch_sync)(void *user, const neko_js_http_request_t *req,
                      neko_js_http_response_t *res);
    void (*fetch_free)(void *user, void *handle);
    /* Asynchronous request used by fetch() and async XMLHttpRequest.  Return 0
     * when the request was accepted and keep req->request_id; later call
     * neko_js_fetch_complete()/neko_js_fetch_fail().  If fetch_start is NULL
     * the runtime falls back to fetch_sync() and settles the promise from a
     * queued task. */
    int (*fetch_start)(void *user, const neko_js_http_request_t *req);
    void (*fetch_abort)(void *user, int request_id);

    /* ---- navigation / UI ----------------------------------------------- */
    void (*navigate)(void *user, const char *url);
    void (*alert)(void *user, const char *message);
    int  (*confirm)(void *user, const char *message);
    char *(*prompt)(void *user, const char *message, const char *def); /* malloc'ed */
    void (*console)(void *user, int level, const char *text);

    /* Called when a script has been running for slow_script_ms.  Return 0 to
     * keep waiting (the UI shows "page unresponsive: wait/stop") or non-zero
     * to stop the script.  If NULL the runtime stops the script.  The runtime
     * asks again every slow_script_ms while the script keeps running. */
    int  (*script_interrupt)(void *user, uint64_t elapsed_ms);

    /* Random bytes; return 0 on success. */
    int  (*random_bytes)(void *user, void *out, size_t len);

    /* ---- storage ------------------------------------------------------- */
    /* area: 0 = localStorage, 1 = sessionStorage.  origin is "scheme://host[:port]".
     * storage_get returns the value length, or -1 if the key is missing/too
     * large for cap.  storage_set with value == NULL removes the key.  When
     * these callbacks are NULL the runtime keeps an in-memory store. */
    int  (*storage_get)(void *user, int area, const char *origin,
                        const char *key, char *out, size_t cap);
    int  (*storage_set)(void *user, int area, const char *origin,
                        const char *key, const char *value, size_t value_len);
    int  (*storage_keys)(void *user, int area, const char *origin,
                         void (*cb)(void *cb_user, const char *key, size_t key_len),
                         void *cb_user);

    /* ---- layout / style / scrolling (all optional) --------------------- */
    /* Return 1 and fill out for nodes that have a layout box, 0 otherwise. */
    int  (*layout_metrics)(void *user, struct lxb_dom_node *node,
                           neko_js_layout_metrics_t *out);
    /* Viewport in CSS pixels; return 1 on success.  Defaults: 1024x768 @1.0. */
    int  (*viewport)(void *user, int *width, int *height, double *dpr);
    /* Computed style lookup; return length copied or -1.  getComputedStyle()
     * falls back to the inline style attribute when this is NULL. */
    int  (*computed_style)(void *user, struct lxb_dom_node *node,
                           const char *property, char *out, size_t cap);
    /* Scroll request; node == NULL means the viewport. */
    void (*scroll)(void *user, struct lxb_dom_node *node, double x, double y);
    /* element.focus()/blur() notification. */
    void (*focus)(void *user, struct lxb_dom_node *node, int focused);
    /* document.elementFromPoint(); return 1 and set *out. */
    int  (*element_from_point)(void *user, double x, double y,
                               struct lxb_dom_node **out);
    /* DOM mutation notification (see NEKO_JS_MUT_*).  The renderer uses this
     * to invalidate style/layout mirrors. */
    void (*dom_mutated)(void *user, struct lxb_dom_node *target, int kind);

    /* ---- ES modules ---------------------------------------------------- */
    /* Return a malloc'ed UTF-8 module source for url, or NULL to fall back to
     * fetch_sync(user, {GET url}).  Async module graphs can be prefetched by
     * the renderer and registered with neko_js_register_module_source(). */
    char *(*module_fetch)(void *user, const char *url, size_t *out_len);

    /* ---- bytecode cache (optional) ------------------------------------ */
    /* Key format: "njs1:<url>#<etag-or-content-hash>".  cache_get returns
     * malloc'ed data (0 on hit, -1 on miss). */
    int  (*cache_get)(void *user, const char *key, uint8_t **out_data, size_t *out_len);
    int  (*cache_put)(void *user, const char *key, const uint8_t *data, size_t len);
    /* Optional: called when History.pushState/replaceState/popstate changes
     * the document URL without a network navigation. */
    void (*url_changed)(void *user, const char *url);
} neko_js_host_t;

typedef struct neko_js_config {
    size_t memory_limit;        /* default NEKO_JS_DEFAULT_MEMORY_LIMIT (512 MiB) */
    uint32_t slow_script_ms;    /* default 10000 */
    uint32_t hard_script_ms;    /* 0 = disabled; absolute watchdog */
    uint32_t gc_threshold_kb;   /* GC threshold hint, default 8192 (KiB-ish) */
    int background;             /* start as background tab (timer clamp 1000 ms) */
    const char *user_agent;     /* default "Mozilla/5.0 (Pixel Neko OS) NekoBrowse/3.0" */
    const char *language;       /* default "zh-CN" */
    const char *platform;       /* default "Pixel Neko OS" */
} neko_js_config_t;

typedef struct neko_js_stats {
    size_t memory_used;         /* QuickJS memory_used_size */
    size_t memory_limit;        /* configured JS heap limit */
    size_t malloc_size;         /* QuickJS malloc_size */
    size_t malloc_count;
    size_t gc_threshold;
    uint64_t eval_count;
    uint64_t task_count;
    uint64_t timer_fired;
    uint64_t gc_count;
    uint64_t fetch_count;
    uint64_t cache_hits;
    uint64_t cache_misses;
} neko_js_stats_t;

/* ------------------------------------------------------------------------- */
/* Lifecycle                                                                 */
/* ------------------------------------------------------------------------- */

void neko_js_config_init(neko_js_config_t *cfg);

/* Create a realm bound to doc (may be NULL; attach later with
 * neko_js_set_document()).  url is the document URL (may be NULL -> "about:blank").
 * host may be NULL (all features degrade gracefully).  cfg may be NULL. */
neko_js_t *neko_js_create(struct lxb_html_document *doc, const char *url,
                          const neko_js_host_t *host, const neko_js_config_t *cfg);
/* Tear down the whole realm: all timers, listeners, wrappers, GC, runtime. */
void neko_js_destroy(neko_js_t *js);

/* Replace the host callback table (copied).  Safe to call between tasks. */
void neko_js_set_host(neko_js_t *js, const neko_js_host_t *host);

/* Bind a new document (new page) to an existing realm.  Document wrapper
 * identity, timers, listeners, History, MutationObservers, module registry
 * and the pending fetch table are reset, matching a same-tab navigation. */
void neko_js_set_document(neko_js_t *js, struct lxb_html_document *doc,
                          const char *url);
struct lxb_html_document *neko_js_document(neko_js_t *js);
const char *neko_js_url(neko_js_t *js);
/* Update the document URL (History.pushState / host).  Does not navigate. */
void neko_js_set_url(neko_js_t *js, const char *url);
/* Set / get the cookie string served by document.cookie. */
void neko_js_set_cookie(neko_js_t *js, const char *cookie);
const char *neko_js_get_cookie(const neko_js_t *js);
/* Update the referrer exposed by document.referrer. */
void neko_js_set_referrer(neko_js_t *js, const char *referrer);

/* ------------------------------------------------------------------------- */
/* Script execution                                                          */
/* ------------------------------------------------------------------------- */

/* Evaluate a classic script.  Returns 0 on success, -1 on syntax/runtime
 * error (details in neko_js_last_error()).  Refused when scripts are disabled. */
int neko_js_eval(neko_js_t *js, const char *code, size_t len, const char *filename);
/* Evaluate an ES module from source.  Static imports go through the module
 * loader (host->module_fetch/fetch_sync or registered sources). */
int neko_js_eval_module(neko_js_t *js, const char *code, size_t len, const char *url);
/* Fetch and evaluate a module graph entry.  Returns 0/-1. */
int neko_js_load_module(neko_js_t *js, const char *url);
/* Pre-register a module source (URL -> source) for an async module graph.
 * The source is copied.  Used before neko_js_eval_module()/load_module(). */
int neko_js_register_module_source(neko_js_t *js, const char *url,
                                   const char *source, size_t len);

/* Evaluate with the bytecode cache: key = URL + ETag (+ content hash).
 * cache_hit is set to 1 when cached bytecode was used.  Returns 0/-1. */
int neko_js_eval_cached(neko_js_t *js, const char *code, size_t len,
                        const char *url, const char *etag, int is_module,
                        int *cache_hit);

/* Execute all <script> elements of the current document in document order
 * (inline + external, classic + module, async/defer).  Returns the number of
 * executed scripts or -1 on the first uncaught error (execution continues for
 * independent scripts?  No: parse-blocking errors are reported and the next
 * script is still run; -1 is returned when at least one failed). */
int neko_js_run_document_scripts(neko_js_t *js);
/* Incremental document script execution: prepare the document's <script> list
 * and execute one script per step so the tab thread can pump user input and
 * paint frames between external script fetches.
 * begin() returns the total number of queued scripts.
 * step() returns 1 when more scripts remain, 0 when finished, -1 on error. */
int neko_js_begin_document_scripts(neko_js_t *js);
int neko_js_step_document_scripts(neko_js_t *js);
void neko_js_cancel_document_scripts(neko_js_t *js);
int neko_js_execute_script_element(neko_js_t *js, struct lxb_dom_node *script);

/* Enable/disable scripting for this realm.  When disabled eval()/script
 * loading refuse to run; timers and microtasks already queued are unaffected. */
void neko_js_set_scripts_enabled(neko_js_t *js, int enabled);
int neko_js_scripts_enabled(const neko_js_t *js);

/* Implement document.write()/writeln() (called by the Document binding).
 * P0 fallback: parsed HTML is inserted after the currently running <script>
 * element, or before the end of <body> when no script is running. */
void neko_js_document_write(neko_js_t *js, const char *text, size_t len);

/* ------------------------------------------------------------------------- */
/* Errors / console                                                          */
/* ------------------------------------------------------------------------- */
const char *neko_js_last_error(const neko_js_t *js); /* "" when none */
int neko_js_has_exception(const neko_js_t *js);
void neko_js_clear_error(neko_js_t *js);
/* Console log ring buffer: returns count / copies entry text.  Entry text
 * pointer stays valid until the next console message or destruction. */
size_t neko_js_console_count(const neko_js_t *js);
int neko_js_console_at(const neko_js_t *js, size_t index, int *level,
                       const char **text);
void neko_js_console_clear(neko_js_t *js);
/* Ask the interrupt handler to stop the currently running script. */
int neko_js_request_stop(neko_js_t *js);

/* ------------------------------------------------------------------------- */
/* Event loop                                                                */
/* ------------------------------------------------------------------------- */
/* Advance the event loop to now_ms: run queued tasks (fetch completions,
 * History popstate, etc.), timers due at now_ms, microtasks after each task,
 * and observer delivery.  Re-entrant safe (ignored when called from inside a
 * callback of the same runtime). */
void neko_js_tick(neko_js_t *js, uint64_t now_ms);
/* Run up to max_tasks queued tasks (0 = all), draining microtasks after each.
 * Returns the number of tasks run. */
int neko_js_run_tasks(neko_js_t *js, int max_tasks);
/* Drain the QuickJS job queue (Promise reactions, queueMicrotask, dynamic
 * import).  Returns 0 or -1 when a job threw. */
int neko_js_run_microtasks(neko_js_t *js);
/* Milliseconds until the next timer/rAF/idle callback is due, or -1. */
int neko_js_next_timeout(neko_js_t *js, uint64_t now_ms);
/* Start a rendering frame: run requestAnimationFrame callbacks for now_ms,
 * then ResizeObserver/IntersectionObserver notifications.  Returns number of
 * rAF callbacks invoked (or -1 on exception). */
int neko_js_begin_frame(neko_js_t *js, uint64_t now_ms);
/* Non-zero when tasks/timers/rAF/idle/fetch requests are pending. */
int neko_js_has_pending_work(const neko_js_t *js);
void neko_js_set_background(neko_js_t *js, int background);
int neko_js_background(const neko_js_t *js);
/* Visibility: dispatches visibilitychange on document when the state changes. */
void neko_js_set_visibility(neko_js_t *js, int visible);
/* Connect the host's clock; used by the built-in fallback clock. */
uint64_t neko_js_now(neko_js_t *js);

/* ------------------------------------------------------------------------- */
/* Host <-> JS dispatch                                                      */
/* ------------------------------------------------------------------------- */
/* Dispatch a DOM event at a node (bubbles/cancelable as given).  Returns 1
 * if defaultPrevented, 0 otherwise, -1 on internal error. */
int neko_js_dispatch_event(neko_js_t *js, struct lxb_dom_node *target,
                           const char *type, int bubbles, int cancelable);
int neko_js_dispatch_key_event(neko_js_t *js, struct lxb_dom_node *target,
                               const char *type, const char *key,
                               const char *code, int key_code, int mods,
                               int bubbles, int cancelable);
int neko_js_dispatch_window_event(neko_js_t *js, const char *type);
/* Notify the runtime that the host mutated the DOM (renderer hooks).  Kinds
 * are NEKO_JS_MUT_*; this feeds MutationObserver and host->dom_mutated is not
 * called back. */
int neko_js_notify_dom(neko_js_t *js, struct lxb_dom_node *target, int kind);
/* Called by the host when an async fetch completes (request_id from
 * request_id in fetch_start).  Copies the data, frees via host->fetch_free,
 * enqueues a task.  Thread-safety: call on the runtime thread (or post to it
 * yourself first). */
void neko_js_fetch_complete(neko_js_t *js, const neko_js_http_response_t *res);
void neko_js_fetch_fail(neko_js_t *js, int request_id, const char *error);
void neko_js_set_online(neko_js_t *js, int online);
/* Override viewport metrics (also queried from host->viewport). */
void neko_js_set_viewport(neko_js_t *js, int width, int height, double dpr);
void neko_js_set_user_agent(neko_js_t *js, const char *ua);
/* Host session-history traversal, e.g. from UI back/forward buttons.  delta
 * -1 = back, +1 = forward.  Fires popstate asynchronously (queued task). */
int neko_js_history_traverse(neko_js_t *js, int delta);

/* ------------------------------------------------------------------------- */
/* Bytecode                                                                  */
/* ------------------------------------------------------------------------- */
/* Compile source to QuickJS bytecode (JS_WriteObject).  *out must be freed
 * with neko_js_bytecode_free().  Returns 0/-1. */
int neko_js_bytecode_compile(neko_js_t *js, const char *code, size_t len,
                             const char *filename, int is_module,
                             uint8_t **out, size_t *out_len);
int neko_js_bytecode_run(neko_js_t *js, const uint8_t *data, size_t len,
                         const char *filename, int is_module);
void neko_js_bytecode_free(neko_js_t *js, uint8_t *data);

/* ------------------------------------------------------------------------- */
/* Memory / GC                                                               */
/* ------------------------------------------------------------------------- */
int neko_js_set_memory_limit(neko_js_t *js, size_t limit);
void neko_js_gc(neko_js_t *js);
void neko_js_get_stats(neko_js_t *js, neko_js_stats_t *stats);
/* Evaluate an expression and return its string representation (host tests /
 * console).  Returns 0 and malloc'ed string in *out. */
int neko_js_eval_string(neko_js_t *js, const char *code, size_t len,
                        const char *filename, char **out);

#ifdef __cplusplus
}
#endif

#endif /* NEKO_JS_H */
