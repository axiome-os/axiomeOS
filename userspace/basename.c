#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "getopt.h"

static void usage(void)
{
    puts("Usage: basename NAME [SUFFIX]");
    puts("Output NAME with any leading directory components removed.");
    puts("If SUFFIX is given and NAME ends with it, the suffix is removed.");
    puts("");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

static void print_basename(const char *name, const char *suffix)
{
    size_t len = strlen(name);
    /* strip trailing slashes (but keep a lone "/") */
    while (len > 1 && name[len - 1] == '/')
        len--;
    /* drop leading components */
    size_t start = 0;
    for (size_t i = 0; i < len; i++)
        if (name[i] == '/')
            start = i + 1;
    const char *base = name + start;
    size_t blen = len - start;
    if (blen == 0)
    {
        puts("/");
        return;
    }
    if (suffix && suffix[0])
    {
        size_t sl = strlen(suffix);
        if (blen > sl && strcmp(base + blen - sl, suffix) == 0)
            blen -= sl;
    }
    fwrite(base, 1, blen, stdout);
    putchar('\n');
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
        case 1000: puts("basename (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'basename --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind >= argc)
    {
        fprintf(stderr, "basename: missing operand\n");
        fprintf(stderr, "Try 'basename --help' for more information.\n");
        sys_exit(1);
    }
    if (optind + 1 < argc)
    {
        /* NAME SUFFIX... : with -a semantics not supported; GNU basename
           with >2 operands errors unless -a. -a is not offered here. */
        fprintf(stderr, "basename: extra operand '%s'\n", argv[optind + 2]);
        fprintf(stderr, "Try 'basename --help' for more information.\n");
        sys_exit(1);
    }
    print_basename(argv[optind], optind + 1 < argc ? argv[optind + 1] : 0);
    sys_exit(0);
}
