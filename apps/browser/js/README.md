# Neko Browse v3 — JavaScript platform (QuickJS-NG + Lexbor NIDL bindings)

This directory implements the browser's JavaScript engine host integration and
Web IDL bindings for **Pixel Neko OS**. It is built into `browser.pxe` by
`apps/browser/Makefile` (`JS_C`) and drives page scripts for each renderer tab.

Design constraints: C11 only, no POSIX APIs in the JS layer (picolibc/pxe
compatible), Lexbor 2.7.0 for HTML/DOM/selectors/URL/encoding, QuickJS-NG
0.18.0 for JS. `JSValue` is a struct: always use `JS_IsUndefined`,
`JS_IsException`, `JS_IsObject`; never compare to `JS_UNDEFINED`/`JS_NULL`.

## Files

| File | Purpose |
| --- | --- |
| `neko_js.h` | Public host API (create/destroy, eval, scripts, timers, fetch, events, host callbacks). |
| `neko_js_internal.h` | Internal runtime state, IDL descriptor glue, helper prototypes. |
| `qjs_host.c` | Runtime/context lifecycle, console/error capture, watchdog, bytecode cache host, runtime shim bootstrap (miniz inflate of embedded deflated shims), eval. |
| `event_loop.c` | Task queue, timers (nesting/background clamps), rAF, idle callbacks, `neko_js_tick` / `neko_js_begin_frame`. |
| `module_loader.c` | ES module normalizer/loader (relative URL resolution, host fetch/cache, registered sources), `import.meta.url`. |
| `bytecode_cache.c` | `JS_WriteObject`/`JS_ReadObject` compile cache keyed by `njs1:<url>#<etag-or-hash>`, host cache callbacks. |
| `events.c` | Event/EventTarget, listener registration (capture/target/bubble, once, passive, AbortSignal, `handleEvent`), Event subclasses, dispatch. |
| `bindings_core.c` | NIDL class/prototype/constructor registration, node wrapper cache/identity, argument helpers, DOMException, construction routing, GC finalizer/mark dispatch. |
| `bindings/neko_bindings_generated.{c,h}` | Generated descriptors from `idl/*.nidl` — do not edit. |
| `dom_core.c` | Lexbor HTML parse/serialize helpers, attributes/mutations, selectors, style/dataset/classList/token list/NamedNodeMap proxies, collections. |
| `dom_bindings.c` | Node/CharacterData/Text/DocumentFragment/Element/Attr/ShadowRoot/DocumentType bindings, `innerHTML`/`outerHTML`, geometry, clone/import/adopt. |
| `html_bindings.c` | HTMLElement and HTML* classes (form/input/select/option/textareas, anchors, images, canvas/media stubs, event handler attributes). |
| `document_bindings.c` | Document attributes/methods (title, cookie, URL, location wiring, createElement/NS, querySelector, import/adopt, write, readyState). |
| `url_encoding.c` | `URL`, `URLSearchParams` (Lexbor URL/encoding; GBK etc. via Lexbor), `TextEncoder`/`TextDecoder`, base64 helpers. |
| `web_apis.c` | Window accessors/functions, Location, History, Navigator, Screen, Storage, Console, Performance, Crypto, matchMedia. |
| `fetch_xhr.c` | `fetch`, Headers, Request, Response, AbortController/Signal, XMLHttpRequest (async + sync fallback). |
| `observers.c` | MutationObserver/IntersectionObserver/ResizeObserver. |
| `script_loader.c` | Classic/external/module script execution from Lexbor DOM, executed registry, `document.write`. |
| `idl/*.nidl` | IDL source for the 80 interfaces (456 attrs, 247 methods across events/dom/html/document/webapi groups). |
| `runtime/base.js`, `runtime/intl.js` | Small runtime shims (iterators, structuredClone, mini Intl). |
| `runtime/manifest.txt` | Shim table: `<name> <path relative to this dir>`. |
| `runtime/neko_runtime_source.c` | Generated deflated UTF-8 shim table (used by PXE build). |
| `runtime/neko_runtime_bytecode.{c,h}` | Optional generated QuickJS bytecode table (not used by default; keep header for the shared struct). |
| `tools/precompile_runtime.py` | Regenerates `neko_runtime_source.c`; `--bytecode` optionally produces the bytecode table. |
| `tools/precompile_js.c` | QuickJS helper used only by `--bytecode`. |

