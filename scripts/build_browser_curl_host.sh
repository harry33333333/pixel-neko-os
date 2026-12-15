#!/bin/bash
#
# Host verification build for Neko Browse v3's vendored libcurl transport.
# Compiles libcurl 8.24.0 (Mbed TLS backend + nghttp2 + Brotli + miniz-zlib)
# and scripts/curl_host_test/test_transport_curl with the same hand-written
# curl_config.h used on the PXE target.
#
# Usage: scripts/build_browser_curl_host.sh [make targets...]
# Environment: CC, AR, JOBS, BUILD
set -e

case "$(uname -s)" in
  MINGW*|MSYS*) ROOT="$(cd "$(dirname "$0")/.." && pwd -W)" ;;
  *)            ROOT="$(cd "$(dirname "$0")/.." && pwd)" ;;
esac

CC="${CC:-gcc}"
AR="${AR:-ar}"
JOBS="${JOBS:-4}"
MAKE="${MAKE:-make}"

"$MAKE" -C "$ROOT/scripts/curl_host_test" -j"$JOBS" \
  ROOT="$ROOT" CC="$CC" AR="$AR" "$@"
