/* ==========================================================================
 * Neko Browse v3 - internal shared definitions for the QuickJS JS platform.
 * ==========================================================================
 */
#ifndef NEKO_JS_INTERNAL_H
#define NEKO_JS_INTERNAL_H

#include "neko_js.h"
#include "bindings/neko_bindings_generated.h"

#include "quickjs.h"

#include "lexbor/html/html.h"
#include "lexbor/dom/dom.h"
#include "lexbor/css/css.h"
#include "lexbor/selectors/selectors.h"
#include "lexbor/url/url.h"
#include "lexbor/encoding/encoding.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#define NEKO_INLINE __inline
#define NEKO_NORETURN __declspec(noreturn)
#else
#define NEKO_INLINE inline
#define NEKO_NORETURN __attribute__((noreturn))
#endif

#define NEKO_CONSOLE_RING 128
#define NEKO_ERROR_MAX 1024
#define NEKO_ORIGIN_MAX 512
#define NEKO_URL_MAX 2048

/* ------------------------------------------------------------------------- */
/* IDL descriptors (generated)                                                */
/* ------------------------------------------------------------------------- */
typedef struct neko_attr_def {
    const char *name;
    int id;
    unsigned char readonly;
    unsigned char has_getter;
    unsigned char has_setter;
} neko_attr_def_t;

typedef struct neko_method_def {
    const char *name;
    int id;
    int length;
} neko_method_def_t;

typedef struct neko_const_def {
    const char *name;
    double value;
} neko_const_def_t;

enum {
    NEKO_KIND_NODE = 1,
    NEKO_KIND_EVENT = 2,
    NEKO_KIND_OTHER = 3
};

typedef struct neko_iface_def {
    const char *name;
    const char *group;
    int parent;
    int kind;
    unsigned char constructible;
    int ctor_length;
    const neko_attr_def_t *attrs;
    size_t attr_count;
    const neko_method_def_t *methods;
    size_t method_count;
    const neko_const_def_t *consts;
    size_t const_count;
} neko_iface_def_t;

extern const neko_iface_def_t neko_iface_defs[NEKO_IF_COUNT];

/* ------------------------------------------------------------------------- */
/* JS wrapper objects                                                         */
/* ------------------------------------------------------------------------- */

/* Every DOM node/proxy wrapper uses this opaque; node->user points at the
 * cache entry so the same Lexbor node always yields the same JS object. */
typedef struct neko_node_wrap neko_node_wrap_t;
typedef struct neko_node_cache {
    neko_node_wrap_t *wrap; /* weak */
    JSContext *ctx;
    JSValue obj;            /* weak raw reference; cleared by finalizer */
} neko_node_cache_t;

struct neko_node_wrap {
    lxb_dom_node_t *node;   /* NULL once the node has been destroyed */
    neko_node_cache_t *cache;
    int iface;
    JSValue style_cache;    /* JS_UNDEFINED when not yet created */
    JSValue classlist_cache;
    JSValue dataset_cache;
    void *shadow_root;      /* lxb_dom_shadow_root_t* for attachShadow (P1) */
    int shadow_mode;        /* 0 none, 1 open, 2 closed */
};

/* One struct covers the whole Event hierarchy. */
typedef struct neko_event {
    char *type;
    int iface;
    int bubbles;
    int cancelable;
    int composed;
    int is_trusted;
    int event_phase;
    int stop_propagation;
    int stop_immediate;
    int default_prevented;
    int cancel_bubble;
    int initialized;
    int has_related_target;
    int has_detail;
    int has_view;
    double time_stamp;
    uint64_t dispatch_id;
    JSValue target;
    JSValue current_target;
    JSValue related_target;
    JSValue detail;
    JSValue view;
    JSValue path;           /* composedPath() array built during dispatch */
    int passive;            /* current listener is passive: preventDefault is a no-op */
    /* MouseEvent */
    double client_x, client_y, screen_x, screen_y, page_x, page_y;
    double offset_x, offset_y;
    int button, buttons;
    int ctrl_key, shift_key, alt_key, meta_key;
    /* KeyboardEvent */
    char *key;
    char *code;
    int key_code, which, repeat, is_composing;
    double location;
    /* InputEvent */
    char *data;
    char *input_type;
} neko_event_t;

/* CSSStyleDeclaration: a live view over the inline style attribute (or the
 * host computed style).  Camel-case properties are implemented with a Proxy
 * handler whose target is this object. */
typedef struct neko_style {
    lxb_dom_node_t *node;
    int computed;
    JSValue proxy; /* weak raw (the proxy wrapping this object); kept for identity */
} neko_style_t;

/* Live or static NodeList/HTMLCollection. */
typedef enum {
    NEKO_COLL_STATIC = 0,
    NEKO_COLL_CHILD_NODES,
    NEKO_COLL_CHILDREN,
    NEKO_COLL_BY_TAG,
    NEKO_COLL_BY_CLASS,
    NEKO_COLL_BY_NAME,
    NEKO_COLL_DOC_SCRIPTS,
    NEKO_COLL_DOC_FORMS,
    NEKO_COLL_DOC_IMAGES,
    NEKO_COLL_DOC_LINKS,
    NEKO_COLL_OPTIONS,
    NEKO_COLL_SELECTED_OPTIONS,
    NEKO_COLL_FORM_ELEMENTS,
    NEKO_COLL_TABLE_ROWS
} neko_coll_kind_t;

