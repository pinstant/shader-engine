// SPDX-License-Identifier: MIT
// math2.c - freestanding libm, the rest of C99 <math.h> (double and float):
// hyperbolics, exp2/log2/log1p/expm1, cbrt, hypot, frexp/ldexp/scalbn, modf,
// exact fmod/remainder, rounding, and every float ("f") form as a real
// symbol (clang turns (float)fmod(f, c) and similar into fmodf calls).
// Float forms compute in double and round once: correctly rounded or within
// an ulp for the ranges a game uses. Copyright (c) 2026 The Pinstant SDK
// authors.

#define _PIN_LIBM_IMPL
#include <math.h>
#include <stdint.h>

typedef union { double f; uint64_t i; } dbits;

// Weak: a program or port that brings its own (say exp2) keeps it, without a
// duplicate-symbol error when something else pulls this object in.
#define W __attribute__((weak))

static const double LN2_ = 6.93147180559945286227e-01;
static const double LOG2E_ = 1.44269504088896338700e+00;

// ---- builtin-backed (single AArch64 instructions), as real symbols too ----
W double sqrt(double x) { return __builtin_sqrt(x); }
W float  sqrtf(float x) { return __builtin_sqrtf(x); }
W double fabs(double x) { return __builtin_fabs(x); }
W float  fabsf(float x) { return __builtin_fabsf(x); }
W double floor(double x) { return __builtin_floor(x); }
W float  floorf(float x) { return __builtin_floorf(x); }
W double ceil(double x) { return __builtin_ceil(x); }
W float  ceilf(float x) { return __builtin_ceilf(x); }
W double trunc(double x) { return __builtin_trunc(x); }
W float  truncf(float x) { return __builtin_truncf(x); }
#if defined(__aarch64__)                                    // frinta
W double round(double x) { return __builtin_round(x); }
W float  roundf(float x) { return __builtin_roundf(x); }
#else                                                       // hosts where the builtin is a call to round itself
W double round(double x) { double t = __builtin_trunc(x); return __builtin_fabs(x - t) >= 0.5 ? t + __builtin_copysign(1.0, x) : t; }
W float  roundf(float x) { return (float)round(x); }
#endif
W double rint(double x) { return __builtin_rint(x); }
W float  rintf(float x) { return __builtin_rintf(x); }
W double nearbyint(double x) { return __builtin_nearbyint(x); }
W float  nearbyintf(float x) { return __builtin_nearbyintf(x); }
W long   lround(double x) { return (long)round(x); }
W long   lroundf(float x) { return (long)round(x); }
W long long llround(double x) { return (long long)round(x); }
W long long llroundf(float x) { return (long long)round(x); }
W long   lrint(double x) { return (long)__builtin_rint(x); }
W long   lrintf(float x) { return (long)__builtin_rintf(x); }
W long long llrint(double x) { return (long long)__builtin_rint(x); }
W long long llrintf(float x) { return (long long)__builtin_rintf(x); }
W double copysign(double x, double y) { return __builtin_copysign(x, y); }
W float  copysignf(float x, float y) { return __builtin_copysignf(x, y); }
#if defined(__aarch64__)                                    // fminnm / fmaxnm
W double fmin(double a, double b) { return __builtin_fmin(a, b); }
W float  fminf(float a, float b) { return __builtin_fminf(a, b); }
W double fmax(double a, double b) { return __builtin_fmax(a, b); }
W float  fmaxf(float a, float b) { return __builtin_fmaxf(a, b); }
#else                                                       // (host tests: the builtins would call these)
W double fmin(double a, double b) { return isnan(a) ? b : isnan(b) ? a : a < b ? a : b; }
W float  fminf(float a, float b) { return (float)fmin(a, b); }
W double fmax(double a, double b) { return isnan(a) ? b : isnan(b) ? a : a > b ? a : b; }
W float  fmaxf(float a, float b) { return (float)fmax(a, b); }
#endif
W double fdim(double a, double b) { return isnan(a) ? a : isnan(b) ? b : a > b ? a - b : 0.0; }
W float  fdimf(float a, float b) { return isnan(a) ? a : isnan(b) ? b : a > b ? a - b : 0.0f; }
#if defined(__aarch64__)                                    // fmadd
W double fma(double a, double b, double c) { return __builtin_fma(a, b, c); }
W float  fmaf(float a, float b, float c) { return __builtin_fmaf(a, b, c); }
#else
W double fma(double a, double b, double c) { return a * b + c; }   // (host tests only: not fused)
W float  fmaf(float a, float b, float c) { return (float)((double)a * b + c); }
#endif

