# Neko Browse v3

Neko Browse v3 is the browser shell and UI for Pixel Neko OS 26A410a. Its
rendering, JavaScript and networking engines are mature third-party components
(Lexbor, litehtml, QuickJS-NG, libcurl/nghttp2, Mbed TLS, RFC 6265bis
CookieJar, ...) with an original browser UI built around one renderer thread
per tab. The former self-written v2 engine was removed when v3 shipped.

## Directory layout

| Path | Purpose |
| :--- | :--- |
| `shell/browser_v3.c` | v3 PXE entry: window/event loop, PXE canvas, UI platform hooks, renderer adapter, downloads, cookie/cache/storage integration, curl backend registration. |
| `shell/renderer_platform.c/.h` | `neko_tab_platform` bridge for renderer threads: synchronous HTTP(S)/file resource loading via `bnet_fetch`, per-tab `out_q`/`allow_insecure`, `BMSG_NET` + document error/cert messages, fonts file reads. |
| `ui/browser_shell.h` | Public shell model + adapter contract (`bshell_t`, tabs, `bshell_platform_t`, `bshell_backend_ops_t`, `bshell_tab_config_t`). |
| `ui/shell_ipc.h` | Renderer <-> UI IPC (`binput_t`, `bmsg_t`, `bframe_t`) and queue API. |
| `ui/shell_queue.c` | Bounded thread-safe SPSC ring buffers (short atomic spinlock). |
| `ui/browser_shell.c` | Shell core: tab lifecycle, navigation, renderer message pump, persistence, native-page control layout, menus, memory pressure. |
| `ui/shell_input.c` | Keyboard, mouse, text editing, omnibox, find bar, native-page hit testing, actions. |
| `ui/shell_render.c` | Full chrome/native-page renderer written only against `bshell_canvas_t`. |
| `ui/shell_internal.h` | Shared geometry, layout constants and control IDs. |
| `ui/shell_canvas.h` | Drawing abstraction (fill/rect/text/blit). |
| `ui/bsettings.h/.c` | Persistent settings + getter API for renderer/net/JS. |
| `ui/urlbar.h/.c` | URL detection, search fallback (Baidu/Bing), UTF-8 cursor helpers, history/bookmark autocomplete. |
| `ui/shell_store.h/.c` | Bookmark/history lists; v2-compatible `bookmarks.ini`/`history.ini` persistence (also accepts `url<TAB>title`). |
| `ui/shell_queue.c` | IPC queues. |
| `ui/test_ui.c` | Host-side unit tests for the whole shell (no OS dependencies). |
| `renderer/` | Lexbor DOM + litehtml layout/paint mirror, font/image/SVG/WOFF2 services, per-tab renderer thread and JS bridge. |
| `net/` | HTTP/2 + TLS libcurl transport, CookieJar, HTTP cache, CORS/HSTS/referrer policy, localStorage, downloads. |
| `js/` | QuickJS-NG 0.18 realm, NIDL-generated DOM/Web IDL bindings, fetch/XHR, observers, modules, event loop, runtime shims. |
| `third_party/` | Vendored libraries with licenses recorded in `docs/THIRD_PARTY_LICENSES.md` and `system/licenses/`. |

## Threading model

* The UI thread owns `bshell_t` exclusively. It handles input, the omnibox,
  find, menus, native pages and compositing. It never runs page scripts.
* Each tab has one renderer thread (`renderer/tab_thread.c`). Tabs exchange
  data through two fixed-capacity rings embedded in the tab:
  * `in_q`  : UI -> renderer (`binput_t`)
  * `out_q` : renderer -> UI (`bmsg_t`)
  Queue addresses are stable for the tab lifetime: tabs live in fixed slots
  and a separate `order[]` array defines visual order. Closing a tab destroys
  its backend handle before the slot and its queues are reused.
* The queue API is single-producer/single-consumer. `bq_push()` never blocks;
  it returns `-1` when full (the producer drops or retries; e.g. a renderer
  drops a stale frame). The UI drains every tab's `out_q` with
  `bshell_pump()`.
