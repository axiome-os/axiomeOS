#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: tr [OPTION]... SET1 [SET2]");
    puts("Translate or delete characters. SETs support ranges (a-z),");
    puts("character classes ([:alpha:] etc.), and escapes \\n \\t \\\\ \\ooo.");
    puts("");
    puts("  -c, -C, --complement    use the complement of SET1");
    puts("  -d, --delete            delete characters in SET1");
    puts("  -s, --squeeze-repeats   replace each input sequence of a repeated");
    puts("                          character with a single occurrence");
    puts("      --help              display this help and exit");
    puts("      --version           output version information and exit");
}

#define MAX_SET 1024
static unsigned char g_set1[MAX_SET];
static int g_n1;
static unsigned char g_set2[MAX_SET];
static int g_n2;

struct setbuf {
    unsigned char *data;
    int n;
    int cap;
};

static int sb_add(struct setbuf *sb, unsigned char c)
{
    if (sb->n >= sb->cap)
        return -1;
    sb->data[sb->n++] = c;
    return 0;
}

static int parse_set_esc(const char **pp, unsigned char *out)
{
    const char *p = *pp;
    if (*p != '\\')
    {
        *out = (unsigned char)*p;
        *pp = p + 1;
        return 0;
    }
    p++;
    if (!*p)
    {
        *out = '\\';
        *pp = p;
        return 0;
    }
    char c = *p++;
    switch (c)
    {
    case 'a': *out = '\a'; break;
    case 'b': *out = '\b'; break;
    case 'f': *out = '\f'; break;
    case 'n': *out = '\n'; break;
    case 'r': *out = '\r'; break;
    case 't': *out = '\t'; break;
    case 'v': *out = '\v'; break;
    case '\\': *out = '\\'; break;
    default:
        if (c >= '0' && c <= '7')
        {
            int v = c - '0';
            int n = 1;
            while (n < 3 && *p >= '0' && *p <= '7')
            {
                v = v * 8 + (*p - '0');
                p++;
                n++;
            }
            *out = (unsigned char)(v & 0xff);
        }
        else
            *out = (unsigned char)c;
        break;
    }
    *pp = p;
    return 0;
}

static int expand_class(struct setbuf *sb, const char *name)
{
    /* add the class members (upper case first for [:upper:] parity) */
    if (strcmp(name, "upper") == 0)
    {
        for (int c = 'A'; c <= 'Z'; c++) sb_add(sb, (unsigned char)c);
    }
    else if (strcmp(name, "lower") == 0)
    {
        for (int c = 'a'; c <= 'z'; c++) sb_add(sb, (unsigned char)c);
    }
    else if (strcmp(name, "alpha") == 0)
    {
        for (int c = 'A'; c <= 'Z'; c++) sb_add(sb, (unsigned char)c);
        for (int c = 'a'; c <= 'z'; c++) sb_add(sb, (unsigned char)c);
    }
    else if (strcmp(name, "digit") == 0)
    {
        for (int c = '0'; c <= '9'; c++) sb_add(sb, (unsigned char)c);
    }
    else if (strcmp(name, "alnum") == 0)
    {
        for (int c = 'A'; c <= 'Z'; c++) sb_add(sb, (unsigned char)c);
        for (int c = 'a'; c <= 'z'; c++) sb_add(sb, (unsigned char)c);
        for (int c = '0'; c <= '9'; c++) sb_add(sb, (unsigned char)c);
    }
    else if (strcmp(name, "xdigit") == 0)
    {
        for (int c = '0'; c <= '9'; c++) sb_add(sb, (unsigned char)c);
        for (int c = 'A'; c <= 'F'; c++) sb_add(sb, (unsigned char)c);
        for (int c = 'a'; c <= 'f'; c++) sb_add(sb, (unsigned char)c);
    }
    else if (strcmp(name, "space") == 0)
    {
        sb_add(sb, ' ');
        sb_add(sb, '\t');
        sb_add(sb, '\n');
        sb_add(sb, '\v');
        sb_add(sb, '\f');
        sb_add(sb, '\r');
    }
    else if (strcmp(name, "blank") == 0)
    {
        sb_add(sb, ' ');
        sb_add(sb, '\t');
    }
    else if (strcmp(name, "cntrl") == 0)
    {
        for (int c = 0; c < 32; c++) sb_add(sb, (unsigned char)c);
        sb_add(sb, 127);
    }
    else if (strcmp(name, "graph") == 0)
    {
        for (int c = 33; c < 127; c++) sb_add(sb, (unsigned char)c);
    }
    else if (strcmp(name, "print") == 0)
    {
        for (int c = 32; c < 127; c++) sb_add(sb, (unsigned char)c);
    }
    else if (strcmp(name, "punct") == 0)
    {
        const char *pun = "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~";
        for (const char *p = pun; *p; p++) sb_add(sb, (unsigned char)*p);
    }
    else
        return -1;
    return 0;
}

