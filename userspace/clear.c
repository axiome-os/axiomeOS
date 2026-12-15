#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "getopt.h"

static void usage(void)
{
    puts("Usage: clear [OPTION]...");
    puts("Clear the terminal screen.");
    puts("");
    puts("  -x       do not clear the scrollback buffer (no-op here)");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int c;
    while ((c = getopt_long(argc, argv, "x", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'x': break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("clear (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'clear --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind < argc)
    {
        fprintf(stderr, "clear: extraneous operand '%s'\n", argv[optind]);
        sys_exit(1);
    }
    /* home cursor + erase display (same sequence as the sh builtin) */
    write(1, "\033[2J\033[H", 7);
    sys_exit(0);
    return 0;
}
