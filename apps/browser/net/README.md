# Neko Browse networking layer (v2 legacy transport + v3 services)

Phase 5.1 runtime base: freestanding compat shim, TLS, HTTP/1.1 client, proxy
support, CookieJar and streaming downloads. All code is C11, Ring 3 PXE only,
no host libc, no GPL sources.

## v3 additions (Phase B)

- `bnet_platform.h` + `platform.c` — tiny portability layer (mutex/condvar,
  UTC wall clock via `pxe_get_unix_time_ms()`, atomic file write, listdir,
  Live CD read-only detection). Host tests replace it with
  `tests/browser/support/bnet_host_test.c`.
- `cookie.c` (rewritten) — RFC 6265bis CookieJar: registrable-domain hash
  buckets, 4000/180/4096 limits with expired-then-LRU eviction, SameSite
  Strict/Lax/None, `__Secure-`/`__Host-`, public-suffix protection via
  `psl_min.c`, SameSite-aware header building for navigation/fetch/form POST,
  optional third-party blocking, `document.cookie` getter/setter sharing the
  jar lock, management/list/delete APIs, versioned TSV persistence at
  `<drive>:\system\browser\cookies.txt` with atomic write, 2 s debounced
  autosave (`bnet_cookies_autosave_tick`) and forced save/save-on-exit.
- `psl_min.c` — original compact public-suffix table (no MPL PSL data).
- `http_date.c` — HTTP-date parser/formatter shared by cookies and cache.
- `url.c` — URL helpers moved out of `http.c` so they are host-testable.
- `cache.c` — memory LRU (64 MiB) + disk cache (512 MiB,
  `<drive>:\system\browser\cache\`), Cache-Control/Expires freshness,
  stale-while-revalidate, ETag/Last-Modified validators with 304 metadata
  refresh, in-flight request coalescing. Integrated in `bnet_fetch` (default,
  `BNET_CACHE_MODE_RELOAD`, `BNET_CACHE_MODE_BYPASS`, `ONLY_IF_CACHED` for
  back/forward). `Vary` is not implemented; bodies are cached decoded.
- `storage.c` — localStorage per origin (5 MiB quota, versioned TSV files
  `<drive>:\system\browser\storage\<hash>.ls`, atomic writes), per-tab
  sessionStorage in memory, IndexedDB availability flag hook.
- `policy.c` — origins/sites, Referrer-Policy (default
  strict-origin-when-cross-origin), mixed-content policy, UA modes (default
  Chromium-compatible Chrome/140 + NekoBrowse/3.0; pure NekoBrowse option),
  Accept/Accept-Language headers, per-tab limiter/breaker.
- `cors.c` — same-origin helpers, simple-request classification, preflight and
  actual response validation; `bnet_fetch` checks cross-origin CORS responses
  for `cors_mode=CORS`; `bnet_cors_preflight_fetch()` issues the OPTIONS hop.
- `hsts.c` — dynamic HSTS store (built-in target-site list, atomic TSV
  persistence `<drive>:\system\browser\hsts.txt`), used by `bnet_fetch` for
  http->https upgrades before requests.
- `transport.h` + `transport.c` — single-hop transport ops seam
  (`bnet_transport_*`) for the curl multi backend, priority constants and
  `bnet_prio_queue_*`. `http.c` dispatches every hop through the active
  backend's `fetch` when it is not the built-in legacy one (and falls back to
  legacy if no ops are registered). The legacy backend remains the default
  (`BNET_BACKEND=legacy`); it speaks HTTP/1.1 only and does not advertise
  ALPN `h2`. `net/transport_curl.c` (registered and selected by
  `shell/browser_v3.c`) supplies curl multi + nghttp2 + ALPN h2.
- `bnet_fetch` v3: buffered body cap 64 MiB (streaming still uncapped),
  browser-level redirects up to 20, HSTS/mixed-content/CORS/cache/cookie
  handling, `Accept` per resource type, `Referer`/`Origin`, extended HTTP
  methods (HEAD/OPTIONS/PUT/DELETE/PATCH), optional per-tab limiter, and
  CORS response-header outputs. Legacy v2 API symbols are preserved.

Host unit tests: `make -C tests/browser run` (see `tests/browser/README.md`).

**Legacy backend limitations:** synchronous per-request I/O (priority values
are carried to the transport seam and ordered by the curl backend's priority
queue, but not scheduled by the legacy backend), HTTP/1.1 only (no ALPN h2),
no upload streaming. The curl backend decodes Content-Encoding itself, so the
browser layer skips its legacy decoder for backend hops. Shared cache/CORS
simplifications: no `Vary`-aware cache keys,
`stale-while-revalidate`/`immutable` handling is simplified, and CORS preflight
must be requested by the JS layer via `bnet_cors_preflight_fetch()`.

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
