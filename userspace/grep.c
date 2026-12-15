#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

/* grep with a small backtracking matcher.
   BRE (default): literals, '.', '*', '^'/'$' anchors at the ends,
   '[...]' classes, '\+'/'\?' quantifiers, '\c' literal c.
   -E: '+', '?' are quantifiers too. Alternation/groups (|, ()) are NOT
   supported in either mode ('(', ')', '|' match literally) — a
   documented limitation while this OS has no regex library.
   -F: fixed-string matching. */

#define MAX_ATOMS 256
#define MAX_PATTERNS 4

enum atype { A_LIT, A_DOT, A_CLASS };
enum quant { Q_ONE, Q_STAR, Q_PLUS, Q_QUEST };

struct atom {
    int type;
    unsigned char ch;
    unsigned char cls[32];
    int quant;
};

struct pattern {
    struct atom atoms[MAX_ATOMS];
    int natoms;
    int anchor_start;
    int anchor_end;
    int fixed;
    char fixed_str[512];
};

static int g_fold;
static int g_invert;
static int g_line_no;
static int g_count_only;
static int g_files_with;
static int g_quiet;
static int g_no_filename;
static int g_with_filename;
static int g_suppress_errors;
static int g_recursive;
static int g_word;
static int g_line_match;
static int g_err;

static unsigned char to_lower_c(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c - 'A' + 'a') : c;
}

static void cls_add(unsigned char *cls, unsigned char c)
{
    cls[c >> 3] |= (unsigned char)(1u << (c & 7));
}

static int cls_has(const unsigned char *cls, unsigned char c)
{
    return (cls[c >> 3] >> (c & 7)) & 1;
}

static int parse_class(const char **pp, unsigned char *cls)
{
    const char *p = *pp;   /* just past '[' */
    int negate = 0;
    int first = 1;
    for (int i = 0; i < 32; i++) cls[i] = 0;
    if (*p == '!' || *p == '^')
    {
        negate = 1;
        p++;
    }
    if (*p == ']')
    {
        cls_add(cls, ']');
        p++;
        first = 0;
    }
    while (*p && *p != ']')
    {
        unsigned char lo = (unsigned char)*p;
        if (lo == '[' && p[1] == ':')
        {
            /* [:alpha:] etc. */
            const char *q = p + 2;
            char name[16];
            int nl = 0;
            while (*q && !(q[0] == ':' && q[1] == ']') && nl < 15)
                name[nl++] = *q++;
            name[nl] = 0;
            if (q[0] == ':' && q[1] == ']')
            {
                q += 2;
                int matched_name = 1;
                if (strcmp(name, "alpha") == 0)
                    for (int c = 'a'; c <= 'z'; c++) cls_add(cls, (unsigned char)c);
                else if (strcmp(name, "digit") == 0)
                    for (int c = '0'; c <= '9'; c++) cls_add(cls, (unsigned char)c);
                else if (strcmp(name, "alnum") == 0)
                {
                    for (int c = 'a'; c <= 'z'; c++) cls_add(cls, (unsigned char)c);
                    for (int c = '0'; c <= '9'; c++) cls_add(cls, (unsigned char)c);
                }
                else if (strcmp(name, "space") == 0)
                {
                    cls_add(cls, ' ');
                    cls_add(cls, '\t');
                    cls_add(cls, '\n');
                }
                else if (strcmp(name, "upper") == 0)
                    for (int c = 'A'; c <= 'Z'; c++) cls_add(cls, (unsigned char)c);
                else if (strcmp(name, "lower") == 0)
                    for (int c = 'a'; c <= 'z'; c++) cls_add(cls, (unsigned char)c);
                else if (strcmp(name, "xdigit") == 0)
                    for (int c = '0'; c <= '9'; c++) cls_add(cls, (unsigned char)c);
                else
                    matched_name = 0;
                if (!matched_name)
                    return -1;
                if (g_fold)
                {
                    unsigned char copy[32];
                    for (int i = 0; i < 32; i++) copy[i] = cls[i];
                    for (int c = 0; c < 256; c++)
                        if ((copy[c >> 3] >> (c & 7)) & 1)
                            cls_add(cls, to_lower_c((unsigned char)c));
                }
                p = q;
                first = 0;
                continue;
            }
        }
        p++;
        if (*p == '-' && p[1] && p[1] != ']')
        {
            unsigned char hi = (unsigned char)p[1];
            p += 2;
            for (int c = lo; c <= hi; c++)
            {
                cls_add(cls, (unsigned char)c);
                if (g_fold)
                    cls_add(cls, to_lower_c((unsigned char)c));
            }
        }
        else
        {
            cls_add(cls, lo);
            if (g_fold)
                cls_add(cls, to_lower_c(lo));
        }
        first = 0;
    }
    if (*p != ']')
        return -1;
    p++;
    if (negate)
        for (int i = 0; i < 32; i++) cls[i] = (unsigned char)~cls[i];
    *pp = p;
    (void)first;
    return 0;
}