* Renderer frames are immutable `bframe_t` objects with XRGB8888 pixels (same
  0x00RRGGBB layout as the PXE RGB32 canvas). The renderer hands ownership to
  the UI through `BMSG_FRAME`; the UI calls `frame->release()` when replacing,
  discarding or closing. Scroll info travels in the message:
  `a = scroll_y, b = content_height, c = scroll_x, d = content_width`.
* Heap payloads (`bmsg_t.data`, `binput_t.data`) are owned by the receiver and
  freed with `free()`. Inline `text` fields are bounded UTF-8 strings.

### UI -> renderer input (`binput_t.type`)

`BIN_MOUSE_MOVE/DOWN/UP` (page-local CSS px, button mask 1 left / 2 right /
4 middle matching PXE), `BIN_MOUSE_WHEEL` (`a = delta_y`, positive = up, `b =
delta_x`), `BIN_KEY_DOWN/UP` (`key` uses the PXE `PXE_KEY_*` numbers which are
mirrored as `BKEY_*`, printable text in `text`, modifiers 1 ctrl / 2 shift /
4 alt), `BIN_FOCUS_IN/OUT`, `BIN_RESIZE` (viewport size + origin for IME),
`BIN_SCROLL` (absolute scroll from the scrollbar), `BIN_FIND` (`text` query,
`a` 0 update / 1 next / 2 prev), `BIN_ZOOM` (`a` percent), `BIN_SETTINGS`
(flags js/images/block-3p-cookies, heap MiB, default zoom, UA string),
`BIN_COPY`, `BIN_SELECT_ALL`, `BIN_PASTE`, `BIN_CONTEXT_MENU`, `BIN_INSPECT`,
`BIN_CERT_PROCEED`, `BIN_STOP`.

The PXE ABI currently delivers key-down events only (`PXE_EV_KEY_UP` does not
exist), so on PXE the renderer never receives `BIN_KEY_UP`; host tests still
exercise it.

### Renderer -> UI messages (`bmsg_t.type`)

| Type | Meaning (fields) |
| :--- | :--- |
| `BMSG_TITLE` | `text` document title (also updates matching history entry). |
| `BMSG_URL` | `text` committed URL; `a=1` push history (link click etc.), `a=0` replace (redirects / pushState). The shell owns the back/forward stack. |
| `BMSG_LOADING` | `a=1` started, `0` finished. |
| `BMSG_PROGRESS` | `a` permille 0..1000 (`-1` unknown). |
| `BMSG_CURSOR` | `a` = `BCURSOR_*`. |
| `BMSG_FRAME` | `ptr = bframe_t*`; scroll/content fields as above. |
| `BMSG_NAV_STATE` | renderer-side back/forward capability (informational; shell keeps its own stack). |
| `BMSG_ERROR` | `a = BNAV_ERR_*`, `b = net rc`, `text` URL, `text2` detail. |
| `BMSG_CERT_WARNING` | `a` can-continue, `text` URL, `text2` detail. |
| `BMSG_CERT_INFO` | `text` subject, `text2` issuer, `a` bit0 valid, `b` days remaining. |
| `BMSG_CRASHED` | renderer thread died; only this tab shows the crash page. |
| `BMSG_FIND_RESULT` | `a` total, `b` current (1-based), `c` active. |
| `BMSG_CLIPBOARD` | text (or `data`) to put on the clipboard after `BIN_COPY`. |
| `BMSG_CONTEXT` | `a = BCTX_*` flags, `text` link URL, `text2` image URL, `data` selection. |
| `BMSG_CONSOLE` | `a` level (0 log, 1 info, 2 warn, 3 error, 4 debug), `b` line, `text` message. |
| `BMSG_NET` | `a` status, `b` duration ms, `c` `BNETLOG_*` flags, `d` resource type (`BIPC_RT_*`, values match `NEKO_RES_*`/`BNET_RT_*`), `u` bytes, `text` URL, `text2` error. |
| `BMSG_STATUS` | `a=1` hover URL (`text`, `""` clears), `a=0` status banner. |
| `BMSG_INSPECT` | `text` element path, `text2` snippet (shown in `neko://console`). |
| `BMSG_MEMORY` | `u` estimated renderer bytes for the tab. |
| `BMSG_OPEN_URL` | `text` URL; `a` bit0 foreground new tab, bit1 background tab. |

