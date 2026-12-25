#include "stdio.h"
#include "syscall.h"
#include "unistd.h"
#include "string.h"
#include "stdlib.h"
#include <stdarg.h>
#include <stddef.h>

#define OUTBUF_SIZE 4096
static char outbuf[OUTBUF_SIZE];
static int outlen = 0;

/* Stdout buffering policy: when fd 1 is a regular file, buffer fully
   (4 KiB) and flush on fflush/exit — a write syscall per printf
   against a transactional filesystem costs a superblock commit
   each. On terminals/pipes keep the historical flush-per-call
   behavior so prompts and interleaved output stay immediate.
   Detection is cached: isatty(1) (TCGETS probe: console + PTY slaves
   answer, regular files do not) wins first — PTY slaves are FD_VNODE
   devfs fds, so an fstat-success test alone misclassifies them as
   regular files and interactive shells on a PTY would buffer their
   prompts/echo until exit. */
static int s_out_is_file = -1;
static int out_is_file(void)
{
    if (s_out_is_file < 0)
    {
        /* Raw syscall, not fstat(): the host test build links this
           file against glibc, whose fstat would write a (larger)
           host struct stat into our buffer. ax_syscall6 is the
           libc kernel boundary on both targets (stubbed on host,
           where it fails and we fall back to unbuffered). */
        struct stat st;
        if (isatty(1))
            s_out_is_file = 0;
        else
            s_out_is_file =
                (ax_syscall6(SYS_FSTAT, 1, (long)&st, 0, 0, 0, 0) >= 0) ? 1 : 0;
    }
    return s_out_is_file;
}

/* FILE*-path buffering for stdout (fputs/fwrite/fputc). Separate
   from the printf buffer above; ordering between the two is kept
   by flushing the other buffer on entry to each path. */
static char s_stdout_filebuf[4096];
static size_t s_stdout_filelen = 0;
static void stdout_file_flush(void)
{
    if (s_stdout_filelen > 0)
    {
        write(1, s_stdout_filebuf, s_stdout_filelen);
        s_stdout_filelen = 0;
    }
}

/* Standard streams */
static FILE _stdin = {0, _IOREAD, 0, 0, NULL, 0, 0, 0};
static FILE _stdout = {1, _IOWRITE, 0, 0, NULL, 0, 0, 0};
static FILE _stderr = {2, _IOWRITE, 0, 0, NULL, 0, 0, 0};

FILE *stdin = &_stdin;
FILE *stdout = &_stdout;
FILE *stderr = &_stderr;

static void flush(void)
{
    if (outlen > 0)
    {
        write(1, outbuf, (size_t)outlen);
        outlen = 0;
    }
}

/* Flush both stdout buffers. Called by sys_exit/exit/crt0 so
   buffered output survives the (raw-syscall) exit paths every
   utility in this tree uses. */
void ax_stdio_flush_all(void)
{
    /* FILE buffer first: it only ever holds data older than the
       printf buffer (fwrite flushes the printf buffer before
       buffering, so anything in the FILE buffer predates anything
       emitted since). */
    stdout_file_flush();
    flush();
}

static void emit(char c)
{
    outbuf[outlen++] = c;
    if (outlen >= (int)sizeof(outbuf) - 1)
        flush();
}

static void emit_str(const char *s)
{
    while (*s)
        emit(*s++);
}

static void emit_uint_width(unsigned long v, int base, int upper, int width, int zero_pad)
{
    char tmp[24];
    int i = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (v == 0)
    {
        tmp[i++] = '0';
    }
    else
    {
        while (v)
        {
            tmp[i++] = digits[v % (unsigned long)base];
            v /= (unsigned long)base;
        }
    }
    
    /* Padding */
    int pad_count = width - i;
    if (pad_count > 0)
    {
        char pad_char = zero_pad ? '0' : ' ';
        while (pad_count--)
            emit(pad_char);
    }
    
    while (i--)
        emit(tmp[i]);
}

static void emit_uint(unsigned long v, int base, int upper)
{
    emit_uint_width(v, base, upper, 0, 0);
}