// ---- exponent handling ----
W double scalbn(double x, int n)
{
    // scale in at most three steps so neither the factor nor an intermediate
    // overflows/underflows early (2^1023 and 2^-969 are representable)
    double y = x;
    if (n > 1023) {
        y *= 0x1p1023; n -= 1023;
        if (n > 1023) { y *= 0x1p1023; n -= 1023; if (n > 1023) n = 1023; }
    } else if (n < -1022) {
        y *= 0x1p-969; n += 969;                     // 2^-1022 * 2^53: keeps the bits of a subnormal result
        if (n < -1022) { y *= 0x1p-969; n += 969; if (n < -1022) n = -1022; }
    }
    dbits u;
    u.i = (uint64_t)(0x3ff + n) << 52;
    return y * u.f;
}
W double ldexp(double x, int n) { return scalbn(x, n); }
W float  scalbnf(float x, int n) { return (float)scalbn(x, n); }
W float  ldexpf(float x, int n) { return (float)scalbn(x, n); }

W double frexp(double x, int *e)
{
    dbits u = { x };
    int ee = (int)((u.i >> 52) & 0x7ff);
    if (!ee) {
        if (x == 0) { *e = 0; return x; }
        x = frexp(x * 0x1p64, e);                    // subnormal
        *e -= 64;
        return x;
    }
    if (ee == 0x7ff) { *e = 0; return x; }           // inf, nan
    *e = ee - 1022;
    u.i = (u.i & 0x800fffffffffffffULL) | 0x3fe0000000000000ULL;   // [0.5, 1)
    return u.f;
}
W float frexpf(float x, int *e) { return (float)frexp(x, e); }

W int ilogb(double x)
{
    if (x == 0) return FP_ILOGB0;
    if (isnan(x)) return FP_ILOGBNAN;
    if (isinf(x)) return 0x7fffffff;
    int e;
    frexp(x, &e);
    return e - 1;
}
W double logb(double x)
{
    if (x == 0) return -HUGE_VAL;
    if (isnan(x)) return x;
    if (isinf(x)) return HUGE_VAL;
    return (double)ilogb(x);
}

W double modf(double x, double *ip)
{
    if (isnan(x)) { *ip = x; return x; }
    double i = __builtin_trunc(x);
    *ip = i;
    if (isinf(x)) return __builtin_copysign(0.0, x);
    return __builtin_copysign(x - i, x);
}
W float modff(float x, float *ip)
{
    double i;
    float r = (float)modf(x, &i);
    *ip = (float)i;
    return r;
}

// exact: every subtraction below is exact (t <= r < 2t)
W double fmod(double x, double y)
{
    if (isnan(x) || isnan(y) || isinf(x) || y == 0) return NAN;
    if (isinf(y)) return x;
    double a = __builtin_fabs(x), b = __builtin_fabs(y);
    if (a < b) return x;
    int eb, er;
    frexp(b, &eb);
    double r = a;
    while (r >= b) {
        frexp(r, &er);
        double t = scalbn(b, er - eb);
        if (t > r) t *= 0.5;
        r -= t;
    }
    return __builtin_copysign(r, x);
}
W float fmodf(float x, float y) { return (float)fmod(x, y); }

W double remainder(double x, double y)
{
    if (isnan(x) || isnan(y) || isinf(x) || y == 0) return NAN;
    if (isinf(y)) return x;
    double b = __builtin_fabs(y), a = __builtin_fabs(x);
    double r = b <= 0x1p1022 ? fmod(a, 2 * b) : a;      // r in [0, 2b); a < 2b anyway when 2b overflows
    int odd = 0;
    if (r >= b) { r -= b; odd = 1; }                     // exact; odd = parity of the quotient
    if (r > b - r || (r == b - r && odd)) r -= b;        // nearest, ties to the even quotient
    return r == 0 ? __builtin_copysign(0.0, x) : (x < 0 ? -r : r);
}
W float remainderf(float x, float y) { return (float)remainder(x, y); }

// ---- exp / log family ----
W double exp2(double x)
{
    if (isnan(x)) return x;
    if (x >= 1024) return HUGE_VAL;
    if (x < -1075) return 0;
    double k = __builtin_floor(x + 0.5);
    return scalbn(exp((x - k) * LN2_), (int)k);
}
W double log2(double x)
{
    if (x > 0 && !isinf(x)) {
        int e;
        double m = frexp(x, &e);                         // exact powers of two stay exact
        if (m == 0.5) return e - 1;
        if (m < 0.70710678118654752) { m *= 2; e--; }
        return e + log(m) * LOG2E_;
    }
    return log(x);                                      // 0, < 0, inf, nan: log's answers
}

