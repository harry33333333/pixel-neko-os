# mimalloc (vendored for Pixel Neko OS)

- Upstream: <https://github.com/microsoft/mimalloc>
- Version: **v3.7.2** (release 2026-11-30), tag commit
  `d152301e379fd5040408a9a1f60b4b0db9811ab4`
- License: **MIT** (see [`LICENSE`](LICENSE); byte-identical to
  `system/licenses/mimalloc.txt`, the renamed copy in the ISO license
  directory)
- Retained upstream paths: `include/**`, `src/**`, `LICENSE`, `readme.md`,
  `SECURITY.md` (plus Neko's `README.neko.md` and `neko-pxe.patch`).
- Removed upstream paths (not needed for the PXE static build): `doc/`,
  `docs/`, `test/`, `contrib/`, `bin/`, `ide/`, `cmake/`, `CMakeLists.txt`,
  `Package.swift`, `.github/`, release scripts.

The retained upstream tree is MIT-licensed; no files under other licenses are
vendored.

## Local Neko changes

All local changes are collected in [`neko-pxe.patch`](neko-pxe.patch) (applies
to the v3.7.2 upstream source tree with `git apply`):

| Path | Change |
| --- | --- |
| `src/prim/pxe/prim.c` | **New**: PXE Ring 3 primitive backend. Selected by `-DMI_PXE=1`. |
| `src/prim/prim.c` | Select the PXE backend; in the process-attach constructor call `pthread_self()` before `_mi_auto_process_init()` so the PXE runtime has installed the main thread's `%fs` base (mimalloc reads the thread pointer from `%fs:0` on x86_64). |
| `src/prim/prim-tls.c` | Only define `__mi_thread_id_helper` when `MI_NO_THREAD_POINTER` is set; it is unused when a thread pointer exists and its unconditional definition emitted a `.tbss` section (PXE has no ELF TLS runtime). |

The PXE backend uses only the SDK/PXE syscall surface:

- `pxe_vm_map_ex()` / `pxe_vm_unmap()` / `pxe_vm_protect()` (`VM_MAP`,
  `VM_UNMAP`, `VM_PROTECT`; lazily-backed zero pages inside the PXE VM arena
  `[0x1000000000, 0x400000000000)`);
- `pxe_sys_query_meminfo()` (`SYS_QUERY(MEMINFO)`) for process/system memory
  info (`mi_process_info().current_rss` and `pxe_mimalloc_stats_get()`);
- `pxe_getrandom()` for the process key/PRNG seed, `pxe_get_time_ns()` for the
  millisecond clock, `pxe_sleep_us()` for thread yield, `write(2)` for stderr;
- pthread keys (`pthread_key_create/getspecific/setspecific/delete`) for
  mimalloc's per-thread state, via `MI_TLS_MODEL_PTHREADS=1`.

### Memory release ("trim") on PXE

PXE has no `madvise()` and `VM_PROTECT` does not release physical pages. The
backend therefore implements a mimalloc purge-decommit as:

1. `pxe_vm_unmap(addr, size)` — the kernel frees the resident physical pages
   and removes the region;
2. `pxe_vm_map_ex(addr, size, READ|WRITE, &out)` with `addr` as the hint — the
   kernel returns the same address because the range was just freed and
   `VM_MAP` honours a valid page-aligned hint when free; the new mapping faults
   in fresh zero pages;
3. reports `needs_recommit = true`, so mimalloc re-commits reused slices with
   `VM_PROTECT` before handing them out.

The map/unmap/protect calls are serialized by a small spin lock inside the
backend so a concurrent mimalloc allocation cannot take the released hint
hole. `VM_MAP` rejects `PROT_NONE`, so reservations are mapped
readable/writable up-front (still lazily backed by the kernel). `_mi_prim_reset`
is a no-op; purging relies on mimalloc's `purge_decommits` option, which is on
by default. `MIMALLOC_PURGE_DECOMMITS=0` (or `purge_delay<0`) disables page
release.

## Build

The PXE static library is built by `sdk/libc/mimalloc/build.sh`:

```sh
# Linux CI
bash sdk/libc/mimalloc/build.sh
# Windows/MSYS (same toolchain setup as sdk/libc/README.md)
export PATH=/c/msys64/usr/bin:/c/temp/dsh-tools:$PATH
PXE_CC=clang.sh AR=ar bash sdk/libc/mimalloc/build.sh
```

It compiles `src/static.c` (single-TU mimalloc) and
`sdk/libc/mimalloc/pxe_mimalloc.c` into `sdk/lib/libmimalloc_pxe.a`.

Key compile definitions (see the build script for the complete flag list):

```
-DMI_PXE=1 -DMI_STATIC_LIB -DMI_MALLOC_OVERRIDE -DMI_NO_CXX_NEW_HANDLER=1
-DMI_TLS_MODEL_PTHREADS=1 -DMI_USE_PTHREADS=1 -DMI_HAS_UNISTDH=0
-DMI_NO_PTHREAD_ATFORK=1 -DNDEBUG
```

The object is built with the same target properties as the SDK POSIX runtime:
`x86_64-unknown-elf`, `-march=core2 -msse2 -mno-red-zone`, `-fPIC -fno-plt
-fvisibility=hidden`, freestanding picolibc headers.

## Integration

Link `sdk/lib/libmimalloc_pxe.a` **before** `libcxx.a`, `libcxxabi.a` and
`libpxec.a` (for example with the proposed `PXE_ALLOC=mimalloc` switch in
`sdk/pxe_app.mk`; see `sdk/libc/mimalloc/README.md`). The archive provides
strong `malloc/free/calloc/realloc/aligned_alloc/posix_memalign/memalign/
valloc/pvalloc/malloc_usable_size` and Itanium C++ `operator new/delete`
definitions; libc++abi's weak operators then resolve to mimalloc. Classic
(`PXE_RUNTIME=classic`) apps never link this library.

Public memory-pressure API: `<pxe/mimalloc.h>` (`pxe_mimalloc_stats_get`,
`pxe_mimalloc_allocated`, `pxe_mimalloc_peak`, `pxe_mimalloc_resident`,
`pxe_mimalloc_trim`, `pxe_mimalloc_version`).

## Limitations (PXE backend)

- `PXE_RUNTIME=posix` only; requires `PXE_RING=3`.
- No ELF TLS (PT_TLS): mimalloc uses `MI_TLS_MODEL_PTHREADS` and reads the
  thread id from `%fs:0` (the current `struct pxe_pthread*`). Every thread that
  allocates must be created with `pthread_create` (or
  `pxe_thread_create_ex(..., tls_base=<pthread descriptor>)`) so that its `%fs`
  base is valid. The main thread's `%fs` base is installed by mimalloc's
  priority-101 constructor. Do not allocate from constructors with priority
  `<= 100` (reserved for the compiler); normal `.init_array` constructors run
  after mimalloc.
- Uses 5 pthread keys (`PTHREAD_KEYS_MAX` is 64 in `sdk/posix/include/pthread.h`).
- `VM_MAP` has no `MAP_FIXED`; the decommit path relies on the kernel honoring
  the freed address as a hint. A concurrent raw `pxe_vm_map()` from another
  thread that bypasses mimalloc could steal the hole; the backend retries
  (unmapping the accidental mapping) while holding its spin lock. Do not issue
  raw VM mappings from render threads concurrently with allocator purging.
- Page-map sizing assumes the PXE VM arena stays below 2^46
  (`NEKO_VM_ARENA_END`).
- `MI_NO_CXX_NEW_HANDLER=1`: allocation failure in `operator new` aborts
  (`-fno-exceptions` runtime); `std::set_new_handler` is not consulted.
- `MI_HAS_UNISTDH=0` / `MI_NO_PTHREAD_ATFORK=1`: no uid/elevation detection and
  no fork handlers (PXE has no fork).
- `realpath()` is a minimal stub (copies the caller's path into the provided
  buffer; no resolution) because picolibc in the PXE build has none and
  mimalloc's `mi_realpath` references it unconditionally.
- `process_resident_bytes` in `pxe_mimalloc_stats_t` is the kernel's
  `SYS_QUERY(MEMINFO).process_used_bytes`; mimalloc's own `committed_current`
  is virtual commitment, not physical memory.
- Verified with host tests and PXE ELF build/link checks
  (`tests/mimalloc/`), not executed under QEMU in this change.