static void emit_int_width(long v, int width, int zero_pad)
{
    if (v < 0)
    {
        emit('-');
        if (width > 0) width--;
        emit_uint_width((unsigned long)(-(v + 1)) + 1, 10, 0, width, zero_pad);
    }
    else
    {
        emit_uint_width((unsigned long)v, 10, 0, width, zero_pad);
    }
}

static void emit_int(long v)
{
    emit_int_width(v, 0, 0);
}

static void emit_str_width(const char *s, int width, int left_align)
{
    int len = 0;
    const char *p = s;
    while (*p++) len++;
    
    if (!left_align && width > len)
    {
        int pad = width - len;
        while (pad--)
            emit(' ');
    }
    
    emit_str(s);
    
    if (left_align && width > len)
    {
        int pad = width - len;
        while (pad--)
            emit(' ');
    }
}

/* ---- floating-point formatting (%f/%e/%g) ----
   Written without libm: scaling loops and u64 integer parts cover the
   ranges the utilities need (values >= 2^64 saturate). Precision is
   capped at 30 digits. `out` must hold at least 96 bytes. */
static double d_pow10_neg(int n)
{
    double r = 1.0;
    while (n-- > 0)
        r *= 0.1;
    return r;
}

static double d_absd(double v)
{
    union { double d; unsigned long long u; } c;
    c.d = v;
    c.u &= 0x7fffffffffffffffULL;
    return c.d;
}

static int d_class(double v)
{
    union { double d; unsigned long long u; } c;
    c.d = v;
    unsigned long long exp = (c.u >> 52) & 0x7ffULL;
    if (exp == 0x7ffULL)
        return (c.u & 0xfffffffffffffULL) ? 2 : 1;   /* 2=nan, 1=inf */
    return 0;
}

static int fmt_d_f(char *out, double av, int prec, int alt)
{
    int cap = prec;
    if (cap > 30) cap = 30;
    if (cap < 0) cap = 0;
    char *p = out;
    av += 0.5 * d_pow10_neg(cap);
    unsigned long long ip;
    double frac;
    if (av >= 18446744073709551616.0)
    {
        ip = ~0ULL;
        frac = 0.0;
    }
    else
    {
        ip = (unsigned long long)av;
        frac = av - (double)ip;
        if (frac < 0) frac = 0;
    }
    char rev[24];
    int n = 0;
    if (ip == 0)
        rev[n++] = '0';
    while (ip)
    {
        rev[n++] = (char)('0' + (ip % 10ULL));
        ip /= 10ULL;
    }
    while (n-- > 0)
        *p++ = rev[n];
    if (cap > 0 || alt)
        *p++ = '.';
    for (int i = 0; i < cap; i++)
    {
        frac *= 10.0;
        int d = (int)frac;
        if (d < 0) d = 0;
        if (d > 9) d = 9;
        frac -= (double)d;
        *p++ = (char)('0' + d);
    }
    *p = 0;
    return (int)(p - out);
}

static int fmt_d_e(char *out, double av, int prec, int alt, int upper)
{
    int cap = prec;
    if (cap > 30) cap = 30;
    if (cap < 0) cap = 0;
    int exp10 = 0;
    if (av != 0.0)
    {
        while (av >= 10.0)
        {
            av /= 10.0;
            exp10++;
        }
        while (av < 1.0)
        {
            av *= 10.0;
            exp10--;
        }
        av += 0.5 * d_pow10_neg(cap);
        if (av >= 10.0)
        {
            av /= 10.0;
            exp10++;
        }
    }
    int d0 = (int)av;
    if (d0 < 0) d0 = 0;
    if (d0 > 9) d0 = 9;
    double frac = av - (double)d0;
    if (frac < 0) frac = 0;
    char *p = out;
    *p++ = (char)('0' + d0);
    if (cap > 0 || alt)
        *p++ = '.';
    for (int i = 0; i < cap; i++)
    {
        frac *= 10.0;
        int d = (int)frac;
        if (d < 0) d = 0;
        if (d > 9) d = 9;
        frac -= (double)d;
        *p++ = (char)('0' + d);
    }
    *p++ = upper ? 'E' : 'e';
    *p++ = exp10 < 0 ? '-' : '+';
    int e = exp10 < 0 ? -exp10 : exp10;
    if (e >= 100)
        *p++ = (char)('0' + (e / 100) % 10);
    *p++ = (char)('0' + (e / 10) % 10);
    *p++ = (char)('0' + e % 10);
    *p = 0;
    return (int)(p - out);
}

