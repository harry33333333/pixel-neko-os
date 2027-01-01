#!/usr/bin/env bash
#
# Build the Pixel Neko OS Ring 3 POSIX C runtime (picolibc 1.8.10 + PXE glue).
#
# Outputs:
#   sdk/libc/include/          generated + installed picolibc headers (tracked)
#   sdk/lib/libpxec.a          picolibc + PXE syscall glue + pthread + bsdsock +
#                              the PXE runtime objects (runtime_r3/thread/gfx/str)
#
# Environment:
#   PICOLIBC_CC / PICOLIBC_AR / PICOLIBC_RANLIB  cross tools for picolibc
#   PXE_CC                                        compiler for the glue (may be a wrapper)
#   AR                                            archiver (GNU ar or llvm-ar; MRI is used
#                                                 with paths relative to the build dir)
#   CMAKE / CMAKE_GENERATOR / CMAKE_MAKE_PROGRAM  CMake selection
#   JOBS                                          parallel build jobs
#
# Linux CI (Debian/Ubuntu):
#   sudo apt-get install -y clang lld cmake ninja-build binutils
#   bash sdk/libc/build.sh
#
# Windows/MSYS local build (paths may be adapted):
#   export PATH=/c/msys64/usr/bin:/c/temp/dsh-tools:$PATH
#   export PICOLIBC_CC="C:/temp/llvm/clang+llvm-23.1.7-x86_64-pc-windows-msvc/bin/clang.exe"
#   export PICOLIBC_AR="C:/temp/llvm/clang+llvm-23.1.7-x86_64-pc-windows-msvc/bin/llvm-ar.exe"
#   export PICOLIBC_RANLIB="C:/temp/llvm/clang+llvm-23.1.7-x86_64-pc-windows-msvc/bin/llvm-ranlib.exe"
#   export PXE_CC=clang.sh AR=ar   # or AR=ar.sh (llvm-ar wrapper) — both work
#   export CMAKE=/c/temp/cmake/cmake-3.31.6-windows-x86_64/bin/cmake.exe
#   export CMAKE_GENERATOR=Ninja CMAKE_MAKE_PROGRAM=C:/temp/ninja/ninja.exe
#   bash sdk/libc/build.sh
#
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SDK="$(cd "$HERE/.." && pwd)"
LIBDIR="$SDK/lib"
BUILD_BASE="${PXE_BUILD_DIR:-$LIBDIR/build}"
PICO_BUILD="$BUILD_BASE/picolibc"
OBJ="$BUILD_BASE/obj_libc"
INCLUDE_OUT="$HERE/include"
JOBS="${JOBS:-4}"
PICOLIBC_AR="${PICOLIBC_AR:-}"
PICOLIBC_RANLIB="${PICOLIBC_RANLIB:-}"

mkdir -p "$LIBDIR" "$BUILD_BASE" "$OBJ" "$INCLUDE_OUT"

to_cmake_path() {
    if command -v cygpath >/dev/null 2>&1; then
        cygpath -m "$1" 2>/dev/null || printf '%s' "$1"
    else
        printf '%s' "$1"
    fi
}

