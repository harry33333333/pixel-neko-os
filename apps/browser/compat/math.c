/*
 * Freestanding soft-float math library for Neko Browse.
 * Adapted/expanded from apps/vplayer/compat/libc_shim.c (SSE2 sqrt + polynomial).
 * All functions are plain C11 with no libm dependency.
 */
#include <math.h>

#include <stdint.h>

typedef union {
    double d;
    uint64_t u;
} d_bits_t;

static inline uint64_t d_bits(double x) {
    d_bits_t b;
    b.d = x;
    return b.u;
}
static inline double d_from_bits(uint64_t u) {
    d_bits_t b;
    b.u = u;
    return b.d;
}
static inline int d_is_nan(double x) { return (d_bits(x) & UINT64_C(0x7ff0000000000000)) == UINT64_C(0x7ff0000000000000) && (d_bits(x) & UINT64_C(0x000fffffffffffff)) != 0; }
static inline int d_is_inf(double x) { return (d_bits(x) & UINT64_C(0x7fffffffffffffff)) == UINT64_C(0x7ff0000000000000); }
static inline double d_nan(void) { return d_from_bits(UINT64_C(0x7ff8000000000000)); }
static inline double d_inf(void) { return d_from_bits(UINT64_C(0x7ff0000000000000)); }

double fabs(double x) { return d_from_bits(d_bits(x) & UINT64_C(0x7fffffffffffffff)); }
float fabsf(float x) { return (float)fabs((double)x); }

double floor(double x) {
    if (d_is_nan(x) || d_is_inf(x)) return x;
    if (fabs(x) >= 4503599627370496.0) return x; /* 2^52 */
    long long i = (long long)x;
    double d = (double)i;
    return (x < d) ? d - 1.0 : d;
}
float floorf(float x) { return (float)floor((double)x); }

double ceil(double x) {
    if (d_is_nan(x) || d_is_inf(x)) return x;
    if (fabs(x) >= 4503599627370496.0) return x;
    long long i = (long long)x;
    double d = (double)i;
    return (x > d) ? d + 1.0 : d;
}
float ceilf(float x) { return (float)ceil((double)x); }

double trunc(double x) {
    if (d_is_nan(x) || d_is_inf(x)) return x;
    if (fabs(x) >= 4503599627370496.0) return x;
    return x < 0.0 ? ceil(x) : floor(x);
}
float truncf(float x) { return (float)trunc((double)x); }

double round(double x) {
    if (d_is_nan(x) || d_is_inf(x)) return x;
    if (fabs(x) >= 4503599627370496.0) return x;
    return x >= 0.0 ? floor(x + 0.5) : ceil(x - 0.5);
}
float roundf(float x) { return (float)round((double)x); }

double rint(double x) {
    if (d_is_nan(x) || d_is_inf(x)) return x;
    if (fabs(x) >= 4503599627370496.0) return x;
    double f = floor(x);
    double frac = x - f;
    if (frac < 0.5) return f;
    if (frac > 0.5) return f + 1.0;
    /* Halfway: round to even. */
    long long fi = (long long)f;
    return (fi & 1) ? f + 1.0 : f;
}
float rintf(float x) { return (float)rint((double)x); }
double nearbyint(double x) { return rint(x); }

long lrint(double x) { return (long)rint(x); }
long lrintf(float x) { return (long)rint((double)x); }
long long llrint(double x) { return (long long)rint(x); }
long lround(double x) { return (long)round(x); }

double sqrt(double x) {
    double r;
    __asm__ volatile("sqrtsd %1, %0" : "=x"(r) : "x"(x));
    return r;
}
float sqrtf(float x) {
    float r;
    __asm__ volatile("sqrtss %1, %0" : "=x"(r) : "x"(x));
    return r;
}

double ldexp(double x, int exp) {
    if (d_is_nan(x) || d_is_inf(x) || x == 0.0) return x;
    while (exp > 1023) { x *= d_from_bits(UINT64_C(0x7fe0000000000000)); exp -= 1023; if (d_is_inf(x)) return x; }
    while (exp < -1022) { x *= d_from_bits(UINT64_C(0x0010000000000000)); exp += 1022; if (x == 0.0) return x; }
    if (exp == 0) return x;
    return x * d_from_bits((uint64_t)(exp + 1023) << 52);
}

