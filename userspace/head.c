#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: head [OPTION]... [FILE]...");
    puts("Print the first lines (or bytes) of each FILE to standard output.");
    puts("With no FILE, or when FILE is -, read standard input.");
    puts("");
    puts("  -c, --bytes=NUM  print the first NUM bytes of each file");
    puts("  -n, --lines=NUM  print the first NUM lines of each file");
    puts("                   (-NUM = all but the last NUM, +NUM = from NUM)");
    puts("      --help       display this help and exit");
    puts("      --version    output version information and exit");
}

static int write_all(int fd, const char *buf, size_t len)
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

/* Read fd fully into a growable buffer. Returns malloc'd buf or NULL. */
static char *read_all(int fd, size_t *len_out)
{
    size_t cap = 8192, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf)
        return 0;
    for (;;)
    {
        if (len + 1024 > cap)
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

static size_t count_lines(const char *buf, size_t len)
{
    size_t n = 0;
    for (size_t i = 0; i < len; i++)
        if (buf[i] == '\n')
            n++;
    return n;
}

static size_t offset_after_lines(const char *buf, size_t len, size_t nlines)
{
    if (nlines == 0)
        return 0;
    size_t seen = 0;
    for (size_t i = 0; i < len; i++)
    {
        if (buf[i] == '\n')
        {
            seen++;
            if (seen == nlines)
                return i + 1;
        }
    }
    return len;
}

/* Positive counts stream: stop reading as soon as the quota is met so
   infinite inputs (yes | head -1) terminate. Negative counts ("all but
   the last N") fall back to the slurp path below. */
static int head_stream(int fd, long long num, int by_bytes, const char *name)
{
    char buf[8192];
    if (by_bytes)
    {
        unsigned long long remaining = (unsigned long long)num;
        while (remaining > 0)
        {
            size_t want = remaining > sizeof(buf) ? sizeof(buf) : (size_t)remaining;
            long r = read(fd, buf, want);
            if (r < 0)
            {
                if (errno == EINTR)
                    continue;
                fprintf(stderr, "head: cannot read '%s': %s\n", name, ax_strerror(errno));
                return 1;
            }
            if (r == 0)
                break;
            if (write_all(1, buf, (size_t)r) < 0)
                return 1;
            remaining -= (unsigned long long)r;
        }
        return 0;
    }
    unsigned long long remaining = (unsigned long long)num;
    if (remaining == 0)
        return 0;
    for (;;)
    {
        long r = read(fd, buf, sizeof(buf));
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "head: cannot read '%s': %s\n", name, ax_strerror(errno));
            return 1;
        }
        if (r == 0)
            break;
        size_t upto = (size_t)r;
        unsigned long long lines_here = 0;
        for (long i = 0; i < r; i++)
        {
            if (buf[i] == '\n')
            {
                lines_here++;
                if (lines_here == remaining)
                {
                    upto = (size_t)i + 1;
                    break;
                }
            }
        }
        if (upto > 0 && write_all(1, buf, upto) < 0)
            return 1;
        if (lines_here >= remaining)
            break;
        remaining -= lines_here;
    }
    return 0;
}

static int head_file(int fd, long long num, int by_bytes, const char *name)
{
    if (num >= 0)
        return head_stream(fd, num, by_bytes, name);
    size_t len = 0;
    char *buf = read_all(fd, &len);
    if (!buf)
    {
        fprintf(stderr, "head: cannot read '%s': %s\n", name, ax_strerror(errno));
        return 1;
    }
    size_t out_len;
    if (by_bytes)
    {
        if (num >= 0)
            out_len = (size_t)num < len ? (size_t)num : len;
        else
        {
            size_t drop = (size_t)(-num);
            out_len = drop < len ? len - drop : 0;
        }
    }
    else
    {
        size_t total = count_lines(buf, len);
        if (num >= 0)
        {
            out_len = offset_after_lines(buf, len, (size_t)num);
        }
        else
        {
            size_t keep = 0;
            if (total > (size_t)(-num))
            {
                size_t endline = total - (size_t)(-num);
                /* keep lines up to endline, i.e. stop before the last lines */
                out_len = offset_after_lines(buf, len, endline);
            }
            else
            {
                out_len = 0;
            }
            (void)keep;
        }
    }
    int rc = 0;
    if (out_len > 0 && write_all(1, buf, out_len) < 0)
        rc = 1;
    free(buf);
    return rc;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"bytes", required_argument, 0, 'c'},
        {"lines", required_argument, 0, 'n'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    long long num = 10;
    int by_bytes = 0;
    int c;
    while ((c = getopt_long(argc, argv, "c:n:", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'c': {
            char *end = 0;
            num = strtoll(optarg, &end, 10);
            if (*end == 'K' || *end == 'k') { num *= 1024; end++; }
            else if (*end == 'M' || *end == 'm') { num *= 1024 * 1024; end++; }
            else if (*end == 'G' || *end == 'g') { num *= 1024 * 1024 * 1024LL; end++; }
            if (end == optarg || *end != 0)
            {
                fprintf(stderr, "head: invalid number of bytes '%s'\n", optarg);
                sys_exit(1);
            }
            by_bytes = 1;
            break;
        }
        case 'n': {
            char *end = 0;
            num = strtoll(optarg, &end, 10);
            if (end == optarg || *end != 0)
            {
                fprintf(stderr, "head: invalid number of lines '%s'\n", optarg);
                sys_exit(1);
            }
            by_bytes = 0;
            break;
        }
        case 'h': usage(); sys_exit(0);
        case 1000: puts("head (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'head --help' for more information.\n");
            sys_exit(1);
        }
    }
    int status = 0;
    if (optind >= argc)
    {
        status = head_file(0, num, by_bytes, "-");
    }
    else
    {
        int nfiles = argc - optind;
        for (int i = optind; i < argc; i++)
        {
            const char *name = argv[i];
            int fd;
            if (strcmp(name, "-") == 0)
            {
                fd = 0;
            }
            else
            {
                fd = open(name, O_RDONLY);
                if (fd < 0)
                {
                    fprintf(stderr, "head: cannot open '%s' for reading: %s\n",
                            name, ax_strerror(errno));
                    status = 1;
                    continue;
                }
            }
            if (nfiles > 1)
                printf("==> %s <==\n", name);
            if (head_file(fd, num, by_bytes, name) != 0)
                status = 1;
            if (nfiles > 1 && i + 1 < argc)
                putchar('\n');
            if (fd != 0)
                close(fd);
        }
    }
    sys_exit(status);
}
