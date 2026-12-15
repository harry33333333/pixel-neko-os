# Browser network host tests (Phase B)

Pure host-side unit tests for `apps/browser/net/` services. They compile the
same C sources used by the PXE browser with `-DBNET_HOST_TEST`; the platform
shim (`support/bnet_host_test.c`) provides pthread mutexes/condvars, a fake
wall clock, and filesystem helpers over the host libc. No kernel or QEMU is
needed.

```sh
# from the repository root (MSYS2 / Linux / macOS, gcc required)
make -C tests/browser run
# or: sh tests/browser/run_host_tests.sh
```

Test programs:

- `url/test_url.c` — URL parsing/serialisation/resolution, IPv4, HTTP-date.
- `cookie/test_cookie.c` — RFC 6265bis CookieJar: Domain/Path defaults,
  Expires/Max-Age, Secure/HttpOnly, SameSite matrix, prefixes, public-suffix
  rejection, 4096-byte names/values, 180/4000 limits with LRU eviction, send
  order/update preservation, document.cookie, management APIs, versioned TSV
  persistence round-trip + debounced autosave.
- `security/test_security.c` — original PSL table, origin/site computation,
  Referrer-Policy, mixed content, CORS simple/preflight checks, HSTS
  (built-in + dynamic + persistence), UA/Accept/Language headers, per-tab
  limiter/breaker, transport backend seam, priority queue.
- `storage/test_storage.c` — localStorage/local origin canonicalisation,
  5 MiB quota, atomic persistence round-trip, sessionStorage per-tab isolation,
  5 MiB quota, IndexedDB availability hook, global wrappers.
- `cache/test_cache.c` — Cache-Control/Expires metadata, freshness and
  stale-while-revalidate, ETag/Last-Modified metadata refresh for 304, memory
  LRU eviction, disk persistence/reload, disk capacity LRU eviction,
  in-flight coalescing with real threads.
- `transport/test_backend.c` — compiles the real `net/http.c` against a mock
  `bnet_transport_ops_t` backend (support/stubs stubs only the unused legacy
  socket/TLS/decompression functions) and exercises backend routing: request
  header block (no request line), cookies/Referer/Origin, POST/PUT bodies,
  browser-layer redirects (302/303, default 20-hop guard, max_redirects),
  HSTS/mixed-content/CORS enforcement, CORS preflight helper, cache
  hit/304-revalidation/only-if-cached/bypass, no double decoding, streaming,
  body limits, HEAD/204, progress/cert-warning/limiter propagation.

Note: URL/encoding tests under `tests/browser/encoding/` belong to the
encoding/JS layer (not part of the Phase B net services).
