#ifndef AXIOME_LIBC_MATH_H
#define AXIOME_LIBC_MATH_H

#include <stdint.h>

/* Math function declarations. Implemented in libc/math.c using GCC builtins. */
double fabs(double x);
double floor(double x);
double ceil(double x);
double sqrt(double x);
double hypot(double x, double y);
double scalbn(double x, int n);
double copysign(double x, double y);
double frexp(double x, int *exp);
double round(double x);
double trunc(double x);
long lrint(double x);
double pow(double x, double y);
double fmod(double x, double y);
double sin(double x);
double cos(double x);
double tan(double x);
double acos(double x);
double asin(double x);
double atan(double x);
double atan2(double x, double y);
double exp(double x);
double log(double x);
double sinh(double x);
double cosh(double x);
double tanh(double x);
double acosh(double x);
double asinh(double x);
double atanh(double x);
double expm1(double x);
double log1p(double x);
double log2(double x);
double log10(double x);
double cbrt(double x);
int signbit(double x);
double modf(double x, double *iptr);

/* IEEE 754 constants and classification macros. */
#define isfinite(x) __builtin_isfinite(x)
#define isinf(x)    __builtin_isinf(x)
#define isnan(x)    __builtin_isnan(x)

#define NAN   (__builtin_nan(""))
#define INFINITY (__builtin_huge_val())

#endif /* AXIOME_LIBC_MATH_H */
