#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: ln [OPTION]... [-T] TARGET LINK_NAME");
    puts("   or:  ln [OPTION]... TARGET");
    puts("   or:  ln [OPTION]... TARGET... DIRECTORY");
    puts("Create a hard or symbolic link to each TARGET in LINK_NAME or DIRECTORY.");
    puts("");
    puts("  -f, --force        remove existing destination files");
    puts("  -s, --symbolic     make symbolic links instead of hard links");
    puts("  -T, --no-target-directory  treat LINK_NAME as a normal file");
    puts("      --help         display this help and exit");
    puts("      --version      output version information and exit");
}

static const char *base_of(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/')
            b = p + 1;
    return b;
}

static int make_link(const char *target, const char *linkname, int symbolic, int force)
{
    int r = symbolic ? symlink(target, linkname) : link(target, linkname);
    if (r == 0)
        return 0;
    if (force && errno == EEXIST)
    {
        struct stat st;
        if (lstat(linkname, &st) == 0 && !S_ISDIR(st.st_mode))
        {
            if (unlink(linkname) == 0 ||
                (S_ISDIR(st.st_mode) && rmdir(linkname) == 0))
                return symbolic ? symlink(target, linkname) : link(target, linkname);
        }
    }
    fprintf(stderr, "ln: failed to create %s link '%s' -> '%s': %s\n",
            symbolic ? "symbolic" : "hard", linkname, target,
            ax_strerror(errno));
    return 1;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"force", no_argument, 0, 'f'},
        {"symbolic", no_argument, 0, 's'},
        {"no-target-directory", no_argument, 0, 'T'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int force = 0, symbolic = 0, no_target_dir = 0;
    int c;
    while ((c = getopt_long(argc, argv, "fsT", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'f': force = 1; break;
        case 's': symbolic = 1; break;
        case 'T': no_target_dir = 1; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("ln (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'ln --help' for more information.\n");
            sys_exit(1);
        }
    }
    int nops = argc - optind;
    if (nops < 1)
    {
        fprintf(stderr, "ln: missing operand\n");
        fprintf(stderr, "Try 'ln --help' for more information.\n");
        sys_exit(1);
    }
    int status = 0;
    if (nops == 1)
    {
        const char *target = argv[optind];
        char dest[512];
        const char *b = base_of(target);
        size_t o = 0;
        while (b[o] && o < sizeof(dest) - 1)
        {
            dest[o] = b[o];
            o++;
        }
        dest[o] = 0;
        if (make_link(target, dest, symbolic, force) != 0)
            status = 1;
        sys_exit(status);
    }
    const char *last = argv[argc - 1];
    struct stat lst;
    int last_is_dir = 0;
    if (!no_target_dir && stat(last, &lst) == 0 && S_ISDIR(lst.st_mode))
        last_is_dir = 1;
    if (last_is_dir)
    {
        for (int i = optind; i < argc - 1; i++)
        {
            const char *target = argv[i];
            char dest[512];
            size_t o = 0;
            const char *s = last;
            while (*s && o < sizeof(dest) - 2)
                dest[o++] = *s++;
            if (o == 0 || dest[o - 1] != '/')
                dest[o++] = '/';
            const char *b = base_of(target);
            size_t k = 0;
            while (b[k] && o < sizeof(dest) - 1)
                dest[o++] = b[k++];
            dest[o] = 0;
            /* symlink targets keep their original spelling (relative) */
            const char *effective_target = target;
            if (make_link(effective_target, dest, symbolic, force) != 0)
                status = 1;
        }
    }
    else
    {
        if (nops > 2)
        {
            fprintf(stderr, "ln: target '%s' is not a directory\n", last);
            sys_exit(1);
        }
        if (make_link(argv[optind], argv[optind + 1], symbolic, force) != 0)
            status = 1;
    }
    sys_exit(status);
}
