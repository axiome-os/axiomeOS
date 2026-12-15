#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: readlink [OPTION]... FILE...");
    puts("Print value of a symbolic link or canonicalized file name.");
    puts("");
    puts("  -f, --canonicalize    follow every symlink component in the final");
    puts("                        element; all but the last must already exist");
    puts("  -n, --no-newline      do not output a trailing newline");
    puts("  -q, --quiet, -s       suppress most error messages");
    puts("      --help            display this help and exit");
    puts("      --version         output version information and exit");
}

static int g_no_newline;
static int g_quiet;

/* Canonicalize: resolve symlinks component-wise. Returns 0 on success
   (result in out), -1 otherwise. All components but the last must exist
   when !allow_missing_last; the last may be missing with -f semantics
   in GNU (prints canonical path) — this implementation requires it to
   exist for simplicity when it is itself a symlink target chain end. */
static int canonicalize(const char *path, char *out, size_t cap)
{
    char cur[512];
    size_t o = 0;
    const char *src = path;
    int absolute = (src[0] == '/');
    if (!absolute)
    {
        char cwd[256];
        if (getcwd(cwd, sizeof(cwd)) != 0)
            return -1;
        while (cwd[o] && o < sizeof(cur) - 1)
        {
            cur[o] = cwd[o];
            o++;
        }
        if (o == 0 || cur[o - 1] != '/')
            cur[o++] = '/';
        cur[o] = 0;
    }
    else
        cur[0] = 0;

    char work[512];
    size_t wl = 0;
    while (src[wl] && wl < sizeof(work) - 1)
    {
        work[wl] = src[wl];
        wl++;
    }
    work[wl] = 0;

    for (int iter = 0; iter < 40; iter++)
    {
        /* take the first component of work */
        char *p = work;
        while (*p == '/')
            p++;
        if (!*p)
            break;
        char comp[256];
        size_t cl = 0;
        while (*p && *p != '/' && cl < sizeof(comp) - 1)
            comp[cl++] = *p++;
        comp[cl] = 0;
        char *rest = p;   /* may start with '/' or be empty */
        if (strcmp(comp, ".") == 0)
        {
            /* drop */
        }
        else if (strcmp(comp, "..") == 0)
        {
            size_t l = strlen(cur);
            while (l > 1 && cur[l - 1] != '/')
                l--;
            if (l > 1)
                l--;   /* drop the slash too */
            cur[l] = 0;
            if (cur[0] == 0)
            {
                cur[0] = '/';
                cur[1] = 0;
            }
        }
        else
        {
            size_t l = strlen(cur);
            if (l == 0 || cur[l - 1] != '/')
            {
                if (l < sizeof(cur) - 1) cur[l++] = '/';
                cur[l] = 0;
            }
            size_t k = 0;
            while (comp[k] && l < sizeof(cur) - 1)
                cur[l++] = comp[k++];
            cur[l] = 0;
            struct stat st;
            if (lstat(cur, &st) == 0 && S_ISLNK(st.st_mode))
            {
                char target[512];
                long tn = readlink(cur, target, sizeof(target) - 1);
                if (tn < 0)
                    return -1;
                target[tn] = 0;
                /* pop the link component, prepend target to rest */
                size_t bl = strlen(cur);
                while (bl > 0 && cur[bl - 1] != '/')
                    bl--;
                if (bl > 0)
                    bl--;
                cur[bl] = 0;
                char newwork[1024];
                size_t no = 0;
                if (target[0] == '/')
                {
                    cur[0] = 0;
                    while (target[no] && no < sizeof(newwork) - 1)
                    {
                        newwork[no] = target[no];
                        no++;
                    }
                }
                else
                {
                    while (cur[no] && no < sizeof(newwork) - 1)
                    {
                        newwork[no] = cur[no];
                        no++;
                    }
                    if (no > 0 && newwork[no - 1] != '/')
                        newwork[no++] = '/';
                    size_t t = 0;
                    while (target[t] && no < sizeof(newwork) - 1)
                        newwork[no++] = target[t++];
                }
                while (*rest && no < sizeof(newwork) - 1)
                    newwork[no++] = *rest++;
                newwork[no] = 0;
                size_t o2 = 0;
                while (newwork[o2] && o2 < sizeof(work) - 1)
                {
                    work[o2] = newwork[o2];
                    o2++;
                }
                work[o2] = 0;
                continue;
            }
        }
        /* shift work to the rest */
        {
            char tail[512];
            size_t t = 0;
            while (*rest && t < sizeof(tail) - 1)
                tail[t++] = *rest++;
            tail[t] = 0;
            size_t o2 = 0;
            while (tail[o2] && o2 < sizeof(work) - 1)
            {
                work[o2] = tail[o2];
                o2++;
            }
            work[o2] = 0;
        }
    }
    if (cur[0] == 0)
    {
        cur[0] = '/';
        cur[1] = 0;
    }
    size_t l = strlen(cur);
    if (l > cap - 1)
        l = cap - 1;
    memcpy(out, cur, l);
    out[l] = 0;
    return 0;
}

static int process_one(const char *path, int canonical)
{
    char buf[512];
    if (canonical)
    {
        if (canonicalize(path, buf, sizeof(buf)) < 0)
        {
            if (!g_quiet)
                fprintf(stderr, "readlink: %s: %s\n", path, ax_strerror(errno));
            return 1;
        }
        fputs(buf, stdout);
    }
    else
    {
        long n = readlink(path, buf, sizeof(buf) - 1);
        if (n < 0)
        {
            if (!g_quiet)
                fprintf(stderr, "readlink: %s: %s\n", path, ax_strerror(errno));
            return 1;
        }
        buf[n < (long)sizeof(buf) - 1 ? n : (long)sizeof(buf) - 1] = 0;
        fwrite(buf, 1, (size_t)n, stdout);
    }
    if (!g_no_newline)
        putchar('\n');
    return 0;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"canonicalize", no_argument, 0, 'f'},
        {"no-newline", no_argument, 0, 'n'},
        {"quiet", no_argument, 0, 'q'},
        {"silent", no_argument, 0, 'q'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int canonical = 0;
    int c;
    while ((c = getopt_long(argc, argv, "fnqs", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'f': canonical = 1; break;
        case 'n': g_no_newline = 1; break;
        case 'q':
        case 's': g_quiet = 1; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("readlink (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'readlink --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind >= argc)
    {
        fprintf(stderr, "readlink: missing operand\n");
        fprintf(stderr, "Try 'readlink --help' for more information.\n");
        sys_exit(1);
    }
    int status = 0;
    for (int i = optind; i < argc; i++)
    {
        if (process_one(argv[i], canonical) != 0)
            status = 1;
    }
    sys_exit(status);
}
