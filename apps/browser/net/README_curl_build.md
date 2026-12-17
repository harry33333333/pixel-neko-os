# Neko Browse v3 B1 — libcurl 8.24.0 transport spike report

Status: **spike complete**. Vendored libcurl + nghttp2, a hand-written target
`curl_config.h`, the libcurl-backed transport (`transport_curl.c/.h`), host
verification tests and a PXE Ring 3 POSIX-runtime build script are in the tree.
The legacy `http.c` backend is untouched and remains the default; integration
into `apps/browser/Makefile` is left to the lead (exact flags/source lists are
below).

## 1. What is verified

| Check | Result |
| :--- | :--- |
| libcurl version/features (host, Mbed TLS backend) | `libcurl/8.24.0 mbedTLS/3.6.8 zlib/1.2.11-neko-miniz brotli/1.2.1 nghttp2/1.71.0`; features include SSL, HTTP2, Brotli |
| HTTPS with CA blob from `system/CAROOTS.PEM` + ALPN `h2` | `https://example.com` -> status 200, `http_version = h2`, leaf cert subject/issuer/dates extracted, connection reuse on second request (`reused=1`) |
| gzip / deflate (zlib) / raw deflate / gzip-over-chunked / Brotli / Brotli-over-chunked | all decoded correctly (292,000 decoded bytes) via the miniz-backed zlib subset and vendored Brotli |
| 1.2 MB body, chunked transfer, download streaming | delivered through `on_body` chunks, no transport-side 8 MiB cap, exact decoded byte counts |
| Redirects | 302 returned to caller with raw `Location` header, not followed |
| 404/HTTP error statuses | `BNET_OK`, `resp.status = 404` |
| Cookies | curl cookie engine compiled out (`CURL_DISABLE_COOKIES`), caller header block passed unchanged (server echo shows exactly browser-provided headers) |
| HTTP proxy (Basic auth): plain HTTP + HTTPS CONNECT | both work through a local proxy; wrong creds for plain HTTP surface as HTTP 407 response |
| SOCKS5h proxy | `https://example.com` via local SOCKS5 server -> 200, h2 |
| Proxy bypass (`CURLOPT_NOPROXY`) | local URL bypasses a bad-credential proxy and succeeds |
| TLS cert failure | `BNET_ERR_CERT`, `cert_warning=0`, curl mbedTLS error text |
| `allow_insecure` | first attempt fails verify, automatic retry with verification disabled succeeds, `cert_warning=1` with reason |
| Async multi engine | concurrent submits, priority/FIFO queue, completion callbacks, shared `curl_multi` (callbacks on network thread) |
| PXE Ring 3 POSIX cross-build + link | see §10; `scripts/build_browser_curl_pxe.sh` compiles nghttp2/Brotli/miniz/Mbed TLS/libcurl/transport for the PXE `PXE_RUNTIME=posix` headers and links `build/curl_pxe/pxe_curl_spike.elf` against `sdk/lib/libpxec.a` (picolibc + bsdsock + pthread + waker) — **link succeeds** |
| QEMU runtime test | **not run** (out of scope for this spike; spike artifact not in `browser.pxe`) |

## 2. Vendored third-party code

| Component | Version / commit source | License | Location |
| :--- | :--- | :--- | :--- |
| libcurl | **8.24.0** (2026-12-09; tag `curl-8_24_0` = commit `e84766b621302deca6061aa5687a24e73bfaabbe`), tarball `curl-8.24.0.tar.gz`, SHA-256 `879678355aba249bff88332d297dae28c606dbd435720faa52d166c2abf15ef4` | curl License (MIT-style); two `curlx` files ISC, `vssh/vssh.c` curl AND ISC | `apps/browser/third_party/curl/` (`include/`, `lib/`, `COPYING`, `RELEASE-NOTES`, `README.neko.md`) |
| nghttp2 | **1.71.0** (2026-11-02; tag `v1.71.0` = commit `80dcb8140af050fac91a7e6af4fc6dd013404bd1`), tarball `nghttp2-1.71.0.tar.gz`, SHA-256 `0cdd35ecec77919b4b7b245f87fe8d2216e3d62da854eb0838c594ff058042fc` | MIT (`lib/sfparse.*` MIT, notices kept) | `apps/browser/third_party/nghttp2/` (`lib/`, `COPYING`, `AUTHORS`, `README.neko.md`) |
| Mbed TLS | existing 3.6.8 | Apache-2.0 (selected) | existing `apps/browser/third_party/mbedtls/` |
| Brotli dec | existing 1.2.1 | MIT | existing `apps/browser/third_party/brotli/` |
| miniz | existing 3.1.2 | MIT | existing `apps/browser/third_party/miniz/` |

