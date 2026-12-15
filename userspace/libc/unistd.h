#ifndef AXIOME_UNISTD_H
#define AXIOME_UNISTD_H

#include <stddef.h>
#include "getopt.h"

/* Thin POSIX-flavoured layer over libc/syscall.h. The fd/path functions
   themselves are declared in syscall.h (open/read/write/access/dup/...);
   this header adds the process/environment-facing names utilities expect
   from <unistd.h> and pulls in getopt. */
#include "syscall.h"

long getpid(void);
int isatty(int fd);

#endif
