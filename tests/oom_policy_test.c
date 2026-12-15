#include <stdio.h>
#include <stdlib.h>
#include "oom_policy.h"

static struct oom_candidate mk(int pid, uint64_t rss, int kernel, int prot,
                               int sys)
{
    struct oom_candidate c;
    c.pid = pid;
    c.rss_frames = rss;
    c.is_kernel_thread = kernel;
    c.is_protected = prot;
    c.is_system_role = sys;
    return c;
}

int main(void)
{
    struct oom_candidate set1[] = {
        mk(0, 9999, 1, 0, 0), /* kernel thread: never */
        mk(1, 8888, 0, 0, 0), /* init: never (respawn loop) */
        mk(5, 100, 0, 0, 0),
        mk(6, 500, 0, 0, 0),
        mk(7, 400, 0, 1, 0), /* protected */
        mk(8, 700, 0, 0, 1), /* system role: still eligible (root apps) */
    };
    int v = oom_pick_victim(set1, 6);
    if (v != 5) {
        fprintf(stderr, "FAIL set1 victim=%d want 5\n", v);
        return 1;
    }
    struct oom_candidate none[] = {
        mk(1, 100, 0, 0, 0),
        mk(2, 100, 1, 0, 0),
    };
    if (oom_pick_victim(none, 2) != -1) {
        fprintf(stderr, "FAIL none-eligible\n");
        return 1;
    }
    struct oom_candidate tie[] = {
        mk(3, 50, 0, 0, 0),
        mk(4, 50, 0, 0, 0),
    };
    if (oom_pick_victim(tie, 2) != 0) {
        fprintf(stderr, "FAIL tie keeps earliest\n");
        return 1;
    }
    if (oom_pick_victim(tie, 0) != -1 || oom_pick_victim(0, 0) != -1) {
        fprintf(stderr, "FAIL empty\n");
        return 1;
    }
    printf("oom_policy_test: ok\n");
    return 0;
}
