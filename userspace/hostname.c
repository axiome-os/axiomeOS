#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: hostname [OPTION] [NAME]");
    puts("Show or set the system's host name.");
    puts("");
    puts("  -s, --short    display the short host name (up to the first '.')");
    puts("  -f, --fqdn     display the fully qualified domain name (same here)");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"short", no_argument, 0, 's'},
        {"fqdn", no_argument, 0, 'f'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int short_mode = 0;
    int c;
    while ((c = getopt_long(argc, argv, "sf", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 's': short_mode = 1; break;
        case 'f': short_mode = 0; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("hostname (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'hostname --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind < argc)
    {
        const char *name = argv[optind];
        if (optind + 1 < argc)
        {
            fprintf(stderr, "hostname: extraneous operand '%s'\n", argv[optind + 1]);
            sys_exit(1);
        }
        if (sys_sethostname(name) < 0)
        {
            fprintf(stderr, "hostname: cannot set host name: %s\n",
                    ax_strerror(errno));
            sys_exit(1);
        }
        sys_exit(0);
    }
    struct utsname u;
    if (uname(&u) < 0)
    {
        fprintf(stderr, "hostname: %s\n", ax_strerror(errno));
        sys_exit(1);
    }
    if (short_mode)
    {
        size_t l = 0;
        while (u.nodename[l] && u.nodename[l] != '.')
            l++;
        fwrite(u.nodename, 1, l, stdout);
        putchar('\n');
    }
    else
    {
        puts(u.nodename);
    }
    sys_exit(0);
}
