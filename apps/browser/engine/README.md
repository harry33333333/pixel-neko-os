# Neko Browse v2 rendering engine

Freestanding C11 HTML/CSS engine + lightweight DOM UI helpers + compact JavaScript
runtime for Pixel Neko OS.  Everything is written in-house (no Lexbor, no QuickJS,
no GPL code); the only vendored code used is `stb_image.h` (public domain/MIT,
decoding) and optionally `stb_truetype.h` (MIT, compile-time off by default).
The engine draws directly into a caller-provided RGB32 buffer with its own pixel
primitives and uses only malloc/calloc/realloc/free + mem/str helpers, so it can
be compiled standalone on the host with libc for testing.

## Files

| File | Purpose |
| :--- | :--- |
| `apps/browser/browser_engine.h` | Public engine API (fully documented there) |
| `engine/utf8.h` | UTF-8 / CJK helpers (header-only) |
| `engine/dom.h/.c` | Tolerant HTML parser, DOM tree, entities, URL resolution, serialization, attributes/classList |
| `engine/style.h/.c` | CSS parser (rules, shorthands, `@media`), selector matching, cascade/specificity/inheritance, UA defaults, querySelector |
| `engine/font.h/.c` | Glyph rasterisation: optional stb_truetype + built-in 8x16 ASCII bitmap + kernel NKFT CJK table fallback, LRU glyph cache |
| `engine/img.h/.c` | stb_image decode (PNG/JPEG/BMP/GIF/TGA + data: URIs) and per-document LRU image cache |
| `engine/layout.h/.c` | Box model, block/inline/inline-block, line breaking (CJK/ASCII, multi font size), flexbox, HTML tables, relative/absolute/fixed, float, forms boxes |
| `engine/paint.h/.c` | Backgrounds, borders, border-radius, text runs, images, background-image, scroll offset, clipping, form control widgets |
| `engine/forms.h/.c` | Form control state, focus/caret/selection editing, click activation, URL-encoded GET/POST submission |
| `engine/engine.c` | Top-level glue implementing `browser_engine.h` (parse, stylesheets/images, layout, render, hit testing, DOM access) |
| `engine/font8x16.h` | 8x16 ASCII bitmap font extracted from the SDK console font |
| `engine/test_engine.c` | Host-only smoke tests (not built by the app Makefile) |
| `browser_js.h`, `js/js_runtime.c`, `js/js_dom.c`, `js/js_internal.h` | Compact JavaScript subset runtime + DOM/event/fetch/localStorage bindings |
| `js/test_js.c` | Host-only JS smoke tests |
| `ui/tabs.h/.c` | Multi-tab model (create/close/select/next/prev, per-tab URL/title/history/scroll/state) — optional; `browser.c` has its own UI model |
| `ui/bookmarks.h/.c` | Bookmarks/history lists + INI persistence (`<sysdrive>:\system\browser\bookmarks.ini`, `history.ini`, tolerant of missing files/dirs) |
| `ui/dl_ui.h/.c` | Download list model + progress/status formatting text |
| `ui/forms.h/.c` | `uiform_build_request()` helper: builds GET URL / POST body from a form + submitter |

## Integration flow