typedef struct neko_collection {
    int iface;              /* NodeList or HTMLCollection */
    neko_coll_kind_t kind;
    lxb_dom_node_t *root;
    char *arg;
    lxb_dom_node_t **nodes; /* snapshot for STATIC */
    size_t count;
    JSValue proxy;          /* weak raw proxy object */
} neko_collection_t;

typedef struct neko_tokenlist {
    lxb_dom_element_t *element;
    JSValue proxy;
} neko_tokenlist_t;

typedef struct neko_namednodemap {
    lxb_dom_element_t *element;
    JSValue proxy;
} neko_namednodemap_t;

typedef struct neko_media_list {
    char *media;
    int matches;
    int listener_idx; /* legacy addListener callback hold, -1 */
    JSValue obj;      /* weak raw wrapper, rooted via root "misc" */
} neko_media_list_t;

/* ---- URL ---------------------------------------------------------------- */
typedef struct neko_url {
    lxb_url_parser_t *parser;
    lxb_url_t *url;
    JSValue search_params; /* weak raw wrapper or undefined; lazily created */
} neko_url_t;

typedef struct neko_urlparams {
    lxb_url_parser_t *parser;
    lexbor_mraw_t *mraw;
    lxb_url_search_params_t *params;
    neko_url_t *owner;     /* for url.searchParams: update owner URL when mutated */
    JSValue owner_obj;     /* weak */
    int owns_mraw;         /* standalone params own an mraw (destroy in finalizer) */
} neko_urlparams_t;

/* ---- encoding ----------------------------------------------------------- */
typedef struct neko_text_encoder {
    neko_js_t *js;
} neko_text_encoder_t;

typedef struct neko_text_decoder {
    neko_js_t *js;
    char *encoding;
    int fatal;
    int ignore_bom;
} neko_text_decoder_t;

/* ---- fetch -------------------------------------------------------------- */
typedef struct neko_headers {
    char **names;
    char **values;
    size_t count;
    size_t cap;
} neko_headers_t;

typedef struct neko_request {
    char *method;
    char *url;
    neko_headers_t headers;
    char *body;
    size_t body_len;
    char *credentials;
    char *mode;
    char *cache;
    char *redirect;
    char *referrer;
    char *destination;
    int keepalive;
    int signal_hold; /* root "misc" hold index of AbortSignal wrapper, -1 */
} neko_request_t;

typedef struct neko_response {
    int status;
    char *status_text;
    char *url;
    char *type;
    int redirected;
    neko_headers_t headers;
    char *body;
    size_t body_len;
    int body_used;
    int body_held; /* root hold of body JSValue for constructed responses, -1 */
} neko_response_t;

typedef struct neko_abort_signal {
    int aborted;
    int reason_hold;       /* root "misc" hold index, -1 */
} neko_abort_signal_t;

typedef struct neko_abort_controller {
    neko_abort_signal_t *signal;
    int signal_obj_hold;   /* root "misc" hold of the AbortSignal wrapper */
} neko_abort_controller_t;

typedef struct neko_xhr {
    neko_js_t *js;
    int ready_state;
    int status;
    int pending;           /* request id while in flight, 0 otherwise */
    int async;
    int aborted;
    int sent;
    int timeout_ms;
    int with_credentials;
    int sync_error;
    unsigned long req_time;
    char *method;
    char *url;             /* absolute URL */
    char *status_text;
    char *response_url;
    char *response_type;   /* "", "text", "json", "arraybuffer" */
    char *response_text;
    char *mime_override;
    char **req_names;
    char **req_values;
    size_t req_count;
    char **resp_names;
    char **resp_values;
    size_t resp_count;
    uint8_t *response_bytes;
    size_t response_len;
    int has_response_bytes;
} neko_xhr_t;

/* ---- event loop --------------------------------------------------------- */
typedef struct neko_timer {
    int id;
    uint64_t due_ms;
    uint32_t interval_ms;  /* 0 = one-shot */
    uint32_t nesting;
    int fn_idx;            /* root "timers" hold */
    int args_idx;          /* root "timerargs" hold (array) */
    int cleared;
    int running;
} neko_timer_t;

typedef struct neko_raf {
    int id;
    int fn_idx;            /* root "raf" hold */
    int canceled;
} neko_raf_t;

typedef struct neko_idle {
    int id;
    int fn_idx;            /* root "idle" hold */
    uint64_t timeout_at;   /* 0 = no timeout */
    int canceled;
} neko_idle_t;

struct neko_task;
typedef struct neko_task {
    struct neko_task *next;
    void (*run)(neko_js_t *js, void *opaque);
    void (*freefn)(void *opaque);
    void *opaque;
    const char *label;
} neko_task_t;

