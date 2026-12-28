#ifndef AXIOME_FREESTANDING_SETJMP_H
#define AXIOME_FREESTANDING_SETJMP_H

/* jmp_buf is an array type that decays to a pointer when passed to
   setjmp/longjmp. Must match userspace/libc/setjmp.h. */
typedef long jmp_buf[16];

#ifdef __cplusplus
extern "C" {
#endif

__attribute__((returns_twice)) int setjmp(jmp_buf env);
__attribute__((noreturn)) void longjmp(jmp_buf env, int val);

#ifdef __cplusplus
}
#endif

#endif /* AXIOME_FREESTANDING_SETJMP_H */