double frexp(double x, int* exp) {
    if (exp) *exp = 0;
    if (d_is_nan(x) || d_is_inf(x) || x == 0.0) return x;
    uint64_t u = d_bits(x);
    int e = (int)((u >> 52) & 0x7ffu);
    if (e == 0) {
        /* Subnormal: normalise. */
        x *= 9007199254740992.0; /* 2^53 */
        u = d_bits(x);
        e = (int)((u >> 52) & 0x7ffu) - 53;
    }
    if (exp) *exp = e - 1022;
    u = (u & ~UINT64_C(0x7ff0000000000000)) | UINT64_C(0x3fe0000000000000);
    return d_from_bits(u);
}

double copysign(double x, double y) {
    return d_from_bits((d_bits(x) & UINT64_C(0x7fffffffffffffff)) | (d_bits(y) & UINT64_C(0x8000000000000000)));
}
float copysignf(float x, float y) { return (float)copysign((double)x, (double)y); }

double modf(double x, double* iptr) {
    if (d_is_nan(x)) { if (iptr) *iptr = x; return x; }
    if (d_is_inf(x)) { if (iptr) *iptr = x; return copysign(0.0, x); }
    double ip = trunc(x);
    if (iptr) *iptr = ip;
    return copysign(x - ip, x);
}

double fmod(double x, double y) {
    if (y == 0.0 || d_is_nan(x) || d_is_nan(y) || d_is_inf(x)) return d_nan();
    if (d_is_inf(y)) return x;
    double ax = fabs(x), ay = fabs(y);
    if (ax < ay) return x;
    int ex, ey;
    frexp(ax, &ex);
    frexp(ay, &ey);
    double r = ax;
    for (int k = ex - ey; k >= 0; k--) {
        double d = ldexp(ay, k);
        if (r >= d) r -= d;
    }
    return x < 0.0 ? -r : r;
}
float fmodf(float x, float y) { return (float)fmod((double)x, (double)y); }

double exp(double x) {
    if (d_is_nan(x)) return x;
    if (x > 709.78271289338397) return d_inf();
    if (x < -745.1332191019411) return 0.0;
    const double ln2 = 0.69314718055994530942;
    int k = (int)floor(x / ln2 + 0.5);
    double r = x - (double)k * ln2;
    /* Taylor series for e^r, |r| <= ln2/2 */
    double term = 1.0, sum = 1.0;
    for (int i = 1; i <= 18; i++) {
        term *= r / (double)i;
        sum += term;
    }
    return ldexp(sum, k);
}

double exp2(double x) {
    if (d_is_nan(x)) return x;
    if (x > 1024.0) return d_inf();
    if (x < -1075.0) return 0.0;
    return exp(x * 0.69314718055994530942);
}

double expm1(double x) {
    if (fabs(x) < 0.25) {
        double term = x, sum = x;
        for (int i = 2; i <= 22; i++) {
            term *= x / (double)i;
            sum += term;
        }
        return sum;
    }
    return exp(x) - 1.0;
}

double log(double x) {
    if (d_is_nan(x)) return x;
    if (x < 0.0) return d_nan();
    if (x == 0.0) return -d_inf();
    if (d_is_inf(x)) return x;
    int e = 0;
    double m = frexp(x, &e);
    if (m < 0.70710678118654752440) {
        m *= 2.0;
        e -= 1;
    }
    /* log(m), m in [0.707, 1.414]: atanh series s=(m-1)/(m+1), |s|<=0.1716 */
    double s = (m - 1.0) / (m + 1.0);
    double s2 = s * s;
    double p = s, sum = s;
    for (int i = 3; i <= 39; i += 2) {
        p *= s2;
        sum += p / (double)i;
    }
    return 2.0 * sum + (double)e * 0.69314718055994530942;
}

double log2(double x) { return log(x) * 1.44269504088896340736; }
double log10(double x) { return log(x) * 0.43429448190325182765; }

double log1p(double x) {
    if (x <= -1.0) return x == -1.0 ? -d_inf() : d_nan();
    if (fabs(x) < 0.25) {
        double term = x, sum = x;
        for (int i = 2; i <= 24; i++) {
            term *= -x;
            sum += term / (double)i;
        }
        return sum;
    }
    return log(1.0 + x);
}