```c
bengine_doc_t* doc = bengine_parse(html, len, base_url);
bengine_set_cjk_font((const void*)0x00006F0000000000ULL);   /* once, for Chinese */
/* optional TTF (needs font.c compiled with -DBENGINE_USE_STBTRUETYPE): */
/* bengine_set_font_data(ttf_bytes, ttf_len); */

b_url_t css[16];
int n = bengine_collect_stylesheets(doc, css, 16);
for (i = 0; i < n; ++i) { fetch(css[i].url, &body); bengine_add_stylesheet(doc, body, css[i].url); }

b_url_t imgs[64];
int m = bengine_collect_images(doc, imgs, 64);   /* <img src> + computed background-image */
for (i = 0; i < m; ++i) {
    if (imgs[i].url starts with "data:") bengine_set_image(doc, imgs[i].url, NULL, 0);
    else { fetch(imgs[i].url, &bytes); bengine_set_image(doc, imgs[i].url, bytes, len); }
}

int content_h = bengine_layout(doc, viewport_w, viewport_h);
/* render into the window surface (RGB32, 0x00RRGGBB, stride in pixels): */
bengine_render(doc, (uint32_t*)surf.pixels, surf.stride, surf.width, surf.height, scroll_y);
/* or render into an off-screen buffer then blit. */

bhit_result_t hit;
int flags = bengine_mouse_down(doc, mx, my, scroll_y, &hit);
if (flags & BENGINE_MOUSE_LINK) navigate(hit.href);
if (flags & BENGINE_MOUSE_SUBMIT) {
    bengine_submit_t sub;
    if (bengine_form_submit(doc, hit.form, hit.submitter, &sub) == 0) {
        if (strcmp(sub.method, "POST") == 0) post(sub.action, sub.data, sub.data_len);
        else navigate(sub.url);                    /* GET URL already has ?query */
        bengine_submit_free(&sub);
    }
}
int kflags = bengine_key_input(doc, BENGINE_KEY_CHAR, "中", 0, 0);
if (kflags & BENGINE_INPUT_SUBMIT) { /* submit focused form with bengine_pending_submitter(doc) */ }

/* after any DOM/style/value mutation: bengine_layout(doc, vw, vh) again */
bengine_free(doc);
```

### API summary (`browser_engine.h`)

* **Document**: `bengine_parse`, `bengine_free`, `bengine_title`, `bengine_base_url`, `bengine_invalidate_layout`.
* **Subresources**: `bengine_collect_stylesheets`, `bengine_add_stylesheet`, `bengine_collect_images`, `bengine_set_image`, `bengine_collect_scripts`, `bengine_set_font_data`, `bengine_set_cjk_font`.
* **Layout/paint**: `bengine_layout` (returns content height), `bengine_content_height`, `bengine_render`, `bengine_anchor_y`, `bengine_resolve_url`.
* **Input/forms**: `bengine_hit_test` (pure), `bengine_mouse_down` (default focus/toggle/select/submit arming), `bengine_key_input`, `bengine_focused_node`, `bengine_focus_node`, `bengine_blur`, `bengine_pending_submitter`, `bengine_form_submit`, `bengine_submit_free`, `bengine_owner_form`, `bengine_default_submitter`, `bengine_form_reset`.
* **DOM (for JS)**: `bengine_document_node`, `bengine_html_node`, `bengine_head_node`, `bengine_body_node`, `bengine_get_element_by_id`, `bengine_query_selector`, `bengine_query_selector_all`, `bengine_matches`, `bengine_create_element`, `bengine_create_text_node`, `bengine_tag_name`, `bengine_node_type`, parent/first/last/next/prev accessors, `bengine_append_child`/`insert_before`/`remove_child`/`remove_node`, attr get/set/remove/has, inner/outer HTML + textContent get/set (strings freed with `bengine_free_string`), classList helpers, `bengine_set_style_property`/`bengine_get_style_property`/`bengine_set_style_text`, and form value helpers `bengine_get_value`/`set_value`/`get_checked`/`set_checked`.

### Hit testing / input details

* Screen coordinates equal layout viewport coordinates; `scroll_y` is subtracted from
  in-flow/absolute boxes but not from fixed-position boxes.  `overflow:hidden` boxes
  clip hit testing.
* `bengine_hit_test` is side-effect free.  `bengine_mouse_down` applies default
  actions (focus text field + place caret, toggle checkbox, check radio, cycle
  `<select>`, arm submit buttons/reset form) and reports `changed`/`submit`/`submitter`
  in `bhit_result_t`; navigation itself is left to the caller.
* `bengine_key_input` supports UTF-8 text insertion, Backspace/Delete, Left/Right/
  Up/Down/Home/End (with Ctrl word jumps and Shift selection), Enter (implicit form
  submit for single-line inputs), Space, Ctrl+A not handled (browser may call
  `bengine_focus_node`/`bengine_key_input`).  Selection/caret are per control.
* Password inputs render masked with `*`.  Text fields scroll horizontally to keep
  the caret visible.

### CJK font

