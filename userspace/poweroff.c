#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: poweroff [OPTION]...");
    puts("Power off the system (requires the admin role).");
    puts("");
    puts("  -f, --force  power off immediately, without a shutdown sequence");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"force", no_argument, 0, 'f'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int c;
    while ((c = getopt_long(argc, argv, "f", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'f': break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("poweroff (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'poweroff --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind < argc)
    {
        fprintf(stderr, "poweroff: extraneous operand '%s'\n", argv[optind]);
        sys_exit(1);
    }
    sys_poweroff();
    fprintf(stderr, "poweroff: %s\n", ax_strerror(errno));
    sys_exit(1);
    return 1;
}
