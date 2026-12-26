#ifndef AXIOME_LIBC_SYS_TYPES_H
#define AXIOME_LIBC_SYS_TYPES_H

/* <sys/types.h> for axiomeOS (x86_64 only).  Basic system data types.
 *
 * intptr_t/uintptr_t/ptrdiff_t/size_t intentionally come from
 * <stdint.h>/<stddef.h> instead, to avoid conflicting typedefs when both
 * headers are included (e.g. by GCC's tsystem.h).  axiomeOS is x86_64-only,
 * so every type is fixed. */

typedef int              pid_t;
typedef unsigned int     uid_t;
typedef unsigned int     gid_t;
typedef unsigned int     mode_t;
typedef unsigned long    dev_t;
typedef unsigned long    ino_t;
typedef unsigned long    nlink_t;
typedef long             off_t;
typedef unsigned long    blksize_t;
typedef unsigned long    blkcnt_t;
typedef unsigned long    fsblkcnt_t;
typedef unsigned long    fsfilcnt_t;
typedef long             ssize_t;

#endif
