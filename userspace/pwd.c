#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "getopt.h"

static void usage(void)
{
    puts("Usage: pwd [OPTION]...");
    puts("Print the name of the current working directory.");
    puts("");
    puts("  -L, --logical    use PWD from the environment when it names the");
    puts("                   current directory.");
    puts("  -P, --physical   resolve '.' through the kernel (default here:");
    puts("                   the kernel tracks the resolved path).");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"logical", no_argument, 0, 'L'},
        {"physical", no_argument, 0, 'P'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int logical = 1;   /* GNU default */
    int c;
    while ((c = getopt_long(argc, argv, "LP", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'L': logical = 1; break;
        case 'P': logical = 0; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("pwd (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'pwd --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind < argc)
    {
        fprintf(stderr, "pwd: extraneous operand '%s'\n", argv[optind]);
        fprintf(stderr, "Try 'pwd --help' for more information.\n");
        sys_exit(1);
    }
    if (logical)
    {
        const char *pwd = getenv("PWD");
        if (pwd && pwd[0])
        {
            struct stat sp, sd;
            if (stat(pwd, &sp) == 0 && stat(".", &sd) == 0 &&
                sp.st_ino == sd.st_ino && sp.st_dev == sd.st_dev)
            {
                puts(pwd);
                sys_exit(0);
            }
        }
    }
    char buf[256];
    if (getcwd(buf, sizeof(buf)) != 0)
    {
        puts(buf);
        sys_exit(0);
    }
    fprintf(stderr, "pwd: error\n");
    sys_exit(1);
}
