#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "getopt.h"
#include "errno.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: rmdir [OPTION]... DIRECTORY...");
    puts("Remove the DIRECTORY entries. An entry being removed must be empty.");
    puts("");
    puts("      --ignore-fail-on-non-empty  ignore any failures that are due");
    puts("                                  solely to a non-empty directory");
    puts("  -p, --parents                 no error if existing, remove");
    puts("                                  DIRECTORY and its ancestors");
    puts("  -v, --verbose                 output a diagnostic for every");
    puts("                                  directory processed");
    puts("      --help                      display this help and exit");
    puts("      --version                   output version information and exit");
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"ignore-fail-on-non-empty", no_argument, 0, 1002},
        {"parents", no_argument, 0, 'p'},
        {"verbose", no_argument, 0, 'v'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int parents = 0, verbose = 0, ignore_nonempty = 0;
    int c;
    while ((c = getopt_long(argc, argv, "pv", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'p': parents = 1; break;
        case 'v': verbose = 1; break;
        case 1002: ignore_nonempty = 1; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("rmdir (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'rmdir --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind >= argc)
    {
        fprintf(stderr, "rmdir: missing operand\n");
        fprintf(stderr, "Try 'rmdir --help' for more information.\n");
        sys_exit(1);
    }
    int status = 0;
    for (int i = optind; i < argc; i++)
    {
        char path[512];
        const char *arg = argv[i];
        size_t l = strlen(arg);
        if (l > sizeof(path) - 1)
            l = sizeof(path) - 1;
        memcpy(path, arg, l);
        path[l] = 0;
        for (;;)
        {
            if (rmdir(path) == 0)
            {
                if (verbose)
                    printf("rmdir: removing directory '%s'\n", path);
            }
            else
            {
                int e = errno;
                if (!(ignore_nonempty && e == ENOTEMPTY) &&
                    !(parents && e == EACCES))
                {
                    fprintf(stderr, "rmdir: failed to remove '%s': %s\n",
                            path, ax_strerror(e));
                    status = 1;
                }
                if (!parents)
                    break;
                if (e == ENOTEMPTY || e == ENOENT)
                    break;
            }
            if (!parents)
                break;
            /* climb to the parent component */
            size_t len = strlen(path);
            while (len > 1 && path[len - 1] == '/')
                path[--len] = 0;
            size_t j = len;
            while (j > 0 && path[j - 1] != '/')
                j--;
            if (j <= 1)
            {
                if (j == 1 && path[0] == '/')
                    break;   /* reached the root */
                break;
            }
            path[j - 1] = 0;
        }
    }
    sys_exit(status);
}
