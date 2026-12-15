#!/usr/bin/env bash
# Build the Neko Browse v3 renderer (Phase C+D) on the host and link the
# headless renderer_selftest tool. Run from Git Bash / MSYS2:
#
#   scripts/tests/build_renderer_host.sh
#
# Output: build/renderer_host/renderer_selftest(.exe)
# Environment: CC (gcc), CXX (g++), JOBS (parallel compiles, default 8),
#              CLEAN=1 to drop the object cache.
set -u
export PATH="/usr/bin:/c/msys64/usr/bin:$PATH"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT" || exit 1

CC="${CC:-gcc}"
CXX="${CXX:-g++}"
JOBS="${JOBS:-8}"
OUT="build/renderer_host"
OBJ="$OUT/obj"
if [ "${CLEAN:-0}" = "1" ]; then rm -rf "$OBJ"; fi
mkdir -p "$OBJ" "$OUT" || exit 1

TP="apps/browser/third_party"
CINC="-Iapps/browser/renderer -I$TP/lexbor/source -I$TP/litehtml/include -I$TP/litehtml/include/litehtml \
-I$TP/stb -I$TP/plutovg/include -I$TP/plutovg/source -I$TP/plutosvg/source -I$TP/libwebp -I$TP/libwebp/src \
-I$TP/woff2/include -I$TP/woff2/src -I$TP/brotli/c/include -I$TP/libunibreak/include -I$TP/libunibreak/src"
CFLAGS="-std=gnu11 -O1 -w -DPLUTOVG_BUILD_STATIC -DPLUTOSVG_BUILD_STATIC -DSTBI_NO_THREAD_LOCALS"
CXXFLAGS="-std=c++17 -O1 -w -fno-exceptions -fno-rtti -DLITEHTML_NO_THREADS -DPLUTOVG_BUILD_STATIC -DPLUTOSVG_BUILD_STATIC"

obj_for() { printf '%s' "$1" | sed 's/[^A-Za-z0-9]/_/g'; }

compile_c() {
  src="$1"
  obj="$OBJ/$(obj_for "$src").o"
  if [ -f "$obj" ] && [ ! "$src" -nt "$obj" ]; then return 0; fi
  $CC $CFLAGS $CINC -c "$src" -o "$obj" 2>"$obj.err" || { echo "CFAIL $src"; head -20 "$obj.err"; return 1; }
  rm -f "$obj.err"
}
compile_cxx() {
  src="$1"
  obj="$OBJ/$(obj_for "$src").o"
  if [ -f "$obj" ] && [ ! "$src" -nt "$obj" ]; then return 0; fi
  $CXX $CXXFLAGS $CINC -c "$src" -o "$obj" 2>"$obj.err" || { echo "CXXFAIL $src"; head -25 "$obj.err"; return 1; }
  rm -f "$obj.err"
}
export OBJ CC CXX CFLAGS CXXFLAGS CINC
export -f obj_for compile_c compile_cxx

C_LIST="$OUT/c_sources.txt"
CXX_LIST="$OUT/cxx_sources.txt"
: > "$C_LIST"
: > "$CXX_LIST"

# --- C sources -------------------------------------------------------------
# Platform port files (ports/posix, ports/windows_nt) define the same symbols;
# they are not needed for parsing/DOM and would collide at link time.
find "$TP/lexbor/source/lexbor" -name '*.c' | grep -v '/ports/' >> "$C_LIST"
# The POSIX memory port provides lexbor_malloc/calloc/realloc/free.
echo "$TP/lexbor/source/lexbor/ports/posix/lexbor/core/memory.c" >> "$C_LIST"
find "$TP/plutovg/source" -maxdepth 1 -name '*.c' >> "$C_LIST"
echo "$TP/plutosvg/source/plutosvg.c" >> "$C_LIST"
find "$TP/libwebp/src/dec" "$TP/libwebp/src/dsp" "$TP/libwebp/src/utils" -name '*.c' \
  | grep -Ev '/(cost|enc|lossless_enc)[^/]*\.c$' >> "$C_LIST"
find "$TP/libunibreak/src" -maxdepth 1 -name '*.c' | grep -Ev '/(tests|test)[^/]*\.c$' >> "$C_LIST"
find "$TP/brotli/c/common" "$TP/brotli/c/dec" -name '*.c' >> "$C_LIST"
echo "apps/browser/renderer/doc.c" >> "$C_LIST"
echo "apps/browser/renderer/font_service.c" >> "$C_LIST"
echo "apps/browser/renderer/image_cache.c" >> "$C_LIST"
echo "apps/browser/renderer/svg.c" >> "$C_LIST"
echo "apps/browser/renderer/display_list.c" >> "$C_LIST"
echo "apps/browser/renderer/scroll.c" >> "$C_LIST"
echo "scripts/tests/renderer_selftest.c" >> "$C_LIST"
echo "scripts/tests/renderer_interaction_test.c" >> "$C_LIST"