static int fmt_double(char *out, double v, int prec, int spec, int plus, int spacef, int alt)
{
    union { double d; unsigned long long u; } c;
    c.d = v;
    int neg = (int)(c.u >> 63);
    int upper = (spec >= 'A' && spec <= 'Z');
    char lo = upper ? (char)(spec - 'A' + 'a') : (char)spec;
    int cls = d_class(v);
    char *p = out;
    if (neg)
        *p++ = '-';
    else if (plus)
        *p++ = '+';
    else if (spacef)
        *p++ = ' ';
    if (cls == 2)
    {
        const char *w = upper ? "NAN" : "nan";
        while (*w) *p++ = *w++;
        *p = 0;
        return (int)(p - out);
    }
    if (cls == 1)
    {
        const char *w = upper ? "INF" : "inf";
        while (*w) *p++ = *w++;
        *p = 0;
        return (int)(p - out);
    }
    double av = d_absd(v);
    int len;
    if (lo == 'f')
    {
        len = fmt_d_f(p, av, prec < 0 ? 6 : prec, alt);
    }
    else if (lo == 'e')
    {
        len = fmt_d_e(p, av, prec < 0 ? 6 : prec, alt, upper);
    }
    else   /* 'g' */
    {
        int psig = prec < 0 ? 6 : prec;
        if (psig == 0) psig = 1;
        if (psig > 30) psig = 30;
        int exp10 = 0;
        double t = av;
        if (t != 0.0)
        {
            while (t >= 10.0) { t /= 10.0; exp10++; }
            while (t < 1.0) { t *= 10.0; exp10--; }
        }
        if (exp10 < -4 || exp10 >= psig)
            len = fmt_d_e(p, av, psig - 1, alt, upper);
        else
            len = fmt_d_f(p, av, psig - 1 - exp10, alt);
        if (!alt)
        {
            /* strip trailing zeros in the fraction (not in exponents) */
            int epos = -1;
            for (int i = 0; i < len; i++)
                if (p[i] == 'e' || p[i] == 'E')
                    epos = i;
            int frac_end = (epos >= 0) ? epos : len;
            int dot = -1;
            for (int i = 0; i < frac_end; i++)
                if (p[i] == '.')
                    dot = i;
            if (dot >= 0)
            {
                int te = frac_end;
                while (te > dot + 1 && p[te - 1] == '0')
                    te--;
                /* keep [0,dot) + (fraction if any remains) + exponent */
                char suffix[16];
                int nsuf = 0;
                for (int i = frac_end; i < len && nsuf < 15; i++)
                    suffix[nsuf++] = p[i];
                suffix[nsuf] = 0;
                int o = dot;
                if (te > dot + 1)
                {
                    p[o++] = '.';
                    for (int i = dot + 1; i < te; i++)
                        p[o++] = p[i];
                }
                for (int i = 0; i < nsuf; i++)
                    p[o++] = suffix[i];
                p[o] = 0;
                len = o;
            }
        }
    }
    return (int)(p - out) + len;
}

