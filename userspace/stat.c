#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "time.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: stat [OPTION]... FILE...");
    puts("Display file or file system status.");
    puts("");
    puts("  -c, --printf=FORMAT  use the specified FORMAT instead of the default");
    puts("  -L, --dereference    follow links (default: describe the link itself)");
    puts("  -f, --file-system    display file system status instead of file status");
    puts("      --help           display this help and exit");
    puts("      --version        output version information and exit");
    puts("");
    puts("FORMAT controls the output: %n name, %s size, %F file type, %a access");
    puts("(octal), %A access as text, %h link count, %i inode, %d device, %u/%U");
    puts("uid, %g/%G gid, %x access time, %y modify time, %z change time,");
    puts("%% a literal %.  \\n and \\t are escapes. In -f mode: %b/%S block size,");
    puts("%B block size, %T/%t file system type, %s total blocks, %f free blocks,");
    puts("%a free blocks for unprivileged users, %i total inodes, %d free inodes.");
}

static void user_name(unsigned int id, char *buf, size_t cap)
{
    buf[0] = 0;
    if (sys_getpwuid(id, buf, cap) == 0 && buf[0])
        return;
    snprintf(buf, cap, "%u", id);
}

static void fmt_time(char *buf, size_t cap, long long t)
{
    time_t tt = (time_t)t;
    struct tm *tm = localtime(&tt);
    if (!tm)
    {
        snprintf(buf, cap, "%lld", t);
        return;
    }
    snprintf(buf, cap, "%04d-%02d-%02d %02d:%02d:%02d",
             tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
             tm->tm_hour, tm->tm_min, tm->tm_sec);
}

static const char *type_name(unsigned int mode)
{
    if (S_ISDIR(mode)) return "directory";
    if (S_ISLNK(mode)) return "symbolic link";
    if (S_ISFIFO(mode)) return "fifo";
    return "regular file";
}

static int print_format_file(const char *fmt, const char *name, const struct stat *st)
{
    for (const char *p = fmt; *p; p++)
    {
        if (*p == '\\' && p[1])
        {
            p++;
            switch (*p)
            {
            case 'n': putchar('\n'); break;
            case 't': putchar('\t'); break;
            case '\\': putchar('\\'); break;
            default: putchar('\\'); putchar(*p); break;
            }
            continue;
        }
        if (*p != '%')
        {
            putchar(*p);
            continue;
        }
        p++;
        if (!*p)
        {
            putchar('%');
            break;
        }
        char buf[128];
        switch (*p)
        {
        case '%': putchar('%'); break;
        case 'n': fputs(name, stdout); break;
        case 's': printf("%llu", st->st_size); break;
        case 'F': fputs(type_name(st->st_mode), stdout); break;
        case 'a': printf("%o", st->st_mode & 07777); break;
        case 'A': {
            char mb[11];
            ax_mode_str(st->st_mode, mb);
            fputs(mb, stdout);
            break;
        }
        case 'h': printf("%u", st->st_nlink); break;
        case 'i': printf("%llu", st->st_ino); break;
        case 'd': printf("%llu", st->st_dev); break;
        case 'u': printf("%u", st->st_uid); break;
        case 'g': printf("%u", st->st_gid); break;
        case 'U': user_name(st->st_uid, buf, sizeof(buf)); fputs(buf, stdout); break;
        case 'G': user_name(st->st_gid, buf, sizeof(buf)); fputs(buf, stdout); break;
        case 'x': fmt_time(buf, sizeof(buf), st->st_atime); fputs(buf, stdout); break;
        case 'y': fmt_time(buf, sizeof(buf), st->st_mtime); fputs(buf, stdout); break;
        case 'z': fmt_time(buf, sizeof(buf), st->st_ctime); fputs(buf, stdout); break;
        case 'b': {
            unsigned long long blocks = (st->st_size + 511) / 512;
            printf("%llu", blocks);
            break;
        }
        case 'B': fputs("512", stdout); break;
        case 'o': printf("%llu", st->st_size); break;
        default:
            fprintf(stderr, "stat: invalid format character '%c'\n", *p);
            return 1;
        }
    }
    putchar('\n');
    return 0;
}