Not imported: curl `tests/ docs/ src/ projects/ scripts/ CMake/` and
autotools build files; nghttp2 tests/examples/tools/third-party/docs/build
files. No vendored source file was modified. `libcurl`'s complete `lib/` tree
is kept (disabled protocols/TLS backends compile to empty translation units)
so upstream updates stay simple. The ISC files (`curlx/inet_ntop.c`,
`curlx/inet_pton.c`, `vssh/vssh.c`) are on the allow-list; `vssh.c` is never
compiled (no SSH).

`docs/THIRD_PARTY_LICENSES.md` still needs entries for curl/nghttp2 (assets/lead).

## 3. Files added by this spike

| File | Purpose |
| :--- | :--- |
| `apps/browser/third_party/curl/**` | vendored libcurl 8.24.0 (see §2) |
| `apps/browser/third_party/nghttp2/**` | vendored nghttp2 1.71.0 (see §2) |
| `apps/browser/net/curl_config.h` | hand-written libcurl configuration used for **both** host and PXE builds |
| `apps/browser/third_party/curl/pxe_include/zlib.h` | zlib-API subset header implemented on miniz (original code) |
| `apps/browser/third_party/curl/curl_zlib_miniz.c` | gzip/zlib/raw inflate adapter over miniz (original code) |
| `apps/browser/net/transport_curl.h` | async multi transport API + seam documentation |
| `apps/browser/net/transport_curl.c` | multi engine, network thread, queue/priority, waker, callbacks, proxy/CA/TLS, seam fetch |
| `scripts/build_browser_curl_host.sh`, `scripts/curl_host_test/` | host verification build (`Makefile`, host Mbed TLS config, `host_main.c`, loopback HTTP/proxy test servers, `run_host_tests.sh`) |
| `scripts/build_browser_curl_pxe.sh`, `scripts/curl_pxe_test/` | PXE POSIX-runtime cross-build + link smoke test (`pxe_main.c`, spike Mbed TLS config) |
| `apps/browser/net/README_curl_build.md` | this document |

No existing app/sdk/kernel/browser_net.h file was edited by this spike.

## 4. libcurl configuration (`apps/browser/net/curl_config.h`)

