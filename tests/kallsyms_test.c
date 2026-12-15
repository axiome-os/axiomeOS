#include <stdio.h>
#include <stdlib.h>
#include "bugcheck/kallsyms.h"

static const struct ksym_entry g_tab[] = {
    { 0x1000, "alpha" },
    { 0x1100, "beta" },
    { 0x2000, "gamma" },
    { 0x2100, "delta" },
};

int main(void)
{
    uint64_t off = 0xFFFF;

    if (ksym_find(g_tab, 4, 0x0FFF, &off) != NULL) {
        fprintf(stderr, "FAIL below-first must be NULL\n");
        return 1;
    }
    if (ksym_find(g_tab, 4, 0x1000, &off) == NULL || off != 0 ||
        ksym_find(g_tab, 4, 0x1000, 0)->name[0] != 'a') {
        fprintf(stderr, "FAIL exact-first\n");
        return 1;
    }
    const struct ksym_entry *e = ksym_find(g_tab, 4, 0x11AB, &off);
    if (!e || e->addr != 0x1100 || off != 0xAB) {
        fprintf(stderr, "FAIL mid offset\n");
        return 1;
    }
    e = ksym_find(g_tab, 4, 0x9999, &off);
    if (!e || e->addr != 0x2100 || off != 0x7899) {
        fprintf(stderr, "FAIL past-end\n");
        return 1;
    }
    if (ksym_find(g_tab, 0, 0x1100, 0) != NULL ||
        ksym_find(0, 4, 0x1100, 0) != NULL) {
        fprintf(stderr, "FAIL empty table\n");
        return 1;
    }
    printf("kallsyms_test: ok\n");
    return 0;
}