The vendored fake-indexeddb bundle is supplied by assets-dev at
`apps/browser/third_party/fake-indexeddb/dist/neko-fake-indexeddb.js` and is
listed in `runtime/manifest.txt` (skipped automatically when absent).

## Regenerating bindings and runtime shims

```sh
# After editing idl/*.nidl:
python3 scripts/gen_bindings.py

# Regenerate the deflated runtime shim source (no absolute paths, deterministic):
python3 apps/browser/js/tools/precompile_runtime.py
# Optional QuickJS bytecode table (only if a host bytecode cache is wanted):
python3 apps/browser/js/tools/precompile_runtime.py --bytecode
```

`precompile_runtime.py` reads `runtime/manifest.txt`, deflates each shim with
zlib level 9 and emits `runtime/neko_runtime_source.c` with the
`neko_runtime_script_t` fields `source_deflate/source_deflate_len/source_len`.
`qjs_host.c` inflates the shim at runtime with `mz_uncompress` from miniz; the
PXE build must link `third_party/miniz/miniz.c` (already in the Makefile).
JS bytecode is tied to the QuickJS version/flags; source embedding is preferred.

## Host tests (no QEMU)

Requirements: Git Bash/MSYS2 (or any POSIX shell), GCC with C11, `ar`,
`python3` (stdlib only, zlib), GNU make for the PXE build.

```sh
bash tests/browser/js/run_all.sh --clean
```

This regenerates the shim table, compiles QuickJS + all Lexbor C sources + the
JS platform (`tests/browser/js/build_libs.sh`), then builds and runs:

- `test_smoke` — realm creation and quick DOM/URL/event checks (`test_smoke.c`);
- `test_quickjs` — modern JS, modules/`import.meta`/dynamic import, bytecode
  round-trip + `eval_cached` hit/miss, memory limit, slow-script watchdog,
  realm isolation (`test_quickjs.c`);
- `test_dom` — DOM/HTML/Document bindings, selectors, attributes, classList,
  dataset, style, geometry via host layout, events, history, storage, URL,
  encoding, crypto, observers, script loader (`test_dom.c`);
- `test_event_loop` — timers/interval/nesting/background clamps, microtasks,
  rAF/idle, async/sync fetch, XHR, AbortController, Headers/Request/Response,
  postMessage, visibilitychange (`test_event_loop.c`).
- `test_string_dom` — rope/slice/atom string lifetimes (large slices at deep
  offsets, slices as property keys/symbol descriptions/regexp patterns) and
  DOM child-detach semantics for `textContent`/`innerHTML`/
  `DocumentFragment.replaceChildren`/`Node.normalize` (`test_string_dom.c`).

Run a single test with `bash tests/browser/js/run_all.sh test_dom`. Build
outputs go to `tests/browser/js/.build/` (safe to delete). Host test link line
includes `third_party/miniz/miniz.c` through `build_libs.sh`.

## PXE build integration

`apps/browser/Makefile` already includes the platform files:

```
JS_C := js/qjs_host.c js/event_loop.c js/module_loader.c js/bytecode_cache.c \
        js/events.c js/dom_core.c js/dom_bindings.c js/html_bindings.c \
        js/document_bindings.c js/url_encoding.c js/web_apis.c js/fetch_xhr.c \
        js/observers.c js/script_loader.c js/bindings_core.c \
        js/bindings/neko_bindings_generated.c js/runtime/neko_runtime_source.c
QUICKJS_C := third_party/quickjs/quickjs.c third_party/quickjs/libregexp.c \
             third_party/quickjs/libunicode.c third_party/quickjs/dtoa.c
```

Required flags (from the Makefile): `-DLXB_STATIC`, `-Ijs -Ijs/bindings
-Ithird_party/quickjs -Ithird_party/lexbor/source` for `js/%.o`, and the
miniz include path for `qjs_host.c` (`-Ithird_party/miniz`). QuickJS objects
need the same `-Ijs -Ithird_party/quickjs -Ithird_party/lexbor/source`; warnings
for third-party sources are suppressed. `miniz.c` must be linked (it already
is via `MINIZ_SRCS`). No libc++ or POSIX APIs are required by the JS layer.

## Host adapter contract (renderer/tab_thread)

