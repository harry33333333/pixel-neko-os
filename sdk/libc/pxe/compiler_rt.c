/*
 * Pixel Neko OS PXE compiler-rt / libgcc integer builtins subset.
 *
 * Clang targeting x86_64-unknown-elf does not link compiler-rt or libgcc for
 * PXE applications.  A few operations (notably 128-bit division/modulo used by
 * Mbed TLS bignum, and popcount/clz/ctz helpers) are emitted as calls to these
 * library routines.  They are original Pixel Neko OS code, based on the classic
 * app-level helpers in apps/browser/compat/compiler_rt.c, and are linked into
 * libpxec.a so every PXE_RUNTIME=posix application gets them automatically.
 *
 * Deliberately implemented without compiler builtins that could lower back to
 * the very same helper (for example __builtin_popcountll -> __popcountdi2), so
 * the helpers are self-contained and cannot recurse.
 */
#include <stdint.h>
#include <stddef.h>

typedef unsigned __int128 u128_t;
typedef __int128 s128_t;

/* =========================================================================
 * popcount
 * ========================================================================= */

int __popcountsi2(uint32_t x) {
    x = x - ((x >> 1) & 0x55555555u);
    x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
    x = (x + (x >> 4)) & 0x0F0F0F0Fu;
    x = x + (x >> 8);
    x = x + (x >> 16);
    return (int)(x & 0x3Fu);
}