W double log1p(double x)
{
    if (isnan(x)) return x;
    if (x == -1) return -HUGE_VAL;
    if (x < -1) return NAN;
    if (__builtin_fabs(x) < 1e-4) return x * (1 - x * (0.5 - x * (1.0 / 3 - x * 0.25)));
    double u = 1 + x;
    return log(u) - ((u - 1) - x) / u;                  // corrects the rounding of 1 + x
}
W double expm1(double x)
{
    if (isnan(x)) return x;
    if (x > 709.7) return HUGE_VAL;
    if (x < -40) return -1;
    if (__builtin_fabs(x) < 1e-5) return x * (1 + x * (0.5 + x * (1.0 / 6)));
    double u = exp(x);
    if (__builtin_fabs(x) > 0.5) return u - 1.0;       // little cancellation out here
    if (u == 1.0) return x;
    return (u - 1.0) * x / log(u);                      // Kahan: cancels the rounding of exp
}

W double sinh(double x)
{
    double a = __builtin_fabs(x), r;
    if (a > 710) r = HUGE_VAL;
    else if (a > 22) r = 0.5 * exp(a);
    else { double t = expm1(a); r = 0.5 * (t + t / (t + 1)); }
    return __builtin_copysign(r, x);
}
W double cosh(double x)
{
    double a = __builtin_fabs(x);
    if (a > 710) return HUGE_VAL;
    if (a > 22) return 0.5 * exp(a);
    double t = exp(a);
    return 0.5 * (t + 1 / t);
}
W double tanh(double x)
{
    double a = __builtin_fabs(x), r;
    if (isnan(x)) return x;
    if (a > 20) r = 1;
    else { double t = expm1(2 * a); r = t / (t + 2); }
    return __builtin_copysign(r, x);
}
W double asinh(double x)
{
    double a = __builtin_fabs(x), r;
    if (isnan(x) || isinf(x)) return x;
    if (a > 1e8) r = log(a) + LN2_;
    else r = log1p(a + a * a / (1 + sqrt(1 + a * a)));
    return __builtin_copysign(r, x);
}
W double acosh(double x)
{
    if (isnan(x) || x < 1) return NAN;
    if (x > 1e8) return log(x) + LN2_;
    double t = x - 1;
    return log1p(t + sqrt(2 * t + t * t));
}
W double atanh(double x)
{
    double a = __builtin_fabs(x);
    if (isnan(x) || a > 1) return NAN;
    if (a == 1) return __builtin_copysign(HUGE_VAL, x);
    return __builtin_copysign(0.5 * log1p(2 * a / (1 - a)), x);
}

W double cbrt(double x)
{
    if (x == 0 || isnan(x) || isinf(x)) return x;
    double a = __builtin_fabs(x);
    int e;
    double m = frexp(a, &e);                            // a = m * 2^e, m in [0.5, 1)
    while (e % 3) { m *= 2; e--; }                      // e multiple of 3: m in [0.5, 4)
    double y = 0.6 + 0.35 * m;                           // rough cbrt(m) on [0.5, 4)
    for (int i = 0; i < 6; i++) y -= (y * y * y - m) / (3 * y * y);
    return __builtin_copysign(scalbn(y, e / 3), x);
}

W double hypot(double x, double y)
{
    if (isinf(x) || isinf(y)) return HUGE_VAL;
    if (isnan(x) || isnan(y)) return NAN;
    double a = __builtin_fabs(x), b = __builtin_fabs(y);
    if (a < b) { double t = a; a = b; b = t; }
    if (a == 0) return 0;
    double r = b / a;
    return a * sqrt(1 + r * r);
}

// ---- float forms ----
W float sinf(float x) { return (float)sin(x); }
W float cosf(float x) { return (float)cos(x); }
W float tanf(float x) { return (float)tan(x); }
W float asinf(float x) { return (float)asin(x); }
W float acosf(float x) { return (float)acos(x); }
W float atanf(float x) { return (float)atan(x); }
W float atan2f(float y, float x) { return (float)atan2(y, x); }
W float sinhf(float x) { return (float)sinh(x); }
W float coshf(float x) { return (float)cosh(x); }
W float tanhf(float x) { return (float)tanh(x); }
W float asinhf(float x) { return (float)asinh(x); }
W float acoshf(float x) { return (float)acosh(x); }
W float atanhf(float x) { return (float)atanh(x); }
W float expf(float x) { return (float)exp(x); }
W float exp2f(float x) { return (float)exp2(x); }
W float expm1f(float x) { return (float)expm1(x); }
W float logf(float x) { return (float)log(x); }
W float log2f(float x) { return (float)log2(x); }
W float log10f(float x) { return (float)log10(x); }
W float log1pf(float x) { return (float)log1p(x); }
W float powf(float x, float y) { return (float)pow(x, y); }
W float cbrtf(float x) { return (float)cbrt(x); }
W float hypotf(float x, float y) { return (float)hypot(x, y); }
W int   ilogbf(float x) { return ilogb(x); }
W float logbf(float x) { return (float)logb(x); }
W void  sincos(double x, double *s, double *c) { *s = sin(x); *c = cos(x); }
W void  sincosf(float x, float *s, float *c) { *s = (float)sin(x); *c = (float)cos(x); }
