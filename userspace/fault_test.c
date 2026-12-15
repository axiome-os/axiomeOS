#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "signal.h"
#include "syscall.h"

/* Fault-containment test program (PR2).
 *
 *   fault_test segv      null deref                 -> SIGSEGV (139)
 *   fault_test div0      divide by zero             -> SIGFPE  (136)
 *   fault_test ill       ud2                        -> SIGILL  (132)
 *   fault_test stack     unbounded recursion        -> SIGSEGV (139)
 *   fault_test handled   SIGSEGV with a handler     -> handler runs, exit 42
 *
 * Default dispositions must kill only this process; the shell and the
 * rest of the system keep running. */
static void segv_handler(int sig)
{
    (void)sig;
    const char msg[] = "fault_test: caught SIGSEGV, exiting 42\n";
    /* write(2) only: stdio buffers may not flush from a handler. */
    write(1, msg, sizeof(msg) - 1);
    sys_exit(42);
}

static volatile int g_sink;

static void __attribute__((noinline)) recurse_forever(void)
{
    volatile char buf[1024];
    buf[0] = 1;
    buf[1023] = 2;
    recurse_forever();
    g_sink += buf[0] + buf[1023]; /* post-call use: no tail-call */
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: fault_test <segv|div0|ill|stack|handled>\n");
        return 2;
    }
    const char *mode = argv[1];
    printf("fault_test: triggering %s\n", mode);
    fflush(stdout);

    if (strcmp(mode, "segv") == 0) {
        *(volatile char *)0 = 1;
    } else if (strcmp(mode, "div0") == 0) {
        __asm__ volatile("mov $7, %%eax; xor %%ecx, %%ecx; div %%ecx"
                         ::: "rax", "rcx", "rdx");
    } else if (strcmp(mode, "ill") == 0) {
        __builtin_trap();
    } else if (strcmp(mode, "stack") == 0) {
        recurse_forever();
    } else if (strcmp(mode, "handled") == 0) {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = segv_handler;
        if (sigaction(SIGSEGV, &sa, 0) != 0) {
            printf("fault_test: sigaction failed\n");
            return 3;
        }
        *(volatile char *)0 = 1;
        printf("fault_test: survived?!\n");
        return 4;
    } else {
        printf("fault_test: unknown mode %s\n", mode);
        return 2;
    }
    printf("fault_test: survived?!\n");
    return 5;
}