int vsnprintf_internal(char *str, size_t size, const char *fmt, va_list ap, int do_write)
{
    size_t pos = 0;
    
    for (; *fmt; fmt++)
    {
        if (*fmt != '%')
        {
            if (do_write && str && pos < size - 1)
                str[pos] = *fmt;
            pos++;
            continue;
        }
        fmt++;
        if (*fmt == 0)
            break;
        if (*fmt == '%')
        {
            if (do_write && str && pos < size - 1)
                str[pos] = '%';
            pos++;
            continue;
        }

        /* Parse flags */
        int left_align = 0;
        int zero_pad = 0;
        int plus_flag = 0;
        int space_flag = 0;
        int alt_flag = 0;
        while (*fmt == '-' || *fmt == '0' || *fmt == '+' || *fmt == ' ' || *fmt == '#')
        {
            if (*fmt == '-') left_align = 1;
            if (*fmt == '0') zero_pad = 1;
            if (*fmt == '+') plus_flag = 1;
            if (*fmt == ' ') space_flag = 1;
            if (*fmt == '#') alt_flag = 1;
            fmt++;
        }
        if (*fmt == 0) break;

        /* Parse width */
        int width = 0;
        while (*fmt >= '0' && *fmt <= '9')
        {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }
        if (*fmt == 0) break;

        /* Parse precision */
        int prec = -1;
        if (*fmt == '.')
        {
            fmt++;
            prec = 0;
            while (*fmt >= '0' && *fmt <= '9')
            {
                prec = prec * 10 + (*fmt - '0');
                fmt++;
            }
        }
        if (*fmt == 0) break;

        int longflag = 0;
        while (*fmt == 'l' || *fmt == 'h' || *fmt == 'z')
        {
            longflag = 1;
            fmt++;
        }
        if (*fmt == 0)
            break;

        char spec = *fmt;
        char tmp_buf[64];
        const char *to_write = NULL;
        int tmp_len = 0;
        
        switch (spec)
        {
        case 'd':
        case 'i': {
            long v = longflag ? va_arg(ap, long) : (long)va_arg(ap, int);
            /* Manual formatting to tmp_buf */
            char *p = tmp_buf;
            if (v < 0) {
                *p++ = '-';
                v = -(v + 1) + 1;
            } else if (plus_flag) {
                *p++ = '+';
            } else if (space_flag) {
                *p++ = ' ';
            }
            char digits[24];
            int i = 0;
            unsigned long uv = (unsigned long)v;
            if (uv == 0) digits[i++] = '0';
            else {
                while (uv) {
                    digits[i++] = '0' + (uv % 10);
                    uv /= 10;
                }
            }
            while (i--) *p++ = digits[i];
            *p = 0;
            to_write = tmp_buf;
            tmp_len = p - tmp_buf;
            break;
        }
        case 'u':
        case 'x':
        case 'X':
        case 'o': {
            unsigned long v = longflag ? va_arg(ap, unsigned long)
                                       : (unsigned long)va_arg(ap, unsigned int);
            int base = (spec == 'u') ? 10 : (spec == 'o') ? 8 : 16;
            const char *digits = (spec == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
            char *p = tmp_buf;
            char dbuf[24];
            int i = 0;
            if (v == 0) dbuf[i++] = '0';
            else {
                while (v) {
                    dbuf[i++] = digits[v % base];
                    v /= base;
                }
            }
            while (i--) *p++ = dbuf[i];
            *p = 0;
            to_write = tmp_buf;
            tmp_len = p - tmp_buf;
            break;
        }
        case 'p': {
            void *ptr = va_arg(ap, void *);
            unsigned long v = (unsigned long)(unsigned long long)ptr;
            char *p = tmp_buf;
            *p++ = '0';
            *p++ = 'x';
            const char *digits = "0123456789abcdef";
            char dbuf[24];
            int i = 0;
            if (v == 0) dbuf[i++] = '0';
            else {
                while (v) {
                    dbuf[i++] = digits[v % 16];
                    v /= 16;
                }
            }
            while (i--) *p++ = dbuf[i];
            *p = 0;
            to_write = tmp_buf;
            tmp_len = p - tmp_buf;
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            to_write = s;
            const char *p = s;
            while (*p++) tmp_len++;
            break;
        }
        case 'c': {
            int c = va_arg(ap, int);
            tmp_buf[0] = (char)c;
            tmp_buf[1] = 0;
            to_write = tmp_buf;
            tmp_len = 1;
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G': {
            static char fbuf[96];
            double dv = va_arg(ap, double);
            tmp_len = fmt_double(fbuf, dv, prec, spec, plus_flag, space_flag, alt_flag);
            to_write = fbuf;
            break;
        }
        default:
            tmp_buf[0] = '%';
            tmp_buf[1] = spec;
            tmp_buf[2] = 0;
            to_write = tmp_buf;
            tmp_len = 2;
            break;
        }
        
        /* Apply width padding (zero padding goes after any sign) */
        int content_start = 0;
        if (!left_align && width > tmp_len)
        {
            int pad = width - tmp_len;
            if (zero_pad && tmp_len > 0 &&
                (to_write[0] == '-' || to_write[0] == '+' || to_write[0] == ' '))
            {
                if (do_write && str && pos < size - 1)
                    str[pos] = to_write[0];
                pos++;
                content_start = 1;
            }
            while (pad--)
            {
                if (do_write && str && pos < size - 1)
                    str[pos] = zero_pad ? '0' : ' ';
                pos++;
            }
        }

        /* Write content */
        for (int i = content_start; i < tmp_len; i++)
        {
            if (do_write && str && pos < size - 1)
                str[pos] = to_write[i];
            pos++;
        }
        
        /* Right padding */
        if (left_align && width > tmp_len)
        {
            int pad = width - tmp_len;
            while (pad--)
            {
                if (do_write && str && pos < size - 1)
                    str[pos] = ' ';
                pos++;
            }
        }
    }

    if (do_write && str && size > 0)
        str[pos < size - 1 ? pos : size - 1] = 0;
    
    return (int)pos;
}

int vprintf(const char *fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);
    if (out_is_file())
        stdout_file_flush();   /* FILE-path data is older (see above) */

    for (; *fmt; fmt++)
    {
        if (*fmt != '%')
        {
            emit(*fmt);
            continue;
        }
        fmt++;
        if (*fmt == 0)
            break;
        if (*fmt == '%')
        {
            emit('%');
            continue;
        }

        /* Parse flags */
        int left_align = 0;
        int zero_pad = 0;
        int plus_flag = 0;
        int space_flag = 0;
        int alt_flag = 0;
        while (*fmt == '-' || *fmt == '0' || *fmt == '+' || *fmt == ' ' || *fmt == '#')
        {
            if (*fmt == '-') left_align = 1;
            if (*fmt == '0') zero_pad = 1;
            if (*fmt == '+') plus_flag = 1;
            if (*fmt == ' ') space_flag = 1;
            if (*fmt == '#') alt_flag = 1;
            fmt++;
        }
        if (*fmt == 0) break;

        /* Parse width */
        int width = 0;
        while (*fmt >= '0' && *fmt <= '9')
        {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }
        if (*fmt == 0) break;

        /* Parse precision */
        int prec = -1;
        if (*fmt == '.')
        {
            fmt++;
            prec = 0;
            while (*fmt >= '0' && *fmt <= '9')
            {
                prec = prec * 10 + (*fmt - '0');
                fmt++;
            }
        }
        if (*fmt == 0) break;

        int longflag = 0;
        while (*fmt == 'l' || *fmt == 'h' || *fmt == 'z')
        {
            longflag = 1;
            fmt++;
        }
        if (*fmt == 0)
            break;

        char spec = *fmt;
        switch (spec)
        {
        case 'd':
        case 'i': {
            long v = longflag ? va_arg(ap2, long) : (long)va_arg(ap2, int);
            if (v >= 0 && (plus_flag || space_flag))
            {
                emit(plus_flag ? '+' : ' ');
                if (width > 0)
                    width--;
            }
            emit_int_width(v, width, zero_pad);
            break;
        }
        case 'u': {
            unsigned long v = longflag ? va_arg(ap2, unsigned long)
                                       : (unsigned long)va_arg(ap2, unsigned int);
            emit_uint_width(v, 10, 0, width, zero_pad);
            break;
        }
        case 'o': {
            unsigned long v = longflag ? va_arg(ap2, unsigned long)
                                       : (unsigned long)va_arg(ap2, unsigned int);
            emit_uint_width(v, 8, 0, width, zero_pad);
            break;
        }
        case 'x': {
            unsigned long v = longflag ? va_arg(ap2, unsigned long)
                                       : (unsigned long)va_arg(ap2, unsigned int);
            emit_uint_width(v, 16, 0, width, zero_pad);
            break;
        }
        case 'X': {
            unsigned long v = longflag ? va_arg(ap2, unsigned long)
                                       : (unsigned long)va_arg(ap2, unsigned int);
            emit_uint_width(v, 16, 1, width, zero_pad);
            break;
        }
        case 'p': {
            void *p = va_arg(ap2, void *);
            emit_str("0x");
            emit_uint((unsigned long)(unsigned long long)p, 16, 0);
            break;
        }
        case 's': {
            const char *s = va_arg(ap2, const char *);
            if (!s)
                s = "(null)";
            emit_str_width(s, width, left_align);
            break;
        }
        case 'c': {
            int c = va_arg(ap2, int);
            emit((char)c);
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G': {
            char fbuf[96];
            double dv = va_arg(ap2, double);
            int flen = fmt_double(fbuf, dv, prec, spec, plus_flag, space_flag, alt_flag);
            if (zero_pad && !left_align && width > flen)
            {
                int pad = width - flen;
                int start = 0;
                if (fbuf[0] == '-' || fbuf[0] == '+' || fbuf[0] == ' ')
                {
                    emit(fbuf[0]);
                    start = 1;
                }
                while (pad-- > 0)
                    emit('0');
                emit_str(fbuf + start);
            }
            else
            {
                emit_str_width(fbuf, width, left_align);
            }
            break;
        }
        default:
            emit('%');
            emit(spec);
            break;
        }
    }

    if (!out_is_file())
        flush();
    va_end(ap2);
    return 0;
}

int printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vprintf(fmt, ap);
    va_end(ap);
    return r;
}

int vfprintf(FILE *stream, const char *fmt, va_list ap)
{
    /* Simple implementation: format to a temporary buffer and write */
    char buf[1024];
    int n = vsnprintf_internal(buf, sizeof(buf), fmt, ap, 1);
    if (n > 0)
        fwrite(buf, 1, n, stream);
    return n;
}

int fprintf(FILE *stream, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(stream, fmt, ap);
    va_end(ap);
    return r;
}

int sprintf(char *str, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf_internal(str, (size_t)-1, fmt, ap, 1);
    va_end(ap);
    return r;
}

int snprintf(char *str, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf_internal(str, size, fmt, ap, 1);
    va_end(ap);
    return r;
}

int vsnprintf(char *str, size_t size, const char *fmt, va_list ap)
{
    return vsnprintf_internal(str, size, fmt, ap, 1);
}

int puts(const char *s)
{
    if (out_is_file())
        stdout_file_flush();
    emit_str(s);
    emit('\n');
    if (!out_is_file())
        flush();
    return 0;
}

int fputs(const char *s, FILE *stream)
{
    return fwrite(s, 1, strlen(s), stream);
}

int putchar(int c)
{
    if (out_is_file())
        stdout_file_flush();
    emit((char)c);
    if (!out_is_file())
        flush();
    return c;
}