The Neko Browse application build enables `-DBENGINE_USE_STBTRUETYPE` and loads
`system/fonts/NotoSans-Regular.ttf` (SIL OFL 1.1) at startup through
`bengine_set_font_data()`; Latin/ASCII text then uses crisp TrueType
rasterisation at the requested CSS pixel size, while CJK falls back to the
shared bitmap table. If the TTF is unavailable the built-in 8x16 bitmap font is
used. `bengine_set_cjk_font(table)` expects the NKFT header (magic `NKFT`, version 1:
`glyph_count`, `cp_offset`, `g16_offset`, `g12_offset`, `total_size`) mapped by the
kernel at `BENGINE_CJK_FONT_VA = 0x00006F0000000000` in Ring 3.  The engine uses
the 16x16 glyph table and scales it to the requested font size.  Without it,
non-ASCII characters are drawn as replacement boxes.  ASCII always works via the
built-in 8x16 bitmap font.  Chinese/English mixed line breaking works in layout
(CJK breaks anywhere, ASCII by word, long words split).

### CSS support

Selectors: tag, `*`, `#id`, `.class`, attribute (`[a]`, `=`, `~=`, `^=`, `$=`, `*=`),
descendant/child/adjacent/general-sibling combinators, comma lists, `:first-child`,
`:last-child`, `:only-child`, `:nth-child(an+b|odd|even)`, `:checked`, `:focus`,
`:link`, `:root`, `:empty`, `:disabled`, `:enabled`, `:not(simple)`; `:hover`/`:active`
never match; pseudo-elements (`::before` etc.) cause that selector to be ignored.

Properties: display (block/inline/inline-block/none/flex/table/table-row/table-cell/
row-groups/list-item), position (static/relative/absolute/fixed/sticky≈relative),
float (left/right), clear (parsed, not implemented), box-sizing, width/height,
min/max width/height, margin/padding (+shorthands, auto margins for centring),
border (+width/style/color per side and shorthands), border-radius (uniform, px),
background-color, background-image (`url()` resolved against the stylesheet/page
base URL), color, font-size (px/em/rem/%/pt/keywords), font-weight, font-style,
line-height (normal/number/px/em/%/rem), text-align, white-space (normal/pre/nowrap/
pre-wrap/pre-line), text-decoration (underline/line-through/overline), overflow
(visible/hidden, per axis), visibility, flex-direction, flex-wrap, justify-content,
align-items, flex-grow/shrink/basis, flex/flex-flow shorthands, gap/row-gap/
column-gap, vertical-align (stored, only used for defaults), top/right/bottom/left,
`inherit`/`initial`/`unset` keywords.  Colours: `#rgb/#rgba/#rrggbb/#rrggbbaa`,
`rgb()/rgba()`, `transparent`, `currentColor`, common named colours.  Includes UA
defaults for common HTML tags and form controls, presentational `align`, `bgcolor`,
`width`/`height` attributes, table `border`/`cellpadding`.

### Layout / painting specifics

* Boxes: content-box sizing by default, border-box support; shrink-to-fit for
  inline-block/floats/abs; auto margins for block-level specified widths.
* Block layout: no parent-child margin collapsing; adjacent sibling margins collapse.
* Inline: line boxes with mixed font sizes, baseline alignment, text-align, white-space
  handling, `<br>`, CJK/ASCII line breaking, long-word splitting, images and form
  controls as atomic inline boxes, `alt` text rendered when an image is unavailable
  (and no explicit size).
* Flexbox: row/row-reverse/column/column-reverse (reverse = reversed order), wrap,
  grow/shrink, gap, justify-content, align-items (stretch/start/end/center/baseline),
  intrinsic item sizes, flex-basis; stretch adjusts item box height without reflowing
  content (cards stretch backgrounds/borders).  Direct text children of flex
  containers are ignored.
* Tables: `table`/`thead`/`tbody`/`tfoot`/`tr`/`td`/`th`, colspan (approximate),
  column widths proportional to max-content widths, stretched row/cell boxes,
  table `border`/`cellpadding` attributes; cell content is top-aligned.
* Positioning: relative offsets shift the box subtree; absolute boxes are laid out
  after normal flow against the nearest positioned ancestor's padding box (or viewport);
  fixed boxes are laid out against the viewport, painted last and ignore scroll.
* Floats: basic left/right placement at the current block cursor; text does not wrap
  around floats.
* Overflow hidden clips painting and hit testing to the padding box.
* Images: decoded images are scaled to the box (content box); `<img>` width/height
  attributes and CSS width/height honoured with aspect ratio preservation when only
  one dimension is given; missing images with explicit size draw a placeholder box
  with alt text naturally wrapped as text when no size is set.
