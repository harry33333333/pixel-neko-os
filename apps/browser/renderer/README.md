# Neko Browse v3 renderer (Phase C + D)

The renderer turns HTML bytes into pixels on top of:

* **Lexbor 2.7.0** — HTML5 parsing, charset conversion, DOM, selectors/URL (the single source of truth).
* **litehtml** (upstream master snapshot, BSD-3) — CSS cascade, style, layout, stacking and paint callbacks. The bundled Gumbo parser was removed; HTML is always parsed by Lexbor and mirrored by `lh_builder.cpp`.
* **plutovg / plutosvg** — antialiased vector rasterization (fills, borders, gradients, shadows) and SVG.
* **stb_truetype / stb_image** — TrueType/CFF glyph rasterization and PNG/JPEG/GIF decoding.
* **libwebp (decode only), woff2 (decode only, with the repo's Brotli), libunibreak** — WebP images, WOFF2 fonts, UAX #14 line breaking.
* **Noto Sans SC / Noto Sans / Noto Sans Mono** — system fonts, configured through `system/fonts/fonts.ini`.

## Sources

| File | Purpose |
| --- | --- |
| `renderer.h` | Public C API (one `neko_renderer` per document). Also included by `tab_thread.h`, C and C++ friendly. |
| `doc.h`, `doc.c` | Phase C: chunked Lexbor parsing, charset detection (HTTP header -> BOM -> meta prescan 1024 bytes -> UTF-8, GB18030 fallback for zh-CN when bytes are not UTF-8), scripting flag, parser script/style callbacks, DOM mutation hooks, fragment/DOM helpers, lifecycle events, meta refresh scan. |
| `lh_builder.h`, `lh_builder.cpp` | Lexbor DOM -> litehtml element tree (`create_element` + `finalize_from_external_root`), bidirectional mapping, `<picture>/<source>/srcset/sizes` selection, `<base>`, `<img>`/`<iframe>` placeholder, inline `<svg>` serialization, UA extras. |
| `neko_container.h`, `neko_container.cpp` | `litehtml::document_container`: fonts (via font service), images (via image cache), plutovg display-list recording for fills/borders/gradients/shadows/transform/opacity, SVG callbacks, `@import`/linked CSS, `@font-face` extraction (`unicode-range`), `prefers-color-scheme` pruning, media features, cursor, anchor clicks, captions, form callbacks. |
| `display_list.h`, `display_list.c` | Paint command list + replay into an opaque ARGB32 target with clips, transforms, opacity, border radii, image tiling, gradients, text, SVG, markers, shadows. |
| `font_service.h`, `font_service.c` | `fonts.ini` loader (families/aliases/defaults), `@font-face` (TTF/OTF/WOFF2), CSS family fallbacks, measurements, glyph blitting (synthetic bold fallback), decoration data. |
| `image_cache.h`, `image_cache.c` | URL-keyed image cache, PNG/JPEG/GIF via stb_image, WebP via libwebp, SVG via plutosvg, bilinear scaling, ARGB blit helper. |
| `svg.h`, `svg.c` | plutosvg wrapper (load, intrinsic size, render to straight ARGB, currentColor, root fill override). |
| `scroll.h`, `scroll.c` | Page scroll state/clamping and a reusable sticky-offset calculation helper (see limitations for sticky). |
| `hit_test.h`, `hit_test.cpp` | Element under point -> Lexbor node, link URL, form/editable flag, image URL, cursor. |
| `forms.cpp` | Form control state mirrored into Lexbor attributes (`value`, `checked`, `selected`, textarea text) and GET/POST form submission (urlencoded or multipart/form-data without file uploads). |
| `renderer.cpp` | Public API implementation, layout/paint orchestration, events, keyboard editing, IME caret rect, selection/find, DOM bridge helpers, resource loading, lifecycle/title/cursor callbacks. |
| `renderer_internal.h` | C++ page state shared by the renderer modules. |
| `url_util.h`, `url_util.cpp` | Minimal URL resolution/origin helpers. |
| `woff2_bridge.cpp` | C bridge for the WOFF2 decoder (C++ library). |
| `tab_thread.h`, `tab_thread.c` | Per-tab pthread + shell IPC bridge (`ui/shell_ipc.h` queues) and optional `neko_js` integration (see below). |

Third-party trees owned by this layer: `third_party/litehtml` (gumbo removed, `encodings.cpp` removed, no iostream/sstream, `LITEHTML_NO_THREADS`, `LITEHTML_ENABLE_PERF` gated), `plutovg`, `plutosvg`, `libwebp`, `woff2`, `libunibreak`. Lexbor lives in `third_party/lexbor` (already present; compiled without `ports/` except the POSIX memory allocator).

## Building on the host

```sh
scripts/tests/build_renderer_host.sh      # incremental; CLEAN=1 drops the object cache
scripts/tests/run_renderer_selftest.sh    # renders 20 page variants + API + tab thread tests
```

Outputs in `build/renderer_host/`:

* `renderer_selftest(.exe)` — `--html FILE [--url URL] --width W --height H [--scale S] [--zoom Z] [--scroll-y N] [--content-type CT] [--out FILE.png|.bmp] [--no-images] [--no-script]`. Prints a `RENDER_OK ...` summary line.
* `renderer_interaction_test(.exe)` — 44 assertions (autofocus, typing/maxlength, DOM sync, clicks, GET form submit, link navigation, find, selection, inner scroll via wheel, page scroll/anchor, dirty rects, device scale, zoom, DOM mutation/rebuild, resize).
* `tab_thread_host_test(.exe)` — tab thread smoke test over the real shell queues (`BIN_SCROLL`, `BIN_RESIZE`, frames).

Host compiler flags (MSYS gcc/g++ 16):

```
C:   -std=gnu11 -O1 -DPLUTOVG_BUILD_STATIC -DPLUTOSVG_BUILD_STATIC -DSTBI_NO_THREAD_LOCALS
C++: -std=c++17 -O1 -fno-exceptions -fno-rtti -DLITEHTML_NO_THREADS
```

Include roots: `apps/browser/renderer`, `third_party/lexbor/source`, `third_party/litehtml/include`, `third_party/litehtml/include/litehtml`, `third_party/stb`, `third_party/plutovg/include`, `third_party/plutovg/source`, `third_party/plutosvg/source`, `third_party/libwebp` (+ `/src`), `third_party/woff2/include`, `third_party/woff2/src`, `third_party/brotli/c/include`, `third_party/libunibreak/include`, `third_party/libunibreak/src`. Link: `g++ objs -lm -pthread` (pthread only for the tab thread test).

Everything except `tab_thread.c` also compiles with the PXE target SDK libc++ headers (tested with `clang++ --target=x86_64-unknown-elf ... -nostdinc++ -isystem sdk/libcxx/include -isystem sdk/libcxx/llvm/libcxx/include -fno-exceptions -frtti`). Runtime-dev/lead own the PXE link/Makefile integration.

## Public API notes (`renderer.h`)

* Coordinates: API coordinates are **CSS pixels relative to the viewport** (client) for input/hit-test/rects; page scroll values and `node_rect` results are in CSS pixels at 100% zoom; when `zoom != 1` the CSS viewport is `width/zoom x height/zoom` (`get_viewport_size` reports layout CSS px; `get_device_size` reports `round(width*device_scale)` device pixels).
* `neko_renderer_render_into(r, pixels, stride, width, height, scroll_y, dirty, dirty_count)` writes XRGB8888 words (`0x00RRGGBB`, same layout as the PXE RGB32 canvas). `scroll_y >= 0` sets the vertical page scroll; `-1` keeps it. Frames are painted white first; dirty rectangles limit both clearing and replay.
* Scrolling uses the litehtml contract: normal-flow content is drawn with `draw(hdc, -scroll_x, -scroll_y, clip)` and fixed elements are already in viewport space; the recorded display list needs no replay scroll. Scroll changes only re-record the display list (no relayout). `position: sticky` is **not** implemented by litehtml and remains a known gap.
* DOM: `neko_renderer_dom()` / `neko_renderer_html_document()` expose Lexbor. JS bindings mutate Lexbor directly; Lexbor node hooks mark the mirror dirty and the next `layout()`/render rebuilds the litehtml mirror from the DOM. Renderer-owned form edits write Lexbor attributes with hooks suppressed, so the DOM stays the source of truth.
* Events: mouse move/down/up (left/middle=open in new window, right unused), wheel (litehtml `on_scroll` first for inner scroll containers, then page scroll), key down (Tab focus cycling, editing keys, Enter submit, Space toggle, arrows/Home/End/PageUp/Down scroll), text input (IME commit), clipboard APIs, caret rect for IME, find-in-page with highlight overlays.
* Navigation/forms: link click, meta refresh (poll with `neko_renderer_take_meta_refresh`), GET form submit and POST form submit (urlencoded/multipart body) are delivered via `on_navigate`. Multipart never includes files.
* Resource loading: `load_resource(user, type, url, referrer, response)` for stylesheets, images, fonts, @import and scripts (the tab thread calls it); `read_file` for `fonts.ini` and font files. Data URIs are decoded internally for fonts and all resource kinds handled by `load_binary`.

## litehtml changes in this tree

* Bundled Gumbo removed: `createFromString`/`parse_html`/`create_node`/`append_children_from_string` are stubs; `encodings.cpp` deleted (CSS UTF-8 sanitizing lives in `css_parser.cpp`).
* No `<sstream>`/`<iomanip>`/`<iostream>` in the build; `perf.h` gates perf classes behind `LITEHTML_ENABLE_PERF`; no `typeid` in `render_item::dump`.
* New hook `document_container::filter_stylesheet(css, baseurl)` called from `document::add_stylesheet`; used to extract `@font-face` (registered with the font service, unicode-range aware) and to drop non-matching `@media (prefers-color-scheme: ...)` blocks.
* `LITEHTML_NO_THREADS` supported (string_id mutex disabled).
* `-webkit-line-clamp`, `-webkit-box`, `text-overflow: ellipsis` and `position: sticky` are **not** implemented in litehtml master and have not been patched here (see limitations).

## Tab thread and JS bridge

`tab_thread.c` is a C11 + pthread per-tab loop speaking the `ui/shell_ipc.h` contract:

* `neko_tab_thread_create(const bshell_tab_config_t*)` -> handle, `destroy`, `navigate`, `reload`, `stop`, `discard`, `view_source`, `shutdown` (matches `bshell_backend_ops_t`).
* Platform hooks via `neko_tab_thread_set_platform`: `load_resource` (synchronous document/subresource fetch), `read_file`, `sleep_ms`, `now_ms`, `log`. Optional JS hooks: `http_request` (method/headers/body/credentials), `storage_get/set/keys`, `random_bytes`, `alert`, `confirm`, `prompt`, `cookie_get/cookie_set`.
* Frames are malloc'ed `bframe_t` objects (tightly packed XRGB, `stride == width`, `release()` frees pixels+frame) posted as `BMSG_FRAME` with `a=scroll_y b=content_height c=scroll_x d=content_width`. Shell-requested navigations post `BMSG_URL a=0`; page-initiated link/GET-form/meta navigations post `a=1`.
* Input: all `BIN_*` events from the shell are consumed. `BIN_MOUSE_WHEEL` `a` is the shell's positive-up delta and is converted to the renderer's positive-down convention.
* JS bridge: when `../js/neko_js.h` is visible at compile time (the browser build) each loaded document creates a QuickJS realm (`neko_js_create(lxb_html_document*, url, host, cfg)`), runs document scripts once, ticks/begin_frame every loop iteration, re-renders on DOM mutations, dispatches basic mouse/click/pointer/key/input/blur events, and destroys the realm on discard/reload. `-DNEKO_TAB_DISABLE_JS` builds the thread without JS (used by the host test). JS host hooks wired: `fetch_sync` (GET/HEAD through `load_resource`, or `http_request` when provided; `fetch_start` NULL so async fetch falls back to fetch_sync + queued task), storage (platform hooks when present, otherwise runtime in-memory), random, alert/confirm/prompt, layout metrics (from `node_rect`), viewport, scroll, focus, element_from_point, dom_mutated, url_changed, cookie get/set synchronization.
* Known tab-thread gaps: POST form navigation cannot be represented in `BMSG_URL` (currently a console error is posted and no navigation happens); synchronous document loading means `BIN_STOP` cannot abort an in-flight fetch; `view-source:` strips the prefix and loads plain via a text/plain content type without HTML pre-wrapping; JS events carry no key/button payload because `neko_js_dispatch_event` only takes a type; parser-blocking script execution is not hooked to Lexbor's `parse_cb->script` yet (scripts run after parsing); async fetch/XHR uses the fallback path unless the JS layer provides `fetch_start`.

## CSS / feature status (verified by the host test pages)

Working (see `tests/browser/reduced/*.html` + `build/renderer_host/out/*.png`):

* Lexbor parsing, chunked feed, UTF-8/GBK `<meta>`/GB18030 fallback/UTF-8 BOM, `@import`, linked CSS, media queries, `@supports`, `@layer` (litehtml master), `@font-face` TTF/OTF/WOFF2 with `unicode-range`.
* Flexbox and CSS Grid (including `repeat(auto-fill, minmax())`, span, gap), `var()`, `calc()`, `min/max/clamp()`, custom properties, fonts, line breaking via libunibreak.
* Backgrounds: color, multiple layers, `background-position/size/repeat`, images (PNG/JPEG/GIF/WebP/SVG), linear/radial gradients, box-shadow (approximate blur), border-radius per-corner and elliptical, borders (solid; dashed/dotted rendered solid), `object-fit/object-position`, `aspect-ratio`.
* 2D transforms, opacity (per-command approximation, not isolated layers), overflow auto/scroll internal scrollers with wheel routing, fixed positioning, selection, sticky/relative/absolute positioning, tables, floats, lists, inline SVG with `<use>` inside the same SVG and `currentColor`, form controls (input/textarea/select/checkbox/radio/button with placeholder/autofocus/maxlength/disabled/readonly).
* Selectors supported by litehtml master: `:hover/:active/:focus/:focus-within/:focus-visible`, `:is/:where/:not(list)`, `:nth-of-type` etc.

Known limitations / gaps:

* `-webkit-line-clamp`/`-webkit-box` two-line ellipsis and `text-overflow: ellipsis` are not implemented (block heights in test cards cap the visible lines; no automatic ellipsis).
* `position: sticky` does not stick (treated as a stacking context only; the page top bar at scroll 0 in `bilibili_like.html` looks right, no offset while scrolling).
* Conic gradients are approximated by a radial gradient; box-shadow blur is layered approximations; `mask`/`mix-blend-mode` callbacks are no-ops; `filter` unsupported; text shadows ignore blur.
* Image/text painting is clipped by rectangular clip regions; rounded border-radius clipping of image/text content uses the command's box but not the exact corner path. Decorative text in transformed elements is positioned through the CTM but glyphs are drawn axis-aligned (no rotated glyph bitmaps).
* Select dropdown popups are not drawn (`show_select_popup` returns false); select options can be changed with keyboard Up/Down/Space while focused or via form state. `<iframe>` is a sized empty placeholder (no child-document navigation); `<template>` content is not rendered (inert as required).
* Inline SVG `<use>` can only reference symbols defined in the same `<svg>` element (cross-SVG sprite references are not resolved).
* No WOFF1 decompression (WOFF2, TTF, OTF supported); no `image/svg+xml` CSS filter, no emoji color fonts, no italic face selection (italic falls back to regular plus synthetic bold only).
* JavaScript integration limitations are listed in the tab thread section; `fetch()` POST requires the optional `platform.http_request` hook.
* PXE build/link is owned by lead's browser Makefile; this directory supplies all sources and the flags above. `tab_thread.c` has been compiled for the PXE target with and without JS; full device timing/memory/fidelity against real sites is not claimed here (only self-authored reduced pages).

## Licenses

Third-party licenses are registered in the repository-level `THIRD_PARTY_LICENSES.md` (plutovg's FreeType-derived rasterizer files under FTL are listed explicitly, per lead's decision). No GPL/LGPL/MPL code was added by this layer.
