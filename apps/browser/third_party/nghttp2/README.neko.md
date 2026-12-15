# nghttp2 1.71.0 (vendored for Neko Browse v3)

- Upstream: <https://nghttp2.org/> / <https://github.com/nghttp2/nghttp2>
- Release: **v1.71.0**, published 2026-11-02; tag `v1.71.0`
  (commit `80dcb8140af050fac91a7e6af4fc6dd013404bd1`)
- Release tarball: `https://github.com/nghttp2/nghttp2/releases/download/v1.71.0/nghttp2-1.71.0.tar.gz`
  - SHA-256: `0cdd35ecec77919b4b7b245f87fe8d2216e3d62da854eb0838c594ff058042fc`
- License: **MIT** (`COPYING`), all retained `lib/` sources carry the MIT
  notice. `lib/sfparse.c`/`sfparse.h` are MIT (sfparse contributors) and keep
  their notices.

## What is retained

- `lib/*.c`, `lib/*.h` — the nghttp2 library sources (frame layer, HPACK,
  session, stream state, submit, callbacks, memory, version, RFC 8941
  parser used for SETTINGS parsing).
- `lib/includes/nghttp2/*.h` — public headers. `nghttp2ver.h` was generated
  from the upstream `nghttp2ver.h.in` template (configure normally does this)
  with `NGHTTP2_VERSION "1.71.0"` and `NGHTTP2_VERSION_NUM 0x014700`.
- `COPYING` — MIT license (required notice).
- `AUTHORS` — provenance.

Not imported: `tests/`, `examples/`, `src/` (nghttp2 client/server tools),
`third-party/`, `doc/`, `bpf/`, `contrib/`, autotools/CMake files.

nghttp2 is built as a plain static C library (no `config.h`/
`HAVE_CONFIG_H`); it only needs C99 headers (`string.h`, `stdlib.h`,
`assert.h`, `stdint.h`) and, for the build config used here,
`HAVE_ARPA_INET_H`/`HAVE_NETINET_IN_H` for `htonl`/`ntohl` on the PXE target.
It is used by libcurl's HTTP/2 framing (`USE_NGHTTP2`); the application never
calls nghttp2 directly.

## Updating

Replace `lib/` with the new release (regenerate `nghttp2ver.h` from
`nghttp2ver.h.in`), update version/checksum here and in
`apps/browser/net/README_curl_build.md`.
