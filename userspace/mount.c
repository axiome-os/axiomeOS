#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: mount [-t TYPE] [-o OPTIONS] [DEVICE] DIRECTORY");
    puts("       mount [OPTION]...  (list mounted filesystems)");
    puts("Mount a file system. TYPE is one of ramfs, fat32 (vfat), axiomefs,");
    puts("axfs2. With one argument (DIRECTORY), a fresh empty ramfs is mounted");
    puts("there. DEVICE may be '0,0,1' (bus,drive,partition) or /dev/sdaN.");
    puts("");
    puts("  -t, --types TYPE  file system types to mount");
    puts("  -o, --options OPTS  mount options (accepted, currently ignored)");
    puts("      --help        display this help and exit");
    puts("      --version     output version information and exit");
}

static const char *fs_name(int t)
{
    switch (t)
    {
    case 0: return "ramfs";
    case 1: return "fat32";
    case 2: return "axiomefs";
    case 3: return "proc";
    case 4: return "devfs";
    case 5: return "axfs2";
    default: return "unknown";
    }
}

static int parse_dev(const char *dev, int *code)
{
    /* "bus,drive,part" */
    const char *comma = strchr(dev, ',');
    if (comma)
    {
        char *e1 = 0, *e2 = 0, *e3 = 0;
        long bus = strtol(dev, &e1, 10);
        long drive = -1, part = -1;
        if (e1 && *e1 == ',')
            drive = strtol(e1 + 1, &e2, 10);
        if (e2 && *e2 == ',')
            part = strtol(e2 + 1, &e3, 10);
        if (e1 != dev && e2 && e3 && *e3 == 0 && drive >= 0 && part >= 0)
        {
            *code = ((bus & 0xff) << 16) | ((drive & 0xff) << 8) | (part & 0xff);
            return 0;
        }
        return -1;
    }
    /* /dev/sda1, sda1, sdb2 ... */
    const char *d = dev;
    const char *slash = strrchr(dev, '/');
    if (slash)
        d = slash + 1;
    /* strip a leading "sd" if present */
    if (d[0] == 's' && d[1] == 'd')
        d += 2;
    if (*d >= 'a' && *d <= 'z' && (d[1] >= '0' && d[1] <= '9'))
    {
        int drive = *d - 'a';
        int part = atoi(d + 1);
        *code = ((0 & 0xff) << 16) | ((drive & 0xff) << 8) | (part & 0xff);
        return 0;
    }
    /* a bare partition number */
    if (*d >= '0' && *d <= '9')
    {
        int part = atoi(d);
        *code = ((0 & 0xff) << 16) | ((0 & 0xff) << 8) | (part & 0xff);
        return 0;
    }
    return -1;
}

/* The kernel canonicalises friendly aliases (/tmp -> /Temporary etc.) for
   lookups but stores mountpoints verbatim, so rewrite the common aliases
   here or mounts at /tmp would never be found. */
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
        {"types", required_argument, 0, 't'},
        {"options", required_argument, 0, 'o'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    const char *type = 0;
    int c;
    while ((c = getopt_long(argc, argv, "t:o:", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 't': type = optarg; break;
        case 'o': break;   /* options accepted and ignored */
        case 'h': usage(); sys_exit(0);
        case 1000: puts("mount (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'mount --help' for more information.\n");
            sys_exit(1);
        }
    }
    int nops = argc - optind;
    if (nops == 0)
    {
        struct mount_info mounts[16];
        int n = sys_mountlist(mounts, 16);
        if (n <= 0)
        {
            puts("/ on axfs2 type axfs2 (ro)");
            sys_exit(0);
        }
        for (int i = 0; i < n; i++)
        {
            int shadowed = 0;
            for (int j = i + 1; j < n; j++)
                if (strcmp(mounts[j].mountpoint, mounts[i].mountpoint) == 0)
                    shadowed = 1;
            if (!shadowed)
                printf("%s on %s type %s\n", mounts[i].mountpoint,
                       mounts[i].mountpoint, fs_name(mounts[i].fs_type));
        }
        sys_exit(0);
    }
    const char *device = 0;
    char dirbuf[512];
    const char *dir = 0;
    if (nops == 1)
        dir = argv[optind];
    else if (nops == 2)
    {
        device = argv[optind];
        dir = argv[optind + 1];
    }
    if (dir)
    {
        canonical_dir(dir, dirbuf, sizeof(dirbuf));
        dir = dirbuf;
    }
    else
    {
        fprintf(stderr, "mount: too many arguments\n");
        sys_exit(1);
    }
    int fstype;
    if (!type)
        type = device ? "fat32" : "ramfs";
    if (strcmp(type, "ramfs") == 0)
        fstype = 0;
    else if (strcmp(type, "fat32") == 0 || strcmp(type, "vfat") == 0)
        fstype = 1;
    else if (strcmp(type, "axiomefs") == 0)
        fstype = 2;
    else if (strcmp(type, "axfs2") == 0)
        fstype = 5;
    else
    {
        fprintf(stderr, "mount: unknown filesystem type '%s'\n", type);
        sys_exit(1);
    }
    int code = 0;
    if (device && fstype != 0)
    {
        if (parse_dev(device, &code) < 0)
        {
            fprintf(stderr, "mount: '%s': unknown device (use bus,drive,part or /dev/sdaN)\n",
                    device);
            sys_exit(1);
        }
    }
    if (mount(fstype, dir, code) < 0)
    {
        fprintf(stderr, "mount: %s: %s\n", dir, ax_strerror(errno));
        sys_exit(1);
    }
    sys_exit(0);
}
