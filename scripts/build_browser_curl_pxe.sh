#!/bin/bash
#
# Cross-build libcurl 8.24.0 + nghttp2 1.71.0 + Brotli + miniz-zlib + Mbed TLS
# for the PXE Ring 3 POSIX runtime (picolibc + bsdsock + pthread) and link a
# smoke ELF to prove there are no undefined symbols.
#
# This is a feasibility/build helper for the B1 transport spike.  Integration
# into apps/browser/Makefile (lead) should reuse the same flags and source
# lists; see apps/browser/net/README_curl_build.md.
#
# Usage (from an MSYS2/Linux shell):
#   scripts/build_browser_curl_pxe.sh
# Environment:
#   CC, AR, LD, TARGET_FLAGS, BUILD, JOBS
# Defaults are the SDK toolchain (gcc/ar/ld).  For the Windows clang cross
# check used during the spike:
#   CC=/c/temp/llvm/.../bin/clang.exe AR=ar LD=ld \
#   TARGET_FLAGS="--target=x86_64-unknown-linux-gnu" \
#   scripts/build_browser_curl_pxe.sh
set -e

case "$(uname -s)" in
  MINGW*|MSYS*) ROOT="${ROOT:-$(cd "$(dirname "$0")/.." && pwd -W)}" ;;
  *)            ROOT="${ROOT:-$(cd "$(dirname "$0")/.." && pwd)}" ;;
esac

SDK="$ROOT/sdk"
BROWSER="$ROOT/apps/browser"
NET="$BROWSER/net"
THIRD="$BROWSER/third_party"
CURL_DIR="$THIRD/curl"
NGH2_DIR="$THIRD/nghttp2"
MBED_DIR="$THIRD/mbedtls"
BROTLI_DIR="$THIRD/brotli"
MINIZ_DIR="$THIRD/miniz"
PXE_TEST="$ROOT/scripts/curl_pxe_test"
BUILD="${BUILD:-$ROOT/build/curl_pxe}"
OBJ="$BUILD/obj"

CC="${CC:-gcc}"
AR="${AR:-ar}"
LD="${LD:-ld}"
JOBS="${JOBS:-1}"
TARGET_FLAGS="${TARGET_FLAGS:-}"

echo "CC=$CC"
echo "ROOT=$ROOT"
echo "BUILD=$BUILD"

mkdir -p "$OBJ/curl" "$OBJ/nghttp2" "$OBJ/brotli" "$OBJ/mbedtls" "$OBJ/miniz" "$OBJ/browser"

# Mirrors PXE_RUNTIME=posix PXE_TARGET_CFLAGS from sdk/pxe_app.mk.
read -r -a BASE <<< "$TARGET_FLAGS -m64 -march=core2 -mno-red-zone \
  -fno-asynchronous-unwind-tables -fPIE -fno-plt -fvisibility=hidden \
  -ffreestanding -nostdlib -nostartfiles -fno-stack-protector \
  -msse2 -std=gnu11 -O2 -D_GNU_SOURCE \
  -I$SDK/posix/include -I$SDK/include -isystem $SDK/libc/include"

# Mbed TLS config for the target: same as the proposed
# compat/browser_mbedtls_config.h update (ENTROPY + CTR_DRBG +
# HARDWARE_ALT/NO_PLATFORM_ENTROPY + SESSION_TICKETS + TLS1.3 PSK modes).
read -r -a MBEDCONF <<< "-I$PXE_TEST -DMBEDTLS_CONFIG_FILE=\"curl_mbedtls_config.h\""

run_compile() {
  # usage: run_compile <out.o> <source> <extra flags...>
  local out="$1" src="$2"; shift 2
  if [ "${SKIP_EXISTING:-0}" = "1" ] && [ -f "$out" ]; then return 0; fi
  if ! "$CC" "${BASE[@]}" "$@" -c "$src" -o "$out"; then
    echo "FAILED: $src"; exit 1
  fi
}

N=0
since_report() { N=$((N + 1)); if [ $((N % 40)) -eq 0 ]; then echo "  ... $N objects"; fi; }

