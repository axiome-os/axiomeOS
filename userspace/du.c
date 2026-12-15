#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: du [OPTION]... [FILE]...");
    puts("Summarize disk usage of each FILE, recursively for directories.");
    puts("Sizes are in 1024-byte blocks (disk usage), apportioned by st_size.");
    puts("");
    puts("  -a, --all             output counts for all files, not just directories");
    puts("  -h, --human-readable  print sizes in human readable format");
    puts("  -s, --summarize       display only a total for each argument");
    puts("      --max-depth=N     print only entries up to N levels deep");
    puts("      --help            display this help and exit");
    puts("      --version         output version information and exit");
}

static int g_all;
static int g_human;
static int g_summarize;
static int g_max_depth;   /* -1 = unlimited */
static int g_err;

static void print_size(unsigned long long bytes)
{
    if (!g_human)
    {
        printf("%llu", (bytes + 1023) / 1024);
        return;
    }
    static const char *units[] = {"", "K", "M", "G", "T"};
    int u = 0;
    double v = (double)bytes;
    while (v >= 1024.0 && u < 4)
    {
        v /= 1024.0;
        u++;
    }
    if (u == 0)
        printf("%llu", bytes);
    else if (v >= 100.0)
        printf("%.0f%s", v, units[u]);
    else
        printf("%.1f%s", v, units[u]);
}

/* Returns total bytes under path (0 on empty). depth = depth of path
   relative to the command-line argument (arg itself is depth 0). */
static unsigned long long du_path(const char *path, int depth, int is_arg)
{
    struct stat st;
    if (lstat(path, &st) < 0)
    {
        fprintf(stderr, "du: cannot access '%s': %s\n", path, ax_strerror(errno));
        g_err = 1;
        return 0;
    }
    unsigned long long total = st.st_size;
    int is_dir = S_ISDIR(st.st_mode);
    if (is_dir)
    {
        /* heap buffer: a static/stack buffer would be clobbered by the
           recursive calls below while we iterate it */
        struct vfs_dirent *ents = (struct vfs_dirent *)malloc(sizeof(struct vfs_dirent) * 64);
        if (!ents)
        {
            fprintf(stderr, "du: cannot allocate directory buffer\n");
            g_err = 1;
            return total;
        }
        int n = readdir(path, ents, 64);
        if (n < 0)
        {
            fprintf(stderr, "du: cannot read directory '%s': %s\n", path, ax_strerror(errno));
            g_err = 1;
        }
        else
        {
            for (int i = 0; i < n; i++)
            {
                const char *nm = ents[i].name;
                if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0)
                    continue;
                char child[512];
                size_t o = 0;
                const char *s = path;
                while (*s && o < sizeof(child) - 2)
                    child[o++] = *s++;
                if (o == 0 || child[o - 1] != '/')
                    child[o++] = '/';
                size_t k = 0;
                while (nm[k] && o < sizeof(child) - 1)
                    child[o++] = nm[k++];
                child[o] = 0;
                unsigned long long sub = du_path(child, depth + 1, 0);
                total += sub;
            }
        }
        free(ents);
    }
    int show;
    if (g_summarize)
        show = is_arg;
    else if (g_max_depth >= 0)
        show = depth <= g_max_depth;
    else
        show = is_dir || g_all;
    if (show)
    {
        print_size(total);
        printf("\t%s\n", path);
    }
    return total;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"all", no_argument, 0, 'a'},
        {"human-readable", no_argument, 0, 'h'},
        {"summarize", no_argument, 0, 's'},
        {"max-depth", required_argument, 0, 1002},
        {"help", no_argument, 0, 'H'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    g_max_depth = -1;
    int c;
    while ((c = getopt_long(argc, argv, "ahs", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'a': g_all = 1; break;
        case 'h': g_human = 1; break;
        case 's': g_summarize = 1; break;
        case 1002: g_max_depth = atoi(optarg); break;
        case 'H': usage(); sys_exit(0);
        case 1000: puts("du (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'du --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind >= argc)
    {
        du_path(".", 0, 1);
    }
    else
    {
        for (int i = optind; i < argc; i++)
            du_path(argv[i], 0, 1);
    }
    sys_exit(g_err ? 1 : 0);
}