### Backend adapter (`bshell_backend_ops_t`)

All callbacks run on the UI thread. `tab_create()` receives a
`bshell_tab_config_t` snapshot (tab id, URL, viewport size/origin, zoom, JS /
images / third-party-cookie / JS-heap settings, UA, `allow_insecure`, queue
pointers) and returns an opaque handle. `tab_navigate/reload/stop/discard/
view_source` are commands into the renderer thread. `tab_destroy()` must wait
for the thread to exit (and tolerate an already-dead thread after a crash).
`tab_discard()` releases page/JS memory but keeps the handle valid; a later
`tab_navigate()` reloads the saved URL.

The PXE entry maps these onto `renderer/tab_thread.h`:

```c
void  neko_tab_thread_set_platform(const neko_tab_platform *platform);
void *neko_tab_thread_create(const bshell_tab_config_t *cfg); /* starts thread, begins cfg->url */
void  neko_tab_thread_destroy(void *handle);  /* joins thread; tolerates a crashed thread */
void  neko_tab_thread_navigate(void *handle, const char *url);
void  neko_tab_thread_reload(void *handle, int bypass_cache);
void  neko_tab_thread_stop(void *handle);
void  neko_tab_thread_discard(void *handle);  /* frees page/JS memory, handle stays valid */
void  neko_tab_thread_view_source(void *handle, const char *url);
void  neko_tab_thread_shutdown(void *backend);
```

`neko_tab_thread_set_platform` is called once by
`browser_renderer_platform_init()` (which `browser_v3.c` runs after
registering the curl transport and before `bshell_init()`). The platform
bridge keeps a small tab registry (registered before `tab_thread_create`,
unregistered after `tab_thread_destroy`) with each tab's `out_q` and
`allow_insecure` flag. `load_resource` is invoked synchronously on the tab
thread for the main document and subresources and:

* uses the v3 `bnet_fetch` (`allow_insecure` per tab, resource type/navigation/
  initiator metadata, cookies, HTTP cache);
* pushes a `BMSG_NET` record for every fetch (status, duration, TLS/cache/
  redirect/error/cookie-sent flags, resource type, bytes, URL, error) so
  `neko://net-internals` works without extra tab-thread hooks;
* when a **document** fetch fails, pushes a specific `BMSG_ERROR` (DNS/
  timeout/TLS/connect/HTTP/other) or `BMSG_CERT_WARNING` (`a=1`) *before*
  returning failure, so the shell shows the right error/certificate page
  instead of tab_thread's generic `BNAV_ERR_OTHER` (the generic follow-up is
  ignored because the shell is already on the error page);
* accepts `file:` URLs and treats a successful fetch with `cert_warning` as an
  insecure cert info record (`BMSG_CERT_INFO`, `a=0`).

`bshell_backend_ops_t` also has an optional `tab_cert_proceed(backend, handle)`
callback. Because tab_thread currently ignores `BIN_CERT_PROCEED`, the PXE
adapter implements it by setting the tab's `allow_insecure` flag and calling
`neko_tab_thread_reload(handle, 1)`; the shell still queues `BIN_CERT_PROCEED`
as well for future tab_thread support. `ad_tab_navigate()` resets
`allow_insecure` for new navigations. Reading local files (fonts.ini / fonts)
and tab-thread sleep/clock/log services are provided by the same bridge.

The optional JS platform hooks from `neko_tab_platform` are implemented too:

* `http_request` drives `fetch()`/`XMLHttpRequest` through `bnet_fetch`:
  methods GET/HEAD/POST/OPTIONS/PUT/DELETE/PATCH, script headers (network-
  managed headers such as Cookie/Host/Origin/Referer/User-Agent are filtered
  out), credentials mode (`omit`/`same-origin`/`include`) and CORS (preflight
  via `bnet_cors_preflight_fetch` for non-simple cross-origin requests, actual
  response check via `bnet_fetch` CORS mode). The tab's current document URL is
  tracked in the registry as the request initiator. Every fetch/XHR fetch also
  produces a `BMSG_NET` record (`NEKO_RES_XHR`).