typedef struct neko_listener {
    int target_is_node;
    lxb_dom_node_t *node;   /* when target_is_node */
    void *obj_ptr;          /* JS_VALUE_GET_PTR(target object) otherwise */
    char *type;
    int capture;
    int once;
    int passive;
    int is_handler;
    int removed;
    int seq;
    int fn_idx;             /* root "listeners" hold */
    int signal_hold;        /* root "misc" hold of AbortSignal wrapper, -1 */
} neko_listener_t;

typedef struct neko_pending_fetch {
    int request_id;
    int kind;               /* 0 = fetch promise, 1 = XHR, 2 = beacon */
    int resolve_idx;        /* root "fetches" hold or -1 */
    int reject_idx;
    int xhr_obj_idx;        /* root "fetches" hold of XHR wrapper or -1 */
    void *xhr;              /* raw pointer, kept alive by xhr_obj_idx */
    lxb_dom_node_t *node;   /* unused */
    neko_abort_signal_t *signal; /* raw, wrapper kept alive via fetch holds */
    int signal_obj_idx;
    struct neko_pending_fetch *next;
} neko_pending_fetch_t;

typedef struct neko_fetch_done {
    int request_id;
    int status;
    char *status_text;
    char *url;
    char *error;
    char **header_names;
    char **header_values;
    size_t header_count;
    char *body;
    size_t body_len;
} neko_fetch_done_t;

/* ---- storage / cache / modules / history -------------------------------- */
typedef struct neko_storage_kv {
    int area;
    char *origin;
    char *key;
    char *value;
    struct neko_storage_kv *next;
} neko_storage_kv_t;

typedef struct neko_cache_entry {
    char *key;
    uint8_t *data;
    size_t len;
    struct neko_cache_entry *next;
} neko_cache_entry_t;

typedef struct neko_module_source {
    char *url;
    char *source;
    size_t len;
    struct neko_module_source *next;
} neko_module_source_t;

typedef struct neko_history_entry {
    char *url;
    int state_idx;          /* root "misc" hold of the JS state value */
} neko_history_entry_t;

typedef struct neko_console_entry {
    int level;
    char *text;
} neko_console_entry_t;

typedef struct neko_storage {
    neko_js_t *js;
    int area;
} neko_storage_t;

/* Opaque observer linked lists live in observers.c; pointers kept here. */
struct neko_mutation_observer;
struct neko_intersection_observer;
struct neko_resize_observer;

/* ------------------------------------------------------------------------- */
/* Realm                                                                      */
/* ------------------------------------------------------------------------- */
struct neko_js {
    JSRuntime *rt;
    JSContext *ctx;
    lxb_html_document_t *doc;
    lxb_html_parser_t *fragment_parser; /* lazily created */
    char *url;
    char origin[NEKO_ORIGIN_MAX];
    char *cookie;
    char *referrer;

    neko_js_host_t host;
    neko_js_config_t cfg;
    char *user_agent;
    char *language;
    char *platform;
    int scripts_enabled;
    int design_mode_on;
    int visible;
    int online;
    int viewport_w, viewport_h;
    double dpr;
    int viewport_explicit;
    int background;
    uint64_t fallback_clock_ms;
    uint64_t start_monotonic_ms;
    double time_origin_ms;

    /* QuickJS bindings */
    JSClassID class_ids[NEKO_IF_COUNT];
    int iface_of_class[512];
    JSValue protos[NEKO_IF_COUNT];   /* raw; kept alive by root "protected" */
    JSValue ctors[NEKO_IF_COUNT];    /* raw; kept alive by root "protected" */
    JSValue global;                  /* raw (global object is a GC root) */
    JSValue root;                    /* root bag object (strong; attached to global) */
    JSAtom root_atom;                /* symbol key used on globalThis */
    JSValue document_obj;            /* raw; protected and set as global.document */
    JSValue dataset_handler;
    JSValue style_handler;
    JSValue collection_handler;
    JSValue storage_handler;
    JSValue tokenlist_handler;
    JSValue map_handler;
    /* Web API singletons (owned references) */
    JSValue location_obj;
    JSValue history_obj;
    JSValue navigator_obj;
    JSValue screen_obj;
    JSValue console_obj;
    JSValue performance_obj;
    JSValue crypto_obj;
    JSValue storage_local_obj;
    JSValue storage_session_obj;
    lxb_dom_node_t *active_element;
    char *window_name;
    char *window_status;
    int internal_ready;

    /* error / console */
    char error[NEKO_ERROR_MAX];
    int has_exception;
    neko_console_entry_t console[NEKO_CONSOLE_RING];
    size_t console_head;
    size_t console_count;
    char *eval_filename;

    /* script watchdog */
    int eval_depth;
    int in_script;
    uint64_t script_start_ms;
    uint64_t next_slow_check_ms;
    int script_stop_requested;
    int script_timed_out;
    int slow_reported;
    int throttled_by_console;

    /* DOM / runtime state */
    neko_listener_t *listeners;
    int listener_count;
    int listener_cap;
    int next_listener_seq;
    int dispatch_depth;
    lxb_dom_node_t *current_script;
    lxb_dom_node_t *write_cursor;
    lxb_dom_node_t **executed_scripts;
    int executed_count;
    int executed_cap;
    lxb_dom_node_t **pending_scripts;
    int pending_script_count;
    int pending_script_pos;
    int writing_document;