Enabled: `USE_MBEDTLS`, `USE_NGHTTP2`, `HAVE_BROTLI`,
`HAVE_BROTLI_DECODE_H`, `CURL_HAVE_ZLIB` (miniz subset), `HAVE_GETADDRINFO` +
`HAVE_GETADDRINFO_THREADSAFE` (PXE bsdsock getaddrinfo allocates result nodes;
without `*_THREADSAFE` curl's IPv4 resolver calls `gethostbyname`, which PXE
does not provide), `HAVE_SOCKET/SEND/RECV`, `HAVE_POLL`/`HAVE_POLL_H`,
`HAVE_SYS_SELECT_H` (curl's `curlx_wait_ms` uses `select()` even with poll),
`HAVE_FCNTL`/`HAVE_FCNTL_O_NONBLOCK`, `HAVE_GETTIMEOFDAY`,
`HAVE_THREADS_POSIX` (global-init/option mutexes in
libcurl), SIZEOF macros for LP64.

Two things curl's configure would normally decide differently:

* `HAVE_GETADDRINFO_THREADSAFE` **must be defined**. Without it curl's
  `vdns/hostip4.c` falls back to `gethostbyname()` (not provided by PXE
  bsdsock, compile error) even when `HAVE_GETADDRINFO` is set. Both PXE
  bsdsock's getaddrinfo (heap-allocated result nodes) and the host glibc
  resolver are thread-safe.
* `HAVE_CLOCK_GETTIME_MONOTONIC` is **not** defined. picolibc 1.8.10 only
  exposes `CLOCK_MONOTONIC` when `_POSIX_MONOTONIC_CLOCK` is defined, which
  its PXE headers do not do (the runtime's `clock_gettime` supports it and
  `sdk/libc/pxe/pxe_posix.c` uses a private fallback constant). curl without
  the macro uses `gettimeofday()` (provided by `libpxec.a`), which is fine
  for its internal timers.

Disabled: all protocols except HTTP/HTTPS (`CURL_DISABLE_FTP, FILE, DICT,
GOPHER, IMAP, LDAP, LDAPS, MQTT, POP3, RTSP, SMTP, TELNET, TFTP, IPFS`),
`CURL_DISABLE_COOKIES`, `CURL_DISABLE_FORM_API`, `CURL_DISABLE_MIME`,
`CURL_DISABLE_NETRC`, `CURL_DISABLE_HSTS`, `CURL_DISABLE_ALTSVC`,
`CURL_DISABLE_DOH`, `CURL_DISABLE_HEADERS_API`, `CURL_DISABLE_GETOPTIONS`,
`CURL_DISABLE_LIBCURL_OPTION`, `CURL_DISABLE_AWS`, `CURL_DISABLE_BEARER_AUTH`,
`CURL_DISABLE_KERBEROS_AUTH`, `CURL_DISABLE_NEGOTIATE_AUTH`,
`CURL_DISABLE_BINDLOCAL`, `CURL_DISABLE_SOCKETPAIR`, `CURL_DISABLE_WEBSOCKETS`,
`CURL_DISABLE_HTTPSIG`. Proxy support and Basic/Digest HTTP auth stay enabled
(proxy 407 handling). IPv6 is off. No threaded resolver, no async DNS, no
signal-based timeouts, no `HAVE_ALARM`/`HAVE_SIGNAL` (kernel never raises
SIGPIPE).

Everything else is default/false, including `HAVE_GETSOCKNAME`,
`HAVE_GETPEERNAME`, `HAVE_GETIFADDRS` (PXE bsdsock has no local/peer address),
`USE_IPV6`.

## 5. Mbed TLS configuration additions required by curl

`third_party/curl/lib/vtls/mbedtls.c` **requires** (Mbed TLS 3.x):

* `MBEDTLS_CTR_DRBG_C` (hard `#error` in curl without it)
* `MBEDTLS_ENTROPY_C` (seeds the CTR_DRBG; curl calls
  `mbedtls_entropy_init` / `mbedtls_entropy_func` / `mbedtls_ctr_drbg_seed`)
* sources `library/entropy.c`, `library/ctr_drbg.c` in addition to the
  existing `MBEDTLS_SRCS` list.
* Existing auth hooks/certs/permissions already cover X.509, PEM, ALPN
  (`MBEDTLS_SSL_ALPN`), SNI, TLS 1.2/1.3, PSA crypto, AES/GCM/SHA/ECDHE.

So `apps/browser/compat/browser_mbedtls_config.h` needs these exact additions:

```c
/* curl vtls/mbedtls.c: RNG for Mbed TLS 3.x */
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_CTR_DRBG_C
#define MBEDTLS_ENTROPY_HARDWARE_ALT      /* mbedtls_hardware_poll -> pxe_getrandom */
#define MBEDTLS_NO_PLATFORM_ENTROPY       /* no /dev/urandom in PXE */
/* TLS session resumption (curl's session cache + TLS 1.3 NewSessionTicket) */
#define MBEDTLS_SSL_SESSION_TICKETS
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ENABLED
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL_ENABLED
```

* `mbedtls_hardware_poll()` is provided by `net/transport_curl.c` (PXE build
  only, calls `pxe_getrandom`). `compat/browser_mbedtls_config.h` already
  defines `MBEDTLS_PLATFORM_MS_TIME_ALT` / `_GMTIME_R_ALT` / `_TIME_ALT` and
  `net/tls.c` already implements `mbedtls_ms_time()`,
  `mbedtls_platform_gmtime_r()` and the time hook — no changes needed there.
  **Add the config macros and `entropy.c`/`ctr_drbg.c` sources and
  `transport_curl.c` to the build in the same change**, otherwise either link
  fails (`mbedtls_entropy_*`, `mbedtls_ctr_drbg_*`, `mbedtls_hardware_poll`)
  or legacy TLS breaks.
* TLS 1.3 session tickets: curl's mbedtls backend enables Mbed TLS 3.6
  NewSessionTicket signalling, **but explicitly disables Mbed TLS's own
  ticket cache** (`mbedtls_ssl_conf_session_tickets(DISABLED)`) and instead
  serializes sessions with `mbedtls_ssl_get_session/session_save/load/set_session`
  into its own SSL session cache on the multi handle. For resumption to work
  the config needs `MBEDTLS_SSL_SESSION_TICKETS` and the TLS 1.3 PSK key
  exchange modes above; transport sets `CURLOPT_SSL_SESSIONID_CACHE=1`.
  No extra transport code is required.
* ALPN: existing `MBEDTLS_SSL_ALPN` is sufficient. curl offers `h2,http/1.1`
  because `USE_NGHTTP2` defines `USE_HTTP2` and transport sets
  `CURLOPT_HTTP_VERSION=CURL_HTTP_VERSION_2TLS`. Verified by the host test
  (`http_version=h2` on example.com).
* Note: `curl`'s mbedtls backend does **not** implement
  `CURLINFO_SSL_VERIFYRESULT`; `bcurl_result_t.tls_verify_flags` is always 0.
  Cert subject/issuer/validity come from `CURLOPT_CERTINFO` +
  `CURLINFO_CERTINFO` (requires `MBEDTLS_SSL_KEEP_PEER_CERTIFICATE`, already
  set). `allow_insecure` therefore is a verified-attempt -> retry-without-
  verification flow, with `cert_warning` set only when that retry happened.

## 6. miniz as zlib: what did not work and what was done

miniz 3.1.2 is **not** a drop-in zlib replacement for libcurl:

1. `mz_inflateInit2()` only accepts windowBits `15`/`-15`; curl's gzip decoder
   calls `inflateInit2(&z, MAX_WBITS + 32)` (47) and miniz returns
   `MZ_PARAM_ERROR`. miniz has no gzip header/trailer support.
2. miniz has no `inflateReset2()`; curl uses it after a `Z_DATA_ERROR` on a
   zlib stream to retry raw deflate.
3. `mz_inflate()` rejects flush=Z_BLOCK (5), which curl passes on every call.

Rather than patching miniz or libcurl, the spike adds:

* `third_party/curl/pxe_include/zlib.h` — a small zlib-compatible header
  (inflate subset only; original code) with `Z_STREAM_END`/`Z_BUF_ERROR`/
  `Z_DATA_ERROR`, `ZLIB_VERNUM 0x12b0` (so curl's >=1.2.5.2 gate passes),
  `z_const`, allocator typedefs.
* `third_party/curl/curl_zlib_miniz.c` — implements
  `inflateInit2/inflate/inflateEnd/inflateReset2/zlibVersion` on top of
  `mz_inflateInit2/mz_inflate/mz_inflateEnd`:
  windowBits 15 = zlib (miniz does header+Adler), -15 = raw deflate, 31/47 =
  gzip (this file parses the gzip header, drives miniz raw deflate, computes
  CRC32/ISIZE from the trailer, supports header/trailer split across calls and
  streaming input/output). It maps `Z_BLOCK` to miniz's no-flush.
  It is not a general zlib (no deflate/compress, windowBits 47 does not auto-
  detect zlib streams) but covers everything curl's `content_encoding.c` uses.

Tested by host build with gzip/zlib/raw data fed in 1-byte chunks and the live
HTTP tests (gzip, deflate, raw deflate, gzip over chunked transfer).

curl's `ZLIB` version string becomes `zlib/1.2.11-neko-miniz`.

## 7. Transport API (`net/transport_curl.h`)

Two layers:

**Async multi API**

* `bcurl_engine_new(opts)` / `bcurl_engine_new_system()` / `bcurl_engine_free()`
  — creates one `CURLM` + one network thread (512 KiB stack). `bcurl_engine_new`
  copies the CA PEM blob once (`CURLOPT_CAINFO_BLOB` + `CURL_BLOB_NOCOPY`);
  `_new_system()` loads `<drive>:\system\CAROOTS.PEM` (system_drive, cdrom,
  C fallback) through `compat/sysutil.c`.
* `bcurl_engine_submit(engine, req, &id)` — safe from any thread; request is
  queued, waker signalled. `bcurl_request_t` holds method/custom method, URL,
  complete header block, body pointer, per-hop timeout, allow_insecure,
  priority, resource type and callbacks:
  `on_headers(user,status,raw_block,len)`, `on_body(user,decoded,len)`,
  `on_progress(user,received,total_or_-1)`, `is_canceled(user)`,
  `on_complete(user,const bcurl_result_t*)` (exactly once, on the network
  thread). Body/header/URL pointers are borrowed until `on_complete`.
* Queueing: pending requests are sorted by (priority asc, submit order) and
  promoted to the multi handle while `max_active` (default 64) slots are free.
  curl multi limits: `CURLMOPT_MAX_TOTAL_CONNECTIONS=64`,
  `CURLMOPT_MAX_HOST_CONNECTIONS=6`, `CURLMOPT_PIPELINING=CURLPIPE_MULTIPLEX`,
  `CURLOPT_PIPEWAIT=1` (so simultaneous same-host requests can share one h2
  connection instead of racing to open extra connections). Highest priority
  is only enforced among *queued* requests; running transfers are not
  preempted.
* Waker/poll: PXE builds use `pxe_sock_waker_open/write/read/close` from
  `pxe/sys.h`; the network thread waits with
  `curl_multi_poll(multi, extra_fd=waker, timeout)` (1 s idle / 250 ms when
  requests are queued so queued cancellations are noticed). On PXE, `poll()`
  is the POSIX runtime wrapper that internally uses `pxe_sock_poll_multi()`.
  The host build substitutes a non-blocking pipe for the waker. No
  `curl_multi_wakeup`/socketpair is used (`CURL_DISABLE_SOCKETPAIR`).
* Per-request easy options: `CURLOPT_FOLLOWLOCATION=0`, protocols `http,https`,
  `CURLOPT_HTTP_VERSION=CURL_HTTP_VERSION_2TLS`, `CURLOPT_SSL_VERIFYPEER=1`,
  `VERIFYHOST=2`, `CURLOPT_CERTINFO=1`, `CURLOPT_SSL_SESSIONID_CACHE=1`,
  `TCP_NODELAY=1`, `ACCEPT_ENCODING=""`, `NOSIGNAL=1`, `TIMEOUT_MS`,
  `CONNECTTIMEOUT_MS`, `EXPECT` suppressed unless caller supplied it,
  caller headers passed via `CURLOPT_HTTPHEADER` (curl adds no duplicates;
  verified by echo endpoint), `CURLOPT_PRIVATE` points at the transfer.
* Result: status, `error` (BNET_*), `error_text`, `final_url`,
  `content_type`, `http_version` (`HTTP/1.0|HTTP/1.1|h2|h3`), cert fields +
  `cert_warning`/text, `tls_verify_flags` (0), `reused_connection`
  (`CURLINFO_NUM_CONNECTS == 0`), `proxy_used`, `bytes_received`,
  `time_total_ms`.
* Error mapping: curl codes -> `BNET_ERR_*` (DNS, CONNECT, TIMEOUT, TLS, CERT,
  PROXY, HTTP, DECODE, ABORTED, IO, NOMEM, INVALID/UNSUPPORTED).
  HTTP 4xx/5xx are still `BNET_OK` with status set. A failure after headers
  (e.g. body timeout / partial file) returns a negative error **with**
  `status` still filled; this differs from a literal reading of transport.h's
  "BNET_OK whenever a response arrived" — returning OK for a truncated 200
  would let the browser cache partial documents. Confirm with net-core-dev.
  Plain-HTTP-via-HTTP-proxy 407 is a normal HTTP response (status 407,
  BNET_OK); CONNECT proxy failures map to `BNET_ERR_PROXY`.
* Proxy: per-request `PXE_NET_CTRL_GET_PROXY` read:
  `PXE_NET_PROXY_HTTP` -> `http://host:port`, `PXE_NET_PROXY_SOCKS5` ->
  `socks5h://host:port` (proxy resolves names, matching v2 SOCKS5 semantics),
  credentials via `CURLOPT_PROXYUSERNAME/PASSWORD`, bypass via
  `CURLOPT_NOPROXY` after normalization (separators , ; space -> comma;
  `*.domain`/`.domain` -> `domain`, trailing dots trimmed, `*` -> bypass all).
  Curl supports CIDR but not legacy prefix wildcards like `192.168.*`; such
  rules pass through and will not match — browser layer/policy should avoid
  relying on them. When no proxy is configured `CURLOPT_PROXY=""` is set so
  environment proxy variables are ignored.
* Redirects/cookies/identity: caller-provided `Cookie` header, caller sees
  raw `Set-Cookie`/`Location` in `on_headers`; no cookie engine. Redirects
  max count is not enforced by transport (browser does; single hop).
* Streaming downloads: response is written straight to `on_body`; transport
  keeps no body buffer (only response header block up to 1 MiB). `on_body`
  returning nonzero aborts with `BNET_ERR_ABORTED`.

**Seam (`net/transport.h`)**

`bcurl_transport_ops()` returns a `bnet_transport_ops_t` named `"curl"` with
`supports_http2=1`, `supports_streaming=1`; `bcurl_transport_register()` calls
`bnet_transport_register_ops(BNET_BACKEND_CURL, ...)`. Its `fetch()` performs
one hop synchronously: builds a `bcurl_request_t` with the request callbacks
wrapped (so `req->cb.user` is preserved), submits to a lazily created shared
engine (system CA/proxy), waits on a condition variable until the network
thread invokes `on_complete`, fills `bnet_transport_response_t` and returns
`BNET_OK` or the mapped error. It must not be called from the network
thread/callback.

## 8. Integration notes for the lead / net-core-dev

1. `apps/browser/Makefile` (lead/net-core-dev own it): switch/add
   - sources: all `third_party/curl/lib/*.c` + `lib/{curlx,vauth,vdns,vtls,vquic,vssh}/*.c`
     (or at least the compiled subset; see `scripts/build_browser_curl_pxe.sh`),
     all `third_party/nghttp2/lib/*.c`, `third_party/curl/curl_zlib_miniz.c`,
     `third_party/mbedtls/library/entropy.c`, `ctr_drbg.c`,
     `net/transport_curl.c`; existing Brotli/miniz sources stay;
   - CFLAGS: `-DHAVE_CONFIG_H -DBUILDING_LIBCURL -DCURL_STATICLIB`,
     includes `-I. -Inet -Ithird_party/curl/include -Ithird_party/curl/lib
     -Ithird_party/curl/pxe_include -Ithird_party/nghttp2/lib/includes
     -Ithird_party/nghttp2/lib -Ithird_party/brotli/c/include
     -Ithird_party/mbedtls/include -Ithird_party/miniz`;
     compile curl/nghttp2/brotli/miniz with `-w`; nghttp2 needs
     `-DNGHTTP2_STATICLIB -DHAVE_ARPA_INET_H=1 -DHAVE_NETINET_IN_H=1`;
     curl's zlib wrapper object needs `-DZLIB_CONST` (or it is already
     defined by curl_setup.h for curl sources).
   - `browser_mbedtls_config.h` additions and `mbedtls_hardware_poll` per §5.
   - New static libraries need to be linked into the PXE ELF; simple
     Makefile-local `.a` archives or adding objects to `APP_SRCS` both work
     (host test uses archives, PXE script links archives).
   - For `PXE_RUNTIME=posix` browser builds, `transport_curl.c` relies on
     `pthread_*` (picolibc/pthread adapter), `pxe_sock_waker_*` +
     `pxe_getrandom` (pxe/sys.h), and `compat/sysutil.c`
     (`bsys_find_system_file`/`bsys_read_file`). `net/platform.c` already
     depends on `compat/sysutil.c`.
   - Use the SDK's `PXE_RUNTIME=posix` link rules: `crt0_r3_posix.o` + app
     objects, then `libcxx.a libcxxabi.a libpxec.a` (do **not** link
     `libpxe_r3.a` in posix mode), and keep the SDK's `-u __posix_stdin`
     link flag. PXE errno values are picolibc's, not Linux's
     (ETIMEDOUT=116, EINPROGRESS=119, ...); curl/transport use the symbolic
     constants only.
2. Register before first `bnet_fetch`: call `bcurl_transport_register()` in
   browser init (or make `bnet_transport_ops(BNET_BACKEND_CURL)` resolution
   automatic in transport.c). Until the browser layer routes `bnet_fetch`
   through ops, service it manually with
   `bnet_transport_ops(BNET_BACKEND_CURL)->fetch(...)`.
3. Legacy switch: nothing in `http.c`/`browser_net.h` was changed; `BNET_BACKEND`
   stays `BNET_BACKEND_LEGACY` by default. With `BNET_BACKEND=1` (curl) the
   legacy backend can still be selected at runtime through
   `bnet_transport_set_active_backend(BNET_BACKEND_LEGACY)`.

## 9. Known limitations / follow-ups

* **CA parsing cost**: curl's Mbed TLS backend parses the CA PEM blob for
  every new TLS connection; curl 8.24 has no CA cache for mbedTLS
  (`CURLOPT_CA_CACHE_TIMEOUT` is only implemented for OpenSSL/GnuTLS/Schannel).
  With 206 roots / 323 KB `CAROOTS.PEM` this happens per connection and can be
  expensive on QEMU. The blob *bytes* are stored once per engine
  (`CURL_BLOB_NOCOPY`), but parsing is not shared. Follow-up options: (a)
  patch `vtls/mbedtls.c` to cache the parsed `mbedtls_x509_crt` chain per
  blob, (b) trim the CA bundle, or (c) measure first. Not done in this spike.
* **Verify flags**: `tls_verify_flags` is always 0 (mbedtls backend limitation);
  use `cert_warning`, `cert_warning_text`, subject/issuer/dates, error code.
* **Queue timeout**: `timeout_ms` starts when curl starts the easy handle
  (after the priority queue), not at submit time. Browser total budget should
  account for queueing or transport can later add a submit-time deadline.
* **No explicit per-request cancel API**: cancellation is via `is_canceled`
  (polled by curl progress and queue checks; queued entries are checked every
  ≤250 ms while slots are full). `bcurl_engine_free` aborts everything.
* **Priority** is queue ordering + `CURLOPT_PIPEWAIT`; no h2 stream-weight
  mapping or preemption of running transfers.
* **Proxy bypass syntax** limits (see §7). Proxy config is read per request.
  SOCKS5 authentication is handled by curl (tested only no-auth SOCKS5).
* **Plain-HTTP proxy 407** arrives as response status 407, not `BNET_ERR_PROXY`.
* **`CURLINFO_NUM_CONNECTS` reuse heuristic** can report `reused=0` for
  concurrent transfers that were started before a connection became
  multiplexable; sequential requests show `reused=1`.
* **Big POST / upload streaming**: transport supports in-memory `body/body_len`
  (POST/custom methods). Streaming request upload is not implemented
  (uploads read via `CURLOPT_POSTFIELDS`); downloads are streamed.
* **Cert retry** sends the request again after the TLS failure (the failed
  attempt never had an HTTP response, so no body/header callbacks fired);
  request bodies must be replayable (they are in-memory borrowed buffers).
* No `CURLOPT_SSL_VERIFYSTATUS` (OCSP), no HTTP cache/HSTS/cookies in curl by
  design. No `zstd` content decoding (not vendored/needed).
* Full PXE *runtime* behavior (kernel sockets, pxe waker, picolibc syscalls)
  was not executed under QEMU in this spike; only cross-compilation and
  linking were verified. See §10 for the exact status.

## 10. Verification evidence

### Host build (MSYS2 gcc 16.2.0; Linux gcc works too)

```sh
bash scripts/build_browser_curl_host.sh       # -> build/curl_host/test_transport_curl(.exe)
PYTHON=/path/to/python bash scripts/curl_host_test/run_host_tests.sh
NEKO_ONLINE_TESTS=1 NEKO_PROXY_TESTS=1 PYTHON=/path/to/python \
  bash scripts/curl_host_test/run_host_tests.sh
```

The host libraries are built from the same `apps/browser/net/curl_config.h`
and the same curl/nghttp2/brotli/miniz sources as the target; the Mbed TLS
backend is the real 3.6.8 tree with
`scripts/curl_host_test/host_mbedtls_config.h` (same module set as target
plus the §5 additions). `curl_version()` output:
`libcurl/8.24.0 mbedTLS/3.6.8 zlib/1.2.11-neko-miniz brotli/1.2.1 nghttp2/1.71.0`.

Loopback tests (`scripts/curl_host_test/test_server.py` + `host_main.c`)
exercise the seam `fetch()` and the async engine: plain, 404, gzip, deflate,
raw deflate, gzip-chunked, br, br-chunked, chunked (524,314 bytes), big
(1,200,009 bytes), 302 (not followed), header echo; proxy tests use
`test_proxy.py` (HTTP Basic-auth proxy with CONNECT + SOCKS5 server).
Online tests (when enabled) use `https://example.com` and
`https://self-signed.badssl.com`.
Final local run with `NEKO_ONLINE_TESTS=1 NEKO_PROXY_TESTS=1`:
**19 passed, 0 failed** (`host tests: 19 passed, 0 failed`).

### PXE Ring 3 POSIX cross-build + link

Toolchain used locally (Windows host, no MSYS cmake): clang 23.1.7
(`C:/temp/llvm/.../clang.exe`, `--target=x86_64-unknown-linux-gnu`) as CC,
MSYS `ar`, and LLVM `ld.lld.exe` as LD (the MSYS `/usr/bin/ld` only supports
PE targets, not ELF; a Linux CI uses the SDK `ld`). Flags mirror
`sdk/pxe_app.mk` `PXE_RUNTIME=posix`
(`PXE_POSIX_BASE_CFLAGS`): `-m64 -march=core2 -mno-red-zone
-fno-asynchronous-unwind-tables -fPIE -fno-plt -fvisibility=hidden
-ffreestanding -nostdlib -nostartfiles -fno-stack-protector -msse2 -std=gnu11
-O2 -D_GNU_SOURCE -I sdk/posix/include -I sdk/include -isystem sdk/libc/include`.

```sh
CC=/c/temp/llvm/clang+llvm-23.1.7-x86_64-pc-windows-msvc/bin/clang.exe \
AR=ar LD=/c/temp/llvm/.../bin/ld.lld.exe TARGET_FLAGS="--target=x86_64-unknown-linux-gnu" \
bash scripts/build_browser_curl_pxe.sh
# -> build/curl_pxe/pxe_curl_spike.elf
```

The script compiles every nghttp2/Brotli/miniz/Mbed TLS/curl source needed,
`net/transport_curl.c`, `net/transport.c`, `compat/sysutil.c` and a smoke main
(`scripts/curl_pxe_test/pxe_main.c`) that pulls in the engine/system-CA path,
plus `compat/compiler_rt.c` (Mbed TLS `bignum.c` references `__udivti3`,
which PXE's lack of libgcc otherwise leaves undefined), then links against
`sdk/crt/crt0_r3_posix.o`, `sdk/lib/libcxx.a`, `libcxxabi.a`, `libpxec.a`
with `sdk/crt/pxe_pie.ld` and the SDK's `-u __posix_stdin` flag. Result of
the spike run:

* **PXE compile**: all nghttp2, Brotli, miniz+zlib adapter, Mbed TLS subset,
  all 194 libcurl `lib/` translation units, transport and smoke main compile
  with zero errors (clang 23.1.7, `-ffreestanding -nostdlib`).
* **PXE link**: `build/curl_pxe/pxe_curl_spike.elf` — `ELF64`, `DYN` (PIE),
  x86-64, 1,451,424 bytes — links with no undefined symbols using the SDK
  POSIX runtime (`poll`, `select`, `socket/connect/send/recv`, `fcntl`,
  `getaddrinfo`, `pthread`, `gettimeofday`, `pxe_sock_waker_*`,
  `pxe_getrandom`) and `compat/compiler_rt.c`. Static archives produced:
  libcurl 1,178,214 B, libnghttp2 302,686 B, libmbedtls 672,394 B, libbrotli
  196,394 B, libminiz (incl. zlib adapter) 56,398 B (sum ≈ 2.41 MB before
  link-time dead-stripping). No QEMU run was performed.

The spike's target Mbed TLS config is `scripts/curl_pxe_test/curl_mbedtls_config.h`
(host config + §5 additions + `MBEDTLS_PLATFORM_MS_TIME_ALT`, with
`mbedtls_ms_time` supplied by `pxe_main.c`). The real browser build should use
`compat/browser_mbedtls_config.h` after the §5 additions (it already has the
time hooks and `net/tls.c` supplies `mbedtls_ms_time`).

## 11. Libraries / source not vendored (and why)

* zstd, nghttp3/ngtcp2/quiche, OpenSSL/GnuTLS/wolfSSL/Rustls/Schannel,
  librtsp/libssh/libssh2, libpsl, libidn2, GSSAPI/Kerberos, zlib proper:
  not needed for HTTP/HTTPS + h2 + Brotli + zlib-compatible gzip/deflate.
* curl tests/docs/src(tool)/examples, nghttp2 tests/examples/src/tools: not
  needed at build time; release notes/license files retained.
* A real zlib was deliberately not added: the miniz adapter covers gzip/
  deflate content decoding; if a future feature needs more zlib API, vendor
  zlib 1.3.x (zlib license) or extend the adapter.

## 12. Next steps (suggested)

1. Lead: add curl/nghttp2/brotli/miniz/mbedtls-extra sources + CFLAGS to
   `apps/browser/Makefile` and register `bcurl_transport_ops()` in browser
   startup (or route `bnet_fetch` through ops in transport.c/http.c).
2. net-core-dev: confirm mid-body-error semantics, response header block
   handling for cookies/cache/HSTS, and wire `bnet_fetch` retries/redirects to
   the curl backend; keep `BNET_BACKEND_LEGACY` fallback.
3. Optional: measure/CA-cache work, QEMU run, certificate warning UI wiring.
