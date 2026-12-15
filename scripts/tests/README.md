# Host tests for the Neko Browse v3 renderer

Run from the repository root in Git Bash (MSYS2 `/usr/bin` is added to PATH by
the scripts):

```sh
scripts/tests/build_renderer_host.sh       # builds deps + renderer + 3 test executables
scripts/tests/run_renderer_selftest.sh     # builds if needed, renders pages, runs tests
```

Outputs live in `build/renderer_host/`:

* `renderer_selftest.exe` — headless renderer CLI. `--html FILE --width W --height H --out OUT.png` renders one frame; also supports `--url`, `--scale`, `--zoom`, `--scroll-y`, `--content-type`, `--no-images`, `--no-script`, `--dump-text`. It loads only local `file://` resources (no network), resolves CSS/images/fonts through the same `neko_resource_fn` contract the browser uses, and prints `RENDER_OK ...` with encoding/title/content size/scroll/device size/command count.
* `renderer_interaction_test.exe` — public API interaction assertions (autofocus, typing/maxlength, DOM attribute sync, checkbox click, GET form submit, link click, find, selection, inner scroll via wheel, page scroll/anchor, dirty rects, device scale, zoom, DOM mutation/rebuild, resize). Prints `INTERACTION_RESULT passed=N failed=M`, exit 0 when all pass.
* `tab_thread_host_test.exe FILE_URL` — builds `renderer/tab_thread.c` with `-DNEKO_TAB_DISABLE_JS` and drives it through real `shell_ipc.h` queues; verifies title/url/loading/frame messages, `BIN_SCROLL` and `BIN_RESIZE`. Prints `TAB_THREAD_SMOKE_OK`.

Reduced pages (`tests/browser/reduced/`):

| Page | Covers |
| --- | --- |
| `smoke.html` | Chinese/Latin text, Noto Sans SC, rounded border, gradient |
| `baidu_like.html` | search box/button, nav links, sprite background-position, results, pagination, fixed sidebar |
| `bing_like.html` | full-width cover background image, gradient overlay, centered shadow card, CSS grid tiles, radial gradient |
| `bilibili_like.html` | sticky header, CSS variables, `repeat(auto-fill, minmax())` grid, WebP/PNG/SVG covers, inline SVG `<use>`/currentColor (same SVG), two-line card titles |
| `zhihu_like.html` | fixed top bar, SSR article typography, inline code, blockquote, avatar background, fixed login card, SVG icon (cross-SVG use is a known limitation) |
| `forms.html` | input types, placeholder/autofocus/maxlength/disabled/readonly, textarea, select (single/multiple/size), checkboxes/radios, buttons, submit/reset |
| `css_showcase.html` | var/calc/min/max/clamp, flex/grid, radius/shadow/transforms/opacity, multiple backgrounds, sprite, object-fit/aspect-ratio, ellipsis (known gap), overflow:auto, tables, float, lists, `:is/:where/:not/:nth-of-type`, `@supports`, `@media` |
| `scroll_page.html` | page scroll, fixed top bar and dock, inner overflow scrollers (wheel routing), horizontal overflow |
| `encoding_gbk_meta.html` / `encoding_gbk_fallback.html` / `encoding_utf8_bom.html` | charset sniffing (GBK meta, zh-CN GB18030 fallback, UTF-8 BOM) |

`assets/` contains original, procedurally generated images created by
`scripts/tests/gen_reduced_assets.py` (Pillow). The rendered PNGs are written to
`build/renderer_host/out/` and are not committed.

The host renderer is verified only against these self-authored pages; it does
not claim real-site fidelity. See `apps/browser/renderer/README.md` for the
feature matrix and remaining limitations.
