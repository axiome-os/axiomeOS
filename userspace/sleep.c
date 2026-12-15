#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "time.h"
#include "getopt.h"

static void usage(void)
{
    puts("Usage: sleep NUMBER[SUFFIX]...");
    puts("Pause for NUMBER seconds. SUFFIX may be 's' (seconds, the default),");
    puts("'m' (minutes), 'h' (hours) or 'd' (days). Unlike most implementations");
    puts("that require NUMBER be non-negative, sleep may also be called with");
    puts("no arguments at all. Floating point numbers are allowed.");
    puts("");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

static int str_case_eq(const char *a, const char *b)
{
    while (*a && *b)
    {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static void sleep_seconds(double total)
{
    while (total > 0.0)
    {
        double chunk = total > 3600.0 ? 3600.0 : total;
        struct timespec ts;
        ts.tv_sec = (long)chunk;
        double frac = chunk - (double)ts.tv_sec;
        ts.tv_nsec = (long)(frac * 1000000000.0);
        if (ts.tv_nsec < 0) ts.tv_nsec = 0;
        if (ts.tv_nsec > 999999999L) ts.tv_nsec = 999999999L;
        nanosleep(&ts, 0);
        total -= chunk;
    }
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int c;
    while ((c = getopt_long(argc, argv, "", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'h': usage(); sys_exit(0);
        case 1000: puts("sleep (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'sleep --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind >= argc)
    {
        fprintf(stderr, "sleep: missing operand\n");
        fprintf(stderr, "Try 'sleep --help' for more information.\n");
        sys_exit(1);
    }
    double total = 0.0;
    int forever = 0;
    for (int i = optind; i < argc; i++)
    {
        const char *a = argv[i];
        if (str_case_eq(a, "infinity") || str_case_eq(a, "inf"))
        {
            forever = 1;
            continue;
        }
        char *end = 0;
        double v = strtod(a, &end);
        if (end == a)
        {
            fprintf(stderr, "sleep: invalid time interval '%s'\n", a);
            fprintf(stderr, "Try 'sleep --help' for more information.\n");
            sys_exit(1);
        }
        if (v < 0.0)
        {
            fprintf(stderr, "sleep: invalid time interval '%s'\n", a);
            fprintf(stderr, "Try 'sleep --help' for more information.\n");
            sys_exit(1);
        }
        double mult = 1.0;
        if (*end == 's' && end[1] == 0)
            mult = 1.0;
        else if (*end == 'm' && end[1] == 0)
            mult = 60.0;
        else if (*end == 'h' && end[1] == 0)
            mult = 3600.0;
        else if (*end == 'd' && end[1] == 0)
            mult = 86400.0;
        else if (*end != 0)
        {
            fprintf(stderr, "sleep: invalid time interval '%s'\n", a);
            fprintf(stderr, "Try 'sleep --help' for more information.\n");
            sys_exit(1);
        }
        total += v * mult;
    }
    if (forever)
    {
        for (;;)
            sleep_seconds(3600.0);
    }
    sleep_seconds(total);
    sys_exit(0);
}
