#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "time.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: tail [OPTION]... [FILE]...");
    puts("Print the last lines (or bytes) of each FILE to standard output.");
    puts("With no FILE, or when FILE is -, read standard input.");
    puts("");
    puts("  -c, --bytes=NUM   print the last NUM bytes of each file");
    puts("                    (+NUM = from byte NUM, -NUM = last NUM bytes)");
    puts("  -f, --follow      output appended data as the file grows");
    puts("  -n, --lines=NUM   print the last NUM lines of each file");
    puts("                    (+NUM = from line NUM, -NUM = last NUM lines)");
    puts("      --help        display this help and exit");
    puts("      --version     output version information and exit");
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

struct tail_opts {
    long long num;      /* as written (sign included) */
    int by_bytes;
    int plus_form;      /* explicit leading '+' */
};

/* Rolling last-bytes window (bytes mode, negative/bare counts). */
static int tail_bytes_rolling(int fd, unsigned long long keep,
                              unsigned long long *consumed)
{
    size_t cap = keep > 8192 ? 8192 : (size_t)(keep ? keep : 1);
    char *buf = (char *)malloc(cap);
    if (!buf)
        return -1;
    size_t len = 0;
    char chunk[8192];
    *consumed = 0;
    for (;;)
    {
        long r = read(fd, chunk, sizeof(chunk));
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            free(buf);
            return -1;
        }
        if (r == 0)
            break;
        *consumed += (unsigned long long)r;
        if (keep == 0)
            continue;
        if (len + (size_t)r > cap)
        {
            size_t need = len + (size_t)r;
            size_t ncap = cap;
            while (ncap < need)
                ncap *= 2;
            char *nb = (char *)realloc(buf, ncap);
            if (!nb)
            {
                free(buf);
                return -1;
            }
            buf = nb;
            cap = ncap;
        }
        memcpy(buf + len, chunk, (size_t)r);
        len += (size_t)r;
        if (len > keep)
        {
            size_t drop = len - (size_t)keep;
            memmove(buf, buf + drop, len - drop);
            len -= drop;
        }
    }
    int rc = 0;
    if (len > 0 && write_all(1, buf, len) < 0)
        rc = 1;
    free(buf);
    return rc;
}

/* Streaming copy for the +NUM forms (skip then copy the rest). */
static int tail_stream_from(int fd, int by_bytes, unsigned long long skip_amt,
                            unsigned long long *consumed)
{
    char chunk[8192];
    unsigned long long skip = skip_amt;
    unsigned long long lines_skipped = 0;
    *consumed = 0;
    for (;;)
    {
        long r = read(fd, chunk, sizeof(chunk));
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0)
            break;
        *consumed += (unsigned long long)r;
        if (by_bytes)
        {
            if (skip >= (unsigned long long)r)
            {
                skip -= (unsigned long long)r;
                continue;
            }
            if (write_all(1, chunk + skip, (size_t)r - (size_t)skip) < 0)
                return 1;
            skip = 0;
        }
        else
        {
            size_t i = 0;
            if (lines_skipped < skip)
            {
                /* find the end of the skip-th newline in this chunk */
                unsigned long long need = skip - lines_skipped;
                size_t upto = (size_t)r;
                unsigned long long seen = 0;
                int found = 0;
                for (long k = 0; k < r; k++)
                {
                    if (chunk[k] == '\n')
                    {
                        seen++;
                        if (seen == need)
                        {
                            upto = (size_t)k + 1;
                            found = 1;
                            break;
                        }
                    }
                }
                if (found)
                {
                    lines_skipped = skip;
                    i = upto;
                }
                else
                {
                    lines_skipped += seen;
                    continue;   /* whole chunk was before the skip point */
                }
            }
            if (i < (size_t)r && write_all(1, chunk + i, (size_t)r - i) < 0)
                return 1;
        }
    }
    return 0;
}

struct queued_line {
    char *text;
    size_t len;
    int has_nl;
};