    /* event loop */
    neko_timer_t *timers;
    int timer_count;
    int timer_cap;
    int next_timer_id;
    int running_timer_nesting;
    int next_raf_id;
    neko_raf_t *rafs;
    int raf_count;
    int raf_cap;
    int next_idle_id;
    neko_idle_t *idles;
    int idle_count;
    int idle_cap;
    uint64_t idle_deadline_ms;
    int in_tick;
    neko_task_t *task_head;
    neko_task_t *task_tail;
    int pending_tasks;
    int next_request_id;
    neko_pending_fetch_t *pending_fetches;
    int pending_fetch_count;
    int in_fetch_complete_copy;
    int online_events;

    /* observers */
    struct neko_mutation_observer *mutation_observers;
    struct neko_intersection_observer *intersection_observers;
    struct neko_resize_observer *resize_observers;
    int observers_flushing;
    neko_media_list_t *media_lists;
    int media_list_count;
    int media_list_cap;

    /* storage fallback */
    neko_storage_kv_t *storage_head;

    /* history */
    neko_history_entry_t *history;
    int history_count;
    int history_cap;
    int history_index;
    char *history_scroll_restoration;

    /* cache / modules */
    neko_cache_entry_t *cache_head;
    neko_module_source_t *module_sources;

    /* stats */
    neko_js_stats_t stats;
};

/* ------------------------------------------------------------------------- */
/* Root bag helpers (bindings_core.c)                                         */
/* ------------------------------------------------------------------------- */
int neko_hold(neko_js_t *js, const char *slot, JSValueConst v);
JSValue neko_held(neko_js_t *js, const char *slot, int idx);
void neko_unhold(neko_js_t *js, const char *slot, int idx);
int neko_protect(neko_js_t *js, JSValueConst v);

/* ------------------------------------------------------------------------- */
/* Wrapper / class helpers (bindings_core.c)                                  */
/* ------------------------------------------------------------------------- */
int neko_bindings_init(neko_js_t *js);
int neko_iface_ancestor(int iface, int ancestor);
neko_js_t *neko_js_from_ctx(JSContext *ctx);
JSValue neko_new_wrapper(neko_js_t *js, int iface, size_t size, void **out);
JSValue neko_new_wrapper_proto(neko_js_t *js, JSValueConst new_target, int iface,
                               size_t size, void **out);
JSValue neko_wrap_opaque_proto(neko_js_t *js, JSValueConst new_target, int iface,
                               void *opaque);
void *neko_get_opaque(neko_js_t *js, JSValueConst v, int *iface_out);
void *neko_this_iface(JSContext *ctx, JSValueConst this_val, int iface,
                      const char *what);
int neko_this_iface_opt(JSContext *ctx, JSValueConst this_val, int iface,
                        const char *what, void **out);
neko_node_wrap_t *neko_this_node(JSContext *ctx, JSValueConst this_val,
                                 const char *what);
lxb_dom_node_t *neko_this_node_ptr(JSContext *ctx, JSValueConst this_val,
                                   const char *what);
JSValue neko_wrap_node(neko_js_t *js, lxb_dom_node_t *node);
int neko_iface_for_node(lxb_dom_node_t *node);
void neko_invalidate_subtree(neko_js_t *js, lxb_dom_node_t *node);
void neko_invalidate_all_nodes(neko_js_t *js);
int neko_node_equal(JSValueConst a, JSValueConst b);
JSValue neko_make_proxy_handler(neko_js_t *js, JSCFunction *get, JSCFunction *set,
                                JSCFunction *del, JSCFunction *own_keys,
                                JSCFunction *get_own_desc, JSCFunction *has);
JSValue neko_new_proxy(neko_js_t *js, JSValueConst target, JSValueConst handler);

/* JS<->C value helpers */
int neko_arg_string(JSContext *ctx, JSValueConst v, const char **out, size_t *len);
int neko_arg_i32(JSContext *ctx, JSValueConst v, int32_t *out);
int neko_arg_u32(JSContext *ctx, JSValueConst v, uint32_t *out);
int neko_arg_double(JSContext *ctx, JSValueConst v, double *out);
int neko_arg_bool(JSContext *ctx, JSValueConst v, int *out);
int neko_arg_node(JSContext *ctx, JSValueConst v, lxb_dom_node_t **out, int allow_null);
int neko_arg_event(JSContext *ctx, JSValueConst v, neko_event_t **out);
int neko_throw(JSContext *ctx, const char *fmt, ...);
JSValue neko_dom_error(JSContext *ctx, const char *name, const char *message);
JSValue neko_make_error(neko_js_t *js, const char *name, const char *message);
char *neko_value_to_utf8(JSContext *ctx, JSValueConst v, size_t *out_len);
JSValue neko_array_from_strings(JSContext *ctx, char *const *items, size_t count);
int neko_is_nullish(JSValueConst v);
double neko_perf_now(neko_js_t *js);
uint64_t neko_now_ms(neko_js_t *js);

