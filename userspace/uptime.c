#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "time.h"
#include "getopt.h"

static void usage(void)
{
    puts("Usage: uptime [OPTION]...");
    puts("Tell how long the system has been running.");
    puts("");
    puts("  -p, --pretty   print uptime in pretty format");
    puts("  -s, --since    system up since (boot time)");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

static void fmt_duration(char *buf, size_t cap, long long secs)
{
    long long days = secs / 86400;
    long long h = (secs % 86400) / 3600;
    long long m = (secs % 3600) / 60;
    if (days > 0)
        snprintf(buf, cap, "%lld day%s, %lld:%02lld", days, days == 1 ? "" : "s", h, m);
    else
        snprintf(buf, cap, "%lld:%02lld", h, m);
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"pretty", no_argument, 0, 'p'},
        {"since", no_argument, 0, 's'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int pretty = 0, since = 0;
    int c;
    while ((c = getopt_long(argc, argv, "ps", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'p': pretty = 1; break;
        case 's': since = 1; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("uptime (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'uptime --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind < argc)
    {
        fprintf(stderr, "uptime: extraneous operand '%s'\n", argv[optind]);
        sys_exit(1);
    }
    long up = sys_uptime();
    if (up < 0)
        up = 0;
    time_t now = time(0);
    if (since)
    {
        time_t boot = now - (time_t)up;
        struct tm *tm = localtime(&boot);
        if (tm)
            printf("%04d-%02d-%02d %02d:%02d:%02d\n",
                   tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                   tm->tm_hour, tm->tm_min, tm->tm_sec);
        sys_exit(0);
    }
    char dur[64];
    fmt_duration(dur, sizeof(dur), up);
    if (pretty)
    {
        printf("up %s\n", dur);
        sys_exit(0);
    }
    {
        struct tm *tm = localtime(&now);
        char tbuf[32];
        tbuf[0] = 0;
        if (tm)
            snprintf(tbuf, sizeof(tbuf), "%02d:%02d:%02d", tm->tm_hour, tm->tm_min, tm->tm_sec);
        printf(" %s up %s,  load average: 0.00, 0.00, 0.00\n", tbuf, dur);
    }
    sys_exit(0);
}