# --- C++ sources -----------------------------------------------------------
find "$TP/litehtml/src" -maxdepth 1 -name '*.cpp' >> "$CXX_LIST"
echo "$TP/woff2/src/woff2_dec.cc" >> "$CXX_LIST"
echo "$TP/woff2/src/woff2_common.cc" >> "$CXX_LIST"
echo "$TP/woff2/src/table_tags.cc" >> "$CXX_LIST"
echo "$TP/woff2/src/variable_length.cc" >> "$CXX_LIST"
echo "$TP/woff2/src/transform.cc" >> "$CXX_LIST"
echo "$TP/woff2/src/woff2_out.cc" >> "$CXX_LIST"
echo "$TP/woff2/src/font.cc" >> "$CXX_LIST"
echo "$TP/woff2/src/glyph.cc" >> "$CXX_LIST"
echo "$TP/woff2/src/normalize.cc" >> "$CXX_LIST"
echo "apps/browser/renderer/woff2_bridge.cpp" >> "$CXX_LIST"
echo "apps/browser/renderer/url_util.cpp" >> "$CXX_LIST"
echo "apps/browser/renderer/lh_builder.cpp" >> "$CXX_LIST"
echo "apps/browser/renderer/neko_container.cpp" >> "$CXX_LIST"
echo "apps/browser/renderer/hit_test.cpp" >> "$CXX_LIST"
echo "apps/browser/renderer/forms.cpp" >> "$CXX_LIST"
echo "apps/browser/renderer/renderer.cpp" >> "$CXX_LIST"

echo "[renderer_host] compiling C sources ($(wc -l < "$C_LIST")) and C++ sources ($(wc -l < "$CXX_LIST")), jobs=$JOBS"
FAILED=0
cat "$C_LIST" | xargs -P "$JOBS" -I{} bash -c 'compile_c "$@"' _ {} || FAILED=1
cat "$CXX_LIST" | xargs -P "$JOBS" -I{} bash -c 'compile_cxx "$@"' _ {} || FAILED=1
if [ "$FAILED" != "0" ]; then echo "[renderer_host] compile failed"; exit 1; fi

EXE="$OUT/renderer_selftest.exe"
OBJS="$(find "$OBJ" -name '*.o' ! -name '*renderer_interaction_test*' | sort)"
# shellcheck disable=SC2086
$CXX -O1 -o "$EXE" $OBJS -lm 2>"$OUT/link.log" || { echo "[renderer_host] link failed:"; head -40 "$OUT/link.log"; exit 1; }
echo "[renderer_host] built $ROOT/$EXE ($(echo "$OBJS" | wc -l) objects)"

# Second executable: API interaction test (same objects minus the selftest main).
EXE2="$OUT/renderer_interaction_test.exe"
OBJS2="$(find "$OBJ" -name '*.o' ! -name '*renderer_selftest*' | sort)"
# shellcheck disable=SC2086
$CXX -O1 -o "$EXE2" $OBJS2 -lm 2>"$OUT/link_interaction.log" || { echo "[renderer_host] link failed (interaction):"; head -30 "$OUT/link_interaction.log"; exit 1; }
echo "[renderer_host] built $ROOT/$EXE2"

# Third executable: per-tab renderer thread smoke test built without the JS
# bridge (the browser build enables JS automatically via __has_include).
TABOBJ="$OUT/tab_obj"
mkdir -p "$TABOBJ"
for src in apps/browser/renderer/tab_thread.c apps/browser/ui/shell_queue.c scripts/tests/tab_thread_host_test.c; do
  obj="$TABOBJ/$(obj_for "$src").o"
  if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ]; then
    $CC $CFLAGS $CINC -DNEKO_TAB_DISABLE_JS -Iapps/browser/ui -c "$src" -o "$obj" 2>"$obj.err" || { echo "CFAIL $src"; head -20 "$obj.err"; exit 1; }
    rm -f "$obj.err"
  fi
done
EXE3="$OUT/tab_thread_host_test.exe"
OBJS3="$(find "$OBJ" -name '*.o' ! -name '*renderer_selftest*' ! -name '*renderer_interaction_test*' | sort)"
if $CXX -O1 -pthread -o "$EXE3" "$TABOBJ"/*.o $OBJS3 -lm 2>"$OUT/link_tab.log"; then
  echo "[renderer_host] built $ROOT/$EXE3"
else
  echo "[renderer_host] tab_thread_host_test not built (pthread link failed):"
  head -12 "$OUT/link_tab.log"
fi