# If the configured compiler is a wrapper shell script (e.g. C:/temp/dsh-tools/
# clang.sh: exec "/c/.../clang.exe" --target=... "$@"), unwrap it to the real
# compiler executable so CMake on Windows can use it directly.
unwrap_tool() {
    local t="$1" p real
    if [ -f "$t" ]; then
        p="$t"
    elif command -v "$t" >/dev/null 2>&1; then
        p="$(command -v "$t")"
    else
        printf '%s' "$t"
        return 0
    fi
    if [ -f "$p" ] && head -n 1 "$p" 2>/dev/null | grep -q '^#!'; then
        real="$(sed -n 's/^[[:space:]]*exec[[:space:]]*"\([^"]*\)".*/\1/p' "$p" | head -n 1)"
        if [ -n "$real" ] && [ -e "$real" ]; then
            printf '%s' "$real"
            return 0
        fi
    fi
    printf '%s' "$t"
}

# ---------------------------------------------------------------- picolibc ----
CMAKE="${CMAKE:-cmake}"

RAW_CC="${PICOLIBC_CC:-}"
if [ -z "$RAW_CC" ]; then
    if [ -n "${CC:-}" ] && command -v "$CC" >/dev/null 2>&1; then
        RAW_CC="$CC"
    elif command -v clang >/dev/null 2>&1; then
        RAW_CC=clang
    else
        RAW_CC="${CC:-gcc}"
    fi
fi
CC_REAL_SHELL="$(unwrap_tool "$RAW_CC")"
PICOLIBC_CC="$(to_cmake_path "$CC_REAL_SHELL")"
IS_CLANG=0
case "$(basename "$CC_REAL_SHELL")" in
    clang*|*clang.exe|*clang++) IS_CLANG=1 ;;
esac

# Auto-detect llvm-ar/llvm-ranlib next to clang (typical Windows LLVM layout).
if [ -z "${PICOLIBC_AR:-}" ] && [ "$IS_CLANG" = 1 ]; then
    cand="$(dirname "$CC_REAL_SHELL")/llvm-ar.exe"
    [ -x "$cand" ] && PICOLIBC_AR="$(to_cmake_path "$cand")"
fi
if [ -z "${PICOLIBC_RANLIB:-}" ] && [ "$IS_CLANG" = 1 ]; then
    cand="$(dirname "$CC_REAL_SHELL")/llvm-ranlib.exe"
    [ -x "$cand" ] && PICOLIBC_RANLIB="$(to_cmake_path "$cand")"
fi

PICO_CFLAGS="-fPIC -ffreestanding -mno-red-zone -march=core2 -msse2 -O2"
GENERATOR="${CMAKE_GENERATOR:-}"
MAKE_PROGRAM="${CMAKE_MAKE_PROGRAM:-}"
if [ -z "$GENERATOR" ]; then
    case "$(uname -s 2>/dev/null || echo unknown)" in
        MINGW*|MSYS*|CYGWIN*) : ;;  # let CMake pick; set CMAKE_GENERATOR explicitly on Windows
        *) if command -v ninja >/dev/null 2>&1; then GENERATOR=Ninja; fi ;;
    esac
fi
if [ -z "$MAKE_PROGRAM" ] && [ "$GENERATOR" = "Ninja" ]; then
    if command -v ninja >/dev/null 2>&1; then
        MAKE_PROGRAM="$(to_cmake_path "$(command -v ninja)")"
    fi
fi

SIG="$PICOLIBC_CC|$PICOLIBC_AR|$PICOLIBC_RANLIB|$PICO_CFLAGS|$GENERATOR|$MAKE_PROGRAM"
if [ ! -f "$PICO_BUILD/.pxe_config_sig" ] ||
   [ "$(cat "$PICO_BUILD/.pxe_config_sig" 2>/dev/null || true)" != "$SIG" ]; then
    rm -rf "$PICO_BUILD"
fi

configure_pico() {
    local args=(
        -S "$HERE/picolibc" -B "$PICO_BUILD"
        -DCMAKE_SYSTEM_NAME=Generic
        -DCMAKE_SYSTEM_PROCESSOR=x86_64
        -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY
        -DCMAKE_C_COMPILER="$PICOLIBC_CC"
        -DCMAKE_ASM_COMPILER="$PICOLIBC_CC"
        -DCMAKE_C_FLAGS="$PICO_CFLAGS"
        -D__GLOBAL_ERRNO=ON
        -D__THREAD_LOCAL_STORAGE=OFF
        -D__SINGLE_THREAD=ON
        -D__TINY_STDIO=ON
        -D__MB_CAPABLE=OFF
        -D__IO_FLOAT=ON
        -D__IO_LONG_LONG=ON
        -D__IO_MINIMAL_LONG_LONG=ON
        -DPOSIX_CONSOLE=ON
        -DTESTS=OFF
    )
    if [ "$IS_CLANG" = 1 ]; then
        args+=(
            -DCMAKE_C_COMPILER_TARGET=x86_64-unknown-elf
            -DCMAKE_ASM_COMPILER_TARGET=x86_64-unknown-elf
        )
    fi
    [ -n "${PICOLIBC_AR:-}" ] && args+=("-DCMAKE_AR=$PICOLIBC_AR")
    [ -n "${PICOLIBC_RANLIB:-}" ] && args+=("-DCMAKE_RANLIB=$PICOLIBC_RANLIB")
    [ -n "$GENERATOR" ] && args+=(-G "$GENERATOR")
    [ -n "$MAKE_PROGRAM" ] && args+=("-DCMAKE_MAKE_PROGRAM=$MAKE_PROGRAM")
    "$CMAKE" "${args[@]}"
}