/* misc DOM interface dispatch (collections, token lists, maps, style) */
JSValue neko_misc_dom_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id);
JSValue neko_misc_dom_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val);
JSValue neko_misc_dom_method(JSContext *ctx, JSValueConst this_val, int method_id,
                             int argc, JSValueConst *argv);
void neko_misc_dom_attr_range(int *first, int *last);
void neko_misc_dom_method_range(int *first, int *last);
void neko_viewport_metrics(neko_js_t *js, int *w, int *h, double *dpr);
int neko_layout_metrics(neko_js_t *js, lxb_dom_node_t *node, neko_js_layout_metrics_t *out);
JSValue neko_dataset_get_proxy(neko_js_t *js, JSValueConst element_obj);
JSValue neko_query_selector_helper(neko_js_t *js, lxb_dom_node_t *root,
                                   JSValueConst selector_val, int all);
JSValue neko_node_get_text_content(JSContext *ctx, lxb_dom_node_t *node);
int neko_node_set_text_content(JSContext *ctx, lxb_dom_node_t *node, const char *s, size_t len);
JSValue neko_node_set_text_content_js(JSContext *ctx, lxb_dom_node_t *node, JSValueConst val);
JSValue neko_get_inner_html(JSContext *ctx, lxb_dom_node_t *node, const char *what);
int neko_set_inner_html(JSContext *ctx, lxb_dom_node_t *node, const char *html, size_t len);
void neko_node_detach(neko_js_t *js, lxb_dom_node_t *node);
lxb_dom_document_t *neko_this_document_node(JSContext *ctx, JSValueConst this_val, const char *what);
void neko_script_reset(neko_js_t *js);

/* attribute reflection helpers (html bindings) */
JSValue neko_reflect_get_str(JSContext *ctx, JSValueConst this_val, const char *attr, const char *what);
JSValue neko_reflect_set_str(JSContext *ctx, JSValueConst this_val, const char *attr, JSValueConst val, const char *what);
JSValue neko_reflect_get_bool(JSContext *ctx, JSValueConst this_val, const char *attr, const char *what);
JSValue neko_reflect_set_bool(JSContext *ctx, JSValueConst this_val, const char *attr, JSValueConst val, const char *what);
JSValue neko_reflect_get_long(JSContext *ctx, JSValueConst this_val, const char *attr, long def, const char *what);
JSValue neko_reflect_set_long(JSContext *ctx, JSValueConst this_val, const char *attr, JSValueConst val, const char *what);
JSValue neko_reflect_get_uint(JSContext *ctx, JSValueConst this_val, const char *attr, unsigned long def, const char *what);
JSValue neko_reflect_set_uint(JSContext *ctx, JSValueConst this_val, const char *attr, JSValueConst val, const char *what);
JSValue neko_reflect_get_double(JSContext *ctx, JSValueConst this_val, const char *attr, double def, const char *what);
JSValue neko_reflect_set_double(JSContext *ctx, JSValueConst this_val, const char *attr, JSValueConst val, const char *what);
int neko_elem_set_attr_str(JSContext *ctx, JSValueConst this_val, const char *attr,
                           const char *val, size_t len, const char *what);

/* Dispatch (implemented per NIDL group) */
JSValue neko_attr_get_events(JSContext *ctx, JSValueConst this_val, int attr_id);
JSValue neko_attr_set_events(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val);
JSValue neko_method_events(JSContext *ctx, JSValueConst this_val, int method_id, int argc, JSValueConst *argv);
JSValue neko_attr_get_dom(JSContext *ctx, JSValueConst this_val, int attr_id);
JSValue neko_attr_set_dom(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val);
JSValue neko_method_dom(JSContext *ctx, JSValueConst this_val, int method_id, int argc, JSValueConst *argv);
JSValue neko_attr_get_html(JSContext *ctx, JSValueConst this_val, int attr_id);
JSValue neko_attr_set_html(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val);
JSValue neko_method_html(JSContext *ctx, JSValueConst this_val, int method_id, int argc, JSValueConst *argv);
JSValue neko_attr_get_document(JSContext *ctx, JSValueConst this_val, int attr_id);
JSValue neko_attr_set_document(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val);
JSValue neko_method_document(JSContext *ctx, JSValueConst this_val, int method_id, int argc, JSValueConst *argv);
JSValue neko_attr_get_webapi(JSContext *ctx, JSValueConst this_val, int attr_id);
JSValue neko_attr_set_webapi(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val);
JSValue neko_method_webapi(JSContext *ctx, JSValueConst this_val, int method_id, int argc, JSValueConst *argv);

/* Constructors called by the generated-class trampoline (bindings_core.c). */
JSValue neko_construct(neko_js_t *js, JSValueConst new_target, int iface,
                       int argc, JSValueConst *argv);

/* Finalization / GC hooks for non-node, non-event wrapper types. */
int neko_finalize_other(neko_js_t *js, int iface, void *opaque);
void neko_mark_other(neko_js_t *js, int iface, void *opaque, JS_MarkFunc *mark_func);
int neko_finalize_observers(neko_js_t *js, int iface, void *opaque);
void neko_mark_observers(neko_js_t *js, int iface, void *opaque, JS_MarkFunc *mark_func);
const char *neko_iface_group_of_slot(int iface);

