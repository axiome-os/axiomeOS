#ifndef AXIOME_FREESTANDING_SETJMP_H
#define AXIOME_FREESTANDING_SETJMP_H

/* Freestanding stub for setjmp.h. axiomeOS userspace has no setjmp.
   ft_setjmp returns 0 (no error recovery); ft_longjmp aborts. Sufficient
   for normal glyph loading. */
typedef struct { volatile long __jb[16]; } jmp_buf;

static inline int setjmp(volatile jmp_buf *b)
{
    (void)b;
    return 0;
}

static inline void longjmp(volatile jmp_buf *b, int v)
{
    (void)b;
    (void)v;
    __builtin_unreachable();
}

#endif