double pow(double x, double y) {
    if (y == 0.0 || x == 1.0) return 1.0;
    if (d_is_nan(x) || d_is_nan(y)) return d_nan();
    if (x == 0.0) {
        if (y < 0.0) return d_inf();
        return 0.0;
    }
    if (x < 0.0) {
        double iy = floor(y);
        if (y != iy) return d_nan();
        double r = exp(y * log(-x));
        return fmod(iy, 2.0) != 0.0 ? -r : r;
    }
    if (d_is_inf(y)) {
        if (x > 1.0) return y > 0.0 ? d_inf() : 0.0;
        return y > 0.0 ? 0.0 : d_inf();
    }
    if (x == 2.0) {
        if (y == floor(y) && y > -1023.0 && y < 1024.0) return ldexp(1.0, (int)y);
    }
    return exp(y * log(x));
}

/* Trigonometric helpers. */
static double sin_core(double x) {
    /* |x| <= pi/4 */
    double x2 = x * x;
    return x * (1.0 - x2 * (1.0 / 6.0 - x2 * (1.0 / 120.0 - x2 * (1.0 / 5040.0 -
           x2 * (1.0 / 362880.0 - x2 * (1.0 / 39916800.0 - x2 * (1.0 / 6227020800.0 -
           x2 / 1307674368000.0)))))));
}
static double cos_core(double x) {
    double x2 = x * x;
    return 1.0 - x2 * (0.5 - x2 * (1.0 / 24.0 - x2 * (1.0 / 720.0 - x2 * (1.0 / 40320.0 -
           x2 * (1.0 / 3628800.0 - x2 * (1.0 / 479001600.0 - x2 * (1.0 / 87178291200.0 -
           x2 / 20922789888000.0)))))));
}

static void sincos_quadrant(double x, int* quadrant, double* r) {
    const double two_over_pi = 0.63661977236758134308;
    double k = rint(x * two_over_pi);
    long long ki = (long long)k;
    *quadrant = (int)(ki & 3);
    /* Cody-Waite style split of pi/2 for better accuracy on large args. */
    const double pio2_hi = 1.57079632673412561417;
    const double pio2_lo = 6.07710050650619224932e-11;
    *r = (x - k * pio2_hi) - k * pio2_lo;
}

double sin(double x) {
    if (d_is_nan(x) || d_is_inf(x)) return d_nan();
    /* Reduce huge arguments modulo 2pi first to keep k finite. */
    const double twopi = 6.28318530717958647692;
    if (fabs(x) > 1e6) x = x - twopi * rint(x / twopi);
    int q; double r;
    sincos_quadrant(x, &q, &r);
    switch (q) {
        case 0: return sin_core(r);
        case 1: return cos_core(r);
        case 2: return -sin_core(r);
        default: return -cos_core(r);
    }
}
float sinf(float x) { return (float)sin((double)x); }

double cos(double x) {
    if (d_is_nan(x) || d_is_inf(x)) return d_nan();
    const double twopi = 6.28318530717958647692;
    if (fabs(x) > 1e6) x = x - twopi * rint(x / twopi);
    int q; double r;
    sincos_quadrant(x, &q, &r);
    switch (q) {
        case 0: return cos_core(r);
        case 1: return -sin_core(r);
        case 2: return -cos_core(r);
        default: return sin_core(r);
    }
}
float cosf(float x) { return (float)cos((double)x); }

double tan(double x) {
    double c = cos(x);
    if (c == 0.0) return d_inf();
    return sin(x) / c;
}
float tanf(float x) { return (float)tan((double)x); }

double atan(double x) {
    if (d_is_nan(x)) return x;
    int neg = 0;
    if (x < 0.0) { neg = 1; x = -x; }
    if (d_is_inf(x)) return neg ? -1.57079632679489661923 : 1.57079632679489661923;
    int inv = 0;
    if (x > 1.0) { inv = 1; x = 1.0 / x; }
    const double tan_pi_8 = 0.41421356237309504880;
    int add_pi4 = 0;
    if (x > tan_pi_8) {
        x = (x - 1.0) / (x + 1.0);
        add_pi4 = 1;
    }
    double x2 = x * x;
    double term = x, sum = x;
    for (int i = 3; i <= 61; i += 2) {
        term *= -x2;
        sum += term / (double)i;
        if (fabs(term) < 1e-18) break;
    }
    if (add_pi4) sum += 0.78539816339744830962;
    if (inv) sum = 1.57079632679489661923 - sum;
    return neg ? -sum : sum;
}