/* ------------------------------------------------------------------------- */
/* Errors / console / jobs (qjs_host.c)                                       */
/* ------------------------------------------------------------------------- */
void neko_set_error(neko_js_t *js, const char *fmt, ...);
int neko_capture_exception(neko_js_t *js, const char *where);
void neko_console_write(neko_js_t *js, int level, const char *text, size_t len);
void neko_console_logf(neko_js_t *js, int level, const char *fmt, ...);
JSValue neko_console_format_args(neko_js_t *js, int argc, JSValueConst *argv);
int neko_run_jobs(neko_js_t *js);
void neko_clear_error(neko_js_t *js);
void neko_exec_begin(neko_js_t *js);
void neko_exec_end(neko_js_t *js);
JSValue neko_call_js(neko_js_t *js, JSValueConst fn, JSValueConst this_val,
                     int argc, JSValueConst *argv, const char *where);
int neko_js_install_runtime_shims(neko_js_t *js);

/* ------------------------------------------------------------------------- */
/* Event loop (event_loop.c)                                                  */
/* ------------------------------------------------------------------------- */
int neko_task_post(neko_js_t *js, void (*run)(neko_js_t *, void *),
                   void (*freefn)(void *), void *opaque, const char *label);
int neko_timer_add(neko_js_t *js, uint32_t delay_ms, int is_interval,
                   JSValueConst fn, int argc, JSValueConst *argv);
void neko_timer_clear(neko_js_t *js, int id);
int neko_raf_add(neko_js_t *js, JSValueConst fn);
void neko_raf_cancel(neko_js_t *js, int id);
int neko_idle_add(neko_js_t *js, JSValueConst fn, double timeout_ms);
void neko_idle_cancel(neko_js_t *js, int id);
void neko_event_loop_reset(neko_js_t *js);
void neko_event_loop_free(neko_js_t *js);
int neko_run_due_timers(neko_js_t *js, uint64_t now_ms, int max);
int neko_timers_pending(neko_js_t *js);
int neko_raf_pending(const neko_js_t *js);
uint64_t neko_event_loop_next_due(neko_js_t *js);

/* ------------------------------------------------------------------------- */
/* Events (events_impl in dom_bindings.c)                                     */
/* ------------------------------------------------------------------------- */
neko_event_t *neko_event_alloc(JSContext *ctx, const char *type, int bubbles,
                               int cancelable, int composed);
void neko_event_free(JSContext *ctx, neko_event_t *ev);
JSValue neko_event_wrap(neko_js_t *js, neko_event_t *ev, int iface);
JSValue neko_event_new(neko_js_t *js, const char *type, int bubbles, int cancelable);
JSValue neko_event_construct(neko_js_t *js, JSValueConst new_target, int iface,
                             int argc, JSValueConst *argv);
void neko_event_init_props(neko_js_t *js, neko_event_t *ev, int argc, JSValueConst *argv);
int neko_event_listener_add(neko_js_t *js, JSValueConst target_obj,
                            lxb_dom_node_t *node, const char *type,
                            JSValueConst fn, int capture, int once, int passive,
                            int is_handler, JSValueConst signal);
void neko_event_listener_remove(neko_js_t *js, JSValueConst target_obj,
                                lxb_dom_node_t *node, const char *type,
                                JSValueConst fn, int capture, int is_handler);
JSValue neko_event_handler_get(neko_js_t *js, JSValueConst target_obj,
                               lxb_dom_node_t *node, const char *type);
void neko_event_handler_set(neko_js_t *js, JSValueConst target_obj,
                            lxb_dom_node_t *node, const char *type, JSValueConst fn);
int neko_event_dispatch(neko_js_t *js, JSValueConst target_obj, lxb_dom_node_t *node,
                        JSValueConst ev_obj, int *default_prevented);
void neko_event_listeners_clear(neko_js_t *js);
int neko_img_src_supported(const char *src, size_t len);
void neko_event_listeners_abort_signal(neko_js_t *js, JSValueConst signal_obj);
void neko_media_list_fire(neko_js_t *js, neko_media_list_t *ml, JSValueConst wrapper_obj);
void neko_event_mark(neko_js_t *js, neko_event_t *ev, JS_MarkFunc *mark_func);
void neko_event_free_wrapper(neko_js_t *js, neko_event_t *ev);

/* ------------------------------------------------------------------------- */
/* DOM implementation helpers (dom_bindings.c)                                */
/* ------------------------------------------------------------------------- */
lxb_dom_document_t *neko_js_doc_dom(neko_js_t *js);
JSValue neko_js_document_wrapper(neko_js_t *js);
JSValue neko_style_get(neko_js_t *js, lxb_dom_node_t *node, int computed);
JSValue neko_tokenlist_get(neko_js_t *js, lxb_dom_element_t *el);
JSValue neko_namednodemap_get(neko_js_t *js, lxb_dom_element_t *el);
JSValue neko_make_collection(neko_js_t *js, int iface, neko_coll_kind_t kind,
                             lxb_dom_node_t *root, const char *arg,
                             lxb_dom_node_t **snapshot, size_t count);