if [ ! -f "$PICO_BUILD/CMakeCache.txt" ] ||
   { [ ! -f "$PICO_BUILD/build.ninja" ] && [ ! -f "$PICO_BUILD/Makefile" ]; }; then
    echo "[libc] configuring picolibc ($PICOLIBC_CC)"
    if ! configure_pico; then
        echo "[libc] configure failed, retrying from a clean picolibc build directory"
        rm -rf "$PICO_BUILD"
        configure_pico
    fi
    printf '%s' "$SIG" > "$PICO_BUILD/.pxe_config_sig"
fi
echo "[libc] building picolibc"
"$CMAKE" --build "$PICO_BUILD" --parallel "$JOBS"

# Install the generated header tree (picolibc.h, newlib.h, sys/*, ...).
rm -rf "$INCLUDE_OUT"
mkdir -p "$INCLUDE_OUT"
cp -R "$PICO_BUILD/picolibc/include/." "$INCLUDE_OUT/"

# ------------------------------------------------------------- PXE objects ----
PXE_CC="${PXE_CC:-${CC:-}}"
if [ -z "$PXE_CC" ]; then
    if command -v clang >/dev/null 2>&1; then PXE_CC=clang; else PXE_CC=gcc; fi
fi
AR="${AR:-ar}"
GLUE_TARGET_FLAGS=()
case "$(basename "$PXE_CC")" in
    clang*|*clang.exe|*clangxx*) GLUE_TARGET_FLAGS+=(--target=x86_64-unknown-elf) ;;
esac
CFLAGS=(
    "${GLUE_TARGET_FLAGS[@]}"
    -m64 -march=core2 -msse2 -mno-red-zone
    -fPIC -fno-plt -fvisibility=hidden
    -ffreestanding -nostdlib -fno-builtin -fno-stack-protector
    -std=gnu11 -O2 -Wall -Wextra -D_GNU_SOURCE
    -I"$SDK/posix/include" -I"$SDK/include" -I"$HERE/include" -I"$HERE/pxe" -I"$SDK/libpxe"
)

compile_c() {
    local src="$1" out="$2"; shift 2
    echo "[libc] CC $src"
    "$PXE_CC" "${CFLAGS[@]}" "$@" -c "$src" -o "$OBJ/$out"
}

# PXE runtime split out of libpxe_r3.a.  The whole-file macros give this copy
# private allocator symbols so it can coexist with picolibc's malloc/free and
# the public malloc in libpxe_r3.a is never pulled into a POSIX app.
compile_c "$SDK/libpxe/runtime_r3.c" runtime_r3_posix.o \
    -Dmalloc=__pxe_rt_malloc -Dfree=__pxe_rt_free \
    -Dcalloc=__pxe_rt_calloc -Drealloc=__pxe_rt_realloc
compile_c "$SDK/libpxe/thread.c" thread_posix.o
compile_c "$SDK/libpxe/gfx.c" gfx_posix.o
compile_c "$SDK/libpxe/gfx_blit_sse2.c" gfx_blit_sse2_posix.o
compile_c "$SDK/libpxe/file_dialog.c" file_dialog_posix.o
compile_c "$SDK/libpxe/theme.c" theme_posix.o