int fputc(int c, FILE *stream)
{
    unsigned char ch = (unsigned char)c;
    return fwrite(&ch, 1, 1, stream) == 1 ? c : EOF;
}

int getchar(void)
{
    char c;
    if (read(0, &c, 1) > 0)
        return (unsigned char)c;
    return -1;
}

int fgetc(FILE *stream)
{
    unsigned char c;
    if (fread(&c, 1, 1, stream) == 1)
        return c;
    return EOF;
}

char *fgets(char *s, int size, FILE *stream)
{
    if (size <= 0)
        return NULL;
    
    int i;
    for (i = 0; i < size - 1; i++)
    {
        int c = fgetc(stream);
        if (c == EOF)
        {
            if (i == 0)
                return NULL;
            break;
        }
        s[i] = (char)c;
        if (c == '\n')
        {
            i++;
            break;
        }
    }
    s[i] = '\0';
    return s;
}

FILE *fopen(const char *path, const char *mode)
{
    int flags = 0;
    int file_flags = 0;
    
    if (!mode || !*mode)
        return NULL;
    
    switch (mode[0])
    {
    case 'r':
        flags = _IOREAD;
        file_flags = O_RDONLY;
        break;
    case 'w':
        flags = _IOWRITE;
        file_flags = O_WRONLY | O_CREAT | O_TRUNC;
        break;
    case 'a':
        flags = _IOWRITE;
        file_flags = O_WRONLY | O_CREAT | O_APPEND;
        break;
    default:
        return NULL;
    }
    
    /* Check for '+' modifier */
    if (mode[1] == '+')
    {
        flags = _IOREAD | _IOWRITE;
        if (mode[0] == 'r')
            file_flags = O_RDWR;
        else if (mode[0] == 'w')
            file_flags = O_RDWR | O_CREAT | O_TRUNC;
        else
            file_flags = O_RDWR | O_CREAT | O_APPEND;
    }
    
    int fd = open(path, file_flags);
    if (fd < 0)
        return NULL;
    
    FILE *f = malloc(sizeof(FILE));
    if (!f)
    {
        close(fd);
        return NULL;
    }
    
    f->fd = fd;
    f->flags = flags;
    f->eof = 0;
    f->err = 0;
    f->buf = NULL;
    f->buf_size = 0;
    f->buf_pos = 0;
    f->buf_len = 0;
    
    return f;
}