static int compile_pattern(struct pattern *pat, const char *text, int fixed, int ere)
{
    memset(pat, 0, sizeof(*pat));
    pat->fixed = fixed;
    if (fixed)
    {
        size_t l = strlen(text);
        if (l > sizeof(pat->fixed_str) - 1) l = sizeof(pat->fixed_str) - 1;
        memcpy(pat->fixed_str, text, l);
        pat->fixed_str[l] = 0;
        return 0;
    }
    const char *p = text;
    if (*p == '^')
    {
        pat->anchor_start = 1;
        p++;
    }
    int prev_atom = -1;
    while (*p)
    {
        if (*p == '$' && p[1] == 0)
        {
            pat->anchor_end = 1;
            p++;
            break;
        }
        if (pat->natoms >= MAX_ATOMS)
            return -1;
        struct atom *a = &pat->atoms[pat->natoms];
        memset(a, 0, sizeof(*a));
        a->quant = Q_ONE;
        if (*p == '[')
        {
            const char *q = p + 1;
            a->type = A_CLASS;
            if (parse_class(&q, a->cls) < 0)
                return -1;
            p = q;
        }
        else if (*p == '.')
        {
            a->type = A_DOT;
            p++;
        }
        else if (*p == '\\')
        {
            p++;
            if (!*p)
                return -1;
            if (!ere && (*p == '+' || *p == '?'))
            {
                if (prev_atom < 0)
                    return -1;
                pat->atoms[prev_atom].quant = (*p == '+') ? Q_PLUS : Q_QUEST;
                p++;
                continue;
            }
            a->type = A_LIT;
            a->ch = (unsigned char)*p;
            p++;
        }
        else if (*p == '*')
        {
            if (prev_atom < 0)
            {
                a->type = A_LIT;
                a->ch = '*';
                p++;
            }
            else
            {
                pat->atoms[prev_atom].quant = Q_STAR;
                p++;
                continue;
            }
        }
        else if (ere && (*p == '+' || *p == '?'))
        {
            if (prev_atom < 0)
                return -1;
            pat->atoms[prev_atom].quant = (*p == '+') ? Q_PLUS : Q_QUEST;
            p++;
            continue;
        }
        else
        {
            a->type = A_LIT;
            a->ch = (unsigned char)*p;
            p++;
        }
        pat->natoms++;
        prev_atom = pat->natoms - 1;
    }
    return 0;
}

static int atom_matches(const struct atom *a, unsigned char c)
{
    if (c == 0)
        return 0;
    switch (a->type)
    {
    case A_DOT:
        return c != '\n';
    case A_LIT:
        if (g_fold)
            return to_lower_c(a->ch) == to_lower_c(c);
        return a->ch == c;
    case A_CLASS:
        if (g_fold)
            return cls_has(a->cls, c) || cls_has(a->cls, to_lower_c(c)) ||
                   (c >= 'A' && c <= 'Z' && cls_has(a->cls, (unsigned char)(c - 'A' + 'a')));
        return cls_has(a->cls, c);
    }
    return 0;
}

