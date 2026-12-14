#ifndef _BROWSER_COMPAT_ASSERT_H
#define _BROWSER_COMPAT_ASSERT_H

/*
 * Freestanding assert shim for Neko Browse (Ring 3 PXE app).
 * Assertions are compiled out by default: this is a desktop browser, a stray
 * third-party assertion must not kill the whole application. Define
 * BROWSER_DEBUG_ASSERTS to route failures to pxe_debug_log().
 */
#ifdef BROWSER_DEBUG_ASSERTS
void __browser_assert_fail(const char* expr, const char* file, int line);
#define assert(expr) ((expr) ? (void)0 : __browser_assert_fail(#expr, __FILE__, __LINE__))
#else
#ifndef assert
#define assert(expr) ((void)0)
#endif
#endif

#endif
