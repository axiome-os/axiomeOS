#include "stdio.h"
#include "syscall.h"
#include "string.h"
#include "errno.h"
#include "util.h"

static int opt_number = 0;        /* -n: number all lines */
static int opt_nonblank = 0;      /* -b: number only nonempty lines */
static int opt_squeeze = 0;       /* -s: squeeze repeated blank lines */
static int opt_showends = 0;      /* -E: display $ at end of lines */

static void usage(void)
{
    puts("Usage: cat [OPTION]... [FILE]...");
    puts("Concatenate FILE(s) to standard output, or standard input if no FILE.");
    puts("");
    puts("  -n, --number           number all output lines");
    puts("  -b, --number-nonblank  number nonempty output lines");
    puts("  -s, --squeeze-blank    suppress repeated empty output lines");
    puts("  -E, --show-ends        display $ at end of each line");
    puts("  -u                     (ignored)");
    puts("  -                      read from standard input");
    puts("      --help             display this help and exit");
}

/* Stream a file descriptor through the line-numbering / squeezing logic.
   Per-byte reads/writes: only used for interactive stdin, where chunked
   reads would block waiting to fill the buffer before echoing. */
static void cat_fd_slow(int fd)
{
    unsigned long lineno = 0;
    int at_start = 1;
    unsigned long blank_run = 0;
    unsigned char b;
    for (;;)
    {
        long r = read(fd, &b, 1);
        if (r <= 0)
            break;
        if (at_start)
        {
            if (b == '\n')
            {
                blank_run++;
                if (opt_squeeze && blank_run > 1)
                    continue;
                if (opt_number && !opt_nonblank)
                    printf("%6lu\t", ++lineno);
                if (opt_showends)
                    putchar('$');
                putchar('\n');
                continue;
            }
            blank_run = 0;
            if (opt_number || opt_nonblank)
                printf("%6lu\t", ++lineno);
            at_start = 0;
        }
        if (b == '\n')
        {
            if (opt_showends)
                putchar('$');
            putchar('\n');
            at_start = 1;
        }
        else
        {
            putchar(b);
        }
    }
}

#define CAT_BUFSZ 8192
static unsigned char cat_inbuf[CAT_BUFSZ];
static unsigned char cat_outbuf[CAT_BUFSZ];
static int cat_outlen;

static void cat_flush(void)
{
    int off = 0;
    while (off < cat_outlen)
    {
        long w = write(1, cat_outbuf + off, (size_t)(cat_outlen - off));
        if (w <= 0)
            break;
        off += (int)w;
    }
    cat_outlen = 0;
}

static void cat_putc(unsigned char c)
{
    if (cat_outlen >= CAT_BUFSZ)
        cat_flush();
    cat_outbuf[cat_outlen++] = c;
}

/* Append "%6lu\t" without going through stdio (ordering vs cat_putc). */
static void cat_num(unsigned long v)
{
    char rev[32];
    char digits[32];
    int rn = 0, n = 0, i;
    if (v == 0)
        digits[n++] = '0';
    else
    {
        while (v)
        {
            rev[rn++] = (char)('0' + (v % 10));
            v /= 10;
        }
        while (rn > 0)
            digits[n++] = rev[--rn];
    }
    for (i = n; i < 6; i++)
        cat_putc(' ');
    for (i = 0; i < n; i++)
        cat_putc((unsigned char)digits[i]);
    cat_putc('\t');
}

/* Buffered streaming for real files/devices: the per-byte path cost
   one syscall (plus a full FS chain/extent walk) per byte. */
