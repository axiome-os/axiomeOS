#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: sort [OPTION]... [FILE]...");
    puts("Sort lines of text files (or standard input).");
    puts("");
    puts("  -b, --ignore-leading-blanks  ignore leading blanks when finding sort keys");
    puts("  -f, --ignore-case            fold lower case to upper case letters");
    puts("  -k, --key=POS1[,POS2]        sort by a key (POS = F[.C][flags])");
    puts("  -n, --numeric-sort           compare according to numeric string value");
    puts("  -o, --output=FILE            write result to FILE instead of stdout");
    puts("  -r, --reverse                reverse the result of comparisons");
    puts("  -s, --stable                 stabilise sort by disabling last-resort");
    puts("                               comparison (ties keep input order)");
    puts("  -t, --field-separator=SEP    use SEP instead of the default field separator");
    puts("  -u, --unique                 only output the first of an equal run");
    puts("      --help                   display this help and exit");
    puts("      --version                output version information and exit");
}

struct line_ent {
    char *line;
    int idx;
};

struct keyspec {
    int field_start;   /* 1-based */
    int char_start;    /* 0-based within field */
    int field_end;     /* 0 = end of line */
    int char_end;      /* 0 = end of field; else last included char (1-based) */
    int numeric;
    int reverse;
    int fold;
    int blanks;
};

static struct keyspec g_keys[4];
static int g_nkeys;
static int g_field_sep;       /* -1 = default blanks */
static int g_global_numeric;
static int g_global_fold;
static int g_global_reverse;
static int g_global_blanks;
static int g_stable;

static int is_blank_c(char c)
{
    return c == ' ' || c == '\t';
}

/* Offset of the start of the 1-based field `field` in `line`. */
static size_t field_offset(const char *line, int field, int ignore_blanks)
{
    const char *p = line;
    int cur = 1;
    if (field <= 1)
    {
        if (ignore_blanks)
            while (is_blank_c(*p)) p++;
        return (size_t)(p - line);
    }
    for (;;)
    {
        if (g_field_sep >= 0)
        {
            while (*p && *p != (char)g_field_sep) p++;
            if (*p == (char)g_field_sep)
                p++;
        }
        else
        {
            while (*p && is_blank_c(*p)) p++;
            while (*p && !is_blank_c(*p)) p++;
        }
        if (!*p)
            return (size_t)(p - line);
        cur++;
        if (cur == field)
        {
            if (ignore_blanks && g_field_sep < 0)
                while (is_blank_c(*p)) p++;
            return (size_t)(p - line);
        }
    }
}

static size_t field_end_offset(const char *line, const struct keyspec *k)
{
    if (k->field_end <= 0)
        return strlen(line);
    size_t start = field_offset(line, k->field_end, k->blanks);
    const char *p = line + start;
    size_t end;
    if (g_field_sep >= 0)
    {
        while (*p && *p != (char)g_field_sep) p++;
        end = (size_t)(p - line);
    }
    else
    {
        const char *q = p;
        while (*q && !is_blank_c(*q)) q++;
        end = (size_t)(q - line);
    }
    if (k->char_end > 0)
    {
        size_t e = start + (size_t)k->char_end;
        if (e < end)
            end = e;
    }
    return end;
}

static double key_numeric(const char *s, size_t len)
{
    char tmp[128];
    if (len > sizeof(tmp) - 1) len = sizeof(tmp) - 1;
    memcpy(tmp, s, len);
    tmp[len] = 0;
    char *end = 0;
    double v = strtod(tmp, &end);
    if (end == tmp)
        return 0.0;
    return v;
}

static int key_cmp(const char *la, const char *lb, const struct keyspec *k)
{
    size_t sa = field_offset(la, k->field_start, k->blanks) + (size_t)k->char_start;
    size_t sb = field_offset(lb, k->field_start, k->blanks) + (size_t)k->char_start;
    size_t ea = field_end_offset(la, k);
    size_t eb = field_end_offset(lb, k);
    if (sa > ea) sa = ea;
    if (sb > eb) sb = eb;
    if (k->numeric)
    {
        double va = key_numeric(la + sa, ea - sa);
        double vb = key_numeric(lb + sb, eb - sb);
        if (va < vb) return -1;
        if (va > vb) return 1;
        return 0;
    }
    size_t na = ea - sa, nb = eb - sb;
    size_t n = na < nb ? na : nb;
    for (size_t i = 0; i < n; i++)
    {
        unsigned char ca = (unsigned char)la[sa + i];
        unsigned char cb = (unsigned char)lb[sb + i];
        if (k->fold)
        {
            if (ca >= 'a' && ca <= 'z') ca = (unsigned char)(ca - 'a' + 'A');
            if (cb >= 'a' && cb <= 'z') cb = (unsigned char)(cb - 'a' + 'A');
        }
        if (ca != cb)
            return ca < cb ? -1 : 1;
    }
    if (na == nb) return 0;
    return na < nb ? -1 : 1;
}