static int parse_set(const char *text, struct setbuf *sb)
{
    const char *p = text;
    sb->n = 0;
    while (*p)
    {
        if (*p == '[' && p[1] == ':')
        {
            const char *q = p + 2;
            char name[16];
            int nl = 0;
            while (*q && !(q[0] == ':' && q[1] == ']') && nl < 15)
                name[nl++] = *q++;
            name[nl] = 0;
            if (q[0] != ':' || q[1] != ']')
                return -1;
            if (expand_class(sb, name) < 0)
                return -1;
            p = q + 2;
            continue;
        }
        unsigned char lo;
        parse_set_esc(&p, &lo);
        if (*p == '-' && p[1] != 0)
        {
            p++;   /* past '-' */
            unsigned char hi;
            if (*p == '[' && p[1] == ':')
                return -1;
            parse_set_esc(&p, &hi);
            if (hi < lo)
            {
                /* GNU tr reports an error; we just emit nothing extra */
                continue;
            }
            for (int c = lo; c <= hi; c++)
                sb_add(sb, (unsigned char)c);
        }
        else
            sb_add(sb, lo);
    }
    return 0;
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

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"complement", no_argument, 0, 'c'},
        {"delete", no_argument, 0, 'd'},
        {"squeeze-repeats", no_argument, 0, 's'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int complement = 0, del = 0, squeeze = 0;
    int c;
    while ((c = getopt_long(argc, argv, "cCds", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'c':
        case 'C': complement = 1; break;
        case 'd': del = 1; break;
        case 's': squeeze = 1; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("tr (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'tr --help' for more information.\n");
            sys_exit(1);
        }
    }
    int nops = argc - optind;
    if (nops < 1)
    {
        fprintf(stderr, "tr: missing operand\n");
        fprintf(stderr, "Try 'tr --help' for more information.\n");
        sys_exit(1);
    }
    if (nops > 2)
    {
        fprintf(stderr, "tr: extra operand '%s'\n", argv[optind + 2]);
        sys_exit(1);
    }
    if (!del && nops < 2 && !squeeze)
    {
        fprintf(stderr, "tr: when translating, the only character classes that are accepted are [:upper:] and [:lower:]\n");
        sys_exit(1);
    }
    struct setbuf s1 = {g_set1, 0, MAX_SET};
    struct setbuf s2 = {g_set2, 0, MAX_SET};
    if (parse_set(argv[optind], &s1) < 0)
    {
        fprintf(stderr, "tr: invalid character class\n");
        sys_exit(1);
    }
    g_n1 = s1.n;
    if (nops >= 2)
    {
        if (parse_set(argv[optind + 1], &s2) < 0)
        {
            fprintf(stderr, "tr: invalid character class\n");
            sys_exit(1);
        }
        g_n2 = s2.n;
    }

    /* Build translation/deletion tables. */
    unsigned char map[256];
    unsigned char in_set1[256] = {0};
    for (int i = 0; i < 256; i++)
        map[i] = (unsigned char)i;
    if (!complement)
    {
        for (int i = 0; i < g_n1; i++)
        {
            in_set1[g_set1[i]] = 1;
            if (!del && g_n2 > 0)
            {
                int idx = i < g_n2 ? i : g_n2 - 1;
                map[g_set1[i]] = g_set2[idx];
            }
        }
    }
    else
    {
        for (int i = 0; i < g_n1; i++)
            in_set1[g_set1[i]] = 1;
        /* complement list in byte order, mapped onto SET2 in order */
        int ci = 0;
        if (!del)
        {
            for (int b = 0; b < 256; b++)
            {
                if (!in_set1[b])
                {
                    int idx = ci < g_n2 ? ci : g_n2 - 1;
                    if (g_n2 > 0)
                        map[b] = g_set2[idx];
                    ci++;
                }
            }
        }
    }
    unsigned char squeeze_set[256] = {0};
    if (squeeze)
    {
        if (nops >= 2)
        {
            /* translate: squeeze SET2 outputs; delete: squeeze SET2 too */
            for (int i = 0; i < g_n2; i++)
                squeeze_set[g_set2[i]] = 1;
        }
        else
        {
            for (int i = 0; i < g_n1; i++)
                squeeze_set[g_set1[i]] = 1;
            if (complement)
            {
                for (int b = 0; b < 256; b++)
                    squeeze_set[b] = in_set1[b] ? 0 : 1;
            }
        }
    }

    char buf[4096];
    char out[4096];
    int status = 0;
    int last_out = -1;
    for (;;)
    {
        long r = read(0, buf, sizeof(buf));
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "tr: read error: %s\n", ax_strerror(errno));
            status = 1;
            break;
        }
        if (r == 0)
            break;
        size_t o = 0;
        for (long i = 0; i < r; i++)
        {
            unsigned char ch = (unsigned char)buf[i];
            int inset = complement ? !in_set1[ch] : in_set1[ch];
            if (del && inset)
                continue;
            unsigned char oc = del ? ch : map[ch];
            if (squeeze && squeeze_set[oc] && (int)oc == last_out)
                continue;
            last_out = oc;
            out[o++] = (char)oc;
        }
        if (o > 0 && write_all_fd(1, out, o) < 0)
        {
            status = 1;
            break;
        }
    }
    sys_exit(status);
}
