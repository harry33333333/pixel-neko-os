/* ==========================================================================
 * Neko Browse v2 - lightweight JavaScript runtime
 * ==========================================================================
 *
 * This is a compact, clearly-marked JavaScript subset interpreter (NOT a full
 * ECMAScript engine; QuickJS-NG is not required).  It supports the scripting
 * patterns used by classic/lightweight web pages:
 *
 *   - var/let/const, functions (declarations + expressions), if/else, for,
 *     while, do/while, return, break, continue, blocks
 *   - literals: numbers, strings, booleans, null, undefined, arrays, objects
 *   - operators: + - * / % ++ -- += -= *= /= comparisons == != === !==
 *     < <= > >=, ! && ||, typeof, ternary, member access, calls, new
 *   - built-ins: String/Number/Boolean conversions, parseInt/parseFloat,
 *     Math, JSON.parse/stringify, Array/String methods commonly used
 *   - DOM bindings: document.getElementById/querySelector/querySelectorAll/
 *     createElement/createTextNode, element.innerHTML/textContent/value/
 *     checked/style/classList/getAttribute/setAttribute/removeAttribute/
 *     addEventListener/onclick/onsubmit/oninput/onchange..., window event
 *     handlers, location, localStorage, console, alert, setTimeout/setInterval,
 *     fetch (thenable response), XMLHttpRequest (synchronous)
 *
 * Safety limits: each bjs_eval() call is capped at BJS_TIME_LIMIT_MS (200 ms,
 * measured with host->now_ms when provided, otherwise via a step budget) and
 * all JS heap allocations are accounted against BJS_MEM_LIMIT_BYTES (64 MiB).
 * There is no garbage collector: memory is released when the runtime is
 * destroyed, so keep long-lived runtimes bounded.
 *
 * Host integration: fill bjs_host_t callbacks; fetch()/XHR/external scripts
 * go through host->fetch (synchronous; return malloc'ed body), navigation via
 * host->navigate, localStorage persistence via storage_get/storage_set.
 * DOM mutations are flagged via bjs_dom_dirty(); the browser should call
 * bengine_layout() before the next render when dirty (and after every tick).
 */
#ifndef BROWSER_JS_H
#define BROWSER_JS_H

#include <stddef.h>
#include <stdint.h>
#include "browser_engine.h"

#define BJS_TIME_LIMIT_MS 200u
#define BJS_MEM_LIMIT_BYTES (64u * 1024u * 1024u)

typedef struct bjs_runtime bjs_runtime_t;

typedef struct bjs_host {
    void* user;
    /* Synchronous HTTP(S) request used by fetch()/XMLHttpRequest and external
     * scripts.  Return 0 on success: *out_body must be a malloc()'ed buffer
     * (the JS runtime frees it) and *out_status the HTTP status.  On failure
     * return non-zero.  May be NULL (network features disabled). */
    int (*fetch)(void* user, const char* method, const char* url, const char* body,
                 size_t body_len, char** out_body, size_t* out_len, int* out_status);
    /* Navigation requested by scripts (location.href = ..., location.assign). */
    void (*navigate)(void* user, const char* url);
    /* alert()/confirm-like messages. */
    void (*alert)(void* user, const char* message);
    /* console.log/info/warn/error and uncaught errors (optional). */
    void (*log)(void* user, const char* text);
    /* localStorage persistence (optional).  origin is "scheme://host[:port]".
     * storage_set with an empty value removes the key. */
    int  (*storage_get)(void* user, const char* origin, const char* key, char* out, size_t cap);
    void (*storage_set)(void* user, const char* origin, const char* key, const char* value);
    /* Monotonic milliseconds for the execution time limit and timers (optional). */
    uint32_t (*now_ms)(void* user);
} bjs_host_t;

/* Create a runtime bound to doc (may be NULL; set later) and its URL.
 * host may be NULL. */
bjs_runtime_t* bjs_create(bengine_doc_t* doc, const char* page_url, const bjs_host_t* host);
void bjs_destroy(bjs_runtime_t* js);

/* Bind a new document (new page) to an existing runtime.  Clears timers,
 * event listeners and element wrapper caches; keeps localStorage contents
 * and the JavaScript heap (no GC). */
void bjs_set_document(bjs_runtime_t* js, bengine_doc_t* doc, const char* page_url);

/* Evaluate a script.  Returns 0 on success, -1 on syntax/runtime error;
 * bjs_last_error() returns a NUL-terminated description. */
int bjs_eval(bjs_runtime_t* js, const char* code, const char* filename);
const char* bjs_last_error(bjs_runtime_t* js);

/* Execute all <script> elements of the current document in document order
 * (inline scripts; external scripts with src are fetched via host->fetch).
 * Fires window.onload / <body onload> afterwards.  Returns the number of
 * scripts executed (>=0), or -1 if a script threw. */
int bjs_run_document_scripts(bjs_runtime_t* js);

/* Drive setTimeout/setInterval callbacks.  now_ms is the current monotonic
 * time in milliseconds (pass 0 to use host->now_ms when available).  Returns
 * nothing; check bjs_last_error() for exceptions. */
void bjs_tick(bjs_runtime_t* js, uint32_t now_ms);
/* Earliest active timer's absolute due time, or 0 when none are pending. */
uint32_t bjs_next_timer_ms(bjs_runtime_t* js);
int bjs_has_pending_timers(const bjs_runtime_t* js);

/* Dispatch a bubbling DOM event (type: "click", "submit", "input", "change",
 * "keydown", "load", ...).  Calls element property handlers (onclick, ...)
 * and listeners registered through addEventListener, bubbling up through
 * ancestors to document and window.  Returns 1 when defaultPrevented (e.g.
 * a handler returned false or called preventDefault()), otherwise 0. */
int bjs_dispatch_event(bjs_runtime_t* js, bnode_t* target, const char* type);

/* Set a global variable to a string (useful for e.g. fetched script text). */
void bjs_set_global(bjs_runtime_t* js, const char* name, const char* string_value);

/* DOM mutation tracking (set when JS changes the document). */
int  bjs_dom_dirty(const bjs_runtime_t* js);
void bjs_clear_dom_dirty(bjs_runtime_t* js);

/* Full engine-compatible test helper not needed: fetch() is optional. */

#endif /* BROWSER_JS_H */
