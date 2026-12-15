// Pixel Neko OS PXE C++ runtime support glue.
//
// libc++ is configured with _LIBCPP_HAS_NO_EXCEPTIONS / -fno-exceptions:
// throwing becomes an abort (the PXE linker script discards .eh_frame and
// libunwind is not linked yet).  RTTI is enabled and provided by the vendored
// libc++abi typeinfo sources (stdlib_typeinfo.cpp, private_typeinfo.cpp).
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <new>

// ELF ABI requires this symbol for __cxa_atexit (provided by picolibc).
void* __dso_handle = &__dso_handle;

extern "C" {

void __cxa_pure_virtual() { abort(); }
void __cxa_deleted_virtual() { abort(); }

// Exception runtime: PXE Phase A1 is abort-only for exceptions.
void __cxa_throw(void*, void (*)(void*), void*) { abort(); }
void __cxa_rethrow() { abort(); }
void* __cxa_allocate_exception(std::size_t bytes) { return std::malloc(bytes ? bytes : 1); }
void __cxa_free_exception(void* p) { std::free(p); }
void* __cxa_begin_catch(void* p) { return p; }
void __cxa_end_catch() {}
void* __cxa_get_exception_ptr(void* p) { return p; }
void* __cxa_current_primary_exception() { return nullptr; }
void __cxa_increment_exception_refcount(void*) {}
void __cxa_decrement_exception_refcount(void*) {}
void __cxa_rethrow_primary_exception(void*) { abort(); }
bool __cxa_uncaught_exception() { return false; }
unsigned int __cxa_uncaught_exceptions() { return 0; }
const void* __cxa_current_exception_type() { return nullptr; }

// Unwinder entry points referenced by code compiled with -fexceptions.
// No unwinding is performed: a thrown exception aborts in __cxa_throw.
void _Unwind_Resume(void*) { abort(); }
void _Unwind_DeleteException(void*) {}
void _Unwind_RaiseException(void*) { abort(); }

} // extern "C"

namespace std {

static terminate_handler g_pxe_terminate_handler = abort;

terminate_handler set_terminate(terminate_handler handler) noexcept {
    terminate_handler old = g_pxe_terminate_handler;
    g_pxe_terminate_handler = handler ? handler : abort;
    return old;
}

terminate_handler get_terminate() noexcept {
    return g_pxe_terminate_handler;
}

[[noreturn]] void terminate() noexcept {
    if (g_pxe_terminate_handler) g_pxe_terminate_handler();
    abort();
}

bool uncaught_exception() noexcept { return false; }
int uncaught_exceptions() noexcept { return 0; }

} // namespace std
