#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"

static void usage(void)
{
    puts("Usage: printf FORMAT [ARGUMENT]...");
    puts("Print ARGUMENT(s) according to FORMAT, or execute FORMAT itself.");
    puts("");
    puts("FORMAT is interpreted as a C format string with backslash escapes:");
    puts("  \\\"  double quote     \\n  newline        \\t  tab");
    puts("  \\r    carriage return \\v vertical tab   \\b  backspace");
    puts("  \\f    form feed       \\a  alert (bell)   \\\\  backslash");
    puts("  \\0ooo octal number (0 to 3 digits)     \\xHH hex number (1 to 2 digits)");
    puts("  \\c    produce no further output");
    puts("");
    puts("Conversions: %d %i %u %x %X %o %c %f %e %E %g %G %s %b %%");
    puts("Numeric arguments may also be given as \\'c / \\\"c character constants.");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Parse one backslash escape at *pp (pointing just past the '\').
   Returns the byte value, or -2 for literal re-emission of the char
   (the char itself is stored in *pp_-1... handled by caller via return
   and the updated pointer). Sets *stop on \c. */
static int parse_escape(const char **pp, int *stop)
{
    const char *p = *pp;
    char c = *p;
    *stop = 0;
    if (!c)
        return '\\';
    p++;
    switch (c)
    {
    case 'a': *pp = p; return '\a';
    case 'b': *pp = p; return '\b';
    case 'e': *pp = p; return 27;
    case 'f': *pp = p; return '\f';
    case 'n': *pp = p; return '\n';
    case 'r': *pp = p; return '\r';
    case 't': *pp = p; return '\t';
    case 'v': *pp = p; return '\v';
    case 'c': *pp = p; *stop = 1; return 0;
    case '\\': *pp = p; return '\\';
    case '"': *pp = p; return '"';
    case '\'': *pp = p; return '\'';
    case '?': *pp = p; return '?';
    case 'x': {
        int v = 0, any = 0;
        while (any < 2 && hexval(*p) >= 0)
        {
            v = v * 16 + hexval(*p);
            p++;
            any++;
        }
        *pp = p;
        if (!any)
            return 'x';
        return v;
    }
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
            *pp = p;
            return v & 0xff;
        }
        *pp = p;
        return (unsigned char)c;
    }
}

static int write_out(const char *buf, size_t len)
{
    while (len > 0)
    {
        long w = write(1, buf, len);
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

static int emit_str(const char *s)
{
    return write_out(s, strlen(s));
}

/* Numeric argument with character-constant support ('a / "a). */
static long long arg_to_ll(const char *a, int *ok)
{
    *ok = 1;
    if (!a || !*a)
        return 0;
    if ((a[0] == '\'' || a[0] == '"') && a[1])
        return (unsigned char)a[1];
    char *end = 0;
    errno = 0;
    long long v = strtoll(a, &end, 0);
    if (end == a)
    {
        *ok = 0;
        return 0;
    }
    return v;
}

static unsigned long long arg_to_ull(const char *a, int *ok)
{
    *ok = 1;
    if (!a || !*a)
        return 0;
    if ((a[0] == '\'' || a[0] == '"') && a[1])
        return (unsigned char)a[1];
    char *end = 0;
    errno = 0;
    long long v = strtoll(a, &end, 0);   /* strtoull lacks nothing here; use ll then cast */
    if (end == a)
    {
        *ok = 0;
        return 0;
    }
    return (unsigned long long)v;
}

static double arg_to_d(const char *a, int *ok)
{
    *ok = 1;
    if (!a || !*a)
        return 0.0;
    if ((a[0] == '\'' || a[0] == '"') && a[1])
        return (double)(unsigned char)a[1];
    char *end = 0;
    double v = strtod(a, &end);
    if (end == a)
    {
        *ok = 0;
        return 0.0;
    }
    return v;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--help") == 0)
    {
        usage();
        sys_exit(0);
    }
    if (argc == 2 && strcmp(argv[1], "--version") == 0)
    {
        puts("printf (axiomeOS) 1.0");
        sys_exit(0);
    }
    int argi = 1;
    if (argc > 1 && strcmp(argv[1], "--") == 0 && argc == 2)
    {
        fprintf(stderr, "printf: missing format operand\n");
        fprintf(stderr, "Try 'printf --help' for more information.\n");
        sys_exit(2);
    }
    if (argc > 1 && strcmp(argv[1], "--") == 0)
        argi = 2;
    if (argi >= argc)
    {
        fprintf(stderr, "printf: missing format operand\n");
        fprintf(stderr, "Try 'printf --help' for more information.\n");
        sys_exit(2);
    }
    const char *fmt = argv[argi++];
    int nargs = argc - argi;
    char **args = argv + argi;
    int argpos = 0;
    int status = 0;
    int stop_all = 0;

    for (;;)
    {
        int consumed_this_pass = 0;
        const char *p = fmt;
        while (*p && !stop_all)
        {
            if (*p != '%')
            {
                if (*p == '\\')
                {
                    p++;
                    int stop = 0;
                    int v = parse_escape(&p, &stop);
                    if (stop)
                    {
                        stop_all = 1;
                        break;
                    }
                    char ch = (char)v;
                    write_out(&ch, 1);
                    continue;
                }
                write_out(p, 1);
                p++;
                continue;
            }
            /* conversion */
            const char *spec_start = p;
            p++;   /* past % */
            if (*p == '%')
            {
                write_out("%", 1);
                p++;
                continue;
            }
            char flags[8];
            int nflags = 0;
            while (*p == '-' || *p == '+' || *p == ' ' || *p == '#' || *p == '0')
            {
                if (nflags < 7) flags[nflags++] = *p;
                p++;
            }
            flags[nflags] = 0;
            /* width: number or * */
            char width_s[16];
            width_s[0] = 0;
            if (*p == '*')
            {
                int ok = 1;
                long long wv = 0;
                if (argpos < nargs)
                {
                    wv = arg_to_ll(args[argpos++], &ok);
                    consumed_this_pass++;
                }
                if (!ok)
                {
                    fprintf(stderr, "printf: '%s': expected numeric argument\n",
                            argpos > 0 ? args[argpos - 1] : "");
                    status = 1;
                }
                if (wv < 0)
                {
                    /* negative width = left-justify with positive width */
                    int has_minus = 0;
                    for (int k = 0; flags[k]; k++)
                        if (flags[k] == '-')
                            has_minus = 1;
                    if (!has_minus && nflags < 7)
                    {
                        for (int k = nflags; k > 0; k--) flags[k] = flags[k - 1];
                        flags[0] = '-';
                        nflags++;
                        flags[nflags] = 0;
                    }
                    wv = -wv;
                }
                snprintf(width_s, sizeof(width_s), "%lld", wv);
                p++;
            }
            else
            {
                int wi = 0;
                while (*p >= '0' && *p <= '9' && wi < 14)
                    width_s[wi++] = *p++;
                width_s[wi] = 0;
            }
            char prec_s[16];
            prec_s[0] = 0;
            int has_prec = 0;
            if (*p == '.')
            {
                has_prec = 1;
                p++;
                if (*p == '*')
                {
                    int ok = 1;
                    long long pv = 0;
                    if (argpos < nargs)
                    {
                        pv = arg_to_ll(args[argpos++], &ok);
                        consumed_this_pass++;
                    }
                    if (!ok)
                    {
                        fprintf(stderr, "printf: '%s': expected numeric argument\n",
                                argpos > 0 ? args[argpos - 1] : "");
                        status = 1;
                    }
                    if (pv < 0)
                    {
                        has_prec = 0;
                        prec_s[0] = 0;
                    }
                    else
                        snprintf(prec_s, sizeof(prec_s), "%lld", pv);
                    p++;
                }
                else
                {
                    int wi = 0;
                    while (*p >= '0' && *p <= '9' && wi < 14)
                        prec_s[wi++] = *p++;
                    prec_s[wi] = 0;
                }
            }
            /* length modifiers (ignored: values are long long/double) */
            while (*p == 'l' || *p == 'h' || *p == 'z' || *p == 'j' || *p == 't' ||
                   *p == 'L')
                p++;
            char spec = *p;
            if (!spec)
            {
                fprintf(stderr, "printf: incomplete conversion specifier\n");
                status = 1;
                break;
            }
            p++;
            const char *arg = (argpos < nargs) ? args[argpos] : 0;
            if (spec != '%')
            {
                if (argpos < nargs)
                {
                    argpos++;
                    consumed_this_pass++;
                }
            }
            char convfmt[48];
            {
                char *o = convfmt;
                *o++ = '%';
                for (int k = 0; flags[k]; k++) *o++ = flags[k];
                for (const char *q = width_s; *q; q++) *o++ = *q;
                if (has_prec)
                {
                    *o++ = '.';
                    for (const char *q = prec_s; *q; q++) *o++ = *q;
                }
                *o++ = spec;
                *o = 0;
            }
            char outbuf[512];
            switch (spec)
            {
            case 'd':
            case 'i': {
                int ok = 1;
                long long v = arg ? arg_to_ll(arg, &ok) : 0;
                if (!ok)
                {
                    fprintf(stderr, "printf: '%s': expected numeric argument\n", arg);
                    status = 1;
                }
                snprintf(outbuf, sizeof(outbuf), convfmt, (long)v);
                emit_str(outbuf);
                break;
            }
            case 'u':
            case 'x':
            case 'X':
            case 'o': {
                int ok = 1;
                unsigned long long v = arg ? arg_to_ull(arg, &ok) : 0;
                if (!ok)
                {
                    fprintf(stderr, "printf: '%s': expected numeric argument\n", arg);
                    status = 1;
                }
                snprintf(outbuf, sizeof(outbuf), convfmt, (unsigned long)v);
                emit_str(outbuf);
                break;
            }
            case 'c': {
                int ch = arg && arg[0] ? (unsigned char)arg[0] : 0;
                snprintf(outbuf, sizeof(outbuf), convfmt, ch);
                /* %c of NUL must still emit the zero byte (snprintf gives
                   one char then NUL-terminator; width padding included). */
                {
                    size_t l = strlen(outbuf);
                    if (width_s[0])
                    {
                        /* recompute visible length from snprintf return */
                        l = (size_t)snprintf(0, 0, convfmt, ch);
                    }
                    if (ch == 0 && l == 0)
                        l = 1;
                    /* outbuf NUL bytes make strlen unreliable when the
                       conversion char itself is 0; fall back to writing
                       the first `l` bytes of the formatted buffer. */
                    write_out(outbuf, l);
                }
                break;
            }
            case 's': {
                const char *s = arg ? arg : "";
                if (has_prec && prec_s[0])
                {
                    long pv = atol(prec_s);
                    char tmp[512];
                    size_t tl = 0;
                    while (s[tl] && (long)tl < pv && tl < sizeof(tmp) - 1)
                    {
                        tmp[tl] = s[tl];
                        tl++;
                    }
                    tmp[tl] = 0;
                    snprintf(outbuf, sizeof(outbuf), convfmt, tmp);
                }
                else
                    snprintf(outbuf, sizeof(outbuf), convfmt, s);
                emit_str(outbuf);
                break;
            }
            case 'b': {
                /* %b: string with backslash escapes; \c stops everything */
                const char *s = arg ? arg : "";
                char bfmt[48];
                {
                    char *o = bfmt;
                    *o++ = '%';
                    for (int k = 0; flags[k]; k++) *o++ = flags[k];
                    for (const char *q = width_s; *q; q++) *o++ = *q;
                    *o++ = 's';
                    *o = 0;
                }
                char expanded[1024];
                size_t eo = 0;
                const char *q = s;
                int stop = 0;
                while (*q && eo < sizeof(expanded) - 1 && !stop)
                {
                    if (*q == '\\')
                    {
                        q++;
                        int v = parse_escape(&q, &stop);
                        if (stop)
                            break;
                        expanded[eo++] = (char)v;
                    }
                    else
                        expanded[eo++] = *q++;
                }
                expanded[eo] = 0;
                if (stop)
                    stop_all = 1;
                snprintf(outbuf, sizeof(outbuf), bfmt, expanded);
                emit_str(outbuf);
                break;
            }
            case 'f':
            case 'F':
            case 'e':
            case 'E':
            case 'g':
            case 'G': {
                int ok = 1;
                double v = arg ? arg_to_d(arg, &ok) : 0.0;
                if (!ok)
                {
                    fprintf(stderr, "printf: '%s': expected numeric argument\n", arg);
                    status = 1;
                }
                snprintf(outbuf, sizeof(outbuf), convfmt, v);
                emit_str(outbuf);
                break;
            }
            default:
                fprintf(stderr, "printf: '%s': invalid conversion specification\n",
                        spec_start);
                status = 1;
                break;
            }
            (void)convfmt;
        }
        if (stop_all)
            break;
        if (consumed_this_pass == 0)
            break;
        if (argpos >= nargs)
            break;
    }
    sys_exit(status);
    return status;
}