FT_DIR="$SDK/../third_party/freetype"
FT_FLAGS=(
    -DFT2_BUILD_LIBRARY -DNEKO_FT_USER
    -I"$FT_DIR/neko" -I"$FT_DIR/include"
    -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function -Wno-unused-variable
)
compile_c "$SDK/libpxe/gfx_ttf.c" gfx_ttf_posix.o -I"$FT_DIR/neko" -I"$FT_DIR/include"
compile_c "$FT_DIR/src/base/ftbase.c" ft_base_posix.o "${FT_FLAGS[@]}"
compile_c "$FT_DIR/src/base/ftinit.c" ft_init_posix.o "${FT_FLAGS[@]}"
compile_c "$FT_DIR/src/base/ftbitmap.c" ft_bitmap_posix.o "${FT_FLAGS[@]}"
compile_c "$FT_DIR/src/truetype/truetype.c" ft_truetype_posix.o "${FT_FLAGS[@]}"
compile_c "$FT_DIR/src/sfnt/sfnt.c" ft_sfnt_posix.o "${FT_FLAGS[@]}"
compile_c "$FT_DIR/src/smooth/smooth.c" ft_smooth_posix.o "${FT_FLAGS[@]}"
compile_c "$FT_DIR/src/autofit/autofit.c" ft_autofit_posix.o "${FT_FLAGS[@]}"
compile_c "$FT_DIR/neko/ftsystem_neko.c" ft_system_posix.o "${FT_FLAGS[@]}"
NASM="${NASM:-nasm}"
echo "[libc] NASM $FT_DIR/neko/ft_setjmp_x64.asm"
"$NASM" -f elf64 -o "$OBJ/ft_setjmp_posix.o" "$FT_DIR/neko/ft_setjmp_x64.asm"
# str.c also provides memcpy/snprintf/...; rename those so picolibc owns the
# standard C names and only the utf8_* helpers are exported from this copy.
compile_c "$SDK/libpxe/str.c" str_posix.o \
    -Dmemcpy=__pxe_str_memcpy -Dmemmove=__pxe_str_memmove -Dmemset=__pxe_str_memset \
    -Dmemcmp=__pxe_str_memcmp -Dstrlen=__pxe_str_strlen -Dstrcpy=__pxe_str_strcpy \
    -Dstrncpy=__pxe_str_strncpy -Dstrcat=__pxe_str_strcat -Dstrcmp=__pxe_str_strcmp \
    -Dstrncmp=__pxe_str_strncmp -Dstrcasecmp=__pxe_str_strcasecmp \
    -Dstrchr=__pxe_str_strchr -Dstrrchr=__pxe_str_strrchr \
    -Dvsnprintf=__pxe_str_vsnprintf -Dsnprintf=__pxe_str_snprintf

compile_c "$HERE/pxe/pxe_posix.c" pxe_posix.o
compile_c "$HERE/pxe/compiler_rt.c" compiler_rt.o
compile_c "$SDK/libpxe/pthread.c" pthread.o
compile_c "$SDK/libpxe/bsdsock.c" bsdsock.o

# ---------------------------------------------------------------- archive ----
echo "[libc] creating libpxec.a"
# Make a private copy of picolibc's archive with the few conflicting members
# removed:
#  - picosbrk.c: uses a linker-script heap; the PXE glue provides sbrk()
#  - strtold.c/atold_engine.c: long-double parsing needs compiler-rt builtins;
#    the PXE glue provides a double-precision strtold().
PICO_LIBC="$OBJ/picolibc_pxe.a"
cp "$PICO_BUILD/libc.a" "$PICO_LIBC"
"$AR" d "$PICO_LIBC" picosbrk.c.obj >/dev/null 2>&1 || true
"$AR" d "$PICO_LIBC" strtold.c.obj atold_engine.c.obj >/dev/null 2>&1 || true

# Use a relative-path MRI script inside $OBJ so both GNU ar (Linux/MSYS) and
# llvm-ar wrappers work (llvm-ar does not understand MSYS /d/... paths inside
# MRI scripts).
rm -f "$LIBDIR/libpxec.a" "$OBJ/libpxec_out.a"
MRI="$OBJ/libpxec.mri"
{
    echo "CREATE libpxec_out.a"
    for o in pxe_posix.o compiler_rt.o pthread.o bsdsock.o runtime_r3_posix.o thread_posix.o gfx_posix.o gfx_blit_sse2_posix.o file_dialog_posix.o theme_posix.o gfx_ttf_posix.o ft_base_posix.o ft_init_posix.o ft_bitmap_posix.o ft_truetype_posix.o ft_sfnt_posix.o ft_smooth_posix.o ft_autofit_posix.o ft_system_posix.o ft_setjmp_posix.o str_posix.o; do
        echo "ADDMOD $o"
    done
    echo "ADDLIB picolibc_pxe.a"
    echo "SAVE"
    echo "END"
} > "$MRI"
( cd "$OBJ" && "$AR" -M < "$MRI" )
mv -f "$OBJ/libpxec_out.a" "$LIBDIR/libpxec.a"

echo "[libc] outputs:"
ls -l "$LIBDIR/libpxec.a"