int fclose(FILE *stream)
{
    if (!stream)
        return EOF;
    
    if (stream == stdout)
    {
        ax_stdio_flush_all();
        return 0;
    }
    if (stream == stdin || stream == stderr)
        return 0;
    
    fflush(stream);
    int r = close(stream->fd);
    if (stream->buf)
        free(stream->buf);
    free(stream);
    return r < 0 ? EOF : 0;
}

int fflush(FILE *stream)
{
    if (!stream || stream == stdout)
    {
        ax_stdio_flush_all();
        return 0;
    }
    /* Other streams are unbuffered. */
    return 0;
}

size_t fread(void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    if (!stream || !ptr || size == 0 || nmemb == 0)
        return 0;
    
    size_t total = size * nmemb;
    long n = read(stream->fd, ptr, total);
    
    if (n < 0)
    {
        stream->err = 1;
        return 0;
    }
    
    if (n == 0)
        stream->eof = 1;
    
    return (size_t)n / size;
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    if (!stream || !ptr || size == 0 || nmemb == 0)
        return 0;

    size_t total = size * nmemb;

    /* Buffered stdout when fd 1 is a regular file (see out_is_file).
       Other streams (stderr, fopen'd files) stay direct-write. */
    if (stream == stdout && out_is_file())
    {
        const uint8_t *p = (const uint8_t *)ptr;
        size_t done = 0;
        flush();   /* printf-buffer data is older than this data */
        while (done < total)
        {
            if (s_stdout_filelen == sizeof(s_stdout_filebuf))
                stdout_file_flush();
            size_t room = sizeof(s_stdout_filebuf) - s_stdout_filelen;
            size_t take = total - done < room ? total - done : room;
            memcpy(s_stdout_filebuf + s_stdout_filelen, p + done, take);
            s_stdout_filelen += take;
            done += take;
        }
        return nmemb;
    }

    long n = write(stream->fd, ptr, total);

    if (n < 0)
    {
        stream->err = 1;
        return 0;
    }

    return (size_t)n / size;
}

int feof(FILE *stream)
{
    return stream ? stream->eof : 0;
}

int ferror(FILE *stream)
{
    return stream ? stream->err : 0;
}

void clearerr(FILE *stream)
{
    if (stream)
    {
        stream->eof = 0;
        stream->err = 0;
    }
}

long ftell(FILE *stream)
{
    (void)stream;
    return -1;
}

int fseek(FILE *stream, long offset, int whence)
{
    (void)stream;
    (void)offset;
    (void)whence;
    return -1;
}
