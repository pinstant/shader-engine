// SPDX-License-Identifier: MIT
// math.h - freestanding libc subset (MIT; relicensed from the Pi400ConsoleProject by its authors). Double precision, accurate to
// a few ulp - plenty for a game engine. C99 functions in double and float
// (libm: runtime/libm/math.c, math2.c). Every function is a real symbol in
// libm; the few that are single AArch64 instructions are also inline here.
// No long double forms (AArch64 long double is 128-bit, done in software).
#ifndef _MATH_H
#define _MATH_H
#ifdef __cplusplus
extern "C" {
#endif

#define PIN_LIBM_C99 1                  /* the C99 set below is here (SDK 1.0, from rc7) */

#define M_E        2.71828182845904523536
#define M_LOG2E    1.44269504088896340736
#define M_LOG10E   0.434294481903251827651
#define M_LN2      0.693147180559945309417
#define M_LN10     2.30258509299404568402
#define M_PI       3.14159265358979323846
#define M_PI_2     1.57079632679489661923
#define M_PI_4     0.785398163397448309616
#define M_1_PI     0.318309886183790671538
#define M_2_PI     0.636619772367581343076
#define M_2_SQRTPI 1.12837916709551257390
#define M_SQRT2    1.41421356237309504880
#define M_SQRT1_2  0.707106781186547524401

#define HUGE_VAL  __builtin_huge_val()
#define HUGE_VALF __builtin_huge_valf()
#define INFINITY  __builtin_inff()
#define NAN       __builtin_nanf("")

#define FP_NAN       0
#define FP_INFINITE  1
#define FP_ZERO      2
#define FP_SUBNORMAL 3
#define FP_NORMAL    4
#define FP_ILOGB0    (-2147483647 - 1)
#define FP_ILOGBNAN  (-2147483647 - 1)
#define fpclassify(x) __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, x)
#define isnan(x)      __builtin_isnan(x)
#define isinf(x)      __builtin_isinf(x)
#define isfinite(x)   __builtin_isfinite(x)
#define isnormal(x)   __builtin_isnormal(x)
#define signbit(x)    __builtin_signbit(x)
#define isgreater(x, y)      __builtin_isgreater(x, y)
#define isgreaterequal(x, y) __builtin_isgreaterequal(x, y)
#define isless(x, y)         __builtin_isless(x, y)
#define islessequal(x, y)    __builtin_islessequal(x, y)
#define islessgreater(x, y)  __builtin_islessgreater(x, y)
#define isunordered(x, y)    __builtin_isunordered(x, y)

typedef float  float_t;
typedef double double_t;

#ifndef _PIN_LIBM_IMPL
/* sqrt/sqrtf: FSQRT directly. __builtin_sqrtf with math errno on (clang's
   default; pin.py passes -fno-math-errno) falls back to calling "sqrtf" by
   name for a negative argument, i.e. this same wrapper: the self-call
   compiles to "b ." and hangs (seen in the console kernel). */
#if defined(__aarch64__)
static inline double sqrt(double x)  { double r; __asm__("fsqrt %d0, %d1" : "=w"(r) : "w"(x)); return r; }
static inline float  sqrtf(float x)  { float r; __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(x)); return r; }
#else
static inline double sqrt(double x)  { return __builtin_sqrt(x); }
static inline float  sqrtf(float x)  { return __builtin_sqrtf(x); }
#endif
static inline double fabs(double x)  { return __builtin_fabs(x); }
static inline float  fabsf(float x)  { return __builtin_fabsf(x); }
static inline double floor(double x) { return __builtin_floor(x); }
static inline float  floorf(float x) { return __builtin_floorf(x); }
static inline double ceil(double x)  { return __builtin_ceil(x); }
static inline float  ceilf(float x)  { return __builtin_ceilf(x); }
static inline float  fminf(float a, float b) { return a < b ? a : b; }
static inline float  fmaxf(float a, float b) { return a > b ? a : b; }
static inline double trunc(double x) { return __builtin_trunc(x); }
static inline double round(double x) { return __builtin_round(x); }
#else
double sqrt(double x);   float sqrtf(float x);
double fabs(double x);   float fabsf(float x);
double floor(double x);  float floorf(float x);
double ceil(double x);   float ceilf(float x);
float  fminf(float a, float b);
float  fmaxf(float a, float b);
double trunc(double x);
double round(double x);
#endif

double sin(double x);            float sinf(float x);
double cos(double x);            float cosf(float x);
double tan(double x);            float tanf(float x);
double asin(double x);           float asinf(float x);
double acos(double x);           float acosf(float x);
double atan(double x);           float atanf(float x);
double atan2(double y, double x); float atan2f(float y, float x);
void   sincos(double x, double *s, double *c);
void   sincosf(float x, float *s, float *c);
double sinh(double x);           float sinhf(float x);
double cosh(double x);           float coshf(float x);
double tanh(double x);           float tanhf(float x);
double asinh(double x);          float asinhf(float x);
double acosh(double x);          float acoshf(float x);
double atanh(double x);          float atanhf(float x);

double exp(double x);            float expf(float x);
double exp2(double x);           float exp2f(float x);
double expm1(double x);          float expm1f(float x);
double log(double x);            float logf(float x);
double log2(double x);           float log2f(float x);
double log10(double x);          float log10f(float x);
double log1p(double x);          float log1pf(float x);
double logb(double x);           float logbf(float x);
int    ilogb(double x);          int ilogbf(float x);
double pow(double x, double y);  float powf(float x, float y);
double cbrt(double x);           float cbrtf(float x);
double hypot(double x, double y); float hypotf(float x, float y);

double frexp(double x, int *e);  float frexpf(float x, int *e);
double ldexp(double x, int e);   float ldexpf(float x, int e);
double scalbn(double x, int e);  float scalbnf(float x, int e);
double modf(double x, double *ip); float modff(float x, float *ip);
double fmod(double x, double y); float fmodf(float x, float y);
double remainder(double x, double y); float remainderf(float x, float y);

float  truncf(float x);
float  roundf(float x);
double rint(double x);           float rintf(float x);
double nearbyint(double x);      float nearbyintf(float x);
long   lround(double x);         long lroundf(float x);
long long llround(double x);     long long llroundf(float x);
long   lrint(double x);          long lrintf(float x);
long long llrint(double x);      long long llrintf(float x);
double copysign(double x, double y); float copysignf(float x, float y);
double fmin(double a, double b);
double fmax(double a, double b);
double fdim(double a, double b); float fdimf(float a, float b);
double fma(double a, double b, double c); float fmaf(float a, float b, float c);

#ifdef __cplusplus
}
#endif
#endif
