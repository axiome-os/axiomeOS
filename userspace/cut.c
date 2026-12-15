#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: cut OPTION... [FILE]...");
    puts("Print selected parts of lines from each FILE to standard output.");
    puts("With no FILE, or when FILE is -, read standard input.");
    puts("");
    puts("  -b, --bytes=LIST        select only these bytes");
    puts("  -c, --characters=LIST   select only these characters (same here)");
    puts("  -d, --delim=DELIM       use DELIM instead of TAB for field delimiter");
    puts("  -f, --fields=LIST       select only these fields; print delimited");
    puts("                          fields with TAB (or DELIM)");
    puts("      --complement        complement the set of selected bytes/fields");
    puts("  -s, --only-delimited    do not print lines not containing a delimiter");
    puts("      --help              display this help and exit");
    puts("      --version           output version information and exit");
    puts("");
    puts("LIST is made up of one or more ranges separated by commas:");
    puts("N, N-M, N-, -M (1-based).");
}

#define MAX_RANGES 64
struct range { long lo, hi; };   /* hi == -1 = to end of line */
static struct range g_ranges[MAX_RANGES];
static int g_nranges;
static int g_by_bytes;      /* 1 = bytes/chars, 0 = fields */
static unsigned char g_delim = '\t';
static int g_only_delim;
static int g_complement;

static int parse_list(const char *s)
{
    g_nranges = 0;
    const char *p = s;
    while (*p)
    {
        if (g_nranges >= MAX_RANGES)
            return -1;
        long lo, hi;
        if (*p == '-')
        {
            lo = 1;
            p++;
        }
        else
        {
            char *end = 0;
            lo = strtol(p, &end, 10);
            if (end == p || lo < 1)
                return -1;
            p = end;
        }
        if (*p == '-')
        {
            p++;
            if (*p == ',' || *p == 0)
            {
                hi = -1;
            }
            else
            {
                char *end = 0;
                hi = strtol(p, &end, 10);
                if (end == p || hi < lo)
                    return -1;
                p = end;
            }
        }
        else
            hi = lo;
        g_ranges[g_nranges].lo = lo;
        g_ranges[g_nranges].hi = hi;
        g_nranges++;
        if (*p == ',')
        {
            p++;
            if (*p == 0)
                return -1;
        }
        else if (*p != 0)
            return -1;
    }
    return g_nranges > 0 ? 0 : -1;
}

static int selected(long pos1)
{
    int in = 0;
    for (int i = 0; i < g_nranges; i++)
    {
        long hi = g_ranges[i].hi;
        if (pos1 >= g_ranges[i].lo && (hi < 0 || pos1 <= hi))
        {
            in = 1;
            break;
        }
    }
    return g_complement ? !in : in;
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

static int process_fd(int fd, const char *name)
{
    size_t cap = 16384, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf)
    {
        fprintf(stderr, "cut: %s: %s\n", name, ax_strerror(ENOMEM));
        return 1;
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
                return 1;
            }
            buf = nb;
            cap = ncap;
        }
        long r = read(fd, buf + len, cap - len);
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "cut: %s: %s\n", name, ax_strerror(errno));
            free(buf);
            return 1;
        }
        if (r == 0)
            break;
        len += (size_t)r;
    }
    int status = 0;
    size_t pos = 0;
    while (pos < len)
    {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n')
            pos++;
        size_t llen = pos - start;
        const char *line = buf + start;
        if (g_by_bytes)
        {
            for (size_t i = 0; i < llen; i++)
            {
                if (selected((long)i + 1))
                {
                    if (write_all_fd(1, line + i, 1) < 0)
                        status = 1;
                }
            }
        }
        else
        {
            /* fields mode */
            int has_delim = 0;
            for (size_t i = 0; i < llen; i++)
                if ((unsigned char)line[i] == g_delim)
                    has_delim = 1;
            if (!has_delim && g_only_delim)
            {
                /* skip */
            }
            else if (!has_delim)
            {
                /* whole line is field 1 */
                if (selected(1))
                {
                    if (write_all_fd(1, line, llen) < 0)
                        status = 1;
                }
            }
            else
            {
                long field = 1;
                size_t fstart = 0;
                int first_out = 1;
                for (size_t i = 0; i <= llen; i++)
                {
                    if (i == llen || (unsigned char)line[i] == g_delim)
                    {
                        if (selected(field))
                        {
                            if (!first_out)
                                write_all_fd(1, (const char *)&g_delim, 1);
                            if (write_all_fd(1, line + fstart, i - fstart) < 0)
                                status = 1;
                            first_out = 0;
                        }
                        field++;
                        fstart = i + 1;
                    }
                }
            }
        }
        write_all_fd(1, "\n", 1);
        if (pos < len)
            pos++;
    }
    free(buf);
    return status;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"bytes", required_argument, 0, 'b'},
        {"characters", required_argument, 0, 'c'},
        {"delim", required_argument, 0, 'd'},
        {"fields", required_argument, 0, 'f'},
        {"complement", no_argument, 0, 1002},
        {"only-delimited", no_argument, 0, 's'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    const char *list = 0;
    int c;
    while ((c = getopt_long(argc, argv, "b:c:d:f:s", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'b':
        case 'c':
            if (list)
            {
                fprintf(stderr, "cut: only one type of list may be specified\n");
                sys_exit(1);
            }
            list = optarg;
            g_by_bytes = 1;
            break;
        case 'd':
            if (optarg[0] == 0)
            {
                fprintf(stderr, "cut: the delimiter must be a single character\n");
                sys_exit(1);
            }
            g_delim = (unsigned char)optarg[0];
            break;
        case 'f':
            if (list)
            {
                fprintf(stderr, "cut: only one type of list may be specified\n");
                sys_exit(1);
            }
            list = optarg;
            g_by_bytes = 0;
            break;
        case 's': g_only_delim = 1; break;
        case 1002: g_complement = 1; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("cut (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'cut --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (!list)
    {
        fprintf(stderr, "cut: you must specify a list of bytes, characters or fields\n");
        fprintf(stderr, "Try 'cut --help' for more information.\n");
        sys_exit(1);
    }
    if (parse_list(list) < 0)
    {
        fprintf(stderr, "cut: invalid decreasing range\n");
        sys_exit(1);
    }
    if (!g_by_bytes && g_only_delim && g_delim == '\t')
    {
        /* -s with default tab delimiter is still meaningful; keep */
    }
    int status = 0;
    if (optind >= argc)
    {
        status = process_fd(0, "-");
    }
    else
    {
        for (int i = optind; i < argc; i++)
        {
            const char *name = argv[i];
            int fd;
            if (strcmp(name, "-") == 0)
                fd = 0;
            else
            {
                fd = open(name, O_RDONLY);
                if (fd < 0)
                {
                    fprintf(stderr, "cut: %s: %s\n", name, ax_strerror(errno));
                    status = 1;
                    continue;
                }
            }
            if (process_fd(fd, name) != 0)
                status = 1;
            if (fd != 0)
                close(fd);
        }
    }
    sys_exit(status);
}