static int line_key_cmp(const char *la, const char *lb)
{
    if (g_nkeys == 0)
    {
        struct keyspec k;
        memset(&k, 0, sizeof(k));
        k.field_start = 1;
        k.numeric = g_global_numeric;
        k.fold = g_global_fold;
        k.blanks = g_global_blanks;
        return key_cmp(la, lb, &k);
    }
    for (int i = 0; i < g_nkeys; i++)
    {
        int r = key_cmp(la, lb, &g_keys[i]);
        if (r != 0)
            return g_keys[i].reverse ? -r : r;
    }
    return 0;
}

static int whole_cmp(const char *la, const char *lb)
{
    if (g_global_fold)
    {
        size_t i = 0;
        for (;;)
        {
            unsigned char ca = (unsigned char)la[i], cb = (unsigned char)lb[i];
            if (ca >= 'a' && ca <= 'z') ca = (unsigned char)(ca - 'a' + 'A');
            if (cb >= 'a' && cb <= 'z') cb = (unsigned char)(cb - 'a' + 'A');
            if (ca != cb)
                return ca < cb ? -1 : 1;
            if (!ca)
                return 0;
            i++;
        }
    }
    return strcmp(la, lb);
}

static int ent_cmp(const void *pa, const void *pb)
{
    const struct line_ent *a = (const struct line_ent *)pa;
    const struct line_ent *b = (const struct line_ent *)pb;
    int r = line_key_cmp(a->line, b->line);
    if (r == 0 && !g_stable && g_nkeys > 0)
        r = whole_cmp(a->line, b->line);
    if (r == 0)
        return a->idx < b->idx ? -1 : (a->idx > b->idx ? 1 : 0);
    if (g_global_reverse)
        r = -r;
    return r;
}

static int parse_pos(const char *s, int *field, int *ch, const char **rest)
{
    char *end = 0;
    long f = strtol(s, &end, 10);
    if (end == s)
        return -1;
    *field = (int)f;
    *ch = 0;
    if (*end == '.')
    {
        const char *dot = end;
        long c = strtol(end + 1, &end, 10);
        if (end == dot + 1)
            return -1;
        *ch = (int)c;
        if (c <= 0)
            *ch = 0;
    }
    *rest = end;
    return 0;
}

static int apply_key_flags(const char *s, struct keyspec *k)
{
    for (; *s; s++)
    {
        switch (*s)
        {
        case 'n': k->numeric = 1; break;
        case 'r': k->reverse = 1; break;
        case 'f': k->fold = 1; break;
        case 'b': k->blanks = 1; break;
        case 'd': case 'i': case 'g':
            /* dictionary/general-numeric/ignore-nonprinting unsupported:
               accepted and ignored */
            break;
        default:
            return (unsigned char)*s;
        }
    }
    return 0;
}