/* Returns the end offset (index into s) of a match starting the recursive
   attempt at atom ai / string offset pos, or -1. */
static int match_from(const struct pattern *pat, int ai, const char *s, int pos)
{
    if (ai >= pat->natoms)
    {
        if (pat->anchor_end && s[pos] != 0)
            return -1;
        return pos;
    }
    const struct atom *a = &pat->atoms[ai];
    switch (a->quant)
    {
    case Q_ONE:
        if (atom_matches(a, (unsigned char)s[pos]))
            return match_from(pat, ai + 1, s, pos + 1);
        return -1;
    case Q_QUEST: {
        int r = match_from(pat, ai + 1, s, pos);
        if (r >= 0)
            return r;
        if (atom_matches(a, (unsigned char)s[pos]))
            return match_from(pat, ai + 1, s, pos + 1);
        return -1;
    }
    case Q_STAR: {
        int k = pos;
        for (;;)
        {
            int r = match_from(pat, ai + 1, s, k);
            if (r >= 0)
                return r;
            if (!atom_matches(a, (unsigned char)s[k]))
                return -1;
            k++;
        }
    }
    case Q_PLUS: {
        if (!atom_matches(a, (unsigned char)s[pos]))
            return -1;
        int k = pos + 1;
        for (;;)
        {
            int r = match_from(pat, ai + 1, s, k);
            if (r >= 0)
                return r;
            if (!atom_matches(a, (unsigned char)s[k]))
                return -1;
            k++;
        }
    }
    }
    return -1;
}

static int is_word_char(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_';
}

/* Try to match pat anywhere in line (respecting anchors / -w / -x).
   On success returns 1. */
static int pattern_matches(const struct pattern *pat, const char *line)
{
    size_t len = strlen(line);
    if (pat->fixed)
    {
        const char *needle = pat->fixed_str;
        if (!*needle)
            return 1;
        for (size_t i = 0; i <= len; i++)
        {
            size_t k = 0;
            while (needle[k] && line[i + k])
            {
                unsigned char a = (unsigned char)needle[k];
                unsigned char b = (unsigned char)line[i + k];
                if (g_fold)
                {
                    a = to_lower_c(a);
                    b = to_lower_c(b);
                }
                if (a != b)
                    break;
                k++;
            }
            if (needle[k] == 0)
            {
                if (g_line_match && i + k != len)
                    continue;
                if (g_word)
                {
                    if (i > 0 && is_word_char((unsigned char)line[i - 1]) &&
                        is_word_char((unsigned char)needle[0]))
                        continue;
                    if (line[i + k] && is_word_char((unsigned char)line[i + k]) &&
                        is_word_char((unsigned char)needle[k - 1]))
                        continue;
                }
                return 1;
            }
            if (!line[i])
                break;
        }
        return 0;
    }
    if (pat->anchor_start)
    {
        int end = match_from(pat, 0, line, 0);
        if (end < 0)
            return 0;
        if (g_line_match && line[end] != 0)
            return 0;
        if (g_word)
        {
            if (is_word_char((unsigned char)line[0]) && end > 0 &&
                is_word_char((unsigned char)line[end - 1]) == 0)
            {
                /* match ends at a word boundary start; handled below */
            }
            if (end > 0 && line[end] && is_word_char((unsigned char)line[end]) &&
                is_word_char((unsigned char)line[end - 1]))
                return 0;
        }
        return 1;
    }
    for (size_t start = 0; start <= len; start++)
    {
        int end = match_from(pat, 0, line, (int)start);
        if (end < 0)
            continue;
        if (g_line_match && (size_t)end != len)
            continue;
        if (g_word)
        {
            if (start > 0 && is_word_char((unsigned char)line[start - 1]) &&
                is_word_char((unsigned char)line[start]))
                continue;
            if (line[end] && is_word_char((unsigned char)line[end]) &&
                end > (int)start && is_word_char((unsigned char)line[end - 1]))
                continue;
        }
        return 1;
    }
    return 0;
}

