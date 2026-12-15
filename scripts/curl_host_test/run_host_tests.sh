#!/bin/bash
# Build (optional) and run host verification tests for transport_curl.c.
#
#   scripts/curl_host_test/run_host_tests.sh
# Environment:
#   PYTHON           Python interpreter used for the loopback test servers
#                    (started with brotli support if available)
#   NEKO_TEST_PORT   loopback HTTP port (default 18080)
#   NEKO_ONLINE_TESTS=1  also test https://example.com (needs internet; h2)
#   NEKO_PROXY_TESTS=1   also run local HTTP/CONNECT + SOCKS5h proxy tests
set -u

case "$(uname -s)" in
  MINGW*|MSYS*) ROOT="$(cd "$(dirname "$0")/../.." && pwd -W)" ;;
  *)            ROOT="$(cd "$(dirname "$0")/../.." && pwd)" ;;
esac
HERE="$ROOT/scripts/curl_host_test"
BIN="$ROOT/build/curl_host/test_transport_curl"
[ -f "$BIN" ] || BIN="$BIN.exe"
CA="$ROOT/system/CAROOTS.PEM"
PORT="${NEKO_TEST_PORT:-18080}"

if [ -z "${PYTHON:-}" ]; then
  if command -v python3 >/dev/null 2>&1; then PYTHON=python3; else PYTHON=python; fi
fi
if [ ! -x "$BIN" ]; then
  echo "missing $BIN; run scripts/build_browser_curl_host.sh first" >&2
  exit 2
fi

PIDS=""
cleanup() {
  for p in $PIDS; do kill "$p" 2>/dev/null || true; done
}
trap cleanup EXIT

"$PYTHON" "$HERE/test_server.py" "$PORT" >/dev/null 2>&1 &
PIDS="$PIDS $!"
sleep 1

FAIL=0
PASS=0
run_case() {
  if "$BIN" "$@"; then PASS=$((PASS + 1)); else echo "^^^ case failed"; FAIL=$((FAIL + 1)); fi
}

BASE="http://127.0.0.1:$PORT"
CAOPT=""
[ -f "$CA" ] && CAOPT="--ca $CA"

echo "== plain/status/headers =="
run_case $CAOPT --expect-status 200 --expect-bytes 12 --body-contains "hello plain" "$BASE/plain"
run_case $CAOPT --expect-status 404 --body-contains "not found body" "$BASE/status404"
run_case $CAOPT --expect-status 200 --body-contains "user-agent: Mozilla/5.0 (X11; PixelNeko x86_64)" "$BASE/echo-headers"

echo "== content decoding (fetch seam) =="
for p in gzip deflate rawdeflate gzip-chunked; do
  run_case $CAOPT --expect-status 200 --expect-bytes 292000 \
    --body-contains "Neko Browse transport test payload" "$BASE/$p"
done
if "$PYTHON" -c "import brotli" >/dev/null 2>&1; then
  for p in br br-chunked; do
    run_case $CAOPT --expect-status 200 --expect-bytes 292000 \
      --body-contains "Neko Browse transport test payload" "$BASE/$p"
  done
else
  echo "note: python brotli module unavailable; skipping br endpoint tests"
fi

echo "== streaming / redirect / large body =="
run_case $CAOPT --expect-status 200 --expect-bytes 524314 --body-contains "chunked-end" "$BASE/chunked"
run_case $CAOPT --expect-status 200 --expect-bytes 1200009 --body-contains ":END" "$BASE/big"
run_case $CAOPT --expect-status 302 --expect-bytes 14 --body-contains "redirect body" "$BASE/redirect"

echo "== async multi engine (concurrent, priority queue) =="
run_case $CAOPT --async --expect-status 200 --expect-bytes 292000 \
  --body-contains "Neko Browse transport test payload" \
  "$BASE/gzip" "$BASE/deflate" "$BASE/gzip-chunked"

if [ "${NEKO_PROXY_TESTS:-0}" = "1" ]; then
  echo "== local proxy tests (HTTP Basic auth, CONNECT, SOCKS5h) =="
  "$PYTHON" "$HERE/test_proxy.py" 18081 18082 neko secret >/dev/null 2>&1 &
  PIDS="$PIDS $!"
  sleep 1
  run_case $CAOPT --proxy "http://neko:secret@127.0.0.1:18081" --expect-status 200 --expect-bytes 12 \
    --body-contains "hello plain" "$BASE/plain"
  run_case $CAOPT --proxy "socks5h://127.0.0.1:18082" --expect-status 200 --expect-bytes 12 \
    --body-contains "hello plain" "$BASE/plain"
  if [ "${NEKO_ONLINE_TESTS:-0}" = "1" ]; then
    run_case $CAOPT --proxy "http://neko:secret@127.0.0.1:18081" --require-http2 \
      --body-contains "<!doctype html>" "https://example.com/"
    run_case $CAOPT --proxy "socks5h://127.0.0.1:18082" --require-http2 \
      --body-contains "<!doctype html>" "https://example.com/"
  fi
fi

if [ "${NEKO_ONLINE_TESTS:-0}" = "1" ]; then
  echo "== online HTTPS / HTTP2 / Brotli / proxy (example.com) =="
  run_case $CAOPT --require-http2 --expect-status 200 --body-contains "<!doctype html>" "https://example.com/"
  run_case $CAOPT --require-http2 --expect-status 200 --body-contains "<!doctype html>" "https://example.com/" "https://example.com/"
fi

echo "host tests: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
