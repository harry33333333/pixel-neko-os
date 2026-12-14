# Neko Browse v2 networking layer

Phase 5.1 runtime base: freestanding compat shim, TLS, HTTP/1.1 client, proxy
support, CookieJar and streaming downloads. All code is C11, Ring 3 PXE only,
no host libc, no GPL sources.

## Files

- `../browser_net.h` — public API used by `browser.c` (URL, fetch, cookies, downloads).
- `../compat/` — libc/math/time shim, slab+arena allocator (`alloc.c`, `bslab_*`),
  OS path helpers (`sysutil.c`, drive fallback system_drive -> cdrom_drive -> C),
  trimmed Mbed TLS config (`browser_mbedtls_config.h`).
- `netutil.c` — monotonic ms clock, poll/wait loops with deadline + cancel hook,
  plain TCP connect via `pxe_sock_open/pxe_sock_connect` (DNS via `pxe_net_resolve`).
- `proxy.c` — `PXE_NET_CTRL_GET_PROXY` config, bypass rules (exact, subdomain,
  `*.domain`, leading `*`, trailing `*`, `192.168.*`, `192.168.`, CIDR),
  HTTP absolute-form + CONNECT tunnel, SOCKS5 (RFC 1928 no-auth and RFC 1929
  username/password; target sent as domain name).
- `tls.c` — Mbed TLS 3.6.8 client (TLS 1.2 + TLS 1.3), custom config:
  SNI, ALPN `http/1.1`, hostname verification, PEM CA roots, no file I/O.
  RNG: `mbedtls_ssl_conf_rng` + PSA external RNG hook both call
  `pxe_getrandom`. Time: `time()` (CMOS RTC UTC) via
  `mbedtls_platform_set_time`; `mbedtls_platform_gmtime_r` and
  `mbedtls_ms_time` provided in `tls.c`. Allocator: `bslab_calloc/free` via
  `MBEDTLS_PLATFORM_CALLOC/FREE_MACRO`. Trust store:
  `<drive>:\system\CAROOTS.PEM` (tries `system_drive`, then `cdrom_drive` for
  Live CD, then `C`), read with `pxe_fs_read_file` and parsed with
  `mbedtls_x509_crt_parse`. Failures fill `bnet_tls_error_t` with verify
  flags/message/subject/issuer/validity; `BNET_TLS_ALLOW_INVALID_CERT` lets
  callers proceed and surface a security warning. Error code
  `BNET_TLS_ERR_CERT` / `BNET_TLS_ERR_NO_ROOTS` maps to `BNET_ERR_CERT`.
- `cookie.c` — in-memory jar (up to 512 cookies) with Domain/Path/
  Secure/HttpOnly/Max-Age/Expires handling, thread-safe via `pxe_mutex_t`,
  INI persistence `<drive>:\system\browser\cookies.ini` (missing file/dir
  tolerated; save creates dir and falls back to other drive candidates).
- `http.c` — URL parse/resolve (RFC 3986 subset, dot-segment normalisation,
  fragment stripping), GET/POST, 4-slot keep-alive pool (30 s idle, stale GET
  retry), redirects (301/302/303 switch POST to GET; 307/308 preserve; max 5),
  Content-Length / chunked / close-delimited bodies, incremental gzip/deflate
  (miniz `tinfl`, zlib or raw deflate auto-detect) and br (vendored Brotli
  decoder) decoding, 8 MiB buffered body cap (streaming-only mode uncapped),
  `stream` callback, `progress(user, received, total_or_-1)` and `is_canceled`.
- `download.c` — 32 KiB buffered file sink over `pxe_create/pxe_write/pxe_close`
  (partial file removed on failure/cancel), synchronous `bnet_download_to_file`,
  async download job on a 128 KiB stack thread.

## Request notes

- `bnet_request_t.post_content_type` is the POST input Content-Type;
  `bnet_request_t.content_type[128]` is the response output Content-Type.
- If `stream` is set and `buffer_body == 0`, `*out_body` is NULL / `*out_len` 0
  and the body is streamed only.
- Cookies go to the global jar unless `jar` is set or `disable_cookies` is 1.
- `allow_insecure` retries TLS with `MBEDTLS_SSL_VERIFY_OPTIONAL`; any
  verification problem is reported via `cert_warning` / `cert_warning_text`.
- Total budget `timeout_ms` covers all redirect hops, connection, TLS and body.
- HTTPS via HTTP proxy uses `CONNECT`; plain HTTP via HTTP proxy uses
  absolute-form request-target and `Proxy-Authorization: Basic ...`.

## Build

`apps/browser/Makefile` adds compat, net, selected Mbed TLS library files
(client/TLS1.3/X509/PEM/PSA crypto/ciphers/hashes; no tests, programs,
server, entropy/DRBG, socket or filesystem modules), miniz (inflate only)
and Brotli common/dec to `APP_SRCS`. `EXTRA_CFLAGS` supplies
`-isystem compat`, `-I.`, include paths and
`-DMBEDTLS_CONFIG_FILE='"browser_mbedtls_config.h"'`.