static struct pattern g_pats[MAX_PATTERNS];
static int g_npats;

static int line_matches(const char *line)
{
    for (int i = 0; i < g_npats; i++)
        if (pattern_matches(&g_pats[i], line))
            return 1;
    return 0;
}

static int process_fd(int fd, const char *name, int show_name)
{
    /* Slurp the whole input (files here are small) and scan lines. */
    size_t cap = 16384, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf)
    {
        if (!g_suppress_errors)
            fprintf(stderr, "grep: %s: %s\n", name, ax_strerror(ENOMEM));
        g_err = 2;
        return 2;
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
                return 2;
            }
            buf = nb;
            cap = ncap;
        }
        long r = read(fd, buf + len, cap - len);
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            if (!g_suppress_errors)
                fprintf(stderr, "grep: %s: %s\n", name, ax_strerror(errno));
            free(buf);
            g_err = 2;
            return 2;
        }
        if (r == 0)
            break;
        len += (size_t)r;
    }
    int binary = memchr(buf, 0, len) != 0;

    long matched_lines = 0;
    int any_match = 0;
    size_t pos = 0;
    long lineno = 0;
    while (pos <= len)
    {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n')
            pos++;
        size_t linelen = pos - start;
        if (pos == len && linelen == 0)
            break;   /* no (further) line */
        lineno++;
        /* NUL-terminate the line in a scratch copy for the matcher */
        char linebuf[1024];
        int truncated = 0;
        size_t cpy = linelen;
        if (cpy > sizeof(linebuf) - 1)
        {
            cpy = sizeof(linebuf) - 1;
            truncated = 1;
        }
        memcpy(linebuf, buf + start, cpy);
        linebuf[cpy] = 0;
        if (truncated)
        {
            /* match on the prefix only (documented line-length cap) */
        }
        int m = line_matches(linebuf);
        if (g_invert)
            m = !m;
        if (m)
        {
            matched_lines++;
            any_match = 1;
            if (g_quiet)
            {
                free(buf);
                return 0;   /* caller exits 0 via g_quiet check */
            }
            if (!g_count_only && !g_files_with)
            {
                if (binary)
                {
                    /* handled after the scan */
                }
                else
                {
                    if (show_name)
                        printf("%s:", name);
                    if (g_line_no)
                        printf("%ld:", lineno);
                    fwrite(linebuf, 1, cpy, stdout);
                    putchar('\n');
                }
            }
        }
        if (pos >= len)
            break;
        pos++;   /* skip '\n' */
        if (pos == len)
            break;
    }
    if (binary && any_match && !g_count_only && !g_files_with && !g_quiet)
        printf("Binary file %s matches\n", name);
    if (g_count_only)
    {
        if (show_name)
            printf("%s:", name);
        printf("%ld\n", matched_lines);
    }
    else if (g_files_with && any_match)
        printf("%s\n", name);
    free(buf);
    if (g_quiet && any_match)
        return 0;
    return any_match ? 0 : 1;
}

static int process_path(const char *name)
{
    int is_stdin = (strcmp(name, "-") == 0);
    int fd;
    if (is_stdin)
        fd = 0;
    else
    {
        fd = open(name, O_RDONLY);
        if (fd < 0)
        {
            if (!g_suppress_errors)
                fprintf(stderr, "grep: %s: %s\n", name, ax_strerror(errno));
            g_err = 2;
            return 2;
        }
    }
    int show_name = g_with_filename && !g_no_filename;
    int rc = process_fd(fd, name, show_name);
    if (!is_stdin)
        close(fd);
    return rc;
}

static int process_any(const char *name);

