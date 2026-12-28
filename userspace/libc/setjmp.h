#ifndef AX_LIBC_SETJMP_H
#define AX_LIBC_SETJMP_H

/* Standard C: jmp_buf is an array type that decays to a pointer when passed
   to setjmp/longjmp. */
typedef long jmp_buf[16];

#ifdef __cplusplus
extern "C" {
#endif

/* returns_twice tells the compiler that setjmp may return twice: once
   directly, and again after a longjmp jump. Without it, live caller-saved
   registers may be clobbered across the setjmp call. */
__attribute__((returns_twice)) int setjmp(jmp_buf env);

/* noreturn tells the compiler longjmp never returns. */
__attribute__((noreturn)) void longjmp(jmp_buf env, int val);

#ifdef __cplusplus
}
#endif

#endif /* AX_LIBC_SETJMP_H */
