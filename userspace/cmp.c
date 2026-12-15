#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: cmp [OPTION]... FILE1 [FILE2]");
    puts("Compare two files byte by byte. '-' means standard input. With no");
    puts("FILE2, cmp reads standard input after FILE1.");
    puts("");
    puts("  -l, --verbose   output all differing bytes as line numbers");
    puts("                  (1-based) with octal values");
    puts("  -s, --silent, --quiet  suppress all normal output");
    puts("      --help      display this help and exit");
    puts("      --version   output version information and exit");
}

static char *read_all(int fd, size_t *len_out, const char *name, int *err)
{
    size_t cap = 8192, len = 0;
    char *buf = (char *)malloc(cap);
    *err = 0;
    if (!buf)
    {
        *err = 1;
        return 0;
    }
    for (;;)
    {
        if (len + 2048 > cap)
        {
            size_t ncap = cap * 2;
            char *nb = (char *)realloc(buf, ncap);
            if (!nb)
            {
                free(buf);
                *err = 1;
                return 0;
            }
            buf = nb;
            cap = ncap;
        }
        long r = read(fd, buf + len, cap - len);
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "cmp: %s: %s\n", name, ax_strerror(errno));
            free(buf);
            *err = 1;
            return 0;
        }
        if (r == 0)
            break;
        len += (size_t)r;
    }
    *len_out = len;
    return buf;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"verbose", no_argument, 0, 'l'},
        {"silent", no_argument, 0, 's'},
        {"quiet", no_argument, 0, 's'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int verbose = 0, silent = 0;
    int c;
    while ((c = getopt_long(argc, argv, "ls", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'l': verbose = 1; break;
        case 's': silent = 1; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("cmp (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'cmp --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind >= argc)
    {
        fprintf(stderr, "cmp: missing operand\n");
        fprintf(stderr, "Try 'cmp --help' for more information.\n");
        sys_exit(1);
    }
    if (optind + 2 < argc)
    {
        fprintf(stderr, "cmp: extra operand '%s'\n", argv[optind + 2]);
        sys_exit(1);
    }
    const char *name1 = argv[optind];
    const char *name2 = (optind + 1 < argc) ? argv[optind + 1] : "-";
    int fd1 = 0, fd2 = 0;
    if (strcmp(name1, "-") != 0)
    {
        fd1 = open(name1, O_RDONLY);
        if (fd1 < 0)
        {
            fprintf(stderr, "cmp: %s: %s\n", name1, ax_strerror(errno));
            sys_exit(2);
        }
    }
    if (strcmp(name2, "-") != 0)
    {
        fd2 = open(name2, O_RDONLY);
        if (fd2 < 0)
        {
            fprintf(stderr, "cmp: %s: %s\n", name2, ax_strerror(errno));
            sys_exit(2);
        }
    }
    size_t len1 = 0, len2 = 0;
    int err = 0;
    char *b1 = read_all(fd1, &len1, name1, &err);
    if (!b1)
        sys_exit(2);
    char *b2 = read_all(fd2, &len2, name2, &err);
    if (!b2)
        sys_exit(2);

    size_t n = len1 < len2 ? len1 : len2;
    int differ = 0;
    size_t first_diff = 0;
    long line = 1;
    size_t i;
    for (i = 0; i < n; i++)
    {
        if ((unsigned char)b1[i] == '\n')
            line++;
        if (b1[i] != b2[i])
        {
            if (!differ)
            {
                differ = 1;
                first_diff = i;
            }
            if (verbose && !silent)
            {
                printf("%llu %03o %03o\n", (unsigned long long)(i + 1),
                       (unsigned char)b1[i], (unsigned char)b2[i]);
            }
            else if (!silent && !verbose)
            {
                /* compute line of first difference */
                long ln = 1;
                for (size_t k = 0; k < i; k++)
                    if (b1[k] == '\n')
                        ln++;
                printf("%s %s differ: byte %llu, line %ld\n",
                       name1, name2, (unsigned long long)(i + 1), ln);
                break;
            }
        }
    }
    (void)line;
    (void)first_diff;
    int status = 0;
    if (len1 != len2)
    {
        if (!differ && !silent && !verbose)
        {
            /* files agree up to the shorter length */
            printf("cmp: EOF on %s after byte %llu\n",
                   len1 < len2 ? name1 : name2,
                   (unsigned long long)(n + 1));
        }
        status = 1;
    }
    else if (differ)
        status = 1;
    free(b1);
    free(b2);
    sys_exit(status);
}
