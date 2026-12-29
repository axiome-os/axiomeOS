/*
 * math.c — math function implementations for axiomeOS libc.
 *
 * Wraps GCC builtins so they exist as real symbols for code that cannot
 * inline them (e.g. when taking function addresses or with -g debug info).
 */

#include "math.h"

double fabs(double x) { return __builtin_fabs(x); }
double floor(double x) { return __builtin_floor(x); }
double ceil(double x) { return __builtin_ceil(x); }
double sqrt(double x) { return __builtin_sqrt(x); }
double hypot(double x, double y) { return __builtin_hypot(x, y); }
double scalbn(double x, int n) { return __builtin_scalbn(x, n); }
double copysign(double x, double y) { return __builtin_copysign(x, y); }
double frexp(double x, int *exp) { return __builtin_frexp(x, exp); }
double round(double x) { return __builtin_round(x); }
double trunc(double x) { return __builtin_trunc(x); }
long lrint(double x) { return __builtin_lrint(x); }
double pow(double x, double y) { return __builtin_pow(x, y); }
double fmod(double x, double y) { return __builtin_fmod(x, y); }
double sin(double x) { return __builtin_sin(x); }
double cos(double x) { return __builtin_cos(x); }
double tan(double x) { return __builtin_tan(x); }
double acos(double x) { return __builtin_acos(x); }
double asin(double x) { return __builtin_asin(x); }
double atan(double x) { return __builtin_atan(x); }
double atan2(double x, double y) { return __builtin_atan2(x, y); }
double exp(double x) { return __builtin_exp(x); }
double log(double x) { return __builtin_log(x); }
double sinh(double x) { return __builtin_sinh(x); }
double cosh(double x) { return __builtin_cosh(x); }
double tanh(double x) { return __builtin_tanh(x); }
double acosh(double x) { return __builtin_acosh(x); }
double asinh(double x) { return __builtin_asinh(x); }
double atanh(double x) { return __builtin_atanh(x); }
double expm1(double x) { return __builtin_expm1(x); }
double log1p(double x) { return __builtin_log1p(x); }
double log2(double x) { return __builtin_log2(x); }
double log10(double x) { return __builtin_log10(x); }
double cbrt(double x) { return __builtin_cbrt(x); }
int signbit(double x) { return __builtin_signbit(x); }
double modf(double x, double *iptr) { return __builtin_modf(x, iptr); }
