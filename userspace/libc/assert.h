#ifndef AXIOME_LIBC_ASSERT_H
#define AXIOME_LIBC_ASSERT_H

#include <stdlib.h>

#define assert(expr) \
    do { \
        if (!(expr)) { \
            abort(); \
        } \
    } while (0)

#endif /* AXIOME_LIBC_ASSERT_H */