lxb_dom_node_t *neko_parse_fragment(neko_js_t *js, lxb_dom_node_t *context,
                                    const char *html, size_t len);
void neko_clear_children_wrappers(neko_js_t *js, lxb_dom_node_t *parent);
int neko_selector_match(lxb_dom_node_t *node, const char *selector, int *out);
int neko_select_nodes(lxb_dom_node_t *root, const char *selector,
                      lxb_dom_node_t ***out_nodes, size_t *out_count);
void neko_mutation_notify(neko_js_t *js, lxb_dom_node_t *target, int type,
                          const char *attr_name, const char *old_value);
void neko_notify_renderer(neko_js_t *js, lxb_dom_node_t *target, int kind);
int neko_is_element(lxb_dom_node_t *node);
int neko_tag_is(lxb_dom_node_t *node, const char *local);
char *neko_node_inner_html(neko_js_t *js, lxb_dom_node_t *node);
char *neko_serialize_node(neko_js_t *js, lxb_dom_node_t *node, size_t *out_len);
const char *neko_dom_local_name(lxb_dom_node_t *node, size_t *len);
char *neko_dom_attr(lxb_dom_node_t *node, const char *name, size_t *len);
int neko_dom_set_attr(neko_js_t *js, lxb_dom_node_t *node, const char *name,
                      const char *value, size_t len);
int neko_set_style_property(neko_js_t *js, lxb_dom_node_t *node, const char *prop,
                            const char *value);
char *neko_get_style_property(neko_js_t *js, lxb_dom_node_t *node, int computed,
                              const char *prop, size_t *out_len);
char *neko_get_style_css_text(neko_js_t *js, lxb_dom_node_t *node, int computed);
char *neko_css_prop_to_js(const char *prop);
char *neko_css_prop_from_js(const char *name);
int neko_history_push(neko_js_t *js, JSValueConst state, const char *url, int replace);
int neko_history_length(neko_js_t *js);
JSValue neko_history_state(neko_js_t *js);
const char *neko_history_url_at(neko_js_t *js, int index);
int neko_history_index(neko_js_t *js);
void neko_history_reset(neko_js_t *js);
int neko_history_traverse(neko_js_t *js, int delta);

/* ------------------------------------------------------------------------- */
/* Web API helpers (web_apis.c / url_encoding.c)                              */
/* ------------------------------------------------------------------------- */
int neko_window_install(neko_js_t *js);
void neko_window_rebuild_document(neko_js_t *js);
JSValue neko_location_get(neko_js_t *js);
JSValue neko_history_get(neko_js_t *js);
JSValue neko_navigator_get(neko_js_t *js);
JSValue neko_screen_get(neko_js_t *js);
JSValue neko_console_get(neko_js_t *js);
JSValue neko_performance_get(neko_js_t *js);
JSValue neko_crypto_get(neko_js_t *js);
JSValue neko_storage_get(neko_js_t *js, int area);
void neko_web_clear(neko_js_t *js);
char *neko_url_resolve(neko_js_t *js, const char *base, const char *rel);
char *neko_url_origin_of(const char *url);
char *neko_url_component_of(const char *href, int part);
int neko_url_parse_into(const char *base, const char *rel, char **out_href, char **out_origin);
void neko_update_origin(neko_js_t *js);
char *neko_b64_encode(const uint8_t *data, size_t len);
uint8_t *neko_b64_decode(const char *text, size_t len, size_t *out_len);
char *neko_percent_decode(const char *s, size_t len, size_t *out_len, int plus_as_space);
char *neko_percent_encode(const char *s, size_t len, int space_as_plus);
int neko_decode_text(const char *encoding, const uint8_t *data, size_t len,
                     int fatal, int ignore_bom, char **out, size_t *out_len,
                     char **out_encoding);
int neko_encode_utf8(const char *input, size_t len, char **out, size_t *out_len);
int neko_encoding_name_canonical(const char *label, char **out);

/* URL / encoding interface support */
JSValue neko_url_construct(neko_js_t *js, JSValueConst new_target, int iface,
                           int argc, JSValueConst *argv);
JSValue neko_url_dispatch(JSContext *ctx, JSValueConst this_val, int attr_id,
                          int is_set, JSValueConst val, int method_id,
                          int argc, JSValueConst *argv);
JSValue neko_urlparams_dispatch(JSContext *ctx, JSValueConst this_val, int attr_id,
                                int is_set, JSValueConst val, int method_id,
                                int argc, JSValueConst *argv);
JSValue neko_textcodec_dispatch(JSContext *ctx, JSValueConst this_val, int iface,
                                int attr_id, int is_set, JSValueConst val,
                                int method_id, int argc, JSValueConst *argv);
int neko_url_finalize(neko_js_t *js, int iface, void *opaque);
void neko_url_mark(neko_js_t *js, int iface, void *opaque, JS_MarkFunc *mark_func);
JSValue neko_url_search_params_get(neko_js_t *js, neko_url_t *url, JSValueConst url_obj);