static void print_default(const char *name, const struct stat *st)
{
    char mb[11];
    char ubuf[64], gbuf[64];
    char tbuf[64];
    ax_mode_str(st->st_mode, mb);
    user_name(st->st_uid, ubuf, sizeof(ubuf));
    user_name(st->st_gid, gbuf, sizeof(gbuf));
    unsigned long long blocks = (st->st_size + 511) / 512;
    char linkbuf[300];
    linkbuf[0] = 0;
    if (S_ISLNK(st->st_mode))
    {
        long r = readlink(name, linkbuf, sizeof(linkbuf) - 1);
        if (r > 0)
        {
            linkbuf[r < (long)sizeof(linkbuf) - 1 ? r : (long)sizeof(linkbuf) - 1] = 0;
            printf("  File: %s -> %s\n", name, linkbuf);
        }
        else
            printf("  File: %s\n", name);
    }
    else
        printf("  File: %s\n", name);
    printf("  Size: %llu\tBlocks: %llu\tIO Block: 4096 %s\n",
           st->st_size, blocks, type_name(st->st_mode));
    printf("Device: %llx\tInode: %llu\tLinks: %u\n",
           st->st_dev, st->st_ino, st->st_nlink);
    printf("Access: (%04o/%s)  Uid: (%5u/%10s)   Gid: (%5u/%10s)\n",
           st->st_mode & 07777, mb, st->st_uid, ubuf, st->st_gid, gbuf);
    fmt_time(tbuf, sizeof(tbuf), st->st_atime);
    printf("Access: %s\n", tbuf);
    fmt_time(tbuf, sizeof(tbuf), st->st_mtime);
    printf("Modify: %s\n", tbuf);
    fmt_time(tbuf, sizeof(tbuf), st->st_ctime);
    printf("Change: %s\n", tbuf);
}

static int print_format_fs(const char *fmt, const char *name, const struct statfs *fs)
{
    for (const char *p = fmt; *p; p++)
    {
        if (*p == '\\' && p[1])
        {
            p++;
            switch (*p)
            {
            case 'n': putchar('\n'); break;
            case 't': putchar('\t'); break;
            case '\\': putchar('\\'); break;
            default: putchar('\\'); putchar(*p); break;
            }
            continue;
        }
        if (*p != '%')
        {
            putchar(*p);
            continue;
        }
        p++;
        if (!*p)
        {
            putchar('%');
            break;
        }
        switch (*p)
        {
        case '%': putchar('%'); break;
        case 'n': fputs(name, stdout); break;
        case 's': printf("%llu", fs->f_blocks); break;
        case 'f': printf("%llu", fs->f_bfree); break;
        case 'a': printf("%llu", fs->f_bavail); break;
        case 'b': printf("%llu", fs->f_bsize); break;
        case 'B': printf("%llu", fs->f_bsize); break;
        case 'S': printf("%llu", fs->f_bsize); break;
        case 'i': printf("%llu", fs->f_files); break;
        case 'd': printf("%llu", fs->f_ffree); break;
        case 'T': fputs(fs->f_fstypename, stdout); break;
        case 't': printf("%x", fs->f_fsid); break;
        default:
            fprintf(stderr, "stat: invalid format character '%c'\n", *p);
            return 1;
        }
    }
    putchar('\n');
    return 0;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"printf", required_argument, 0, 'c'},
        {"dereference", no_argument, 0, 'L'},
        {"file-system", no_argument, 0, 'f'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    const char *format = 0;
    int deref = 0, fs_mode = 0;
    int c;
    while ((c = getopt_long(argc, argv, "c:Lf", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'c': format = optarg; break;
        case 'L': deref = 1; break;
        case 'f': fs_mode = 1; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("stat (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'stat --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind >= argc)
    {
        fprintf(stderr, "stat: missing operand\n");
        fprintf(stderr, "Try 'stat --help' for more information.\n");
        sys_exit(1);
    }
    int status = 0;
    for (int i = optind; i < argc; i++)
    {
        const char *name = argv[i];
        if (fs_mode)
        {
            struct statfs fs;
            if (statfs(name, &fs) < 0)
            {
                fprintf(stderr, "stat: cannot stat '%s': %s\n", name, ax_strerror(errno));
                status = 1;
                continue;
            }
            if (format)
            {
                if (print_format_fs(format, name, &fs) != 0)
                    status = 1;
            }
            else
            {
                printf("  File: %s\n", name);
                printf("    ID: %x Namelen: 255 Type: %s\n", fs.f_fsid, fs.f_fstypename);
                printf("Block size: %llu Fundamental block size: %llu\nBlocks: Total: %llu Free: %llu Available: %llu\nInodes: Total: %llu Free: %llu\n",
                       fs.f_bsize, fs.f_bsize, fs.f_blocks, fs.f_bfree, fs.f_bavail,
                       fs.f_files, fs.f_ffree);
            }
            continue;
        }
        struct stat st;
        int r = deref ? stat(name, &st) : lstat(name, &st);
        if (r < 0)
        {
            fprintf(stderr, "stat: cannot stat '%s': %s\n", name, ax_strerror(errno));
            status = 1;
            continue;
        }
        if (format)
        {
            if (print_format_file(format, name, &st) != 0)
                status = 1;
        }
        else
            print_default(name, &st);
    }
    sys_exit(status);
}
