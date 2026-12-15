# PXE mimalloc integration (optional, PXE_RUNTIME=posix)

This directory holds the Pixel Neko OS glue for
[`apps/browser/third_party/mimalloc`](../../../apps/browser/third_party/mimalloc)
(mimalloc **v3.7.2**, MIT, tag commit `d152301e379fd5040408a9a1f60b4b0db9811ab4`).

It is **opt-in** for `PXE_RUNTIME=posix` applications. Classic apps
(`PXE_RUNTIME=classic`) are untouched, and POSIX apps that do not link the
library keep using picolibc's nano allocator.

| Path | Purpose |
| --- | --- |
| `build.sh` | Compiles the vendored mimalloc (`src/static.c`, PXE backend selected by `-DMI_PXE=1`) and `pxe_mimalloc.c` into `sdk/lib/libmimalloc_pxe.a`. |
| `pxe_mimalloc.c` | Implementation of `<pxe/mimalloc.h>`: statistics/trim glue over `mi_stats_get`/`mi_collect`/`mi_arenas_purge`. |
| `README.md` | This file. |
| `pxe_app.mk.patch` | Proposed `sdk/pxe_app.mk` change (`PXE_ALLOC=mimalloc`); `sdk/pxe_app.mk` is owned by the lead. |

Public header: [`sdk/include/pxe/mimalloc.h`](../../include/pxe/mimalloc.h).

## Build

```sh
# Linux CI
bash sdk/libc/mimalloc/build.sh

# Windows/MSYS (same toolchain setup as sdk/libc/README.md)
export PATH=/c/msys64/usr/bin:/c/temp/dsh-tools:$PATH
PXE_CC=clang.sh AR=ar bash sdk/libc/mimalloc/build.sh
```

Output: `sdk/lib/libmimalloc_pxe.a` (members `mimalloc_pxe.o`, `pxe_mimalloc.o`).

Flags used for the mimalloc target (`pxe_mimalloc.c` uses the common flags only):

```
--target=x86_64-unknown-elf -m64 -march=core2 -msse2 -mno-red-zone
-fPIC -fno-plt -fvisibility=hidden -ffreestanding -nostdlib -fno-builtin
-fno-stack-protector -std=gnu11 -O2 -DNDEBUG -D_GNU_SOURCE
-DMI_PXE=1 -DMI_STATIC_LIB -DMI_MALLOC_OVERRIDE -DMI_NO_CXX_NEW_HANDLER=1
-DMI_TLS_MODEL_PTHREADS=1 -DMI_USE_PTHREADS=1 -DMI_HAS_UNISTDH=0
-DMI_NO_PTHREAD_ATFORK=1 -Wno-attribute-alias
-I apps/browser/third_party/mimalloc/include
-I sdk/posix/include -I sdk/include -I sdk/libc/include -I sdk/libc/pxe -I sdk/libpxe
```

## Linking and the `PXE_ALLOC=mimalloc` switch

**Link order matters**: `libmimalloc_pxe.a` must come before `libcxx.a`,
`libcxxabi.a`, and `libpxec.a`:

```
libmimalloc_pxe.a libcxx.a libcxxabi.a libpxec.a
```

The mimalloc object defines strong `malloc/calloc/realloc/free`,
`aligned_alloc`, `posix_memalign`, `memalign`, `valloc`, `pvalloc`,
`malloc_usable_size`, `strdup/strndup`, and the Itanium C++ `operator
new/delete` entry points. Scanning the archive first resolves the app's and
picolibc's/libc++'s allocation calls to mimalloc; picolibc's nano-malloc
member is never pulled. libc++abi's weak `operator new/delete` definitions are
overridden by mimalloc's strong ones.

Proposed `sdk/pxe_app.mk` change (see `pxe_app.mk.patch`):

1. `PXE_ALLOC ?= default` (`default` or `mimalloc`);
2. in the `PXE_RUNTIME=posix` block, prepend
   `$(SDK_DIR)/lib/libmimalloc_pxe.a` to `PXE_POSIX_LIBS` when
   `PXE_ALLOC=mimalloc`;
3. reject `PXE_ALLOC=mimalloc` with `PXE_RUNTIME=classic`;
4. add a rule for `$(SDK_DIR)/lib/libmimalloc_pxe.a` that runs
   `PXE_CC="$(CC)" AR="$(AR)" bash sdk/libc/mimalloc/build.sh`.

`tests/mimalloc/pxe/Makefile` emulates step 2 locally (it prepends the archive
after including `sdk/pxe_app.mk`) so the smoke test can be built before the
lead lands the switch.

## API (`<pxe/mimalloc.h>`)

```c
typedef struct pxe_mimalloc_stats_s {
    uint64_t allocated_current, allocated_peak, allocated_total, freed_total;
    uint64_t reserved_current, committed_current, pages_current;
    uint64_t process_resident_bytes;   /* kernel SYS_QUERY(MEMINFO) */
    uint64_t system_total_bytes, system_free_bytes, system_used_bytes;
    uint32_t page_size, meminfo_valid;
} pxe_mimalloc_stats_t;

int      pxe_mimalloc_stats_get(pxe_mimalloc_stats_t* out);
uint64_t pxe_mimalloc_allocated(void);
uint64_t pxe_mimalloc_peak(void);
uint64_t pxe_mimalloc_resident(void);
int      pxe_mimalloc_trim(void);
const char* pxe_mimalloc_version(void);
```