static int parse_key(const char *text)
{
    if (g_nkeys >= 4)
        return -1;
    struct keyspec k;
    memset(&k, 0, sizeof(k));
    k.field_start = 1;
    k.numeric = g_global_numeric;
    k.fold = g_global_fold;
    k.blanks = g_global_blanks;
    k.reverse = g_global_reverse;
    const char *rest = 0;
    if (parse_pos(text, &k.field_start, &k.char_start, &rest) < 0)
        return -1;
    if (k.char_start > 0)
        k.char_start--;
    /* flags up to ',' */
    const char *comma = rest;
    while (*comma && *comma != ',')
        comma++;
    {
        char flags[16];
        size_t fl = (size_t)(comma - rest);
        if (fl > sizeof(flags) - 1) fl = sizeof(flags) - 1;
        memcpy(flags, rest, fl);
        flags[fl] = 0;
        int bad = apply_key_flags(flags, &k);
        if (bad)
        {
            fprintf(stderr, "sort: invalid option in key: '%c'\n", bad);
            return -1;
        }
    }
    if (*comma == ',')
    {
        const char *r2 = 0;
        if (parse_pos(comma + 1, &k.field_end, &k.char_end, &r2) < 0)
            return -1;
        if (apply_key_flags(r2, &k) != 0)
            return -1;
        /* end copies start's mode flags if not separately given is
           approximated by sharing the numeric/fold/blanks bits above */
    }
    g_keys[g_nkeys++] = k;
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

static int read_lines(int fd, struct line_ent **ents, int *nents, int *cap)
{
    size_t bcap = 8192, blen = 0;
    char *buf = (char *)malloc(bcap);
    if (!buf)
        return -1;
    for (;;)
    {
        if (blen + 2048 > bcap)
        {
            size_t ncap = bcap * 2;
            char *nb = (char *)realloc(buf, ncap);
            if (!nb)
            {
                free(buf);
                return -1;
            }
            buf = nb;
            bcap = ncap;
        }
        long r = read(fd, buf + blen, bcap - blen);
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            free(buf);
            return -1;
        }
        if (r == 0)
            break;
        blen += (size_t)r;
    }
    size_t pos = 0;
    while (pos < blen)
    {
        size_t start = pos;
        while (pos < blen && buf[pos] != '\n')
            pos++;
        size_t llen = pos - start;
        char *line = (char *)malloc(llen + 1);
        if (!line)
        {
            free(buf);
            return -1;
        }
        memcpy(line, buf + start, llen);
        line[llen] = 0;
        if (*nents >= *cap)
        {
            int ncap = *cap ? *cap * 2 : 256;
            struct line_ent *ne = (struct line_ent *)realloc(*ents, sizeof(struct line_ent) * (size_t)ncap);
            if (!ne)
            {
                free(line);
                free(buf);
                return -1;
            }
            *ents = ne;
            *cap = ncap;
        }
        (*ents)[*nents].line = line;
        (*ents)[*nents].idx = *nents;
        (*nents)++;
        if (pos < blen)
            pos++;   /* skip newline */
    }
    free(buf);
    return 0;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"ignore-leading-blanks", no_argument, 0, 'b'},
        {"ignore-case", no_argument, 0, 'f'},
        {"key", required_argument, 0, 'k'},
        {"numeric-sort", no_argument, 0, 'n'},
        {"output", required_argument, 0, 'o'},
        {"reverse", no_argument, 0, 'r'},
        {"stable", no_argument, 0, 's'},
        {"field-separator", required_argument, 0, 't'},
        {"unique", no_argument, 0, 'u'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    g_field_sep = -1;
    const char *output = 0;
    int unique = 0;
    int c;
    /* Keys are collected as strings first so global -n/-f/-r apply
       regardless of option order (GNU semantics for flags before -k). */
    const char *key_texts[4];
    int nkey_texts = 0;
    while ((c = getopt_long(argc, argv, "bfk:no:rst:u", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'b': g_global_blanks = 1; break;
        case 'f': g_global_fold = 1; break;
        case 'k':
            if (nkey_texts < 4)
                key_texts[nkey_texts++] = optarg;
            break;
        case 'n': g_global_numeric = 1; break;
        case 'o': output = optarg; break;
        case 'r': g_global_reverse = 1; break;
        case 's': g_stable = 1; break;
        case 't':
            if (optarg[0] == 0)
            {
                fprintf(stderr, "sort: separator cannot be empty\n");
                sys_exit(1);
            }
            g_field_sep = (unsigned char)optarg[0];
            break;
        case 'u': unique = 1; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("sort (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'sort --help' for more information.\n");
            sys_exit(1);
        }
    }
    for (int i = 0; i < nkey_texts; i++)
    {
        if (parse_key(key_texts[i]) < 0)
        {
            fprintf(stderr, "sort: invalid key: '%s'\n", key_texts[i]);
            sys_exit(1);
        }
    }

    struct line_ent *ents = 0;
    int nents = 0, cap = 0;
    int status = 0;
    if (optind >= argc)
    {
        if (read_lines(0, &ents, &nents, &cap) < 0)
        {
            fprintf(stderr, "sort: read error\n");
            sys_exit(1);
        }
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
                    fprintf(stderr, "sort: cannot read '%s': %s\n", name, ax_strerror(errno));
                    status = 1;
                    continue;
                }
            }
            if (read_lines(fd, &ents, &nents, &cap) < 0)
            {
                fprintf(stderr, "sort: cannot read '%s': %s\n", name, ax_strerror(errno));
                status = 1;
            }
            if (fd != 0)
                close(fd);
            (void)name;
        }
    }

    if (nents > 1)
        qsort(ents, (size_t)nents, sizeof(struct line_ent), ent_cmp);

    int outfd = 1;
    if (output)
    {
        outfd = open(output, O_WRONLY | O_CREAT | O_TRUNC);
        if (outfd < 0)
        {
            fprintf(stderr, "sort: cannot open '%s' for writing: %s\n",
                    output, ax_strerror(errno));
            sys_exit(1);
        }
    }
    for (int i = 0; i < nents; i++)
    {
        if (unique && i > 0)
        {
            /* keep the first of each key-equal run */
            if (line_key_cmp(ents[i - 1].line, ents[i].line) == 0)
                continue;
        }
        if (write_all_fd(outfd, ents[i].line, strlen(ents[i].line)) < 0 ||
            write_all_fd(outfd, "\n", 1) < 0)
        {
            fprintf(stderr, "sort: write error\n");
            status = 1;
            break;
        }
        free(ents[i].line);
    }
    free(ents);
    if (outfd != 1)
        close(outfd);
    sys_exit(status);
}
