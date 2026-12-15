#!/usr/bin/env bash
# Render the reduced regression pages with the host renderer and run the
# API interaction test. Exit code 0 = every page rendered and all assertions
# passed. Screenshots go to build/renderer_host/out/.
#
#   scripts/tests/run_renderer_selftest.sh [--no-build]
set -u
export PATH="/usr/bin:/c/msys64/usr/bin:$PATH"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT" || exit 1
OUT="build/renderer_host/out"
mkdir -p "$OUT"
LOG="$OUT/selftest.log"
: > "$LOG"

if [ "${1:-}" != "--no-build" ]; then
  JOBS="${JOBS:-8}" bash scripts/tests/build_renderer_host.sh | tee -a "$LOG" || exit 1
fi

EXE="build/renderer_host/renderer_selftest.exe"
[ -f "$EXE" ] || EXE="build/renderer_host/renderer_selftest"
EXE2="build/renderer_host/renderer_interaction_test.exe"
[ -f "$EXE2" ] || EXE2="build/renderer_host/renderer_interaction_test"

FAIL=0
TOTAL=0
render() {
  local name="$1"; shift
  local png="$OUT/$name.png"
  local line
  line="$("$EXE" "$@" --out "$png" 2>/dev/null | grep '^RENDER_OK' | tail -1)"
  TOTAL=$((TOTAL + 1))
  if [ -z "$line" ] || [ ! -s "$png" ]; then
    echo "FAIL  $name" | tee -a "$LOG"
    FAIL=$((FAIL + 1))
  else
    echo "ok    $name  ${line}" | tee -a "$LOG"
  fi
}

R="tests/browser/reduced"
render smoke            --html "$R/smoke.html" --width 800 --height 600
render baidu_like       --html "$R/baidu_like.html" --width 980 --height 660
render baidu_like_1280  --html "$R/baidu_like.html" --width 1280 --height 720
render bing_like        --html "$R/bing_like.html" --width 980 --height 660
render bilibili_like    --html "$R/bilibili_like.html" --width 980 --height 660
render bilibili_640     --html "$R/bilibili_like.html" --width 640 --height 900
render zhihu_like       --html "$R/zhihu_like.html" --width 980 --height 660
render zhihu_scroll300  --html "$R/zhihu_like.html" --width 980 --height 660 --scroll-y 300
render forms            --html "$R/forms.html" --width 980 --height 720
render css_showcase     --html "$R/css_showcase.html" --width 980 --height 1500
render css_showcase_bot --html "$R/css_showcase.html" --width 980 --height 660 --scroll-y 1126
render css_showcase_720 --html "$R/css_showcase.html" --width 720 --height 900
render css_showcase_dpr --html "$R/css_showcase.html" --width 980 --height 1100 --scale 2
render css_showcase_zoom --html "$R/css_showcase.html" --width 980 --height 900 --zoom 1.5
render scroll_page      --html "$R/scroll_page.html" --width 980 --height 660
render scroll_page_360  --html "$R/scroll_page.html" --width 980 --height 660 --scroll-y 360
render scroll_noimg     --html "$R/bilibili_like.html" --width 980 --height 660 --no-images
render encoding_gbk     --html "$R/encoding_gbk_meta.html" --width 700 --height 260
render encoding_fallback --html "$R/encoding_gbk_fallback.html" --width 700 --height 260
render encoding_bom     --html "$R/encoding_utf8_bom.html" --width 700 --height 260

# Encoding assertions: meta GBK -> gbk, no declaration + zh-CN -> gb18030.
grep 'RENDER_OK' "$LOG" | grep -q 'encoding=gbk ' && echo "ok    encoding=gbk (meta)" | tee -a "$LOG" || { echo "FAIL  encoding=gbk (meta)" | tee -a "$LOG"; FAIL=$((FAIL+1)); }
grep 'RENDER_OK' "$LOG" | grep -q 'encoding=gb18030 ' && echo "ok    encoding=gb18030 (zh-CN fallback)" | tee -a "$LOG" || { echo "FAIL  encoding=gb18030 (zh-CN fallback)" | tee -a "$LOG"; FAIL=$((FAIL+1)); }

if [ -x "$EXE2" ]; then
  if "$EXE2" > "$OUT/interaction.log" 2>&1; then
    echo "ok    interaction test: $(grep INTERACTION_RESULT "$OUT/interaction.log")" | tee -a "$LOG"
  else
    echo "FAIL  interaction test (see $OUT/interaction.log)" | tee -a "$LOG"
    grep 'FAIL' "$OUT/interaction.log" | tee -a "$LOG"
    FAIL=$((FAIL + 1))
  fi
else
  echo "FAIL  interaction test binary missing" | tee -a "$LOG"
  FAIL=$((FAIL + 1))
fi

EXE3="build/renderer_host/tab_thread_host_test.exe"
[ -f "$EXE3" ] || EXE3="build/renderer_host/tab_thread_host_test"
if [ -x "$EXE3" ]; then
  WINPAGE="$(cygpath -m "$ROOT/tests/browser/reduced/scroll_page.html" 2>/dev/null || echo "$ROOT/tests/browser/reduced/scroll_page.html")"
  case "$WINPAGE" in
    /*) PAGE_URL="file://$WINPAGE" ;;
    *)  PAGE_URL="file:///$WINPAGE" ;;
  esac
  if "$EXE3" "$PAGE_URL" > "$OUT/tab_thread.log" 2>&1; then
    echo "ok    tab_thread host smoke: $(grep TAB_THREAD_SMOKE "$OUT/tab_thread.log")" | tee -a "$LOG"
  else
    echo "FAIL  tab_thread host smoke (see $OUT/tab_thread.log)" | tee -a "$LOG"
    tail -20 "$OUT/tab_thread.log" | tee -a "$LOG" || true
    FAIL=$((FAIL + 1))
  fi
fi

echo "SELFTEST_RESULT pages=$TOTAL failures=$FAIL" | tee -a "$LOG"
[ "$FAIL" = "0" ]
