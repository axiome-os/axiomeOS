#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "util.h"

/* Parse a GNU size: [+|-]NUM[SUFFIX]. Suffixes K/M/G/T are 1024-based,
   KB/MB/GB/TB are 1000-based, plain block counts are bytes. */
static int parse_size(const char *s, long long *out, int *relative)
{
    *relative = 0;
    if (*s == '+' || *s == '-') {
        *relative = (*s == '+') ? 1 : -1;
        s++;
    }
    if (!*s)
        return -1;
    char *end = 0;
    unsigned long long v = strtoull(s, &end, 10);
    if (end == s)
        return -1;
    unsigned long long mult = 1;
    if (*end) {
        int pow10 = 0, pow2 = 0;
        switch (*end) {
        case 'K': case 'k': pow2 = 1; break;
        case 'M': case 'm': pow2 = 2; break;
        case 'G': case 'g': pow2 = 3; break;
        case 'T': case 't': pow2 = 4; break;
        default: return -1;
        }
        end++;
        if (*end == 'B' || *end == 'b') {
            pow10 = pow2;
            pow2 = 0;
            end++;
        }
        if (*end)
            return -1;
        for (int i = 0; i < pow2; i++)
            mult *= 1024ULL;
        for (int i = 0; i < pow10; i++)
            mult *= 1000ULL;
    }
    *out = (long long)(v * mult);
    return 0;
}

static void usage(void)
{
    puts("Usage: truncate [OPTION]... FILE...");
    puts("Shrink or extend the size of each FILE to the specified size.");
    puts("");
    puts("  -c, --no-create    do not create files that do not exist");
    puts("  -r, --reference=RFILE  use RFILE's size");
    puts("  -s, --size=SIZE    set file size to SIZE (+- relative, suffixes");
    puts("                     K/M/G/T = 1024-based, KB/MB/... = 1000-based)");
    puts("      --help         display this help and exit");
}

int main(int argc, char **argv)
{
    static long long opt_size = 0;
    int relative = 0;
    int have_size = 0;
    int nocreate = 0;
    const char *reffile = 0;
    const char *files[256];
    int nfiles = 0;
    int end_opts = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!end_opts && strcmp(a, "--") == 0) {
            end_opts = 1;
            continue;
        }
        if (!end_opts && a[0] == '-' && a[1] == '-' && a[2]) {
            const char *opt = a + 2;
            if (strcmp(opt, "help") == 0) {
                usage();
                sys_exit(0);
            }
            if (strcmp(opt, "no-create") == 0) {
                nocreate = 1;
                continue;
            }
            if (strncmp(opt, "size=", 5) == 0) {
                if (parse_size(opt + 5, &opt_size, &relative) < 0) {
                    fprintf(stderr, "truncate: invalid size '%s'\n", opt + 5);
                    sys_exit(1);
                }
                have_size = 1;
                continue;
            }
            if (strncmp(opt, "reference=", 10) == 0) {
                reffile = opt + 10;
                continue;
            }
            if (strcmp(opt, "size") == 0 || strcmp(opt, "reference") == 0) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "truncate: option '--%s' requires an argument\n", opt);
                    sys_exit(1);
                }
                if (opt[0] == 's') {
                    if (parse_size(argv[++i], &opt_size, &relative) < 0) {
                        fprintf(stderr, "truncate: invalid size '%s'\n", argv[i]);
                        sys_exit(1);
                    }
                    have_size = 1;
                } else {
                    reffile = argv[++i];
                }
                continue;
            }
            fprintf(stderr, "truncate: unrecognized option '%s'\n", a);
            sys_exit(1);
        }
        if (!end_opts && a[0] == '-' && a[1]) {
            int stop = 0;
            for (const char *p = a + 1; *p && !stop; p++) {
                switch (*p) {
                case 'c':
                    nocreate = 1;
                    break;
                case 's':
                case 'r': {
                    const char *val;
                    if (p[1]) {
                        val = p + 1;
                        stop = 1;
                    } else if (i + 1 < argc) {
                        val = argv[++i];
                    } else {
                        fprintf(stderr, "truncate: option requires an argument -- '%c'\n", *p);
                        sys_exit(1);
                    }
                    if (*p == 's') {
                        if (parse_size(val, &opt_size, &relative) < 0) {
                            fprintf(stderr, "truncate: invalid size '%s'\n", val);
                            sys_exit(1);
                        }
                        have_size = 1;
                    } else {
                        reffile = val;
                    }
                    stop = 1;
                    break;
                }
                default:
                    fprintf(stderr, "truncate: invalid option -- '%c'\n", *p);
                    fprintf(stderr, "Try 'truncate --help' for more information.\n");
                    sys_exit(1);
                }
            }
            continue;
        }
        if (nfiles < (int)(sizeof(files) / sizeof(files[0])))
            files[nfiles++] = a;
    }

    if (nfiles == 0) {
        fprintf(stderr, "truncate: missing file operand\n");
        fprintf(stderr, "Try 'truncate --help' for more information.\n");
        sys_exit(1);
    }

    long long ref_size = -1;
    if (reffile) {
        struct stat rs;
        if (stat(reffile, &rs) != 0) {
            fprintf(stderr, "truncate: cannot stat '%s': %s\n",
                    reffile, ax_strerror(errno));
            sys_exit(1);
        }
        ref_size = (long long)rs.st_size;
        relative = 0;
        have_size = 1;
    }
    if (!have_size) {
        fprintf(stderr, "truncate: you must specify a size\n");
        fprintf(stderr, "Try 'truncate --help' for more information.\n");
        sys_exit(1);
    }

    int st = 0;
    for (int i = 0; i < nfiles; i++) {
        const char *fn = files[i];
        struct stat sb;
        long long target;
        if (stat(fn, &sb) != 0) {
            if (errno != ENOENT) {
                fprintf(stderr, "truncate: cannot open '%s': %s\n",
                        fn, ax_strerror(errno));
                st = 1;
                continue;
            }
            if (nocreate)
                continue;
            int fd = open(fn, O_CREAT | O_WRONLY);
            if (fd < 0) {
                fprintf(stderr, "truncate: cannot create '%s': %s\n",
                        fn, ax_strerror(errno));
                st = 1;
                continue;
            }
            close(fd);
            if (stat(fn, &sb) != 0) {
                st = 1;
                continue;
            }
        }
        if (ref_size >= 0)
            target = ref_size;
        else if (relative > 0)
            target = (long long)sb.st_size + opt_size;
        else if (relative < 0)
            target = (long long)sb.st_size - opt_size;
        else
            target = opt_size;
        if (target < 0)
            target = 0;
        if (truncate(fn, (unsigned long long)target) != 0) {
            fprintf(stderr, "truncate: cannot truncate '%s': %s\n",
                    fn, ax_strerror(errno));
            st = 1;
        }
    }
    sys_exit(st);
    return st;
}