`renderer/tab_thread.c` already contains the reference adapter. Minimal flow
per tab (run on the tab thread with a 1 MiB stack):

1. Load the top-level document in Lexbor (`lxb_html_document_t *hd`), set its
   URL, and create one realm: `neko_js_create(hd, url, &host, &jcfg)`.
   `neko_js_host_t.user` is your tab; `neko_js_config_t` carries memory limit,
   user agent, language, platform, `slow_script_ms`, script enable flag.
2. Post/preload scripts if desired (`neko_js_execute_script_element`,
   `neko_js_register_module_source`), then `neko_js_run_document_scripts(js)`
   to execute inline, external (`src`) and `type=module` scripts in document
   order. It returns the number executed, or `< 0` (use `neko_js_last_error`).
3. In the tab loop call `neko_js_tick(js, now_ms)` every iteration and
   `neko_js_begin_frame(js, now_ms)` when rendering a frame;
   `neko_js_has_pending_work(js)` reports timers/rAF/fetches. `tick` now drains
   queued microtasks/MutationObserver records and notifications (`dom_mutated`
   host callback) so the renderer can re-layout.
4. Dispatch input events with `neko_js_dispatch_event(js, lxb_dom_node,
   "click"/"mousedown"/..., bubbles, cancelable)` and window events
   (`load`, `resize`, ...) with `neko_js_dispatch_window_event(js, type)`.
5. Network: either implement asynchronous `fetch_start(const
   neko_js_http_request_t*)` and later call `neko_js_fetch_complete(js, &res)`
   / `neko_js_fetch_fail(js, id, msg)` (responses carry method/body/headers,
   credentials mode); or leave `fetch_start == NULL` and provide `fetch_sync`
   (tab_thread currently does the latter; POST/body/headers route through
   `platform.http_request` → `bnet_fetch`). `res.body` may be NULL when
   `body_len == 0` (HEAD/204): the tab bridge now treats that as a successful
   empty response.
6. Cookies: before scripts, call `neko_js_set_cookie(js, cookie_header)` from
   the jar (`cookie_get`). `document.cookie` writes update the realm's combined
   cookie string. `tab_thread.c` polls `neko_js_get_cookie()` and **diffs
   individual pairs**: it calls `platform.cookie_set` once per changed
   `name=value` and sends `name=; Max-Age=0` for deleted pairs (the platform's
   `bnet_cookie_js_set` only parses one Set-Cookie line).
7. Dialogs/storage/random: `alert`/`confirm`/`prompt`, `storage_get/set/keys`
   (localStorage area 0, sessionStorage area 1), `random_bytes` are optional;
   when NULL the runtime uses console/in-memory/deterministic fallbacks.
8. Destroy with `neko_js_destroy(js)` before freeing the Lexbor document.

Host callback semantics (see `neko_js.h`):

- `now_ms`/`time_origin_ms` — monotonic milliseconds used by timers, performance
  and the watchdog; `layout_metrics` fills `neko_js_layout_metrics_t` in CSS px;
  `viewport` returns inner size/DPR; `computed_style` returns a property or -1;
  `scroll` and `focus` forward to the renderer; `element_from_point` hit-tests.
- `dom_mutated` fires after script DOM mutations; call renderer dom-dirty there.
- `fetch_sync` fills `neko_js_http_response_t` and owns `free_handle` (freed
  via `fetch_free`). `fetch_start` is asynchronous; completions must happen on
  the tab thread through the `neko_js_fetch_complete/fail` entry points.
- `storage_get` writes at most `cap-1` bytes and returns the full length (or
  -1); `storage_set` with `value == NULL` removes the key; `storage_keys`
  enumerates keys via callback. `cookie_get` returns a malloc'ed Cookie header;
  `cookie_set` takes one Set-Cookie line. `random_bytes` should use kernel
  entropy (`getrandom`); `script_interrupt(0=wait, nonzero=stop)` is called at
  most once per `slow_script_ms` while a script is slow.
- Known limitations: `neko_resource_response` carries no arbitrary response
  headers, so JS `Response.headers` currently contains `content-type` only;
  `Attribute` nodes passed to `setAttributeNode` are copied into the element
  (the original wrapper's `ownerElement` stays null); the `body onload`
  content attribute is not auto-dispatched as a window load handler; the
  platform's `confirm/prompt` hooks are optional (defaults: false/default text).