static void cat_fd_buffered(int fd)
{
    unsigned long lineno = 0;
    int at_start = 1;
    unsigned long blank_run = 0;

    if (!opt_number && !opt_nonblank && !opt_squeeze && !opt_showends)
    {
        for (;;)
        {
            long r = read(fd, cat_inbuf, sizeof(cat_inbuf));
            if (r <= 0)
                return;
            long off = 0;
            while (off < r)
            {
                long w = write(1, cat_inbuf + off, (size_t)(r - off));
                if (w <= 0)
                    return;
                off += w;
            }
        }
    }

    cat_outlen = 0;
    for (;;)
    {
        long r = read(fd, cat_inbuf, sizeof(cat_inbuf));
        if (r <= 0)
            break;
        for (long i = 0; i < r; i++)
        {
            unsigned char b = cat_inbuf[i];
            if (at_start)
            {
                if (b == '\n')
                {
                    blank_run++;
                    if (opt_squeeze && blank_run > 1)
                        continue;
                    if (opt_number && !opt_nonblank)
                        cat_num(++lineno);
                    if (opt_showends)
                        cat_putc('$');
                    cat_putc('\n');
                    continue;
                }
                blank_run = 0;
                if (opt_number || opt_nonblank)
                    cat_num(++lineno);
                at_start = 0;
            }
            if (b == '\n')
            {
                if (opt_showends)
                    cat_putc('$');
                cat_putc('\n');
                at_start = 1;
            }
            else
            {
                cat_putc(b);
            }
        }
        cat_flush();
    }
    cat_flush();
}

static void cat_fd(int fd)
{
    /* stdin stays per-char (interactive tty semantics); opened files
       and devices stream in chunks. */
    if (fd == 0)
        cat_fd_slow(fd);
    else
        cat_fd_buffered(fd);
}

int main(int argc, char **argv)
{
    const char *files[256];
    int nfiles = 0;
    int end_opts = 0;

    for (int i = 1; i < argc; i++)
    {
        const char *a = argv[i];
        if (!end_opts && a[0] == '-' && a[1] == '-' && a[2] == 0)
        {
            end_opts = 1;
            continue;
        }
        if (!end_opts && a[0] == '-' && a[1] == '-' && a[2] != 0)
        {
            const char *opt = a + 2;
            if (strcmp(opt, "number") == 0) { opt_number = 1; continue; }
            if (strcmp(opt, "number-nonblank") == 0)
            { opt_number = 1; opt_nonblank = 1; continue; }
            if (strcmp(opt, "squeeze-blank") == 0) { opt_squeeze = 1; continue; }
            if (strcmp(opt, "show-ends") == 0) { opt_showends = 1; continue; }
            if (strcmp(opt, "help") == 0) { usage(); sys_exit(0); }
            fprintf(stderr, "cat: unrecognized option '%s'\n", a);
            sys_exit(1);
        }
        /* A lone "-" is standard input, not a flag. */
        if (!end_opts && a[0] == '-' && a[1] != 0)
        {
            char bad = 0;
            for (const char *p = a + 1; *p; p++)
                if (*p != 'n' && *p != 'b' && *p != 's' && *p != 'E' &&
                    *p != 'u')
                {
                    bad = *p;
                    break;
                }
            if (bad)
            {
                fprintf(stderr, "cat: invalid option -- '%c'\n", bad);
                fprintf(stderr, "Try 'cat --help' for more information.\n");
                sys_exit(1);
            }
            for (const char *p = a + 1; *p; p++)
            {
                if (*p == 'n') opt_number = 1;
                else if (*p == 'b') { opt_number = 1; opt_nonblank = 1; }
                else if (*p == 's') opt_squeeze = 1;
                else if (*p == 'E') opt_showends = 1;
                /* 'u' is accepted and ignored, as in GNU cat. */
            }
            continue;
        }
        if (nfiles < (int)(sizeof(files) / sizeof(files[0])))
            files[nfiles++] = a;
    }

    if (nfiles == 0)
    {
        cat_fd(0);
        sys_exit(0);
        return 0;
    }

    int st = 0;
    for (int k = 0; k < nfiles; k++)
    {
        const char *fn = files[k];
        if (strcmp(fn, "-") == 0)
        {
            cat_fd(0);
            continue;
        }
        struct stat sb;
        if (stat(fn, &sb) < 0)
        {
            fprintf(stderr, "cat: %s: %s\n", fn, ax_strerror(errno));
            st = 1;
            continue;
        }
        if (sb.st_mode & S_IFDIR)
        {
            fprintf(stderr, "cat: %s: Is a directory\n", fn);
            st = 1;
            continue;
        }
        int fd = open(fn, O_RDONLY);
        if (fd < 0)
        {
            fprintf(stderr, "cat: %s: %s\n", fn, ax_strerror(errno));
            st = 1;
            continue;
        }
        cat_fd(fd);
        close(fd);
    }
    sys_exit(st);
    return st;
}