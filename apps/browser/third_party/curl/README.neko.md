# libcurl 8.24.0 (vendored for Neko Browse v3)

- Upstream: <https://curl.se/> / <https://github.com/curl/curl>
- Release: **8.24.0**, published 2026-12-09; tag `curl-8_24_0`
  (commit `e84766b621302deca6061aa5687a24e73bfaabbe`)
- Release tarball: `https://curl.se/download/curl-8.24.0.tar.gz`
  - SHA-256: `879678355aba249bff88332d297dae28c606dbd435720faa52d166c2abf15ef4`
- License: **curl** (MIT-style, see `COPYING`), SPDX `curl` on every retained
  source file. Two files are ISC (`lib/curlx/inet_ntop.c`,
  `lib/curlx/inet_pton.c`) and `lib/vssh/vssh.c` is `curl AND ISC`; both
  licenses are on the project allow-list (MIT/ISC).

## What is retained

- `include/curl/*.h` — public libcurl headers (curl 8.24.0 API).
- `lib/**` — the complete curl library source tree (`*.c`, `*.h`,
  `Makefile.inc`, `CMakeLists.txt`). Only the sources selected by
  `apps/browser/net/curl_config.h` are compiled; protocol/TLS/SSH/QUIC
  back-ends that are disabled compile to empty translation units.
- `COPYING` — curl license (required notice).
- `RELEASE-NOTES` — upstream release notes for provenance.

Not imported: `tests/`, `docs/`, `src/` (curl tool), `projects/`, `scripts/`,
`CMake/`, autotools files, `Makefile.in`/`configure*`, `m4/`. No source file
under `lib/` or `include/` was modified. `lib/vssh/vssh.c` is retained but
never compiled (no SSH support enabled); the ISC notice in that file is
preserved as-is.

## Build configuration

The Neko Browse build does **not** run curl's configure/CMake. It compiles
the required sources with a hand-maintained `curl_config.h`
(`apps/browser/net/curl_config.h`) and `-DHAVE_CONFIG_H`. Enabled features:

| Feature | Config macro | Dependency |
| :--- | :--- | :--- |
| HTTP + HTTPS only | all `CURL_DISABLE_*` protocol macros | — |
| TLS backend | `USE_MBEDTLS` | `apps/browser/third_party/mbedtls` 3.6.8 |
| HTTP/2 | `USE_NGHTTP2` | `apps/browser/third_party/nghttp2` 1.71.0 |
| Brotli | `HAVE_BROTLI`, `HAVE_BROTLI_DECODE_H` | `apps/browser/third_party/brotli` |
| gzip/deflate | `CURL_HAVE_ZLIB` | `apps/browser/third_party/miniz` via a `zlib.h` wrapper |
| cookies | **disabled** (`CURL_DISABLE_COOKIES`) | browser CookieJar |
| redirects | not followed (per-easy `CURLOPT_FOLLOWLOCATION=0`) | browser layer |
| threads | none (`USE_THREADS` undefined; synchronous resolver) | single network thread owns the multi handle |
| IPv6 | disabled | PXE is IPv4-only |
| socketpair | disabled (`CURL_DISABLE_SOCKETPAIR`) | PXE has no socketpair; transport polls with its own waker |

No curl plugin/bash completion/etc. features are enabled. mbedTLS 3.x requires
`MBEDTLS_CTR_DRBG_C` and `MBEDTLS_ENTROPY_C` by curl's `vtls/mbedtls.c` (see
`apps/browser/net/README_curl_build.md` for the exact config additions).

## Updating

1. Replace `include/` and `lib/` with the new release's counterparts.
2. Update version/SHA-256 above and in `apps/browser/net/README_curl_build.md`.
3. Re-run the host build (`scripts/build_browser_curl_host.sh`) and the PXE
   build (`scripts/build_browser_curl_pxe.sh`) and add any new source file
   names referenced by the selected configurations.
