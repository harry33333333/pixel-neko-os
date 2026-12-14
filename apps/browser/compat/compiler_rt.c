/*
 * Freestanding replacements for the libgcc / compiler-rt helper routines
 * that Clang may emit for 128-bit division and bit manipulation. PXE does not
 * link libgcc, so these must live in the app when referenced.
 */
#include <stdint.h>
#include <stddef.h>

int __popcountsi2(uint32_t x) {
    int c = 0;
    while (x) { x &= x - 1u; c++; }
    return c;
}

int __popcountdi2(uint64_t x) {
    int c = 0;
    while (x) { x &= x - 1ULL; c++; }
    return c;
}

int __clzsi2(uint32_t x) {
    if (x == 0) return 32;
    int n = 0;
    for (int bit = 31; bit >= 0; bit--) {
        if (x & (1u << bit)) break;
        n++;
    }
    return n;
}

int __clzdi2(uint64_t x) {
    if (x == 0) return 64;
    int n = 0;
    for (int bit = 63; bit >= 0; bit--) {
        if (x & (1ULL << bit)) break;
        n++;
    }
    return n;
}

int __ctzsi2(uint32_t x) {
    if (x == 0) return 32;
    int n = 0;
    while ((x & 1u) == 0) { x >>= 1; n++; }
    return n;
}

int __ctzdi2(uint64_t x) {
    if (x == 0) return 64;
    int n = 0;
    while ((x & 1ULL) == 0) { x >>= 1; n++; }
    return n;
}

uint32_t __bswapsi2(uint32_t x) {
    return ((x & 0x000000ffu) << 24) | ((x & 0x0000ff00u) << 8) |
           ((x & 0x00ff0000u) >> 8) | ((x & 0xff000000u) >> 24);
}

uint64_t __bswapdi2(uint64_t x) {
    return ((uint64_t)__bswapsi2((uint32_t)x) << 32) |
           (uint64_t)__bswapsi2((uint32_t)(x >> 32));
}

typedef unsigned __int128 u128_t;
typedef __int128 s128_t;

static void udivmod128(u128_t n, u128_t d, u128_t* q, u128_t* r) {
    if (d == 0) {
        if (q) *q = 0;
        if (r) *r = 0;
        return;
    }
    u128_t quo = 0;
    u128_t rem = 0;
    for (int i = 127; i >= 0; i--) {
        rem = (rem << 1) | ((n >> i) & 1u);
        if (rem >= d) {
            rem -= d;
            quo |= ((u128_t)1 << i);
        }
    }
    if (q) *q = quo;
    if (r) *r = rem;
}

u128_t __udivmodti4(u128_t a, u128_t b, u128_t* rem) {
    u128_t q = 0;
    udivmod128(a, b, &q, rem);
    return q;
}

u128_t __udivti3(u128_t a, u128_t b) {
    u128_t q = 0;
    udivmod128(a, b, &q, NULL);
    return q;
}

u128_t __umodti3(u128_t a, u128_t b) {
    u128_t r = 0;
    udivmod128(a, b, NULL, &r);
    return r;
}

s128_t __divti3(s128_t a, s128_t b) {
    int neg = 0;
    u128_t ua, ub;
    if (a < 0) { neg = !neg; ua = (u128_t)(-(a + 1)) + 1u; } else ua = (u128_t)a;
    if (b < 0) { neg = !neg; ub = (u128_t)(-(b + 1)) + 1u; } else ub = (u128_t)b;
    u128_t q = 0;
    udivmod128(ua, ub, &q, NULL);
    return neg ? -(s128_t)q : (s128_t)q;
}

s128_t __modti3(s128_t a, s128_t b) {
    int neg = (a < 0);
    u128_t ua, ub;
    if (a < 0) ua = (u128_t)(-(a + 1)) + 1u; else ua = (u128_t)a;
    if (b < 0) ub = (u128_t)(-(b + 1)) + 1u; else ub = (u128_t)b;
    u128_t r = 0;
    udivmod128(ua, ub, NULL, &r);
    return neg ? -(s128_t)r : (s128_t)r;
}
