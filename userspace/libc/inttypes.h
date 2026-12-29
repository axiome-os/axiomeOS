#ifndef AXIOME_LIBC_INTTYPES_H
#define AXIOME_LIBC_INTTYPES_H

#include <stdint.h>

/* 64-bit format macros (long long is 64-bit on x86_64). */
#define PRId64  "lld"
#define PRIu64  "llu"
#define PRIx64  "llx"
#define PRIX64  "llX"
#define SCNd64  "lld"
#define SCNu64  "llu"
#define SCNx64  "llx"

#endif /* AXIOME_LIBC_INTTYPES_H */