echo "[1/7] nghttp2"
for src in "$NGH2_DIR"/lib/*.c; do
  name="$(basename "$src" .c)"
  run_compile "$OBJ/nghttp2/$name.o" "$src" -w -DNGHTTP2_STATICLIB \
    -I"$NGH2_DIR/lib/includes" -I"$NGH2_DIR/lib" \
    -DHAVE_ARPA_INET_H=1 -DHAVE_NETINET_IN_H=1
  since_report
done

echo "[2/7] Brotli decoder"
for src in "$BROTLI_DIR"/c/common/*.c "$BROTLI_DIR"/c/dec/*.c; do
  name="$(basename "$src" .c)"
  run_compile "$OBJ/brotli/$name.o" "$src" -w -I"$BROTLI_DIR/c/include"
  since_report
done

echo "[3/7] miniz + zlib subset"
run_compile "$OBJ/miniz/miniz.o" "$MINIZ_DIR/miniz.c" -w -I"$MINIZ_DIR" \
  -DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DMINIZ_NO_ARCHIVE_APIS
run_compile "$OBJ/miniz/curl_zlib_miniz.o" "$CURL_DIR/curl_zlib_miniz.c" -w \
  -DZLIB_CONST -I"$CURL_DIR/pxe_include" -I"$MINIZ_DIR"
since_report

echo "[4/7] Mbed TLS 3.6.8 subset"
MBED_LIB="$MBED_DIR/library"
MBED_SRCS="platform.c platform_util.c error.c threading.c constant_time.c \
  bignum.c bignum_core.c bignum_mod.c bignum_mod_raw.c aes.c gcm.c ccm.c \
  chacha20.c chachapoly.c poly1305.c cipher.c cipher_wrap.c md.c sha1.c \
  sha256.c sha512.c hkdf.c pk.c pk_wrap.c pkparse.c pk_ecc.c rsa.c \
  rsa_alt_helpers.c ecdsa.c ecdh.c ecp.c ecp_curves.c asn1parse.c asn1write.c \
  oid.c base64.c pem.c x509.c x509_crt.c ssl_tls.c ssl_msg.c ssl_client.c \
  ssl_tls12_client.c ssl_tls13_client.c ssl_tls13_generic.c ssl_tls13_keys.c \
  ssl_ciphersuites.c psa_crypto.c psa_crypto_client.c psa_crypto_aead.c \
  psa_crypto_cipher.c psa_crypto_ecp.c psa_crypto_ffdh.c psa_crypto_hash.c \
  psa_crypto_mac.c psa_crypto_rsa.c psa_crypto_slot_management.c \
  psa_crypto_random.c psa_crypto_driver_wrappers_no_static.c psa_util.c \
  entropy.c ctr_drbg.c"
for name in $MBED_SRCS; do
  run_compile "$OBJ/mbedtls/${name%.c}.o" "$MBED_LIB/$name" -w \
    -I"$MBED_DIR/include" "${MBEDCONF[@]}"
  since_report
done

echo "[5/7] libcurl 8.24.0 (all lib sources; disabled protocols compile empty)"
CURLFLAGS=(-w -DHAVE_CONFIG_H -DBUILDING_LIBCURL -DCURL_STATICLIB
  -I"$NET" -I"$CURL_DIR/include" -I"$CURL_DIR/lib" -I"$CURL_DIR/pxe_include"
  -I"$NGH2_DIR/lib/includes" -I"$BROTLI_DIR/c/include" -I"$MBED_DIR/include"
  "${MBEDCONF[@]}")
for src in "$CURL_DIR"/lib/*.c; do
  name="$(basename "$src" .c)"
  run_compile "$OBJ/curl/$name.o" "$src" "${CURLFLAGS[@]}"
  since_report
done
for d in curlx vauth vdns vtls vquic vssh; do
  mkdir -p "$OBJ/curl/$d"
  for src in "$CURL_DIR"/lib/$d/*.c; do
    [ -e "$src" ] || continue
    name="$(basename "$src" .c)"
    run_compile "$OBJ/curl/$d/$name.o" "$src" "${CURLFLAGS[@]}"
    since_report
  done
done

echo "[6/7] browser transport + seam + PXE smoke main"
run_compile "$OBJ/browser/transport_curl.o" "$NET/transport_curl.c" -w \
  -I"$BROWSER" -I"$NET" -I"$CURL_DIR/include" -I"$CURL_DIR/lib"
run_compile "$OBJ/browser/transport.o" "$NET/transport.c" -w -I"$BROWSER" -I"$NET"
run_compile "$OBJ/browser/sysutil.o" "$BROWSER/compat/sysutil.c" -w \
  -I"$BROWSER/compat"
# Mbed TLS bignum.c needs __udivti3 (128-bit division); PXE has no libgcc and
# the browser already ships compat/compiler_rt.c for these helpers.
run_compile "$OBJ/browser/compiler_rt.o" "$BROWSER/compat/compiler_rt.c" -w \
  -I"$BROWSER/compat"
run_compile "$OBJ/browser/pxe_main.o" "$PXE_TEST/pxe_main.c" -w \
  -I"$BROWSER" -I"$NET" -I"$CURL_DIR/include" -I"$MBED_DIR/include" "${MBEDCONF[@]}"

echo "[7/7] archives + link"
rm -f "$BUILD"/lib*_neko.a
"$AR" rcs "$BUILD/libnghttp2_neko.a" "$OBJ"/nghttp2/*.o
"$AR" rcs "$BUILD/libbrotli_neko.a" "$OBJ"/brotli/*.o
"$AR" rcs "$BUILD/libminiz_neko.a" "$OBJ"/miniz/*.o
"$AR" rcs "$BUILD/libmbedtls_neko.a" "$OBJ"/mbedtls/*.o
"$AR" rcs "$BUILD/libcurl_neko.a" "$OBJ"/curl/*.o "$OBJ"/curl/*/*.o

LDFLAGS=(-m elf_x86_64 -nostdlib -pie -Bsymbolic --no-dynamic-linker \
  --build-id=none -z max-page-size=0x1000 -z norelro -z noexecstack \
  -T "$SDK/crt/pxe_pie.ld" -e _start -u __posix_stdin)
"$LD" "${LDFLAGS[@]}" -o "$BUILD/pxe_curl_spike.elf" \
  "$SDK/crt/crt0_r3_posix.o" \
  "$OBJ/browser/transport_curl.o" "$OBJ/browser/transport.o" \
  "$OBJ/browser/sysutil.o" "$OBJ/browser/compiler_rt.o" \
  "$OBJ/browser/pxe_main.o" \
  --start-group "$BUILD/libcurl_neko.a" "$BUILD/libnghttp2_neko.a" \
    "$BUILD/libmbedtls_neko.a" "$BUILD/libbrotli_neko.a" \
    "$BUILD/libminiz_neko.a" \
    "$SDK/lib/libcxx.a" "$SDK/lib/libcxxabi.a" "$SDK/lib/libpxec.a" \
  --end-group

echo "OK: $BUILD/pxe_curl_spike.elf ($(wc -c < "$BUILD/pxe_curl_spike.elf") bytes)"
