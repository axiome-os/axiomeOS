#ifndef AXIOME_LIBC_STDLIB_H
#define AXIOME_LIBC_STDLIB_H

#include <stddef.h>

void *malloc(size_t n);
void *calloc(size_t nmemb, size_t size);
void *realloc(void *ptr, size_t size);
void free(void *p);
int atoi(const char *s);
long atol(const char *s);
long strtol(const char *nptr, char **endptr, int base);
long long strtoll(const char *nptr, char **endptr, int base);
unsigned long strtoul(const char *nptr, char **endptr, int base);
unsigned long long strtoull(const char *nptr, char **endptr, int base);
double strtod(const char *nptr, char **endptr);
void qsort(void *base, size_t nmemb, size_t size,
           int (*compar)(const void *, const void *));
void abort(void);
/* alloca() — stack allocation, maps to GCC builtin. */
#define alloca(size) __builtin_alloca(size)
void exit(int status);
char *getenv(const char *name);
int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);
int putenv(char *string);

extern char **environ;

/* Integer abs/div.  axiomeOS provides implementations in libc/stdlib.c;
   declared here so target libgcc (which references them via gcov code that
   userspace never calls) compiles. */
typedef struct { int quot, rem; } div_t;
typedef struct { long quot, rem; } ldiv_t;
typedef struct { long long quot, rem; } lldiv_t;
int abs(int);
long labs(long);
long long llabs(long long);
div_t div(int, int);
ldiv_t ldiv(long, long);
lldiv_t lldiv(long long, long long);

#endif
