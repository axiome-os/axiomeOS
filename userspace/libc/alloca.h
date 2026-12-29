#ifndef AXIOME_LC_ALLOCA_H
#define AXIOME_LC_ALLOCA_H

#include <stddef.h>

/* alloca() — GCC builtin for stack allocation. Declared here so freestanding
   code can use it without including host headers. */
void *alloca(size_t __size);

#endif /* AXIOME_LC_ALLOCA_H */
