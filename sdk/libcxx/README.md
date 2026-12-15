# SDK POSIX C++ runtime (LLVM libc++ 19.1.7)

`PXE_RUNTIME=posix` applications can use C++17/20 STL headers from libc++.
Classic applications (`PXE_RUNTIME=classic`) are unchanged and keep
`-fno-exceptions -fno-rtti` without the STL.

## Layout

| Path | Contents |
| --- | --- |
| `llvm/libcxx/{include,src}` | LLVM libc++ 19.1.7 headers and sources (`LICENSE.TXT`, `CREDITS.TXT`). |
| `llvm/libcxxabi/{include,src}` | LLVM libc++abi headers/sources (`LICENSE.TXT`), including `src/demangle`. |
| `llvm/libunwind/{include,src}` | LLVM libunwind 19.1.7 headers/sources (`LICENSE.TXT`). Vendored for future unwinder work; **not built or linked** in Phase A1. |
| `include/__config_site` | Pixel Neko OS freestanding libc++ configuration. |
| `include/__assertion_handler` | Upstream default assertion handler (`vendor/llvm/default_assertion_handler.in`). |
| `pxe/cxx_support.cpp` | `__dso_handle`, aborting exception/`_Unwind_*` stubs, `std::terminate`/`uncaught_exceptions`, `__cxa_pure_virtual`. |
| `build.sh` | Builds `sdk/lib/libcxx.a` and `sdk/lib/libcxxabi.a`. |

Upstream: LLVM 19.1.7 (tag `llvmorg-19.1.7`),
https://github.com/llvm/llvm-project.  License: Apache-2.0 WITH LLVM-exception
(each component keeps its `LICENSE.TXT`).  Tests, benchmarks, docs, examples,
CMake glue and `libcxx/modules`, `libcxx/utils`, `libcxx/vendor` are not
vendored (only the assertion template was copied into `include/`).  No
GPL/LGPL/AGPL/MPL source files are present in the retained subtrees.

## Configuration

`sdk/libcxx/include/__config_site`:

```
_LIBCPP_ABI_VERSION 1
_LIBCPP_HARDENING_MODE_DEFAULT _LIBCPP_HARDENING_MODE_NONE
_LIBCPP_HAS_NO_THREADS
_LIBCPP_HAS_NO_LOCALIZATION
_LIBCPP_HAS_NO_WIDE_CHARACTERS
_LIBCPP_HAS_NO_TIME_ZONE_DATABASE
_LIBCPP_HAS_NO_MONOTONIC_CLOCK
_LIBCPP_HAS_NO_RANDOM_DEVICE
_LIBCPP_HAS_NO_FILESYSTEM
_LIBCPP_HAS_NO_STD_MODULES
_LIBCPP_HAS_NO_VENDOR_AVAILABILITY_ANNOTATIONS
_LIBCPP_DISABLE_VISIBILITY_ANNOTATIONS
```

Compiled with: `-ffreestanding -fPIC -fno-plt -fvisibility=hidden
-std=gnu++20 -O2 -fno-exceptions -frtti -nostdinc++`, including the overlay,
`llvm/libcxx/include` and the picolibc headers from `sdk/libc/include`
(`build.sh` adds `--target=x86_64-unknown-elf` when using clang).

libc++ objects: `algorithm any bind call_once charconv chrono error_category
functional hash legacy_pointer_safety memory memory_resource new_handler
new_helpers optional print stdexcept string system_error typeinfo valarray
variant vector verbose_abort ryu/{d2fixed,d2s,f2s}`.

libc++abi objects: `abort_message stdlib_new_delete stdlib_exception
stdlib_typeinfo private_typeinfo cxa_guard` (guard built with
`-D_LIBCXXABI_HAS_NO_THREADS`), plus `pxe/cxx_support.cpp`.

With `-frtti` these provide `typeid`, `dynamic_cast` (`__dynamic_cast` from
`private_typeinfo.cpp`) and the `std::exception`/`bad_cast`/`bad_alloc` vtables.
`operator new/delete` come from libc++abi's `stdlib_new_delete.cpp` (weak
symbols, single-argument and aligned forms); an application may override them.

**Exceptions are disabled and abort-only**: `_Unwind_Resume`/`_Unwind_RaiseException`
and `__cxa_throw` in `cxx_support.cpp` call `abort()`.  `sdk/crt/pxe_pie.ld`
discards `.eh_frame`, and libunwind is not linked.  Code written with
`-fno-exceptions` (the default for `PXE_RUNTIME=posix`) is unaffected.

## Build

Debian/Ubuntu CI packages: `clang` (recommended; `g++` also works for the
headers), `binutils`.  No CMake is needed for this step.

```sh
CXX=clang++ AR=ar bash sdk/libcxx/build.sh
```

Outputs: `sdk/lib/libcxx.a` and `sdk/lib/libcxxabi.a`.  On Windows/MSYS:
`CXX=clangxx.sh AR=ar bash sdk/libcxx/build.sh` with
`/c/msys64/usr/bin:/c/temp/dsh-tools` on `PATH`.  `pxe_app.mk` invokes this
script on demand when the libraries are missing.

## Using it

`PXE_RUNTIME=posix` in an application Makefile adds:

- include path: `-isystem sdk/libcxx/include -isystem
  sdk/libcxx/llvm/libcxx/include` before picolibc headers;
- C++ flags: `-std=gnu++20 -fno-exceptions -frtti` by default
  (`PXE_RTTI=0` selects `-fno-rtti`; `PXE_CXX_STD=gnu++17` is also possible);
- link: `crt0_r3_posix.o app.o ... libcxx.a libcxxabi.a libpxec.a`.

Note: `-ffreestanding` is removed from the POSIX C++ command line because
clang mangles `int main(...)` into `_Z4mainiPPc` under `-ffreestanding`; the
PXE startup code expects a C `main` symbol (as usual for clang C++).

## Known limitations

- No locale/iostream integration: `<iostream>`, `<sstream>`, `<locale>`,
  `<fstream>`, `<filesystem>`, `<thread>`/`<mutex>` support is omitted or
  unavailable with the configuration above.  Use `<cstdio>`, `<string>`,
  containers, `<functional>`, `<memory>`, `<optional>`, `<variant>`,
  `<algorithm>`, `<chrono>` (steady/system clocks via picolibc), `<charconv>`.
  litehtml's two `<sstream>` uses must be patched/avoided; define
  `LITEHTML_NO_THREADS` for its mutex usage.
- No exceptions (throw aborts), no `std::uncaught_exceptions` state.
- RTTI is enabled in the prebuilt library.  Applications compiled with
  `-fno-rtti` may use non-RTTI templates but should not instantiate
  `std::any`/`dynamic_cast`; mixing is unsupported.
- `std::thread`, `std::mutex`, `std::condition_variable` are not provided by
  libc++ here (`_LIBCPP_HAS_NO_THREADS`).  The C `pthread` API from
  `sdk/libpxe/pthread.c` is available for C/C++ code.
- Long-double math is limited by the picolibc runtime (see
  `sdk/libc/README.md`); `std::stold` falls back to double precision.
- Initialization order: `.init_array` runs in `crt0_r3_posix.asm` before
  `main`; `.fini_array`/atexit run through picolibc `exit()`.