static int process_dir(const char *name)
{
    struct stat st;
    if (stat(name, &st) < 0 || !S_ISDIR(st.st_mode))
        return process_path(name);
    /* heap buffer: recursion below has its own listing */
    struct vfs_dirent *ents = (struct vfs_dirent *)malloc(sizeof(struct vfs_dirent) * 64);
    if (!ents)
    {
        if (!g_suppress_errors)
            fprintf(stderr, "grep: %s: %s\n", name, ax_strerror(ENOMEM));
        g_err = 2;
        return 2;
    }
    int n = readdir(name, ents, 64);
    if (n < 0)
    {
        if (!g_suppress_errors)
            fprintf(stderr, "grep: %s: %s\n", name, ax_strerror(errno));
        g_err = 2;
        free(ents);
        return 2;
    }
    int rc = 1;
    int any = 0;
    for (int i = 0; i < n; i++)
    {
        const char *nm = ents[i].name;
        if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0)
            continue;
        char child[512];
        size_t o = 0;
        const char *s = name;
        while (*s && o < sizeof(child) - 2)
            child[o++] = *s++;
        if (o == 0 || child[o - 1] != '/')
            child[o++] = '/';
        size_t k = 0;
        while (nm[k] && o < sizeof(child) - 1)
            child[o++] = nm[k++];
        child[o] = 0;
        int r = process_any(child);
        if (r == 0)
        {
            any = 1;
            rc = 0;
        }
        else if (r == 2)
            rc = 2;
        if (g_quiet && any)
        {
            free(ents);
            return 0;
        }
    }
    free(ents);
    return rc;
}

static int process_any(const char *name)
{
    struct stat st;
    if (lstat(name, &st) == 0 && S_ISDIR(st.st_mode))
    {
        if (g_recursive)
            return process_dir(name);
        if (!g_suppress_errors)
            fprintf(stderr, "grep: %s: Is a directory\n", name);
        g_err = 2;
        return 2;
    }
    return process_path(name);
}