/* fetch / XHR */
void neko_fetch_init(neko_js_t *js);
void neko_fetch_clear(neko_js_t *js);
void neko_fetch_free_all(neko_js_t *js);
JSValue neko_fetch_window_call(neko_js_t *js, int argc, JSValueConst *argv);
JSValue neko_fetch_construct(neko_js_t *js, JSValueConst new_target, int iface,
                             int argc, JSValueConst *argv, JSValue *out);
JSValue neko_fetch_dispatch(JSContext *ctx, JSValueConst this_val, int attr_id,
                            int is_set, JSValueConst val, int method_id,
                            int argc, JSValueConst *argv);
int neko_fetch_finalize(neko_js_t *js, int iface, void *opaque);
void neko_fetch_mark(neko_js_t *js, int iface, void *opaque, JS_MarkFunc *mark_func);
neko_headers_t *neko_headers_of(neko_js_t *js, JSValueConst v, int iface);
int neko_headers_add(neko_headers_t *h, const char *name, const char *value);
void neko_headers_free(neko_headers_t *h);
const char *neko_headers_get(const neko_headers_t *h, const char *name);
char *neko_headers_serialize(const neko_headers_t *h);
void neko_pending_fetch_remove(neko_js_t *js, int request_id);
int neko_xhr_abort(neko_js_t *js, neko_xhr_t *xhr);
void neko_fetch_abort_signal(neko_js_t *js, void *signal);
void neko_urlparams_sync_to_url(neko_urlparams_t *pp);
void neko_url_sync_from_urlparams(neko_js_t *js, neko_url_t *url);

/* observers */
void neko_observers_init(neko_js_t *js);
void neko_observers_clear(neko_js_t *js);
void neko_observers_mutation(neko_js_t *js, lxb_dom_node_t *target, int type,
                             const char *attr_name, const char *old_value);
void neko_observers_flush_mutations(neko_js_t *js);
int neko_observers_frame(neko_js_t *js, uint64_t now_ms);
int neko_observers_pending(neko_js_t *js);
int neko_observers_has_intersection_or_resize(neko_js_t *js);
JSValue neko_observers_construct(neko_js_t *js, JSValueConst new_target, int iface,
                                 int argc, JSValueConst *argv);
JSValue neko_observers_dispatch(JSContext *ctx, JSValueConst this_val, int attr_id,
                                int is_set, JSValueConst val, int method_id,
                                int argc, JSValueConst *argv);

/* bytecode */
int neko_bytecode_compile(neko_js_t *js, const char *code, size_t len,
                          const char *filename, int is_module,
                          uint8_t **out, size_t *out_len);
int neko_bytecode_run(neko_js_t *js, const uint8_t *data, size_t len,
                      const char *filename, int is_module);
int neko_cache_get(neko_js_t *js, const char *key, uint8_t **data, size_t *len);
void neko_cache_put(neko_js_t *js, const char *key, const uint8_t *data, size_t len);
void neko_cache_clear(neko_js_t *js);
void neko_hash_hex(const uint8_t *data, size_t len, char *out, size_t out_cap);

/* modules */
void neko_module_init(neko_js_t *js);
void neko_module_free(neko_js_t *js);
int neko_module_register_source(neko_js_t *js, const char *url,
                                const char *source, size_t len);
char *neko_module_fetch_source(neko_js_t *js, const char *url, size_t *len);
int neko_module_eval_entry(neko_js_t *js, const char *source, size_t len,
                           const char *url);
int neko_module_load_entry(neko_js_t *js, const char *url);
int neko_eval_source(neko_js_t *js, const char *code, size_t len,
                     const char *filename, int is_module, int compile_only,
                     JSValue *out);

/* script loader */
int neko_script_run_all(neko_js_t *js);
int neko_script_run_element(neko_js_t *js, lxb_dom_node_t *script);
void neko_document_write_text(neko_js_t *js, const char *text, size_t len);

/* Util */
static NEKO_INLINE void *neko_realloc(void *p, size_t n)
{
    return realloc(p, n);
}
static NEKO_INLINE char *neko_strdup(const char *s)
{
    size_t n;
    char *r;
    if (!s) s = "";
    n = strlen(s) + 1;
    r = (char *)malloc(n);
    if (r) memcpy(r, s, n);
    return r;
}
static NEKO_INLINE char *neko_strndup(const char *s, size_t n)
{
    char *r = (char *)malloc(n + 1);
    if (r) { memcpy(r, s, n); r[n] = 0; }
    return r;
}
static NEKO_INLINE int neko_lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}
static NEKO_INLINE int neko_strcasecmp(const char *a, const char *b)
{
    while (*a && *b) {
        int d = neko_lower((unsigned char)*a) - neko_lower((unsigned char)*b);
        if (d) return d;
        a++; b++;
    }
    return neko_lower((unsigned char)*a) - neko_lower((unsigned char)*b);
}
static NEKO_INLINE int neko_strncasecmp(const char *a, const char *b, size_t n)
{
    while (n && *a && *b) {
        int d = neko_lower((unsigned char)*a) - neko_lower((unsigned char)*b);
        if (d) return d;
        a++; b++; n--;
    }
    if (n == 0) return 0;
    return neko_lower((unsigned char)*a) - neko_lower((unsigned char)*b);
}

#endif /* NEKO_JS_INTERNAL_H */
