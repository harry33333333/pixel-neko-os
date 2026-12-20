#!/usr/bin/env bash
# CI-ready host test runner for the Neko Browse v3 JavaScript platform.
#
# Usage:
#   bash tests/browser/js/run_all.sh            # regenerate shims, build, run all tests
#   bash tests/browser/js/run_all.sh --clean    # remove scratch/build outputs first
#   bash tests/browser/js/run_all.sh test_dom   # build and run only named test(s)
#
# Requirements: bash, gcc (C11), ar, python3, zlib (Python stdlib). No QEMU needed.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
B="$HERE/.build"
CC="${CC:-gcc}"
JOBS="${JOBS:-24}"
if [ "${1:-}" = "--clean" ]; then
  rm -rf "$B"
  shift
fi
mkdir -p "$B"

echo "== 1/4 regenerate runtime shim table (source-deflate) =="
python3 "$ROOT/apps/browser/js/tools/precompile_runtime.py"

echo "== 2/4 build QuickJS + Lexbor + Neko JS platform libs =="
JOBS="$JOBS" CC="$CC" bash "$HERE/build_libs.sh"

if [ "$#" -gt 0 ]; then
  TESTS=("$@")
else
  TESTS=(test_smoke test_quickjs test_dom test_event_loop test_string_dom)
fi

echo "== 3/4 compile tests =="
for t in "${TESTS[@]}"; do
  "$CC" -std=gnu11 -O0 -g -I "$HERE" -I "$ROOT/apps/browser/js" \
    -I "$ROOT/apps/browser/third_party/lexbor/source" \
    -I "$ROOT/apps/browser/third_party/quickjs" \
    "$HERE/$t.c" "$B/libnekojs.a" "$B/libquickjs.a" "$B/liblexbor.a" -lm -o "$B/$t"
done

echo "== 4/4 run tests =="
failed=0
for t in "${TESTS[@]}"; do
  if "$B/$t"; then :; else failed=1; fi
done
if [ "$failed" -ne 0 ]; then
  echo "JS host tests: FAILED" >&2
  exit 1
fi
echo "JS host tests: all passed"