double atan2(double y, double x) {
    if (d_is_nan(x) || d_is_nan(y)) return d_nan();
    if (x > 0.0) return atan(y / x);
    if (x < 0.0) {
        if (y >= 0.0) return atan(y / x) + 3.14159265358979323846;
        return atan(y / x) - 3.14159265358979323846;
    }
    if (y > 0.0) return 1.57079632679489661923;
    if (y < 0.0) return -1.57079632679489661923;
    return 0.0;
}

double asin(double x) {
    if (d_is_nan(x)) return x;
    if (x > 1.0 || x < -1.0) return d_nan();
    if (x == 1.0) return 1.57079632679489661923;
    if (x == -1.0) return -1.57079632679489661923;
    return atan2(x, sqrt(1.0 - x * x));
}

double acos(double x) {
    if (d_is_nan(x)) return x;
    if (x > 1.0 || x < -1.0) return d_nan();
    return 1.57079632679489661923 - asin(x);
}

double sinh(double x) {
    if (x > 709.78271289338397) return d_inf();
    if (x < -709.78271289338397) return -d_inf();
    if (fabs(x) < 1e-5) return x + x * x * x / 6.0;
    double ep = exp(x), em = 1.0 / ep;
    return 0.5 * (ep - em);
}

double cosh(double x) {
    if (fabs(x) > 709.78271289338397) return d_inf();
    double ep = exp(x), em = 1.0 / ep;
    return 0.5 * (ep + em);
}

double tanh(double x) {
    if (x > 20.0) return 1.0;
    if (x < -20.0) return -1.0;
    double e2 = exp(2.0 * x);
    return (e2 - 1.0) / (e2 + 1.0);
}

double asinh(double x) {
    if (x < 0.0) return -asinh(-x);
    return log(x + sqrt(x * x + 1.0));
}

double acosh(double x) {
    if (x < 1.0) return d_nan();
    return log(x + sqrt(x * x - 1.0));
}

double atanh(double x) {
    if (x >= 1.0 || x <= -1.0) return x == 1.0 ? d_inf() : (x == -1.0 ? -d_inf() : d_nan());
    return 0.5 * log((1.0 + x) / (1.0 - x));
}

double hypot(double x, double y) {
    x = fabs(x);
    y = fabs(y);
    if (d_is_inf(x) || d_is_inf(y)) return d_inf();
    if (x < y) { double t = x; x = y; y = t; }
    if (x == 0.0) return 0.0;
    double r = y / x;
    return x * sqrt(1.0 + r * r);
}

double cbrt(double x) {
    if (x == 0.0 || d_is_nan(x) || d_is_inf(x)) return x;
    int neg = x < 0.0;
    double a = fabs(x);
    int e = 0;
    double m = frexp(a, &e);
    /* Scale exponent in multiples of 3. */
    int e3 = e / 3;
    int rem = e - e3 * 3;
    double r = ldexp(m, rem); /* r in [0.5, 8) */
    double y = 1.5;
    for (int i = 0; i < 40; i++) {
        double ny = (2.0 * y + r / (y * y)) / 3.0;
        if (fabs(ny - y) < 1e-16 * fabs(ny)) { y = ny; break; }
        y = ny;
    }
    double res = ldexp(y, e3);
    return neg ? -res : res;
}

double fmax(double x, double y) {
    if (d_is_nan(x)) return y;
    if (d_is_nan(y)) return x;
    return x > y ? x : y;
}

double fmin(double x, double y) {
    if (d_is_nan(x)) return y;
    if (d_is_nan(y)) return x;
    return x < y ? x : y;
}

double fdim(double x, double y) {
    if (d_is_nan(x) || d_is_nan(y)) return d_nan();
    return x > y ? x - y : 0.0;
}

double fma(double x, double y, double z) {
    return x * y + z;
}

double nan(const char* tag) {
    (void)tag;
    return d_nan();
}
