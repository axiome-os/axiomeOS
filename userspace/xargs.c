#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: xargs [OPTION]... [COMMAND [INITIAL-ARGUMENT]...]");
    puts("Build and execute command lines from standard input items.");
    puts("Items are separated by blanks (or NULs with -0) unless -I/-i is used.");
    puts("");
    puts("  -0, --null            items are terminated by NUL");
    puts("  -I, --replace[=STR]   replace STR in initial arguments with items");
    puts("                          from standard input (STR defaults to _)");
    puts("  -n, --max-args=MAX    use at most MAX arguments per command line");
    puts("  -t, --verbose         print the command line before executing it");
    puts("      --help            display this help and exit");
    puts("      --version         output version information and exit");
}

static char *read_all(int fd, size_t *len_out)
{
    size_t cap = 8192, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf)
        return 0;
    for (;;)
    {
        if (len + 2048 > cap)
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

static int run_once(char *const *argv, int verbose)
{
    if (verbose)
    {
        for (int i = 0; argv[i]; i++)
            fprintf(stderr, "%s%s", i ? " " : "", argv[i]);
        fputc('\n', stderr);
    }
    char *envp[1];
    envp[0] = 0;
    /* Pass the real environment: spawnve with environ as envp. */
    long pid = sys_spawnve(argv[0], argv, environ);
    (void)envp;
    if (pid < 0)
    {
        fprintf(stderr, "xargs: %s: %s\n", argv[0],
                errno == ENOENT ? "No such file or directory" : ax_strerror(errno));
        return 127;
    }
    int st = 0;
    sys_waitpid((int)pid, &st);
    if (st == 0)
        return 0;
    if (st >= 128)
        return 120;   /* signallled: GNU xargs exits 125/124ish; use 123 family */
    return st;
}

int main(int argc, char **argv)
{
    int nulls = 0;
    int verbose = 0;
    int max_args = 0;
    const char *replace = 0;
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
        if (!end_opts && a[0] == '-' && a[1] == '-')
        {
            if (strcmp(a, "--help") == 0) { usage(); sys_exit(0); }
            if (strcmp(a, "--version") == 0)
            {
                puts("xargs (axiomeOS) 1.0");
                sys_exit(0);
            }
            if (strcmp(a, "--null") == 0) { nulls = 1; continue; }
            if (strcmp(a, "--verbose") == 0) { verbose = 1; continue; }
            if (strncmp(a, "--max-args=", 11) == 0)
            {
                max_args = atoi(a + 11);
                continue;
            }
            if (strncmp(a, "--replace=", 10) == 0)
            {
                replace = a + 10;
                continue;
            }
            if (strcmp(a, "--replace") == 0)
            {
                replace = "_";
                continue;
            }
            fprintf(stderr, "xargs: unrecognized option '%s'\n", a);
            fprintf(stderr, "Try 'xargs --help' for more information.\n");
            sys_exit(1);
        }
        if (!end_opts && a[0] == '-' && a[1] != 0)
        {
            int stop = 0;
            int bad = 0;
            for (int k = 1; a[k] && !stop && !bad; k++)
            {
                switch (a[k])
                {
                case '0': nulls = 1; break;
                case 't': verbose = 1; break;
                case 'r': break;   /* --no-run-if-empty: accepted, no items -> still runs once per GNU default? GNU default runs once; -r not tracked */
                case 'n':
                    if (a[k + 1]) { max_args = atoi(a + k + 1); stop = 1; }
                    else if (i + 1 < argc) max_args = atoi(argv[++i]);
                    else bad = 1;
                    stop = 1;
                    break;
                case 'I':
                    if (a[k + 1]) { replace = a + k + 1; stop = 1; }
                    else replace = "_";
                    break;
                case 'i':
                    replace = a[k + 1] ? a + k + 1 : "_";
                    stop = 1;
                    break;
                default:
                    bad = 1;
                    fprintf(stderr, "xargs: invalid option -- '%c'\n", a[k]);
                    break;
                }
            }
            if (!bad)
                continue;
            fprintf(stderr, "Try 'xargs --help' for more information.\n");
            sys_exit(1);
        }
        break;
    }

    const char *cmd_default[] = {"echo", 0};
    char **cmd_argv;
    int cmd_argc;
    char *cmd_store[64];
    if (i >= argc)
    {
        cmd_argv = (char **)cmd_default;
        cmd_argc = 1;
    }
    else
    {
        cmd_argc = argc - i;
        if (cmd_argc > 63)
            cmd_argc = 63;
        for (int k = 0; k < cmd_argc; k++)
            cmd_store[k] = argv[i + k];
        cmd_store[cmd_argc] = 0;
        cmd_argv = cmd_store;
    }
    (void)cmd_argc;

    size_t len = 0;
    char *input = read_all(0, &len);
    if (!input)
    {
        fprintf(stderr, "xargs: read error\n");
        sys_exit(124);
    }

    int status = 0;
    if (replace && replace[0])
    {
        /* One input line per invocation; substitute in every initial arg. */
        size_t pos = 0;
        int ran = 0;
        size_t rlen = strlen(replace);
        while (pos < len)
        {
            size_t start = pos;
            while (pos < len && input[pos] != '\n')
                pos++;
            size_t llen = pos - start;
            while (llen > 0 && (input[start + llen - 1] == ' ' ||
                                input[start + llen - 1] == '\t'))
                llen--;
            /* leading blanks are skipped by default in -I mode */
            while (llen > 0 && (input[start] == ' ' || input[start] == '\t'))
            {
                start++;
                llen--;
            }
            if (pos < len)
                pos++;
            if (llen == 0 && pos > len)
                break;
            char item[512];
            size_t cl = llen < sizeof(item) - 1 ? llen : sizeof(item) - 1;
            memcpy(item, input + start, cl);
            item[cl] = 0;
            char *call_argv[64];
            int na = 0;
            static char subst_store[64][512];
            for (int k = 0; cmd_argv[k] && na < 63; k++)
            {
                const char *src = cmd_argv[k];
                char *dst = subst_store[na];
                size_t o = 0;
                int replaced_any = 0;
                for (size_t si = 0; src[si]; si++)
                {
                    if (strncmp(src + si, replace, rlen) == 0)
                    {
                        for (size_t t = 0; item[t] && o < 510; t++)
                            dst[o++] = item[t];
                        si += rlen - 1;
                        replaced_any = 1;
                    }
                    else if (o < 510)
                        dst[o++] = src[si];
                }
                dst[o] = 0;
                (void)replaced_any;
                call_argv[na++] = dst;
            }
            call_argv[na] = 0;
            int r = run_once(call_argv, verbose);
            ran = 1;
            if (r != 0)
                status = 123;
            if (pos >= len)
                break;
        }
        if (!ran)
        {
            /* GNU runs the command once even with empty input (without -r) */
            int r = run_once(cmd_argv, verbose);
            if (r != 0)
                status = 123;
        }
        free(input);
        sys_exit(status);
    }

    /* Tokenize input by blanks (or NULs). */
    char **items = (char **)malloc(sizeof(char *) * 1024);
    int nitems = 0, icap = 1024;
    if (!items)
    {
        free(input);
        sys_exit(124);
    }
    size_t pos = 0;
    while (pos < len)
    {
        while (pos < len && (nulls ? input[pos] == 0
                                   : (input[pos] == ' ' || input[pos] == '\t' ||
                                      input[pos] == '\n')))
            pos++;
        if (pos >= len)
            break;
        size_t start = pos;
        while (pos < len && (nulls ? input[pos] != 0
                                   : !(input[pos] == ' ' || input[pos] == '\t' ||
                                       input[pos] == '\n')))
            pos++;
        size_t ilen = pos - start;
        char *item = (char *)malloc(ilen + 1);
        if (!item)
            break;
        memcpy(item, input + start, ilen);
        item[ilen] = 0;
        if (nitems >= icap)
        {
            icap *= 2;
            char **ni = (char **)realloc(items, sizeof(char *) * (size_t)icap);
            if (!ni)
            {
                free(item);
                break;
            }
            items = ni;
        }
        items[nitems++] = item;
        if (pos < len)
            pos++;
    }
    free(input);

    if (!max_args || max_args > 32)
        max_args = 32;
    int base_argc = 0;
    while (cmd_argv[base_argc])
        base_argc++;
    /* Items may also arrive as a single batch when no -n limit matters;
       batch by max_args items per invocation. */
    int idx = 0;
    int ran = 0;
    for (;;)
    {
        char *call_argv[96];
        int na = 0;
        for (int k = 0; cmd_argv[k] && na < 90; k++)
            call_argv[na++] = cmd_argv[k];
        int room = max_args;
        int took = 0;
        while (idx < nitems && room > 0 && na < 95)
        {
            call_argv[na++] = items[idx++];
            room--;
            took++;
        }
        call_argv[na] = 0;
        if (took == 0 && ran)
            break;
        if (took == 0 && nitems == 0 && !ran)
        {
            /* empty input: still run once (GNU default) */
        }
        int r = run_once(call_argv, verbose);
        ran = 1;
        if (r == 127)
            status = 127;
        else if (r != 0)
            status = 123;
        if (idx >= nitems)
            break;
        if (took == 0)
            break;
    }
    for (int k = 0; k < nitems; k++)
        free(items[k]);
    free(items);
    sys_exit(status);
}