* Background images are drawn at the padding/content origin clipped to the box
  (no tiling/position/size keywords).
* Paint order: block backgrounds/borders, inline text fragments, child boxes in
  document order, out-of-flow (abs) boxes, then fixed boxes; no z-index stacking
  contexts.

### Forms

Controls: `<input>` text/password/search/checkbox/radio/submit/reset/button/hidden/
image/other text-like types, `<textarea>`, `<select>/<option>` (single select; click
or Up/Down cycles/selects; no popup), `<button>`.  Values are initialised from
attributes/DOM and editable via API/JS/keyboard.  `bform_submit` collects successful
controls (name, value; checkbox/radio when checked; submitter included only when it
is the activated submitter; disabled controls skipped), URL-encodes
(`application/x-www-form-urlencoded`, newlines as CRLF), applies GET/POST and
`formaction`/`formmethod` overrides, and resolves the action URL; for GET the query is
appended to `out->url`.  `enctype=multipart/form-data`, file uploads and constraint
validation are not implemented.

## JavaScript runtime (`browser_js.h`)

`js/js_runtime.c` + `js/js_dom.c` implement a compact JavaScript subset interpreter
(not full ECMAScript / no QuickJS dependency):

* Statements/expressions: `var`/`let`/`const`, function declarations/expressions &
  closures, `if/else`, `for`, `while`, `do/while`, `return`, `break`, `continue`;
  numbers, strings, booleans, `null`, `undefined`, arrays, object literals, member
  access, calls, `new`, ternary, assignment/compound assignment, `++`/`--`,
  arithmetic/comparison/logical operators, `typeof`, comma expressions.
* Built-ins: `parseInt`, `parseFloat`, `isNaN`, `String`, `Number`, `Boolean`,
  `encodeURIComponent`/`decodeURIComponent`, `Math` (floor/ceil/round/abs/sqrt/pow/
  min/max/random/trunc/PI), `JSON.parse`/`JSON.stringify`, common Array methods
  (push/pop/join/indexOf/forEach/map/filter/slice/reverse), String methods (length,
  charAt, charCodeAt, indexOf, substring, substr, slice, upper/lowercase, trim,
  split, replace, startsWith, endsWith, includes), Number toFixed/toString,
  function call/apply.
* DOM: `document.getElementById/querySelector/querySelectorAll/createElement/
  createTextNode/getElementsByTagName/getElementsByClassName`, element
  `innerHTML/textContent/value/checked/style.x/classList.{add,remove,toggle,contains}/
  getAttribute/setAttribute/removeAttribute/hasAttribute/children/parentNode/
  appendChild/removeChild/insertBefore/remove/focus/blur/click/querySelector(All)`,
  event properties (`onclick`, `onsubmit`, `oninput`, `onchange`, ...), inline `on*`
  attributes, `addEventListener`/`removeEventListener` with bubbling and
  `preventDefault`/`stopPropagation`/return false, `window.onload` + body onload.
* Browser APIs: `location.href/assign/replace`, `location` URL parts getters,
  `localStorage.getItem/setItem/removeItem/clear` + property-style access, `console.*`,
  `alert`, `setTimeout`/`setInterval`/`clearTimeout`/`clearInterval`,
  `fetch(url).then(function(resp){...})` (synchronous under the hood; response exposes
  `ok/status/responseText` and `text()/json()`), `XMLHttpRequest` (`open/send/onload/
  onreadystatechange/onerror`, synchronous), `window`/`self` global proxy.
* Limits: 200 ms per `bjs_eval`/handler (via `host->now_ms` when supplied, else a
  6M-step budget), 64 MiB accounted arena for all JS values/AST, recursion depth
  limits.  No GC: memory is freed on `bjs_destroy`.  No `try/catch`, `switch`,
  `for...in`, `async/await`, Promises beyond the synchronous thenable fetch response,
  regular expressions, template interpolation, getters/setters, or prototypes/classes.
  Unsupported syntax yields a `SyntaxError` in `bjs_last_error()`; runtime errors in
  event handlers are logged through `host->log` and swallowed so the page keeps
  working.  `bjs_run_document_scripts` runs inline scripts and fetches external
  `<script src>` via `host->fetch`, then dispatches `load`.