* `storage_get/set/keys` use the net layer: `localStorage` via the global
  `bnet_local_storage_*` store, `sessionStorage` via one
  `bnet_session_storage_t` per tab (created lazily, freed when the tab handle
  is destroyed).
* `random_bytes` uses `pxe_getrandom`; `cookie_get/cookie_set` use
  `bnet_cookie_js_get_alloc` / `bnet_cookie_js_set` on the global RFC 6265bis
  jar, so `document.cookie` shares cookies with HTTP requests.
* `alert` is non-blocking: it flashes a status-bar message and adds a console
  entry. `confirm`/`prompt` are left NULL so the tab thread's safe fallbacks
  apply (confirm -> false, prompt -> default text); there are no modal JS
  dialogs in this phase.

`tab_thread.c` owns the per-tab renderer/JS event loop: it pops the `in_q`
ring, dispatches to `neko_renderer_*`, and pushes `BMSG_*` on `out_q` (using
`cfg->tab_id`), including title/URL/loading/progress/cursor/frame/console/
status/hover/find/clipboard/context/inspect/open-url messages. The UA string
is shared by both sides: `bsettings_user_agent()` matches
`bnet_user_agent_for_mode()` (Chrome/140.0.0.0 + NekoBrowse/3.0, or pure
NekoBrowse/3.0) and the entry calls `bnet_set_user_agent_mode()` when the
setting changes.

The renderer/navigation flow:

1. `bshell_navigate()` resolves omnibox input (URL, scheme guess, or search
   engine query) and calls `bshell_navigate_url()`.
2. Native `neko://` pages are handled entirely by the shell (renderer stopped,
   frame released). Unknown `neko://` names show an error page.
3. HTTP(S) URLs push a history entry, update the address bar, create the tab
   handle if needed and call `tab_navigate`. The shell sets `expect_replace`;
   the first `BMSG_URL` replaces the requested entry, later `a=1` messages push.
