# mimalloc integration tests

Host tests and PXE build checks for the mimalloc v3.7.2 integration
(`apps/browser/third_party/mimalloc`, `sdk/libc/mimalloc`, `<pxe/mimalloc.h>`).
No QEMU is required for these; the PXE smoke ELF is built and packaged but must
be run under QEMU separately.

## Host tests

```sh
make -C tests/mimalloc run      # MSYS: make -C tests/mimalloc run CC=gcc CXX=g++
```

Requirements: host `gcc`/`g++` with pthreads (Linux CI or MSYS2).

- `test_mimalloc_api` — builds the vendored mimalloc for the host **without**
  the PXE backend and links `sdk/libc/mimalloc/pxe_mimalloc.c` with a mock
  `pxe_sys_query_meminfo`.  Covers:
  - `mi_malloc`/`mi_free`/`mi_calloc`/`mi_zalloc`/`mi_realloc` (including
    preservation, NULL/zero sizes), all size classes, 16 MiB blocks;
  - `mi_malloc_aligned`/`mi_posix_memalign`/`mi_aligned_alloc`/`mi_memalign`/
    `mi_valloc`/`mi_pvalloc` for alignments 16..65536, and `mi_new` variants;
  - 60,000-operation randomized stress with realloc/free and pattern checks;
  - 4 pthread workers doing allocate/fill/check/free plus another 4 threads
    concurrently freeing a batch allocated by the main thread (cross-thread
    free);
  - `<pxe/mimalloc.h>` stats (`allocated_current/peak/total`, reserved,
    committed, pages, kernel meminfo fields, convenience accessors) and
    `pxe_mimalloc_trim()` + post-trim allocations.
- `test_mimalloc_pxe_sim` — builds the vendored mimalloc with `-DMI_PXE=1`
  (the real PXE primitive backend) for the host and links `pxe_sim_stubs.c`,
  which emulates `pxe_vm_map_ex`/`pxe_vm_unmap`/`pxe_vm_protect`,
  `pxe_sys_query_meminfo`, `pxe_getrandom`, `pxe_get_time_ns` and
  `pxe_sleep_us` with host `mmap`/`munmap`/`mprotect` and counters.  It checks:
  - allocations/pages work through the PXE VM backend;
  - `mi_reserve_os_memory(32 MiB, commit=false, ...)` works even though PXE
    `VM_MAP` rejects `PROT_NONE` (the backend maps reservations read/write);
  - after freeing 8 MiB and calling `pxe_mimalloc_trim()`, the mock sees
    `VM_UNMAP` calls (bytes released) followed by `VM_MAP` remaps, and
    reallocating the same slices still yields correct data (recommit path);
  - 4 pthreads allocate/free through PTHREADS TLS keys, followed by trim;
  - the stats/trim glue works with the PXE backend.

  Run target sets `MIMALLOC_MAX_VABITS=47` for this test only: the host mmap
  returns MSYS/Windows addresses near 2^47 (`0x6fff...`), while the PXE kernel
  VM arena (`NEKO_VM_ARENA_END = 2^46`) fits mimalloc's default 46-bit page
  map.  This is a host-mock accommodation, not a PXE setting.

Why no host `MI_MALLOC_OVERRIDE` test: on MSYS/Cygwin, mimalloc intentionally
does not override the Cygwin DLL allocator (`_DLL` is defined by w32api), and
forcing it into an MSYS executable makes the Cygwin startup recurse before
constructors run.  The override itself is verified in the PXE ELF link check
below (`malloc == mi_malloc`, `free == mi_free`, strong `_Znwm`/`_ZdlPv`, no
picolibc nano-malloc members).

## PXE smoke app (`pxe/`)

`pxe/mimalloc_smoke.cpp` uses `malloc/calloc/realloc/aligned_alloc/
posix_memalign`, `operator new/delete`, STL containers, pthread workers and
`<pxe/mimalloc.h>` stats/trim.  Its Makefile emulates the proposed
`PXE_ALLOC=mimalloc` switch by prepending `sdk/lib/libmimalloc_pxe.a` to
`PXE_LIBS` after including `sdk/pxe_app.mk`:

```sh
# Windows/MSYS (from this directory, with /c/temp/dsh-tools in PATH)
make CC=clang.sh CXX=clangxx.sh LD=ld.sh AR=ar.sh \
     PYTHON3=C:/Python312/python.exe OUT_DIR=C:/temp/mimalloc-pxe-test/out
# Linux CI
make CC=clang CXX=clang++ LD=ld.lld AR=llvm-ar OUT_DIR=/tmp/mimalloc-pxe
```

It builds `sdk/lib/libmimalloc_pxe.a` (if missing) via
`sdk/libc/mimalloc/build.sh`, links the ELF, and packages a `.pxe` with
`mkpxe.py`.

Build/link checks performed on the resulting ELF (no QEMU execution):

- `llvm-nm`: `malloc` has the same address as `mi_malloc`, `free` as
  `mi_free`, `calloc`/`realloc`/`aligned_alloc`/`posix_memalign`/`memalign`/
  `valloc`/`pvalloc`/`malloc_usable_size` and `_Znwm`/`_Znam`/`_ZdlPv`/`_ZdaPv`/
  `_ZdlPvm`/`_ZdaPvm` are present as strong symbols; `pxe_mimalloc_stats_get`
  and `pxe_mimalloc_trim` are linked;
- `llvm-readelf -S`: no `.tbss`/`.tdata`/TLS sections;
- `llvm-nm -u`: zero undefined symbols;
- `.init_array` contains `mi_process_attach` (priority 101 constructor) before
  plain constructors; `.fini_array` contains `mi_process_detach`;
- `mkpxe.py` accepts the ELF (mkpxe rejects unresolved dynamic symbols).
