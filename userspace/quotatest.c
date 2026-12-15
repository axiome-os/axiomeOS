#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "time.h"
#include "syscall.h"

/* Quota test (PR10):
 *   quotatest cpu  set CPU quota 100 ms per 1000 ms, then busy-loop a
 *                  fixed amount of work; wall time from the uptime
 *                  prints shows the ~10x stretch vs the unquota'd run.
 *   quotatest mem  set memory limit 16 MiB, mmap 4 MiB chunks until
 *                  refused, report held amount, exit 0.
 *   quotatest none busy-loop the same work with no quota (baseline). */
static volatile unsigned long s_sink;

static void busy_work(unsigned long iters)
{
    unsigned long acc = 0;
    for (unsigned long i = 0; i < iters; i++)
        acc += i * 2654435761UL >> 13;
    s_sink += acc;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: quotatest <cpu|mem|none>\n");
        return 2;
    }
    if (strcmp(argv[1], "cpu") == 0) {
        if (sys_setquota(100000, 1000000) != 0) {
            printf("quotatest: setquota failed\n");
            return 3;
        }
        printf("quotatest: cpu quota 100ms/1000ms armed uptime=%lu\n",
               sys_uptime());
        fflush(stdout);
        busy_work(600000000UL);
        printf("quotatest: busy done uptime=%lu sink=%lu\n", sys_uptime(),
               s_sink);
        return 0;
    }
    if (strcmp(argv[1], "none") == 0) {
        printf("quotatest: baseline run uptime=%lu\n", sys_uptime());
        fflush(stdout);
        busy_work(600000000UL);
        printf("quotatest: busy done uptime=%lu sink=%lu\n", sys_uptime(),
               s_sink);
        return 0;
    }
    if (strcmp(argv[1], "mem") == 0) {
        if (sys_setmemlimit(16 * 1024) != 0) {
            printf("quotatest: setmemlimit failed\n");
            return 3;
        }
        uint64_t addr = 0x10020000000ULL;
        unsigned long chunks = 0;
        for (;;) {
            void *p = mmap(-1, 0, addr, 1024 * 1024, 0, 0);
            if (!p || (long)p < 0)
                break;
            memset(p, 0xA5, 1024 * 1024);
            addr += 1024 * 1024;
            chunks++;
        }
        printf("quotatest: memlimit 16MiB held %lu MiB chunks\n", chunks);
        return 0;
    }
    printf("quotatest: unknown mode %s\n", argv[1]);
    return 2;
}
