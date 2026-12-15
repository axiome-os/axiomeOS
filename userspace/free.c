#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "getopt.h"

static void usage(void)
{
    puts("Usage: free [OPTION]...");
    puts("Display amount of free and used memory in the system.");
    puts("");
    puts("  -h, --human   show human-readable output");
    puts("      --help    display this help and exit");
    puts("      --version output version information and exit");
}

static void print_human(unsigned long long bytes)
{
    static const char *units[] = {"B", "K", "M", "G", "T"};
    int u = 0;
    double v = (double)bytes;
    while (v >= 1024.0 && u < 4)
    {
        v /= 1024.0;
        u++;
    }
    if (u == 0)
        printf("%lluB", bytes);
    else if (v >= 100.0)
        printf("%.0f%s", v, units[u]);
    else
        printf("%.1f%s", v, units[u]);
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"human", no_argument, 0, 'h'},
        {"help", no_argument, 0, 'H'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int human = 0;
    int c;
    while ((c = getopt_long(argc, argv, "h", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'h': human = 1; break;
        case 'H': usage(); sys_exit(0);
        case 1000: puts("free (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'free --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind < argc)
    {
        fprintf(stderr, "free: extraneous operand '%s'\n", argv[optind]);
        sys_exit(1);
    }
    struct meminfo mi;
    if (sys_meminfo(&mi) < 0)
    {
        fprintf(stderr, "free: cannot obtain memory information\n");
        sys_exit(1);
    }
    unsigned long long total = mi.total_bytes;
    unsigned long long freeb = mi.free_bytes;
    unsigned long long used = total >= freeb ? total - freeb : 0;
    if (human)
    {
        printf("               total        used        free      shared  buff/cache   available\n");
        printf("Mem:           ");
        print_human(total);
        printf("  ");
        print_human(used);
        printf("  ");
        print_human(freeb);
        printf("  0B  0B  ");
        print_human(freeb);
        printf("\nSwap:              0B          0B          0B\n");
    }
    else
    {
        unsigned long long tk = total / 1024, fk = freeb / 1024, uk = used / 1024;
        printf("               total        used        free      shared  buff/cache   available\n");
        printf("Mem:        %11llu %11llu %11llu           0           0 %11llu\n",
               tk, uk, fk, fk);
        printf("Swap:               0           0           0\n");
    }
    sys_exit(0);
}
