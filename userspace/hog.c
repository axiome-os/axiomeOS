#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "time.h"
#include "syscall.h"

/* Memory hog for OOM-killer verification (PR6): mmap and touch 4 MiB
 * anonymous chunks until the kernel refuses, print how much is held,
 * then sleep forever holding it. (malloc is a fixed 4 MiB static heap
 * in this libc, so it can never pressure the PMM; mmap is the way real
 * allocations consume frames.) Under pressure on a small-RAM QEMU
 * guest the watchdog OOM scan should pick this process (largest RSS)
 * and kill it with SIGKILL while the rest of the system survives. */
#define CHUNK (256 * 1024)
/* USERSPACE_BASE + 512 MiB: clear of the ELF image/libc heap at the
 * load base (kernel/vmm.h USERSPACE_BASE is 0x10000000000). */
#define HOG_BASE 0x10020000000ULL

int main(void)
{
    unsigned long held_kib = 0;
    uint64_t addr = HOG_BASE;
    for (;;) {
        void *chunk = mmap(-1, 0, addr, CHUNK, 0, 0);
        if (!chunk || (long)chunk < 0) {
            printf("hog: mmap failed after %lu MiB held\n", held_kib / 1024);
            fflush(stdout);
            break;
        }
        memset(chunk, 0x5A, CHUNK);
        addr += CHUNK;
        held_kib += CHUNK / 1024;
        if ((held_kib % (64 * 1024)) == 0) {
            printf("hog: holding %lu MiB\n", held_kib / 1024);
            fflush(stdout);
        }
    }
    printf("hog: holding %lu MiB, sleeping\n", held_kib / 1024);
    fflush(stdout);
    for (;;) {
        struct timespec ts;
        ts.tv_sec = 5;
        ts.tv_nsec = 0;
        nanosleep(&ts, 0);
    }
    return 0;
}
