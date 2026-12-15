#!/usr/bin/env bash
#
# Build the Pixel Neko OS PXE mimalloc library (PXE_RUNTIME=posix, opt-in).
#
# Sources:
#   apps/browser/third_party/mimalloc/src/static.c   mimalloc 3.7.2 (MIT) with
#                                                    the PXE primitive backend
#                                                    src/prim/pxe/prim.c
#   sdk/libc/mimalloc/pxe_mimalloc.c                <pxe/mimalloc.h> stats/trim glue
#
# Output:
#   sdk/lib/libmimalloc_pxe.a   (mimalloc_pxe.o + pxe_mimalloc.o)
#
# Link it BEFORE sdk/lib/libpxec.a for a POSIX app to use mimalloc as the C and
# C++ allocator (see sdk/libc/mimalloc/README.md and the PXE_ALLOC=mimalloc hook
# reported for sdk/pxe_app.mk).
#
# Environment:
#   PXE_CC         compiler (default: CC, then clang/gcc).  A clang wrapper such
#                  as sdk/libc/build.sh's clang.sh (already adding --target) works.
#   AR             archiver (default: llvm-ar, then ar)
#   MIMALLOC_DIR   vendored mimalloc tree (default: <repo>/apps/browser/third_party/mimalloc)
#   OUT_LIB        output archive (default: <sdk>/lib/libmimalloc_pxe.a)
#   PXE_BUILD_DIR  build directory base (default: <sdk>/lib/build)
#
# Windows/MSYS example (same setup as sdk/libc/README.md):
#   export PATH=/c/msys64/usr/bin:/c/temp/dsh-tools:$PATH
#   export PXE_CC=clang.sh AR=ar
#   bash sdk/libc/mimalloc/build.sh
#
# Linux CI:
#   sudo apt-get install -y clang lld binutils
#   bash sdk/libc/mimalloc/build.sh
#
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SDK="$(cd "$HERE/../.." && pwd)"
REPO="$(cd "$SDK/.." && pwd)"

MIMALLOC_DIR="${MIMALLOC_DIR:-$REPO/apps/browser/third_party/mimalloc}"
OUT_LIB="${OUT_LIB:-$SDK/lib/libmimalloc_pxe.a}"
BUILD_BASE="${PXE_BUILD_DIR:-$SDK/lib/build}"
OBJ="${BUILD_BASE}/mimalloc"

if [ ! -f "$MIMALLOC_DIR/src/static.c" ] || [ ! -f "$MIMALLOC_DIR/include/mimalloc.h" ]; then
    echo "[mimalloc] missing vendored source under $MIMALLOC_DIR" >&2
    exit 1
fi

PXE_CC="${PXE_CC:-${CC:-}}"
if [ -z "$PXE_CC" ]; then
    if command -v clang >/dev/null 2>&1; then PXE_CC=clang; else PXE_CC=gcc; fi
fi
if [ -z "${AR:-}" ]; then
    if command -v llvm-ar >/dev/null 2>&1; then AR=llvm-ar; else AR=ar; fi
fi

TARGET_FLAGS=()
case "$(basename "$PXE_CC")" in
    clang*|*clang.exe|*clang.sh) TARGET_FLAGS+=(--target=x86_64-unknown-elf) ;;
esac

mkdir -p "$OBJ" "$(dirname "$OUT_LIB")"

INCLUDES=(
    -I"$MIMALLOC_DIR/include"
    -I"$SDK/posix/include"
    -I"$SDK/include"
    -I"$SDK/libc/include"
    -I"$SDK/libc/pxe"
    -I"$SDK/libpxe"
)

# Same target properties as sdk/libc/build.sh: Ring 3, PIE/PIC, core2 + SSE2,
# freestanding picolibc headers.  -DNDEBUG selects mimalloc's release defaults
# (assertions off; MI_STATS=1 statistics stay enabled).
COMMON_FLAGS=(
    "${TARGET_FLAGS[@]}"
    -m64 -march=core2 -msse2 -mno-red-zone
    -fPIC -fno-plt -fvisibility=hidden
    -ffreestanding -nostdlib -fno-builtin -fno-stack-protector
    -std=gnu11 -O2 -DNDEBUG -D_GNU_SOURCE
    "${INCLUDES[@]}"
)

# NOTE: clang.sh wrappers already pass --target; passing it twice is harmless.
MIMALLOC_FLAGS=(
    -DMI_PXE=1
    -DMI_STATIC_LIB
    -DMI_MALLOC_OVERRIDE
    -DMI_NO_CXX_NEW_HANDLER=1
    -DMI_TLS_MODEL_PTHREADS=1
    -DMI_USE_PTHREADS=1
    -DMI_HAS_UNISTDH=0
    -DMI_NO_PTHREAD_ATFORK=1
    -Wno-attribute-alias
)

echo "[mimalloc] CC $MIMALLOC_DIR/src/static.c"
"$PXE_CC" "${COMMON_FLAGS[@]}" "${MIMALLOC_FLAGS[@]}" \
    -c "$MIMALLOC_DIR/src/static.c" -o "$OBJ/mimalloc_pxe.o"

echo "[mimalloc] CC $HERE/pxe_mimalloc.c"
"$PXE_CC" "${COMMON_FLAGS[@]}" -Wall -Wextra \
    -c "$HERE/pxe_mimalloc.c" -o "$OBJ/pxe_mimalloc.o"

echo "[mimalloc] creating $(basename "$OUT_LIB")"
rm -f "$OBJ/mimalloc_out.a"
( cd "$OBJ" && "$AR" rcs mimalloc_out.a mimalloc_pxe.o pxe_mimalloc.o )
mv -f "$OBJ/mimalloc_out.a" "$OUT_LIB"

echo "[mimalloc] outputs:"
ls -l "$OUT_LIB"