/* Lines mode (bare/-NUM): keep only the last `keep` lines. */
static int tail_lines_rolling(int fd, unsigned long long keep,
                              unsigned long long *consumed)
{
    struct queued_line *q = 0;
    size_t qn = 0, qcap = 0;
    char *partial = 0;
    size_t plen = 0, pcap = 0;
    char chunk[8192];
    *consumed = 0;

    for (;;)
    {
        long r = read(fd, chunk, sizeof(chunk));
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            goto oom;
        }
        if (r == 0)
            break;
        *consumed += (unsigned long long)r;
        size_t i = 0;
        while (i < (size_t)r)
        {
            size_t start = i;
            while (i < (size_t)r && chunk[i] != '\n')
                i++;
            size_t seg = i - start;
            int at_nl = (i < (size_t)r);
            if (plen == 0 && at_nl && keep > 0)
            {
                /* whole line inside this chunk */
                if (qn >= qcap)
                {
                    size_t ncap = qcap ? qcap * 2 : 16;
                    struct queued_line *nq = (struct queued_line *)realloc(q, ncap * sizeof(*nq));
                    if (!nq) goto oom;
                    q = nq;
                    qcap = ncap;
                }
                if (qn >= keep)
                {
                    free(q[0].text);
                    memmove(q, q + 1, (qn - 1) * sizeof(*q));
                    qn--;
                }
                q[qn].text = (char *)malloc(seg + 1);
                if (!q[qn].text) goto oom;
                memcpy(q[qn].text, chunk + start, seg);
                q[qn].text[seg] = 0;
                q[qn].len = seg;
                q[qn].has_nl = 1;
                qn++;
            }
            else
            {
                if (plen + seg + 1 > pcap)
                {
                    size_t ncap = pcap ? pcap : 256;
                    while (ncap < plen + seg + 1)
                        ncap *= 2;
                    char *np = (char *)realloc(partial, ncap);
                    if (!np) goto oom;
                    partial = np;
                    pcap = ncap;
                }
                memcpy(partial + plen, chunk + start, seg);
                plen += seg;
                partial[plen] = 0;
            }
            if (at_nl)
            {
                i++;   /* consume newline */
                if (plen > 0 || pcap > 0)
                {
                    if (keep > 0)
                    {
                        if (qn >= qcap)
                        {
                            size_t ncap = qcap ? qcap * 2 : 16;
                            struct queued_line *nq = (struct queued_line *)realloc(q, ncap * sizeof(*nq));
                            if (!nq) goto oom;
                            q = nq;
                            qcap = ncap;
                        }
                        if (qn >= keep)
                        {
                            free(q[0].text);
                            memmove(q, q + 1, (qn - 1) * sizeof(*q));
                            qn--;
                        }
                        q[qn].text = partial;
                        q[qn].len = plen;
                        q[qn].has_nl = 1;
                        qn++;
                        partial = 0;
                        plen = 0;
                        pcap = 0;
                    }
                    else
                    {
                        plen = 0;
                    }
                }
            }
        }
    }
    /* trailing partial line (no newline at EOF) */
    if (plen > 0 && keep > 0)
    {
        if (qn >= qcap)
        {
            size_t ncap = qcap ? qcap * 2 : 16;
            struct queued_line *nq = (struct queued_line *)realloc(q, ncap * sizeof(*nq));
            if (!nq) goto oom;
            q = nq;
            qcap = ncap;
        }
        if (qn >= keep)
        {
            free(q[0].text);
            memmove(q, q + 1, (qn - 1) * sizeof(*q));
            qn--;
        }
        q[qn].text = partial;
        q[qn].len = plen;
        q[qn].has_nl = 0;
        qn++;
        partial = 0;
    }
    {
        int rc = 0;
        for (size_t i = 0; i < qn; i++)
        {
            if (write_all(1, q[i].text, q[i].len) < 0)
                rc = 1;
            if (q[i].has_nl && write_all(1, "\n", 1) < 0)
                rc = 1;
            free(q[i].text);
        }
        free(q);
        free(partial);
        return rc;
    }
oom:
    for (size_t i = 0; i < qn; i++)
        free(q[i].text);
    free(q);
    free(partial);
    return -1;
}