static void usage(void)
{
    puts("Usage: grep [OPTION]... PATTERNS [FILE]...");
    puts("Search for PATTERNS in each FILE (or standard input).");
    puts("PATTERNS is one or more patterns separated by newline, or -e PATTERNS.");
    puts("");
    puts("  -c, --count             only print a count of matching lines");
    puts("  -E, --extended-regexp   use extended regular expressions");
    puts("                          (+ and ? are quantifiers; | and () are literal)");
    puts("  -F, --fixed-strings     treat patterns as fixed strings");
    puts("  -G, --basic-regexp      use basic regular expressions (default)");
    puts("  -H, --with-filename     print the file name with output lines");
    puts("  -h, --no-filename       suppress the file name prefix");
    puts("  -i, --ignore-case       ignore case distinctions");
    puts("  -l, --files-with-matches print only names of files with matches");
    puts("  -n, --line-number       prefix each output line with its number");
    puts("  -q, --quiet, --silent   suppress all output, exit on first match");
    puts("  -r, --recursive         read all files under each directory");
    puts("  -s, --no-messages       suppress error messages");
    puts("  -v, --invert-match      select non-matching lines");
    puts("  -w, --word-regexp       match whole words only");
    puts("  -x, --line-regexp       match whole lines only");
    puts("  -e, --regexp=PATTERN    specify a pattern (repeatable)");
    puts("      --help              display this help and exit");
    puts("      --version           output version information and exit");
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"count", no_argument, 0, 'c'},
        {"extended-regexp", no_argument, 0, 'E'},
        {"fixed-strings", no_argument, 0, 'F'},
        {"basic-regexp", no_argument, 0, 'G'},
        {"with-filename", no_argument, 0, 'H'},
        {"no-filename", no_argument, 0, 'h'},
        {"ignore-case", no_argument, 0, 'i'},
        {"files-with-matches", no_argument, 0, 'l'},
        {"line-number", no_argument, 0, 'n'},
        {"quiet", no_argument, 0, 'q'},
        {"silent", no_argument, 0, 'q'},
        {"recursive", no_argument, 0, 'r'},
        {"no-messages", no_argument, 0, 's'},
        {"invert-match", no_argument, 0, 'v'},
        {"word-regexp", no_argument, 0, 'w'},
        {"line-regexp", no_argument, 0, 'x'},
        {"regexp", required_argument, 0, 'e'},
        {"help", no_argument, 0, 1003},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int fixed = 0, ere = 0;
    const char *pat_arg = 0;
    int c;
    while ((c = getopt_long(argc, argv, "cEFHhilnqrsvwxe:", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'c': g_count_only = 1; break;
        case 'E': ere = 1; fixed = 0; break;
        case 'F': fixed = 1; break;
        case 'G': ere = 0; fixed = 0; break;
        case 'H': g_with_filename = 1; g_no_filename = 0; break;
        case 'h': g_no_filename = 1; g_with_filename = 0; break;
        case 'i': g_fold = 1; break;
        case 'l': g_files_with = 1; g_count_only = 0; break;
        case 'n': g_line_no = 1; break;
        case 'q': g_quiet = 1; break;
        case 'r': g_recursive = 1; break;
        case 's': g_suppress_errors = 1; break;
        case 'v': g_invert = 1; break;
        case 'w': g_word = 1; break;
        case 'x': g_line_match = 1; break;
        case 'e':
            if (g_npats < MAX_PATTERNS)
            {
                if (compile_pattern(&g_pats[g_npats], optarg, fixed, ere) == 0)
                    g_npats++;
                else
                {
                    fprintf(stderr, "grep: invalid pattern: %s\n", optarg);
                    sys_exit(2);
                }
            }
            break;
        case 1003: usage(); sys_exit(0);
        case 1000: puts("grep (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'grep --help' for more information.\n");
            sys_exit(2);
        }
    }
    if (g_npats == 0)
    {
        if (optind >= argc)
        {
            fprintf(stderr, "Usage: grep [OPTION]... PATTERNS [FILE]...\n");
            fprintf(stderr, "Try 'grep --help' for more information.\n");
            sys_exit(2);
        }
        pat_arg = argv[optind++];
        /* Patterns may be newline-separated */
        char patbuf[1024];
        size_t o = 0;
        const char *s = pat_arg;
        while (*s && o < sizeof(patbuf))
            patbuf[o++] = *s++;
        patbuf[o < sizeof(patbuf) ? o : sizeof(patbuf) - 1] = 0;
        char *save = patbuf;
        char *line = patbuf;
        size_t idx = 0;
        (void)save;
        while (idx <= strlen(patbuf) && g_npats < MAX_PATTERNS)
        {
            char *nl = strchr(line, '\n');
            if (nl) *nl = 0;
            if (compile_pattern(&g_pats[g_npats], line, fixed, ere) < 0)
            {
                fprintf(stderr, "grep: invalid pattern: %s\n", pat_arg);
                sys_exit(2);
            }
            g_npats++;
            if (!nl)
                break;
            line = nl + 1;
            idx = (size_t)(line - patbuf);
        }
    }
    if (g_npats == 0)
    {
        fprintf(stderr, "grep: no pattern\n");
        sys_exit(2);
    }

    int nfiles = argc - optind;
    if (nfiles > 1)
        g_with_filename = 1;
    if (g_recursive)
        g_with_filename = 1;

    int rc = 1;
    if (nfiles == 0)
    {
        if (g_recursive)
        {
            g_with_filename = 1;
            rc = process_dir(".");
            if (g_quiet && rc == 0)
                sys_exit(0);
            sys_exit(g_err ? 2 : rc);
        }
        rc = process_fd(0, "-", g_with_filename && !g_no_filename);
        sys_exit(g_quiet ? (rc == 0 ? 0 : 1) : (g_err ? 2 : rc));
    }
    for (int i = optind; i < argc; i++)
    {
        int r = g_recursive ? process_any(argv[i]) : process_path(argv[i]);
        if (r == 0)
        {
            rc = 0;
            if (g_quiet)
                sys_exit(0);
        }
        else if (r == 2)
            rc = 2;
    }
    sys_exit(g_err ? 2 : rc);
    return rc;
}