int __popcountdi2(uint64_t x) {
    x = x - ((x >> 1) & 0x5555555555555555ULL);
    x = (x & 0x3333333333333333ULL) + ((x >> 2) & 0x3333333333333333ULL);
    x = (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0FULL;
    x = x + (x >> 8);
    x = x + (x >> 16);
    x = x + (x >> 32);
    return (int)(x & 0x7Fu);
}

int __popcountti2(u128_t x) {
    return __popcountdi2((uint64_t)x) + __popcountdi2((uint64_t)(x >> 64));
}

/* =========================================================================
 * Count leading / trailing zeros
 * ========================================================================= */

int __clzsi2(uint32_t x) {
    if (x == 0) return 32;
    int n = 0;
    if ((x & 0xFFFF0000u) == 0) { n += 16; x <<= 16; }
    if ((x & 0xFF000000u) == 0) { n += 8;  x <<= 8;  }
    if ((x & 0xF0000000u) == 0) { n += 4;  x <<= 4;  }
    if ((x & 0xC0000000u) == 0) { n += 2;  x <<= 2;  }
    if ((x & 0x80000000u) == 0) { n += 1; }
    return n;
}

int __clzdi2(uint64_t x) {
    uint32_t hi = (uint32_t)(x >> 32);
    if (hi != 0) return __clzsi2(hi);
    return 32 + __clzsi2((uint32_t)x);
}

int __clzti2(u128_t x) {
    uint64_t hi = (uint64_t)(x >> 64);
    if (hi != 0) return __clzdi2(hi);
    return 64 + __clzdi2((uint64_t)x);
}

int __ctzsi2(uint32_t x) {
    if (x == 0) return 32;
    int n = 0;
    if ((x & 0x0000FFFFu) == 0) { n += 16; x >>= 16; }
    if ((x & 0x000000FFu) == 0) { n += 8;  x >>= 8;  }
    if ((x & 0x0000000Fu) == 0) { n += 4;  x >>= 4;  }
    if ((x & 0x00000003u) == 0) { n += 2;  x >>= 2;  }
    if ((x & 0x00000001u) == 0) { n += 1; }
    return n;
}

int __ctzdi2(uint64_t x) {
    uint32_t lo = (uint32_t)x;
    if (lo != 0) return __ctzsi2(lo);
    return 32 + __ctzsi2((uint32_t)(x >> 32));
}

int __ctzti2(u128_t x) {
    uint64_t lo = (uint64_t)x;
    if (lo != 0) return __ctzdi2(lo);
    return 64 + __ctzdi2((uint64_t)(x >> 64));
}

/* =========================================================================
 * Parity / byte swap / clrsb
 * ========================================================================= */

int __paritysi2(uint32_t x) { return __popcountsi2(x) & 1; }
int __paritydi2(uint64_t x) { return __popcountdi2(x) & 1; }
int __parityti2(u128_t x) { return __popcountti2(x) & 1; }

uint32_t __bswapsi2(uint32_t x) {
    return ((x & 0x000000FFu) << 24) | ((x & 0x0000FF00u) << 8) |
           ((x & 0x00FF0000u) >> 8)  | ((x & 0xFF000000u) >> 24);
}

uint64_t __bswapdi2(uint64_t x) {
    return ((uint64_t)__bswapsi2((uint32_t)x) << 32) |
           (uint64_t)__bswapsi2((uint32_t)(x >> 32));
}

int __clrsbsi2(uint32_t x) {
    uint32_t v = (x & 0x80000000u) ? ~x : x;
    return __clzsi2(v) - 1;
}

int __clrsbdi2(uint64_t x) {
    uint64_t v = (x & 0x8000000000000000ULL) ? ~x : x;
    return __clzdi2(v) - 1;
}

/* =========================================================================
 * 128-bit arithmetic helpers
 * ========================================================================= */

/* Low 128 bits of a * b, computed from 64-bit partial products so no
 * __multi3 self-call is emitted. */
u128_t __multi3(u128_t a, u128_t b) {
    uint64_t al = (uint64_t)a;
    uint64_t ah = (uint64_t)(a >> 64);
    uint64_t bl = (uint64_t)b;
    uint64_t bh = (uint64_t)(b >> 64);
    uint64_t lo = al * bl;
    uint64_t mid = al * bh + ah * bl;
    return (u128_t)lo + ((u128_t)mid << 64);
}

/* 128-bit shifts (the operations themselves are inline on x86_64). */
u128_t __ashlti3(u128_t a, int b) {
    return (b & 127) ? (u128_t)(a << (b & 127)) : a;
}

s128_t __ashrti3(s128_t a, int b) {
    return (b & 127) ? (s128_t)(a >> (b & 127)) : a;
}

u128_t __lshrti3(u128_t a, int b) {
    return (b & 127) ? (u128_t)(a >> (b & 127)) : a;
}

static int bitlen128(u128_t x) {
    return x ? (128 - __clzti2(x)) : 0;
}

/* Unsigned 128-bit division with remainder.  The quotient is returned and, if
 * rem is non-NULL, the remainder is stored there.  Division by zero returns
 * quotient 0 / remainder 0 instead of trapping (Mbed TLS checks divisors). */
u128_t __udivmodti4(u128_t n, u128_t d, u128_t* rem) {
    if (d == 0) {
        if (rem) *rem = 0;
        return 0;
    }
    if (n < d) {
        if (rem) *rem = n;
        return 0;
    }
    int shift = bitlen128(n) - bitlen128(d);
    u128_t q = 0;
    u128_t r = n;
    u128_t dd = d << shift;
    for (int i = shift; i >= 0; --i) {
        if (r >= dd) {
            r -= dd;
            q |= (u128_t)1 << i;
        }
        dd >>= 1;
    }
    if (rem) *rem = r;
    return q;
}

u128_t __udivti3(u128_t a, u128_t b) {
    return __udivmodti4(a, b, NULL);
}

u128_t __umodti3(u128_t a, u128_t b) {
    u128_t r = 0;
    (void)__udivmodti4(a, b, &r);
    return r;
}

static u128_t neg128(u128_t x) {
    return (u128_t)0 - x; /* works for x == 0 as well as 2^127 */
}

s128_t __divti3(s128_t a, s128_t b) {
    int neg = (a < 0) != (b < 0);
    u128_t ua = (a < 0) ? neg128((u128_t)a) : (u128_t)a;
    u128_t ub = (b < 0) ? neg128((u128_t)b) : (u128_t)b;
    u128_t q = __udivmodti4(ua, ub, NULL);
    return neg ? (s128_t)neg128(q) : (s128_t)q;
}

s128_t __modti3(s128_t a, s128_t b) {
    int neg = (a < 0);
    u128_t ua = (a < 0) ? neg128((u128_t)a) : (u128_t)a;
    u128_t ub = (b < 0) ? neg128((u128_t)b) : (u128_t)b;
    u128_t r = 0;
    (void)__udivmodti4(ua, ub, &r);
    return neg ? (s128_t)neg128(r) : (s128_t)r;
}

s128_t __divmodti4(s128_t a, s128_t b, s128_t* rem) {
    int neg_q = (a < 0) != (b < 0);
    int neg_r = (a < 0);
    u128_t ua = (a < 0) ? neg128((u128_t)a) : (u128_t)a;
    u128_t ub = (b < 0) ? neg128((u128_t)b) : (u128_t)b;
    u128_t r = 0;
    u128_t q = __udivmodti4(ua, ub, &r);
    if (rem) *rem = neg_r ? (s128_t)neg128(r) : (s128_t)r;
    return neg_q ? (s128_t)neg128(q) : (s128_t)q;
}

/* picolibc's strerror() calls this weak user hook for unknown errno values.
 * A weak undefined reference is rejected by the PXE image loader, so provide
 * a strong definition returning NULL (the standard fallback behavior). */
char* _user_strerror(int errnum, int internal, int* errptr) {
    (void)errnum;
    (void)internal;
    (void)errptr;
    return 0;
}