- `allocated_*` come from mimalloc's `mi_stats_t.allocated` (live/peak/total
  bytes). Statistics are merged lazily; call `mi_collect(false)` before reading
  if exact current numbers are needed immediately after cross-thread activity.
- `reserved_current`/`committed_current` are virtual memory, not physical
  pages (mimalloc reserves a 1 GiB arena; after startup `reserved_current` is
  already around 1 GiB while little is physically resident).
- `process_resident_bytes` is `pxe_meminfo_t.process_used_bytes` from
  `SYS_QUERY(MEMINFO)` — the kernel's count of physical pages currently mapped
  by the process. Use this (plus `system_free_bytes`/`system_used_bytes`) for
  browser memory-pressure decisions.
- `pxe_mimalloc_trim()` calls `mi_collect(true)` and `mi_arenas_purge()`.
  On PXE, empty pages/slices are decommitted through `VM_UNMAP` + `VM_MAP` in
  `src/prim/pxe/prim.c`, releasing physical pages while keeping arena
  addresses. It does not free live allocations.
- Per-tab JS heaps can use mimalloc's own heap API (`mi_heap_new`,
  `mi_heap_malloc`, `mi_heap_destroy`) via the vendored
  `apps/browser/third_party/mimalloc/include/mimalloc.h`.

## How PXE-specific requirements are handled

| Requirement | Handling |
| --- | --- |
| TLS (no ELF TLS in PXE libc) | `MI_TLS_MODEL_PTHREADS=1` (pthread keys); `%fs:0` supplies the unique thread id. The process-attach constructor calls `pthread_self()` so the main thread's `%fs` base is installed before mimalloc initializes. |
| `mmap`/`munmap`/`mprotect` | New PXE primitive backend calls `pxe_vm_map_ex`/`pxe_vm_unmap`/`pxe_vm_protect` directly. |
| No `madvise`/page discard while mapped | Purge-decommit = `VM_UNMAP` + `VM_MAP` at the same address; mimalloc is told to recommit via `VM_PROTECT`. A spin lock serializes mimalloc's VM calls. |
| No `PROT_NONE` in `VM_MAP` | The backend maps reservations readable/writable; PXE pages are lazily backed. `VM_PROTECT` still supports guard/protect operations. |
| `sysconf`, `madvise`, `getuid/...`, `pthread_atfork`, `realpath` missing | PXE backend eliminates the first four (`MI_HAS_UNISTDH=0`, `MI_NO_PTHREAD_ATFORK=1`) and provides a minimal `realpath` stub. |
| C++ new-handler symbol | `MI_NO_CXX_NEW_HANDLER=1` avoids a weak `_ZSt15get_new_handlerv` reference; `new` failure aborts (runtime is `-fno-exceptions`). |

## Limitations / caveats

- **Not run under QEMU in this change.** Host tests (`tests/mimalloc/`)
  exercise the allocator, the PXE backend via mock PXE VM/syscall stubs, and
  the `<pxe/mimalloc.h>` API; PXE ELF build/link checks verify the override
  symbols and packaging. Runtime behavior on the real kernel (page faults,
  trim, threads) still needs a QEMU smoke run.
- `pxe_mimalloc_trim()` releases physical pages only if mimalloc's
  `purge_decommits` option is enabled (default `1`) and purging is not disabled
  (`MIMALLOC_PURGE_DECOMMITS=0` or `purge_delay<0`). Otherwise decommit frees
  nothing until process exit.
- The decommit `VM_UNMAP` + `VM_MAP` path keeps the address range free for a
  short window. The backend's spin lock covers mimalloc's own VM calls; raw
  `pxe_vm_map()` calls from another thread during that window can steal the
  hint address, in which case the backend unmaps the accidental mapping and
  retries. Avoid raw VM mapping from threads while allocator trim may run.
- Every allocating thread needs a valid PXE pthread `%fs` descriptor (use
  `pthread_create`; if using raw `pxe_thread_create_ex`, pass the descriptor as
  `tls_base`). Do not allocate from constructors with priority `<= 100`.
- Page-map sizing assumes the PXE VM arena stays below 2^46
  (`NEKO_VM_ARENA_END`), which is the current kernel ABI.
- mimalloc's `mi_realpath` stub does not resolve relative paths.
- `MI_NO_CXX_NEW_HANDLER=1` means `std::set_new_handler` is not called.
- In `pxe_mimalloc_stats_t`, `committed_current` is virtual commitment; do not
  use it as resident memory. Use `process_resident_bytes` for physical usage.
- This is a **full picolibc allocator replacement** when linked: mixing
  pointers allocated before mimalloc was linked (e.g. from picolibc's own
  startup allocations) with `free` is not supported, but the PXE process
  starts with mimalloc's constructor before `main` and picolibc's malloc
  member is not pulled when link order is correct.
- If `PXE_ALLOC=mimalloc` is not enabled, apps keep picolibc's nano-malloc.
  Removing the archive from the link restores the default allocator.
