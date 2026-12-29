#ifndef AXIOME_LIBC_STDINT_H
#define AXIOME_LIBC_STDINT_H

/* <stdint.h> for axiomeOS (x86_64 only).  Fixed-width integer types.
 *
 * GCC already provides <stddef.h> (size_t, ptrdiff_t, NULL, offsetof)
 * and <stdarg.h> (va_list, va_start, ...) as fixed headers included
 * automatically on the include path, so this header only needs to
 * define the fixed-width integer types and their limits/suffix macros.
 *
 * axiomeOS is x86_64-only, so every width is fixed and there is no
 * platform-dependent typedef selection.  `intptr_t`/`uintptr_t` are
 * 64-bit, matching the x86_64 ABI. */

typedef signed char         int8_t;
typedef signed short        int16_t;
typedef signed int          int32_t;
typedef signed long long    int64_t;

typedef unsigned char       uint8_t;
typedef unsigned short      uint16_t;
typedef unsigned int        uint32_t;
typedef unsigned long long  uint64_t;

typedef signed long long    intmax_t;
typedef unsigned long long  uintmax_t;

typedef signed long long    intptr_t;
typedef unsigned long long  uintptr_t;

/* ---- limits ---- */

#define INT8_MIN   (-128)
#define INT16_MIN  (-32767 - 1)
#define INT32_MIN  (-2147483647 - 1)
#define INT64_MIN  (-INT64_C(9223372036854775807) - 1)
#define INTMAX_MIN INT64_MIN
#define INTPTR_MIN INT64_MIN

#define INT8_MAX   127
#define INT16_MAX  32767
#define INT32_MAX  2147483647
#define INT64_MAX  INT64_C(9223372036854775807)
#define INTMAX_MAX INT64_MAX
#define INTPTR_MAX INT64_MAX

#define UINT8_MAX    0xff
#define UINT16_MAX   0xffff
#define UINT32_MAX   0xffffffffu
#define UINT64_MAX   UINT64_C(18446744073709551615)
#define UINTMAX_MAX  UINT64_MAX
#define UINTPTR_MAX  UINT64_MAX
#define SIZE_MAX     UINT64_MAX

/* ---- width suffix macros ---- */

#define INT8_C(c)   (c)
#define INT16_C(c)  (c)
#define INT32_C(c)  (c)
#define INT64_C(c)  (c ## LL)

#define UINT8_C(c)  (c)
#define UINT16_C(c) (c)
#define UINT32_C(c) (c ## U)
#define UINT64_C(c) (c ## ULL)

#define INTMAX_C(c)  (c ## LL)
#define UINTMAX_C(c) (c ## ULL)

#endif
