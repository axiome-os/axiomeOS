#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bugcheck/bc_format.h"

static char g_buf[1024];
static size_t g_len;

static void cap_putc(void *arg, char c)
{
    (void)arg;
    if (g_len < sizeof(g_buf) - 1)
        g_buf[g_len++] = c;
    g_buf[g_len] = '\0';
}

static void reset(void)
{
    g_len = 0;
    g_buf[0] = '\0';
}

#define CHECK(expr, want)                                                    \
    do {                                                                     \
        reset();                                                             \
        expr;                                                              \
        if (strcmp(g_buf, want) != 0) {                                      \
            fprintf(stderr, "FAIL: got '%s', want '%s'\n", g_buf, want);     \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

int main(void)
{
    CHECK(bc_format(cap_putc, 0, "hello"), "hello");
    CHECK(bc_format(cap_putc, 0, "code=0x%08X", 0xE), "code=0x0000000E");
    CHECK(bc_format(cap_putc, 0, "vec=%d err=0x%lx", 14, 0xdeadUL),
          "vec=14 err=0xdead");
    CHECK(bc_format(cap_putc, 0, "%s:%s", "arch", (const char *)0),
          "arch:(null)");
    CHECK(bc_format(cap_putc, 0, "%u %ld %c %%", 42u, -7L, 'x'),
          "42 -7 x %");
    CHECK(bc_format(cap_putc, 0, "%p", (void *)(unsigned long)0x1234),
          "0x1234");
    CHECK(bc_format(cap_putc, 0, "[%5d]", 3), "[    3]");
    CHECK(bc_format(cap_putc, 0, "%08X", 0x10000001u), "10000001");
    CHECK(bc_format(cap_putc, 0, ""), "");
    printf("bugcheck_format_test: ok\n");
    return 0;
}
