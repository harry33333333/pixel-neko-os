#!/usr/bin/env bash
#
# Build LLVM libc++ 19.1.7 + libc++abi for Pixel Neko OS Ring 3 PXE.
#
# Outputs:
#   sdk/lib/libcxx.a     libc++ (containers, strings, algorithms, RTTI helpers)
#   sdk/lib/libcxxabi.a  libc++abi typeinfo/guard/new-delete + PXE support glue
#
# Configuration: freestanding x86_64 PXE, -fno-exceptions -frtti, no threads,
# no localization/wide chars/filesystem/timezone/random device (see
# sdk/libcxx/include/__config_site).  Exceptions are abort-only in Phase A1;
# libunwind sources are vendored under sdk/libcxx/llvm/libunwind but not built
# or linked until the unwinder/EH frame model is supported by the PXE loader.
#
# Environment:
#   CXX        compiler (default: clang++ if available, else g++)
#   AR         archiver (default: ar)
#   EXTRA_CXXFLAGS
#
# Debian/Ubuntu CI: clang (or g++ for the headers) + binutils.  We recommend
# clang because build.sh adds --target=x86_64-unknown-elf for clang, keeping
# host /usr/include headers out of the freestanding build.
#
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SDK="$(cd "$HERE/.." && pwd)"
LIBDIR="$SDK/lib"
BUILD_BASE="${PXE_BUILD_DIR:-$LIBDIR/build}"
OBJ="$BUILD_BASE/obj_libcxx"
AR="${AR:-ar}"

LIBCXX="$HERE/llvm/libcxx"
LIBCXXABI="$HERE/llvm/libcxxabi"
OVERLAY="$HERE/include"
C_INC="$SDK/libc/include"

CXX="${CXX:-}"
if [ -z "$CXX" ]; then
    if command -v clang++ >/dev/null 2>&1; then
        CXX=clang++
    else
        CXX="${CXX:-g++}"
    fi
fi
TARGET_FLAGS=()
case "$(basename "$CXX")" in
    clang*|*clang++*|*clangxx*) TARGET_FLAGS+=(--target=x86_64-unknown-elf) ;;
esac

CXXFLAGS=(
    -m64 -march=core2 -msse2 -mno-red-zone
    -fPIC -fno-plt -fvisibility=hidden
    -ffreestanding -fno-stack-protector
    -std=gnu++20 -O2 -fno-exceptions -frtti -D_GNU_SOURCE
    -nostdinc++
    -isystem "$OVERLAY"
    -isystem "$LIBCXX/include"
    -isystem "$C_INC"
    -I "$LIBCXX/src"
    -I "$LIBCXXABI/include"
    -I "$LIBCXXABI/src"
    ${EXTRA_CXXFLAGS:-}
)

rm -rf "$OBJ"
mkdir -p "$OBJ/libcxx" "$OBJ/libcxxabi" "$LIBDIR"

# Minimal libc++ core that litehtml / curl / browser code needs.  Files that
# require locale, iostream/locale, filesystem, threads, exception unwinding or
# unsupported platform facilities are intentionally omitted.
LIBCXX_SRCS=(
    algorithm any bind call_once charconv chrono error_category functional
    hash legacy_pointer_safety memory memory_resource new_handler new_helpers
    optional print stdexcept string system_error typeinfo valarray variant
    vector verbose_abort
    ryu/d2fixed ryu/d2s ryu/f2s
)

for f in "${LIBCXX_SRCS[@]}"; do
    name="$(printf '%s' "$f" | tr '/' '_')"
    echo "[libcxx] CXX $f.cpp"
    "$CXX" "${TARGET_FLAGS[@]}" "${CXXFLAGS[@]}" -c "$LIBCXX/src/$f.cpp" -o "$OBJ/libcxx/$name.o"
done

LIBCXXABI_SRCS=(
    abort_message stdlib_new_delete stdlib_exception stdlib_typeinfo
    private_typeinfo cxa_guard
)

for f in "${LIBCXXABI_SRCS[@]}"; do
    echo "[libcxx] CXX(abi) $f.cpp"
    "$CXX" "${TARGET_FLAGS[@]}" "${CXXFLAGS[@]}" -D_LIBCXXABI_HAS_NO_THREADS \
        -c "$LIBCXXABI/src/$f.cpp" -o "$OBJ/libcxxabi/$f.o"
done

echo "[libcxx] CXX support glue"
"$CXX" "${TARGET_FLAGS[@]}" "${CXXFLAGS[@]}" -c "$HERE/pxe/cxx_support.cpp" -o "$OBJ/libcxxabi/cxx_support.o"

rm -f "$LIBDIR/libcxx.a" "$LIBDIR/libcxxabi.a"
"$AR" rcs "$LIBDIR/libcxx.a" "$OBJ"/libcxx/*.o
"$AR" rcs "$LIBDIR/libcxxabi.a" "$OBJ"/libcxxabi/*.o

echo "[libcxx] outputs:"
ls -l "$LIBDIR/libcxx.a" "$LIBDIR/libcxxabi.a"