Host callbacks (`bjs_host_t`): `fetch(user, method, url, body, body_len, &out_body,
&out_len, &status)` returning 0 on success with a malloc'ed body (runtime frees it);
`navigate`, `alert`, `log`, `storage_get` (return 1 when found), `storage_set`
(empty value removes the key), `now_ms`.

## Build notes

Add engine sources (`engine/dom.c engine/style.c engine/font.c engine/img.c
engine/forms.c engine/layout.c engine/paint.c engine/engine.c`) and include paths
`-Iapps/browser` and `-Iapps/browser/third_party/stb` (for `stb_image.h` used by
`img.c`; `-DSTBI_NO_THREAD_LOCALS` is fine).  JS sources (`js/js_runtime.c
js/js_dom.c`) need only the same include path.  Optional `ui/*.c` modules need
`<pxe/fs.h>`, `<pxe/sys.h>` and the standard compat headers.

* `font.c` uses the built-in 8x16 bitmap + kernel NKFT CJK font by default.  Add
  `-DBENGINE_USE_STBTRUETYPE` (and keep `-Iapps/browser/third_party/stb`) to enable
  TrueType rendering; call `bengine_set_font_data(ttf, len)` after loading a font
  from disk.
* `img.c` decodes PNG/JPEG/BMP/GIF/TGA (and data: URIs via `bengine_set_image` with
  `data == NULL`).  WebP is not supported (no decoder vendored).  SVG is ignored.
* The engine never calls pxe/gfx; pass the window surface pixels/stride directly or
  render to an off-screen uint32_t buffer.

## Host tests

```sh
# engine smoke tests (parse, CSS, flex/table/absolute/fixed paint, images incl. data URI,
# hit testing/mouse, forms GET/POST submit, keyboard editing, DOM mutation)
gcc -std=gnu11 -O1 -g -Iapps/browser -Iapps/browser/third_party/stb \
    apps/browser/engine/test_engine.c apps/browser/engine/dom.c apps/browser/engine/style.c \
    apps/browser/engine/font.c apps/browser/engine/img.c apps/browser/engine/forms.c \
    apps/browser/engine/layout.c apps/browser/engine/paint.c apps/browser/engine/engine.c \
    -o /tmp/test_engine && /tmp/test_engine

# JS runtime smoke tests
gcc -std=gnu11 -O1 -g -Iapps/browser -Iapps/browser/third_party/stb \
    apps/browser/js/test_js.c apps/browser/js/js_runtime.c apps/browser/js/js_dom.c \
    apps/browser/engine/dom.c apps/browser/engine/style.c apps/browser/engine/font.c \
    apps/browser/engine/img.c apps/browser/engine/forms.c apps/browser/engine/layout.c \
    apps/browser/engine/paint.c apps/browser/engine/engine.c -o /tmp/test_js && /tmp/test_js
```

## Known approximations / limitations

* No Lexbor/QuickJS integration; parser and JS are in-house subsets (see above).
* No parent-child margin collapsing, no inline backgrounds/borders (text only),
  no z-index/stacking contexts, no CSS transforms/animations/transitions, no
  `position: sticky`, no `calc()`, no CSS variables, no `@import` fetching,
  `@media` is parsed generically (print-only blocks skipped), no charset conversion
  (input must be UTF-8).
* Flex/table/grid: no CSS Grid (display:grid treated as block), no `order`,
  `align-self`, `align-content`, `flex-basis: content`, percentage gaps degrade;
  flex container height stretch works via box height adjustment (content top-aligned).
* `vertical-align` values beyond baseline are parsed but not used for baseline shifts.
* `colspan` support is approximate; `rowspan` is not supported.
* Image scaling is nearest-neighbour; no image smoothing.  Background images are not
  repeated or positioned.  No SVG/WebP/AVIF; no `<picture>`/`srcset`.
* JS has no GC and limited language coverage; long-lived pages with heavy scripts can
  consume memory up to the 64 MiB cap.  `fetch` is synchronous (no network
  concurrency from JS) and there is no real Promise/async support.
* `ui/` modules are standalone helpers (browser.c currently integrates equivalent
  logic itself); the UI tables are not referenced by the engine.