static int process_stream(int fd, const struct tail_opts *o,
                          unsigned long long *consumed, const char *name)
{
    int rc;
    if (o->plus_form)
    {
        unsigned long long skip = o->num > 0 ? (unsigned long long)(o->num - 1) : 0;
        rc = tail_stream_from(fd, o->by_bytes, skip, consumed);
    }
    else if (o->by_bytes)
    {
        unsigned long long keep = o->num < 0 ? (unsigned long long)(-o->num)
                                             : (unsigned long long)o->num;
        rc = tail_bytes_rolling(fd, keep, consumed);
    }
    else
    {
        unsigned long long keep = o->num < 0 ? (unsigned long long)(-o->num)
                                             : (unsigned long long)o->num;
        rc = tail_lines_rolling(fd, keep, consumed);
    }
    if (rc < 0)
    {
        fprintf(stderr, "tail: cannot read '%s': %s\n", name, ax_strerror(errno));
        return 1;
    }
    return rc;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"bytes", required_argument, 0, 'c'},
        {"follow", no_argument, 0, 'f'},
        {"lines", required_argument, 0, 'n'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    struct tail_opts opts;
    opts.num = 10;
    opts.by_bytes = 0;
    opts.plus_form = 0;
    int follow = 0;
    int c;
    while ((c = getopt_long(argc, argv, "c:fn:", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'c': {
            opts.plus_form = (optarg[0] == '+');
            char *end = 0;
            opts.num = strtoll(optarg, &end, 10);
            if (*end == 'K' || *end == 'k') { opts.num *= 1024; end++; }
            else if (*end == 'M' || *end == 'm') { opts.num *= 1024 * 1024; end++; }
            else if (*end == 'G' || *end == 'g') { opts.num *= 1024 * 1024 * 1024LL; end++; }
            if (end == optarg || *end != 0)
            {
                fprintf(stderr, "tail: invalid number of bytes '%s'\n", optarg);
                sys_exit(1);
            }
            opts.by_bytes = 1;
            break;
        }
        case 'n': {
            opts.plus_form = (optarg[0] == '+');
            char *end = 0;
            opts.num = strtoll(optarg, &end, 10);
            if (end == optarg || *end != 0)
            {
                fprintf(stderr, "tail: invalid number of lines '%s'\n", optarg);
                sys_exit(1);
            }
            opts.by_bytes = 0;
            break;
        }
        case 'f': follow = 1; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("tail (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'tail --help' for more information.\n");
            sys_exit(1);
        }
    }
    int status = 0;
    int nfiles = optind < argc ? argc - optind : 1;

    struct follow_ent { int fd; unsigned long long off; const char *name; };
    static struct follow_ent s_follow[16];
    int nfollow = 0;

    for (int ai = optind; ai < argc || optind >= argc; ai++)
    {
        const char *name = (optind >= argc) ? "-" : argv[ai];
        int fd;
        if (strcmp(name, "-") == 0)
        {
            fd = 0;
            if (follow)
            {
                fprintf(stderr, "tail: cannot follow standard input with '-f'\n");
                sys_exit(1);
            }
        }
        else
        {
            fd = open(name, O_RDONLY);
            if (fd < 0)
            {
                fprintf(stderr, "tail: cannot open '%s' for reading: %s\n",
                        name, ax_strerror(errno));
                status = 1;
                continue;
            }
        }
        if (nfiles > 1 && optind < argc)
            printf("==> %s <==\n", name);
        unsigned long long consumed = 0;
        if (process_stream(fd, &opts, &consumed, name) != 0)
            status = 1;
        if (follow && fd != 0)
        {
            if (nfollow < 16)
            {
                s_follow[nfollow].fd = fd;
                s_follow[nfollow].name = name;
                s_follow[nfollow].off = consumed;
                nfollow++;
            }
            else
                close(fd);
        }
        else if (fd != 0)
            close(fd);
        if (optind >= argc)
            break;
    }

    if (follow && nfollow > 0)
    {
        char chunk[4096];
        for (;;)
        {
            int any = 0;
            for (int i = 0; i < nfollow; i++)
            {
                struct stat st;
                if (fstat(s_follow[i].fd, &st) != 0)
                    continue;
                if ((unsigned long long)st.st_size < s_follow[i].off)
                    s_follow[i].off = 0;   /* truncated/rotated */
                if ((unsigned long long)st.st_size > s_follow[i].off)
                {
                    any = 1;
                    if (nfollow > 1)
                        printf("\n==> %s <==\n", s_follow[i].name);
                    long r;
                    while ((r = pread(s_follow[i].fd, chunk, sizeof(chunk),
                                      (long)s_follow[i].off)) > 0)
                    {
                        write_all(1, chunk, (size_t)r);
                        s_follow[i].off += (unsigned long long)r;
                    }
                }
            }
            if (!any)
            {
                struct timespec ts;
                ts.tv_sec = 0;
                ts.tv_nsec = 250000000L;
                nanosleep(&ts, 0);
            }
        }
    }
    sys_exit(status);
}
