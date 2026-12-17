#ifndef AXIOME_LIBC_ERRNO_H
#define AXIOME_LIBC_ERRNO_H

extern int errno;

#define ENOSYS 38
#define EINVAL 22
#define ENOMEM 12
#define ENOENT 2
#define EPERM  1
#define ESRCH  3
#define EINTR  4
#define EFAULT 14
#define EACCES 13
#define EEXIST 17
#define ENOTDIR 20
#define EISDIR 21
#define EBADF  9
#define ECHILD 10
#define EAGAIN 11
#define EIO    5
#define EBUSY  16
#define E2BIG  7
#define EXDEV  18
#define ENOSPC 28
#define ENODEV 19
#define ESPIPE 29
#define EROFS  30
#define ELOOP  40
#define ENOTEMPTY 39
#define EMFILE 24
#define EPIPE  32
#define ERANGE 34

/* perror - print error message to stderr */
void perror(const char *s);

#endif
