#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: umount [OPTION]... DIR|DEVICE");
    puts("Unmount filesystems mounted at DIR.");
    puts("");
    puts("  -l, --lazy  detach later (accepted; same as normal unmount here)");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

/* Kernel canonicalises friendly aliases (/tmp -> /Temporary etc.) for
   lookups but stores/reports mountpoints canonically; rewrite here so
   `umount /tmp` finds the mount made as /Temporary (see mount.c). */
static void canonical_dir(const char *in, char *out, size_t cap)
{
    static const struct { const char *alias; const char *canon; } map[] = {
        {"/tmp", "/Temporary"},
        {"/bin", "/Binaries"},
        {"/sbin", "/Binaries"},
        {"/home", "/Users"},
        {"/dev", "/Devices"},
        {"/etc", "/System/Configuration"},
        {"/var", "/System/Variable"},
        {"/proc", "/System/Process"},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
    {
        size_t al = strlen(map[i].alias);
        if (strncmp(in, map[i].alias, al) == 0 &&
            (in[al] == 0 || in[al] == '/'))
        {
            size_t o = 0;
            const char *c = map[i].canon;
            while (c[o] && o < cap - 1)
            {
                out[o] = c[o];
                o++;
            }
            size_t k = 0;
            while (in[al + k] && o < cap - 1)
                out[o++] = in[al + k++];
            out[o] = 0;
            return;
        }
    }
    size_t o = 0;
    while (in[o] && o < cap - 1)
    {
        out[o] = in[o];
        o++;
    }
    out[o] = 0;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"lazy", no_argument, 0, 'l'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int c;
    while ((c = getopt_long(argc, argv, "l", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'l': break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("umount (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'umount --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind >= argc)
    {
        fprintf(stderr, "umount: missing operand\n");
        fprintf(stderr, "Try 'umount --help' for more information.\n");
        sys_exit(1);
    }
    int status = 0;
    for (int i = optind; i < argc; i++)
    {
        char canon[512];
        canonical_dir(argv[i], canon, sizeof(canon));
        if (umount(canon) < 0)
        {
            fprintf(stderr, "umount: %s: %s\n", argv[i], ax_strerror(errno));
            status = 1;
        }
    }
    sys_exit(status);
}
