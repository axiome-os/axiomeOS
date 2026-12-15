#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "getopt.h"

static void usage(void)
{
    puts("Usage: dirname NAME...");
    puts("Output each NAME with its final component removed; if NAME contains");
    puts("no '/', the output is '.'.");
    puts("");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

static void print_dirname(const char *name)
{
    size_t len = strlen(name);
    while (len > 1 && name[len - 1] == '/')
        len--;
    size_t last = len;
    int found = 0;
    while (last > 0)
    {
        last--;
        if (name[last] == '/')
        {
            found = 1;
            break;
        }
    }
    if (!found)
    {
        puts(".");
        return;
    }
    size_t end = last;
    while (end > 0 && name[end - 1] == '/')
        end--;
    if (end == 0)
    {
        puts("/");
        return;
    }
    fwrite(name, 1, end, stdout);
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
        case 1000: puts("dirname (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'dirname --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind >= argc)
    {
        fprintf(stderr, "dirname: missing operand\n");
        fprintf(stderr, "Try 'dirname --help' for more information.\n");
        sys_exit(1);
    }
    for (int i = optind; i < argc; i++)
        print_dirname(argv[i]);
    sys_exit(0);
}
