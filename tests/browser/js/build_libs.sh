#!/usr/bin/env bash
# Build QuickJS-NG 0.18.0 + Lexbor 2.7.0 + the Neko JS platform (NIDL bindings,
# host integration, Web APIs, runtime bytecode) for host tests.
# Usage: bash tests/browser/js/build_libs.sh [--force]
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
BUILD="$HERE/.build"
CC="${CC:-gcc}"
AR="${AR:-ar}"
QJS="$ROOT/apps/browser/third_party/quickjs"
LEX="$ROOT/apps/browser/third_party/lexbor/source"
JS="$ROOT/apps/browser/js"
MINIZ="$ROOT/apps/browser/third_party/miniz"
mkdir -p "$BUILD/qjs" "$BUILD/lexbor" "$BUILD/nekojs"
FORCE=0
[ "${1:-}" = "--force" ] && FORCE=1

needs_build() { [ "$FORCE" = 1 ] || [ ! -f "$2" ] || [ "$1" -nt "$2" ]; }

# ---------------- QuickJS ----------------
QJS_CFLAGS="-O1 -g -fno-strict-aliasing -I$QJS"
for s in quickjs libregexp libunicode dtoa; do
  src="$QJS/$s.c"; obj="$BUILD/qjs/$s.o"
  if needs_build "$src" "$obj"; then
    echo "[qjs] $s.c"
    $CC $QJS_CFLAGS -c "$src" -o "$obj"
  fi
done
rm -f "$BUILD/libquickjs.a"
$AR rcs "$BUILD/libquickjs.a" "$BUILD/qjs/quickjs.o" "$BUILD/qjs/libregexp.o" \
  "$BUILD/qjs/libunicode.o" "$BUILD/qjs/dtoa.o"

# ---------------- Lexbor ----------------
LEX_CFLAGS="-O1 -g -DLXB_STATIC -I$LEX"
compile_lexbor() {
  src="$1"; obj="$2"
  if [ "$FORCE" = 1 ] || [ ! -f "$obj" ] || [ "$src" -nt "$obj" ]; then
    $CC $LEX_CFLAGS -c "$src" -o "$obj"
  fi
}
export -f compile_lexbor
export CC LEX_CFLAGS FORCE
# Windows port files are not buildable on Linux/macOS; only the POSIX memory
# allocator port is needed (matching the renderer host build).
{
  find "$LEX/lexbor" -name '*.c' ! -path '*/ports/*' -print0
  printf '%s\0' "$LEX/lexbor/ports/posix/lexbor/core/memory.c"
} | xargs -0 -P "${JOBS:-24}" -I{} bash -c '
  src="$1"
  rel="${src#'"$LEX"'/lexbor/}"
  obj="'"$BUILD"'/lexbor/$(echo "$rel" | sed "s|/|__|g; s|\\.c$|\\.o|")"
  compile_lexbor "$src" "$obj" || { echo "lexbor compile failed: $src" >&2; exit 1; }
' _ {}
rm -f "$BUILD/liblexbor.a"
# shellcheck disable=SC2046
$AR rcs "$BUILD/liblexbor.a" "$BUILD"/lexbor/*.o

# ---------------- Neko JS platform ----------------
NEKO_CFLAGS="-std=gnu11 -O1 -g -fno-strict-aliasing -DLXB_STATIC -I$JS -I$LEX -I$QJS -I$MINIZ"
NEKO_SRCS="bindings_core.c qjs_host.c event_loop.c module_loader.c bytecode_cache.c
events.c dom_core.c dom_bindings.c html_bindings.c document_bindings.c url_encoding.c
web_apis.c fetch_xhr.c observers.c script_loader.c bindings/neko_bindings_generated.c
runtime/neko_runtime_source.c"
NEKO_OBJS=""
for s in $NEKO_SRCS; do
  obj="$BUILD/nekojs/$(echo "$s" | sed 's|/|__|g; s|\.c$|.o|')"
  NEKO_OBJS="$NEKO_OBJS $obj"
  if needs_build "$JS/$s" "$obj" || [ "$JS/bindings/neko_bindings_generated.h" -nt "$obj" ] || \
     [ "$JS/neko_js_internal.h" -nt "$obj" ] || [ "$JS/neko_js.h" -nt "$obj" ]; then
    echo "[nekojs] $s"
    $CC $NEKO_CFLAGS -c "$JS/$s" -o "$obj"
  fi
done
rm -f "$BUILD/libnekojs.a"
# shellcheck disable=SC2086
$AR rcs "$BUILD/libnekojs.a" $NEKO_OBJS
# miniz: needed by qjs_host.c to inflate the embedded runtime shim sources
if needs_build "$MINIZ/miniz.c" "$BUILD/nekojs/third_party__miniz.o"; then
  echo "[nekojs] third_party/miniz.c"
  $CC -std=gnu11 -O1 -g -fno-strict-aliasing -DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DMINIZ_NO_ARCHIVE_APIS -I"$MINIZ" -c "$MINIZ/miniz.c" -o "$BUILD/nekojs/third_party__miniz.o"
fi
$AR r "$BUILD/libnekojs.a" "$BUILD/nekojs/third_party__miniz.o"
echo "[build_libs] done: $BUILD/libnekojs.a $BUILD/libquickjs.a $BUILD/liblexbor.a"