4. Back/forward/reload move the shell history cursor and navigate/reload the
   URL (removing the renderer's navigation state from the critical path).

## Tabs and chrome features

* Up to **16 tabs** in fixed slots. New tab (`Ctrl+T`, `+` button, or middle
  click `+`), close (`x` or middle click on a tab; closing the last tab asks
  the app to exit), next/previous (`Ctrl+Tab`, `Ctrl+Shift+Tab`), tab titles,
  loading spinner, discarded marker.
* Toolbar: back, forward, reload/stop, home, address bar with security
  indicator (`TLS`/`!`/`neko`; clicking TLS opens the certificate popup),
  bookmark star, downloads panel, main menu.
* Address bar: URL/search resolution (Baidu default, Bing selectable), HTTPS
  scheme guessing, history/bookmark suggestions with keyboard selection,
  inline completion accepted with Tab/Right-arrow, `Ctrl+L`/`Alt+D`, UTF-8
  cursor editing, copy/paste, IME cursor placement.
* Loading: progress bar (nav bar + inline percent), stop (Esc / reload button
  while loading), reload (`F5`, `Ctrl+R`), force reload (`Ctrl+F5`,
  `Ctrl+Shift+R` bypasses the HTTP cache).
* Menus: main menu (new tab, history, bookmarks, downloads, find, zoom,
  settings, about, JS console, network internals, exit), bookmarks and history
  panels (`Ctrl+H`), downloads panel (`Ctrl+J`) with cancel, page context menu.
* Context menu: open link in new tab, copy link address, save image as...,
  copy image address, copy selection, view page source, inspect element,
  copy page address. The renderer answers `BIN_CONTEXT_MENU` with
  `BMSG_CONTEXT`.
* Find bar (`Ctrl+F`): highlights via `BIN_FIND`, next/previous with
  Enter/Shift+Enter/F3/Ctrl+G, match counter, Esc closes.
* Zoom (`Ctrl+=`/`Ctrl+-`/`Ctrl+0`, also Ctrl+wheel), per-tab, sent with
  `BIN_ZOOM`; status bar shows non-100% zoom.
* Text selection/copy (`Ctrl+C` -> `BIN_COPY` -> `BMSG_CLIPBOARD`), paste
  (`Ctrl+V` -> `BIN_PASTE`), select all (`Ctrl+A`). Clipboard buffers are
  256 KiB (`>= 64 KiB` UTF-8 requirement).
* Downloads manager, bookmarks and history are connected to the shell store
  and persisted to `system\browser\{bookmarks,history}.ini` in the v2 format.
  Downloads stream through `bnet_download_*` and are updated by polling.
* `F11` requests true fullscreen through `pxe_win_set_state`.

## Native pages

All native pages are drawn by the shell through `bshell_canvas_t`, so they
work even when the renderer thread is unavailable and are fully host-testable.

| URL | Contents |
| :--- | :--- |
| `neko://home` | New tab page: search box (uses default engine), up to 8 bookmarks and 10 recent history entries; clicking navigates. |
| `neko://settings` | Default search engine, UA mode (Chromium-compatible + NekoBrowse/3.0 vs NekoBrowse only), JavaScript on/off, images on/off, third-party cookie policy (allow `SameSite=None; Secure` vs block), default zoom, JS heap limit, clear browsing data (cookies/cache/storage/history/all), per-site cookie manager with delete. |
| `neko://about` | Neko Browse 3.0.0 / OS 26A410a, engine summary, third-party component + license list; each row opens the license text read from `<sysdrive>:\system\licenses\<file>` in a scrollable viewer. |
| `neko://console` | JS console messages/errors per tab (or all tabs), newest first; Clear and This/All tabs toggle. |
| `neko://net-internals` | Request log: status, duration, size, URL, cookie-sent / set-cookie / cache / TLS / third-party-blocked / redirect / error flags and error text; This/All tabs and Clear. |
| Error / crash pages | DNS, timeout, certificate (with "Continue anyway" when allowed -> `BIN_CERT_PROCEED`), TLS/connect/other errors, renderer crash with Reload (respawns the tab thread) / Close tab. |

## Settings

`system\browser\settings.ini` (INI, written atomically by the shell's
platform hook; missing file -> defaults):

```ini
# Neko Browse v3 settings
search_engine=baidu      ; baidu | bing
ua_mode=compat           ; compat | neko
js_enabled=1
images_enabled=1
third_party_cookies=allow ; allow | block
default_zoom=100          ; 50..200, step 10
js_heap_limit_mb=512      ; 64..4096, step 128
```

Getters available to renderer/net/JS (`ui/bsettings.h`):

* `bsettings_user_agent()` (`BUA_COMPAT`: `Mozilla/5.0 (X11; PixelNeko x86_64)
  AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 Safari/537.36
  NekoBrowse/3.0`; `BUA_NEKO`: `NekoBrowse/3.0`). These strings are kept
  identical to `bnet_user_agent_for_mode()` in `net/policy.c`
  (`BNET_CHROME_VERSION`); the PXE entry calls `bnet_set_user_agent_mode()`
  whenever `ua_mode` changes so navigator.userAgent and HTTP headers agree.
* `bsettings_js_enabled()`, `bsettings_images_enabled()`,
  `bsettings_block_third_party_cookies()`, `bsettings_default_zoom()`,
  `bsettings_js_heap_limit_mb()`, `bsettings_js_heap_bytes()`.
* `bsettings_search_url()` / `bsettings_search_home()` / search engine names.
* Settings changes are persisted immediately and broadcast to every live tab
  as `BIN_SETTINGS` (including the current UA string). The PXE entry also
  synchronises the net layer's third-party cookie policy
  (`bnet_cookie_set_third_party_block`) and new tabs receive a fresh config
  snapshot.

## Memory pressure

Each tab reports its footprint with `BMSG_MEMORY` (falling back to a 24 MiB
estimate). The PXE entry polls `pxe_sys_query_meminfo()` every 500 ms and sets
scaled thresholds (discard below ~25% of RAM clamped to 64..256 MiB, hard
close below ~10% clamped to 24..64 MiB). Policy implemented in
`bshell_memory_pressure()`:

1. Below the soft threshold: discard inactive renderer tabs, least-recently
   active first, via `tab_discard` + frame/queue release, until the threshold
   is met. The active tab and background tabs still loading are skipped.
   Selecting a discarded tab later reloads it automatically.
2. Below the hard threshold: after discarding, close inactive renderer tabs
   and then any remaining inactive tabs (oldest first), always keeping the
   active tab. If only the active tab remains and memory is still critical the
   shell sets `quit_requested` and asks the platform to quit (`request_quit`).
3. Every discard/close is reported in the status bar. Closing a tab destroys
   its backend handle and frees queued frames and payloads.

`bshell_set_memory_limits()` overrides thresholds (used by host tests).

## Persistence and data clearing

| File / store | Owner |
| :--- | :--- |
| `system\browser\settings.ini` | shell (`bsettings`) |
| `system\browser\bookmarks.ini`, `history.ini` | shell (`shell_store`; v2-compatible) |
| `system\browser\cookies.txt` | `bnet_cookie_*` (RFC 6265bis jar, autosave 2 s + flush on exit) |
| `system\browser\cache\` | `bnet_cache_*` |
| `system\browser\storage\` | `bnet_storage_*` |
| `system\licenses\*.txt` | license viewer (`neko://about`) |
| `Downloads\` | `bnet_download_*` destinations |

Clear browsing data calls the platform's `clear_data(mask)`; the PXE
implementation clears the global cookie jar + saves, clears the HTTP cache,
and clears/flushes local storage. History is cleared in the shell store.
Cookie management uses `bnet_cookie_site_list()` / `bnet_cookie_delete_site()`
through platform callbacks, so the UI does not depend on net-layer internals.

## Clipboard and IME

* Clipboard uses the platform hooks; the PXE hooks call
  `pxe_clipboard_get/set`. Host tests exercise a 100 KB UTF-8 payload.
* `bshell_ime_cursor()` returns the on-screen caret position of the focused
  edit control (address bar, find bar, home search box); `browser_v3.c` feeds
  it to `pxe_ime_set_cursor_pos()`. Renderer-side text controls get the
  viewport origin in their tab config so they can position the IME themselves.

## CI smoke contract

The upstream QEMU smoke test launches the browser with
`http://10.0.2.100:8080/smoke` and expects the debug marker. The shell emits
`[BROWSE] HTTP HTML rendered` through `pxe_debug_log` once per load when the
first frame for an `http(s)` document arrives without a navigation error
(guarded by `tab->rendered_logged`). The marker is covered by `ui/test_ui.c`.

## Build / integration

Build the browser from the repository root:

```sh
make -C apps/browser CC=clang CXX=clang++ LD=ld.lld AR=ar
```

`apps/browser/Makefile` uses `PXE_RUNTIME=posix`, `PXE_ALLOC=mimalloc` and
`PXE_RTTI=0`, links the C++ renderer against the SDK picolibc/libc++ runtime,
and builds the `browser.pxe` image (kept below the 8 MiB PXE limit; the C++
renderer, QuickJS, Lexbor, litehtml, libcurl/nghttp2 and Mbed TLS objects are
built with `-Os`/`-ffunction-sections`, QuickJS with `-Oz`, and the linker is
run with `--gc-sections --icf=safe`).

* `browser.pxi`: version `3.0.0`, `stack_size = 1M`, `heap_init_size = 16M`,
  `heap_max = 4G`, default 980x660, min 460x260 (already updated; validated
  with `sdk/tools/mkpxe.py`).
* `shell/browser_v3.c` includes `renderer/tab_thread.h` and calls
  `bcurl_transport_register()` + `bnet_transport_set_active_backend(
  BNET_BACKEND_CURL)`, `bnet_cookies_load()`, `browser_renderer_platform_init()`
  (installs the `neko_tab_platform` hooks) before `bshell_init()`. On exit it
  calls `bshell_shutdown()` (which destroys tab handles and calls
  `neko_tab_thread_shutdown(backend)`), flushes cookies/storage and destroys
  the window.

## Host tests

Run with any host C11 compiler (no PXE SDK or OS dependencies):

```sh
gcc -std=gnu11 -O1 -g -Wall -Wextra -Iapps/browser/ui \
    apps/browser/ui/test_ui.c \
    apps/browser/ui/browser_shell.c apps/browser/ui/shell_input.c \
    apps/browser/ui/shell_render.c apps/browser/ui/shell_queue.c \
    apps/browser/ui/bsettings.c apps/browser/ui/shell_store.c \
    apps/browser/ui/urlbar.c -o test_ui && ./test_ui
```

Covered groups:

1. settings defaults / INI parsing / clamping / UA / search URL encoding /
   save+load round trip;
2. URL detection, scheme guessing, search fallback, UTF-8 cursors,
   history+bookmark autocomplete;
3. bookmark/history store (v2 INI + TSV), ring queue semantics, full/drop
   accounting;
4. shell init, 16-tab limit, tab cycling, closing the last tab, shutdown;
5. renderer navigation through the omnibox, `BIN_*` request verification,
   titles/URLs/loading/progress/frames, CI marker, history push vs replace,
   back/forward, force reload, zoom, find bar, copy/clipboard (incl. 100 KB),
   IME caret, resize;
6. DNS error page, reload, certificate warning + Continue
   (`BIN_CERT_PROCEED` fallback; the optional `tab_cert_proceed` backend hook is
   covered too), renderer crash isolation + respawn;
7. settings page controls (with `BIN_SETTINGS` broadcast and persistence),
   clear-data actions, per-site cookie delete, about/license viewer, console
   and net-internals rings/filters/clear, main menu;
8. context menu actions, save image download start/cancel/done, bookmarks
   star/menus, address autocomplete + Tab completion, search fallback, cert
   popup, home search box, memory-pressure discard / close / quit policy and
   persistence round trip.
9. extra shell shortcuts (Ctrl+T/W, middle-click tab close, `BMSG_OPEN_URL`),
   context actions (open link new tab, inspect element `BIN_INSPECT`, view
   source hook, copy selection), bookmarks/history panels via the main menu and
   Ctrl+H, and menu Exit.

## Known gaps / follow-ups

* Renderer layout follows litehtml master: `-webkit-line-clamp`/`text-overflow:
  ellipsis`, `position: sticky`, `<select>` popup drawing, CSS `:has()`,
  WOFF1 and cross-SVG `<use>` are not implemented; box-shadow/mask/blend/rotate
  are approximate. See `renderer/README.md` for the full list.
* Known `tab_thread.c` limits: POST form submits cannot pass through
  `BMSG_URL` (tab_thread posts a `BMSG_CONSOLE` error instead); `BIN_STOP`
  cannot abort an in-progress synchronous document fetch; view-source loads the
  raw bytes as `text/plain` without a preformatted wrapper. Scripts execute
  after the document is parsed (no parser-blocking pause yet), JS input events
  carry only event type (no key/button payload), and async fetch_start is a
  synchronous fallback.
* JS `alert` is a non-blocking status/console notice; `confirm`/`prompt` use
  the tab thread fallback (false / default text) — no modal dialogs yet.
* JS `Response.headers` currently exposes `Content-Type` only (the renderer
  resource response has no general header list). The JS fetch bridge infers
  CORS mode from method/headers/credentials because the host request carries no
  `mode`/`redirect`/`cache` fields; simple cross-origin GET fetches with
  default credentials are treated like no-CORS subresource loads.
* `load_resource` is synchronous per tab thread. The network layer serialises
  `bnet_fetch`, so a slow subresource blocks that tab's thread but not the UI.
* Cert info (`BMSG_CERT_INFO` subject/issuer/validity) is not exposed by the
  current `bnet_fetch` API; the lock popup shows "(not reported)" except after
  "Continue anyway" (where it records that the certificate was not verified).
* Native pages have no partial-row clipping (the PXE canvas has no rectangle
  clip); rows scroll in whole-row steps.
* High-DPI scaling, favicons, tab dragging/reordering, tab restore after exit
  and form autofill are intentionally out of scope for this phase.
