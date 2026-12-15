#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"

static void usage(void)
{
    puts("Usage: seq [OPTION]... FIRST INCREMENT LAST");
    puts("       seq [OPTION]... LAST");
    puts("Print numbers from FIRST to LAST, incrementing by INCREMENT.");
    puts("");
    puts("  -f, --format FORMAT  write numbers using FORMAT (one %f/%e/%g)");
    puts("  -s, --separator STR  use STR to separate numbers (default: newline)");
    puts("  -w, --equal-width    equalize width by padding with leading zeroes");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

static int frac_digits(const char *s)
{
    const char *dot = 0;
    for (const char *p = s; *p; p++)
        if (*p == '.')
            dot = p;
    if (!dot)
        return 0;
    int n = 0;
    for (const char *p = dot + 1; *p >= '0' && *p <= '9'; p++)
        n++;
    return n;
}

static int parse_double(const char *s, double *out)
{
    char *end = 0;
    double v = strtod(s, &end);
    if (end == s || *end != 0)
        return -1;
    *out = v;
    return 0;
}

static void fmt_num(char *buf, size_t cap, const char *fmt, double v)
{
    /* The format contains exactly one floating conversion by construction. */
    snprintf(buf, cap, fmt, v);
}

int main(int argc, char **argv)
{
    const char *format = 0;
    const char *sep = "\n";
    int equal_width = 0;
    int i = 1;
    int end_opts = 0;
    for (; i < argc; i++)
    {
        const char *a = argv[i];
        if (!end_opts && strcmp(a, "--") == 0)
        {
            end_opts = 1;
            continue;
        }
        if (!end_opts && a[0] == '-' &&
            ((a[1] >= '0' && a[1] <= '9') ||
             (a[1] == '.' && a[2] >= '0' && a[2] <= '9')))
            break;   /* negative number operand, not an option */
        if (!end_opts && a[0] == '-')
        {
            if (strcmp(a, "--help") == 0) { usage(); sys_exit(0); }
            if (strcmp(a, "--version") == 0)
            {
                puts("seq (axiomeOS) 1.0");
                sys_exit(0);
            }
            if (strcmp(a, "-w") == 0 || strcmp(a, "--equal-width") == 0)
            {
                equal_width = 1;
                continue;
            }
            if (strncmp(a, "--format=", 9) == 0)
            {
                format = a + 9;
                continue;
            }
            if (strncmp(a, "--separator=", 12) == 0)
            {
                sep = a + 12;
                continue;
            }
            if (a[1] == '-' && a[2] != 0)
                goto bad_opt;
            /* short cluster: -w, -f ARG, -s ARG (attached or separate) */
            int stop = 0;
            for (int k = 1; a[k] && !stop; k++)
            {
                switch (a[k])
                {
                case 'w': equal_width = 1; break;
                case 'f':
                    if (a[k + 1]) { format = a + k + 1; stop = 1; }
                    else if (i + 1 < argc) format = argv[++i];
                    else goto missing_arg;
                    stop = 1;
                    break;
                case 's':
                    if (a[k + 1]) { sep = a + k + 1; stop = 1; }
                    else if (i + 1 < argc) sep = argv[++i];
                    else goto missing_arg;
                    stop = 1;
                    break;
                default:
                    goto bad_opt;
                }
            }
            continue;
        }
        break;
    }
    goto have_args;
missing_arg:
    fprintf(stderr, "seq: option requires an argument\n");
    sys_exit(1);
bad_opt:
    fprintf(stderr, "seq: invalid option\n");
    fprintf(stderr, "Try 'seq --help' for more information.\n");
    sys_exit(1);
have_args:
    if (i >= argc)
    {
        fprintf(stderr, "seq: missing operand\n");
        fprintf(stderr, "Try 'seq --help' for more information.\n");
        sys_exit(1);
    }
    int nops = argc - i;
    if (nops > 3)
    {
        fprintf(stderr, "seq: extra operand '%s'\n", argv[i + 3]);
        sys_exit(1);
    }
    double first = 1.0, incr = 0.0, last = 0.0;
    int have_incr = 0;
    if (nops == 1)
    {
        if (parse_double(argv[i], &last) < 0)
            goto bad_num;
        first = last < 1.0 ? 1.0 : 1.0;
        if (last < first)
            incr = -1.0;
        else
            incr = 1.0;
        have_incr = 1;
    }
    else if (nops == 2)
    {
        if (parse_double(argv[i], &first) < 0 || parse_double(argv[i + 1], &last) < 0)
            goto bad_num;
        incr = last >= first ? 1.0 : -1.0;
        have_incr = 1;
    }
    else
    {
        if (parse_double(argv[i], &first) < 0 ||
            parse_double(argv[i + 1], &incr) < 0 ||
            parse_double(argv[i + 2], &last) < 0)
            goto bad_num;
        have_incr = 1;
    }
    (void)have_incr;
    if (incr == 0.0)
    {
        fprintf(stderr, "seq: invalid increment (zero)\n");
        sys_exit(1);
    }
    {
        char fmtbuf[128];
        if (format)
        {
            /* validate exactly one floating conversion */
            int nconv = 0;
            for (const char *p = format; *p; p++)
            {
                if (*p != '%')
                    continue;
                p++;
                if (*p == '%')
                    continue;
                while (*p && !((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')))
                    p++;
                if (*p == 'f' || *p == 'F' || *p == 'e' || *p == 'E' ||
                    *p == 'g' || *p == 'G')
                    nconv++;
                else if (*p)
                {
                    fprintf(stderr, "seq: format '%s' has no floating conversion\n", format);
                    sys_exit(1);
                }
            }
            if (nconv != 1)
            {
                fprintf(stderr, "seq: format '%s' has no floating conversion\n", format);
                sys_exit(1);
            }
            size_t l = strlen(format);
            if (l > sizeof(fmtbuf) - 1) l = sizeof(fmtbuf) - 1;
            memcpy(fmtbuf, format, l);
            fmtbuf[l] = 0;
        }
        else
        {
            int prec = 0;
            if (nops >= 1)
            {
                int d = frac_digits(argv[i]);
                if (d > prec) prec = d;
            }
            if (nops == 2)
            {
                int d = frac_digits(argv[i + 1]);
                if (d > prec) prec = d;
            }
            if (nops == 3)
            {
                int d1 = frac_digits(argv[i + 1]);
                int d2 = frac_digits(argv[i + 2]);
                if (d1 > prec) prec = d1;
                if (d2 > prec) prec = d2;
            }
            if (equal_width)
            {
                char b1[64], b2[64];
                snprintf(fmtbuf, sizeof(fmtbuf), "%%.%df", prec);
                fmt_num(b1, sizeof(b1), fmtbuf, first);
                fmt_num(b2, sizeof(b2), fmtbuf, last);
                size_t w = strlen(b1) > strlen(b2) ? strlen(b1) : strlen(b2);
                /* zero-pad: %0<width>.<prec>f (keep any '-' sign first) */
                snprintf(fmtbuf, sizeof(fmtbuf), "%%0%u.%df", (unsigned int)w, prec);
            }
            else
            {
                snprintf(fmtbuf, sizeof(fmtbuf), "%%.%df", prec);
            }
        }
        int first_out = 1;
        double v = first;
        double eps = 1e-9;
        /* Iteration guard against pathological FP stalls. */
        for (long iter = 0; iter < 100000000L; iter++)
        {
            if (incr > 0 && v > last + eps)
                break;
            if (incr < 0 && v < last - eps)
                break;
            if (!first_out)
                fputs(sep, stdout);
            first_out = 0;
            char buf[128];
            fmt_num(buf, sizeof(buf), fmtbuf, v);
            fputs(buf, stdout);
            double next = v + incr;
            if (next == v)
                break;
            v = next;
        }
        if (!first_out)
            putchar('\n');
    }
    sys_exit(0);
bad_num:
    fprintf(stderr, "seq: invalid floating point argument\n");
    fprintf(stderr, "Try 'seq --help' for more information.\n");
    sys_exit(1);
}
