#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: uniq [OPTION]... [INPUT [OUTPUT]]");
    puts("Filter adjacent matching lines from INPUT (or standard input),");
    puts("writing to OUTPUT (or standard output).");
    puts("");
    puts("  -c, --count            prefix lines by the number of occurrences");
    puts("  -d, --repeated         only print lines that are repeated");
    puts("  -f, --skip-fields=N    avoid comparing the first N fields");
    puts("  -s, --skip-chars=N     avoid comparing the first N characters");
    puts("      --help             display this help and exit");
    puts("      --version          output version information and exit");
}

static int g_skip_fields;
static int g_skip_chars;

static const char *skip_parts(const char *s)
{
    int f = g_skip_fields;
    while (f > 0)
    {
        while (*s == ' ' || *s == '\t')
            s++;
        while (*s && *s != ' ' && *s != '\t')
            s++;
        f--;
    }
    int cnum = g_skip_chars;
    while (*s && cnum > 0)
    {
        s++;
        cnum--;
    }
    return s;
}

static int write_all_fd(int fd, const char *buf, size_t len)
{
    while (len > 0)
    {
        long w = write(fd, buf, len);
        if (w < 0)
        {
            if (errno == EINTR)
                continue;
            return -1;
        }
        buf += w;
        len -= (size_t)w;
    }
    return 0;
}

static char *read_all(int fd, size_t *len_out)
{
    size_t cap = 8192, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf)
        return 0;
    for (;;)
    {
        if (len + 2048 > cap)
        {
            size_t ncap = cap * 2;
            char *nb = (char *)realloc(buf, ncap);
            if (!nb)
            {
                free(buf);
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
            free(buf);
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
        {"count", no_argument, 0, 'c'},
        {"repeated", no_argument, 0, 'd'},
        {"skip-fields", required_argument, 0, 'f'},
        {"skip-chars", required_argument, 0, 's'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int show_count = 0, only_repeated = 0;
    int c;
    while ((c = getopt_long(argc, argv, "cdf:s:", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'c': show_count = 1; break;
        case 'd': only_repeated = 1; break;
        case 'f': g_skip_fields = atoi(optarg); break;
        case 's': g_skip_chars = atoi(optarg); break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("uniq (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'uniq --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (g_skip_fields < 0) g_skip_fields = 0;
    if (g_skip_chars < 0) g_skip_chars = 0;
    if (optind + 2 < argc)
    {
        fprintf(stderr, "uniq: extra operand '%s'\n", argv[optind + 2]);
        fprintf(stderr, "Try 'uniq --help' for more information.\n");
        sys_exit(1);
    }
    int infd = 0, outfd = 1;
    const char *inname = "-";
    if (optind < argc && strcmp(argv[optind], "-") != 0)
    {
        inname = argv[optind];
        infd = open(inname, O_RDONLY);
        if (infd < 0)
        {
            fprintf(stderr, "uniq: cannot open '%s' for reading: %s\n",
                    inname, ax_strerror(errno));
            sys_exit(1);
        }
    }
    if (optind + 1 < argc && strcmp(argv[optind + 1], "-") != 0)
    {
        outfd = open(argv[optind + 1], O_WRONLY | O_CREAT | O_TRUNC);
        if (outfd < 0)
        {
            fprintf(stderr, "uniq: cannot open '%s' for writing: %s\n",
                    argv[optind + 1], ax_strerror(errno));
            sys_exit(1);
        }
    }
    size_t len = 0;
    char *buf = read_all(infd, &len);
    if (!buf)
    {
        fprintf(stderr, "uniq: cannot read '%s': %s\n", inname, ax_strerror(errno));
        sys_exit(1);
    }
    /* Emit runs of equal lines (compared on the skipped view). */
    char *prev_line = 0;
    size_t prev_len = 0;
    long run = 0;
    size_t pos = 0;
    int status = 0;

    /* helper lambda-like block via a small state machine */
    while (pos <= len)
    {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n')
            pos++;
        size_t llen = pos - start;
        int last = (pos >= len);
        if (!last || llen > 0 || run > 0)
        {
            char *line = (char *)malloc(llen + 1);
            if (!line)
            {
                status = 1;
                break;
            }
            memcpy(line, buf + start, llen);
            line[llen] = 0;
            int equal = 0;
            if (prev_line)
                equal = strcmp(skip_parts(prev_line), skip_parts(line)) == 0;
            if (equal)
            {
                free(line);
                run++;
            }
            else
            {
                if (prev_line && (!only_repeated || run > 1))
                {
                    char hdr[32];
                    size_t hl = 0;
                    if (show_count)
                    {
                        snprintf(hdr, sizeof(hdr), "%7ld ", run);
                        hl = strlen(hdr);
                        write_all_fd(outfd, hdr, hl);
                    }
                    if (write_all_fd(outfd, prev_line, prev_len) < 0 ||
                        write_all_fd(outfd, "\n", 1) < 0)
                        status = 1;
                }
                free(prev_line);
                prev_line = line;
                prev_len = llen;
                run = 1;
            }
        }
        if (last)
            break;
        pos++;   /* skip newline */
        if (pos >= len)
        {
            /* trailing newline: no further (empty) line */
            break;
        }
    }
    if (prev_line && (!only_repeated || run > 1))
    {
        if (show_count)
        {
            char hdr[32];
            snprintf(hdr, sizeof(hdr), "%7ld ", run);
            write_all_fd(outfd, hdr, strlen(hdr));
        }
        if (write_all_fd(outfd, prev_line, prev_len) < 0 ||
            write_all_fd(outfd, "\n", 1) < 0)
            status = 1;
    }
    free(prev_line);
    free(buf);
    if (infd != 0) close(infd);
    if (outfd != 1) close(outfd);
    sys_exit(status);
}
