#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: df [OPTION]... [FILE]...");
    puts("Report file system disk space usage. With no FILE, report all");
    puts("mounted file systems (here: the root file system at '/').");
    puts("");
    puts("  -h, --human-readable  print sizes in human readable format (1K 234M 2G)");
    puts("  -T, --print-type      print file system type");
    puts("      --help            display this help and exit");
    puts("      --version         output version information and exit");
}

static void print_human(unsigned long long bytes)
{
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

static int g_human;
static int g_print_type;

static int df_one(const char *path)
{
    struct statfs fs;
    if (statfs(path, &fs) < 0)
    {
        fprintf(stderr, "df: %s: %s\n", path, ax_strerror(errno));
        return 1;
    }
    unsigned long long bsize = fs.f_bsize ? fs.f_bsize : 512;
    unsigned long long total = fs.f_blocks * bsize;
    unsigned long long freeb = fs.f_bfree * bsize;
    unsigned long long used = total >= freeb ? total - freeb : 0;
    unsigned long long avail = fs.f_bavail * bsize;
    long pct = 0;
    if (used + avail > 0)
        pct = (long)((100.0 * (double)used) / (double)(used + avail) + 0.5);
    if (g_human)
    {
        printf("%-16s", fs.f_fstypename);
        if (g_print_type)
            printf(" %-8s", fs.f_fstypename);
        printf(" ");
        print_human(total);
        printf(" ");
        print_human(used);
        printf(" ");
        print_human(avail);
        printf(" %ld%% %s\n", pct, path);
    }
    else
    {
        printf("%-16s", fs.f_fstypename);
        if (g_print_type)
            printf(" %-8s", fs.f_fstypename);
        printf(" %8llu %8llu %8llu %3ld%% %s\n",
               total / 1024, used / 1024, avail / 1024, pct, path);
    }
    return 0;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"human-readable", no_argument, 0, 'h'},
        {"print-type", no_argument, 0, 'T'},
        {"help", no_argument, 0, 'H'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int c;
    while ((c = getopt_long(argc, argv, "hT", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'h': g_human = 1; break;
        case 'T': g_print_type = 1; break;
        case 'H': usage(); sys_exit(0);
        case 1000: puts("df (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'df --help' for more information.\n");
            sys_exit(1);
        }
    }
    printf("Filesystem");
    if (g_print_type)
        printf(" Type");
    if (g_human)
        printf("     Size  Used Avail Use%% Mounted on\n");
    else
        printf("     1K-blocks  Used Available Use%% Mounted on\n");
    int status = 0;
    if (optind >= argc)
    {
        /* List mounted filesystems (deduplicated by mountpoint, last wins
           like the kernel's mount_find). */
        struct mount_info mounts[16];
        int n = sys_mountlist(mounts, 16);
        if (n <= 0)
        {
            status = df_one("/");
        }
        else
        {
            for (int i = 0; i < n; i++)
            {
                int shadowed = 0;
                for (int j = i + 1; j < n; j++)
                    if (strcmp(mounts[j].mountpoint, mounts[i].mountpoint) == 0)
                        shadowed = 1;
                if (!shadowed)
                {
                    if (df_one(mounts[i].mountpoint) != 0)
                        status = 1;
                }
            }
        }
    }
    else
    {
        for (int i = optind; i < argc; i++)
        {
            if (df_one(argv[i]) != 0)
                status = 1;
        }
    }
    sys_exit(status);
}
