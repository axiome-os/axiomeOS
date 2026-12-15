#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"

static void usage(void)
{
    puts("Usage: id [OPTION]... [USER]");
    puts("Print user and group information for the specified USER, or for");
    puts("the current user when USER is omitted.");
    puts("");
    puts("  -g, --group          print only the effective group id");
    puts("  -G, --groups         print all group ids (only the primary group");
    puts("                       is known to the kernel)");
    puts("  -n, --name           with -u/-g/-G, print names instead of numbers");
    puts("  -u, --user           print only the effective user id");
    puts("      --role           print the axiomeOS role (guest/user/admin/system)");
    puts("      --help           display this help and exit");
    puts("      --version        output version information and exit");
}

static void name_for_uid(unsigned int uid, char *buf, size_t cap)
{
    buf[0] = 0;
    if (sys_getpwuid(uid, buf, cap) != 0 || !buf[0])
    {
        /* fall back to the numeric form */
        const char *d = "0123456789";
        unsigned int v = uid;
        char tmp[12];
        int n = 0;
        if (v == 0) tmp[n++] = '0';
        while (v)
        {
            tmp[n++] = d[v % 10];
            v /= 10;
        }
        size_t o = 0;
        while (n > 0 && o + 1 < cap)
            buf[o++] = tmp[--n];
        buf[o] = 0;
    }
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"group", no_argument, 0, 'g'},
        {"groups", no_argument, 0, 'G'},
        {"name", no_argument, 0, 'n'},
        {"user", no_argument, 0, 'u'},
        {"role", no_argument, 0, 1002},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int mode = 0;   /* 0=full 1=uid 2=gid 3=groups 4=role */
    int names = 0;
    int c;
    while ((c = getopt_long(argc, argv, "gGnu", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'g': mode = 2; break;
        case 'G': mode = 3; break;
        case 'n': names = 1; break;
        case 'u': mode = 1; break;
        case 1002: mode = 4; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("id (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'id --help' for more information.\n");
            sys_exit(1);
        }
    }
    uid_t uid = getuid();
    gid_t gid = getgid();
    if (optind < argc)
    {
        const char *user = argv[optind];
        if (optind + 1 < argc)
        {
            fprintf(stderr, "id: extraneous operand '%s'\n", argv[optind + 1]);
            sys_exit(1);
        }
        if (sys_getpwnam(user, &uid, &gid) < 0)
        {
            fprintf(stderr, "id: '%s': no such user\n", user);
            sys_exit(1);
        }
    }
    char uname_buf[64], gname_buf[64];
    name_for_uid(uid, uname_buf, sizeof(uname_buf));
    name_for_uid(gid, gname_buf, sizeof(gname_buf));
    switch (mode)
    {
    case 1:
        if (names) puts(uname_buf);
        else printf("%u\n", (unsigned int)uid);
        break;
    case 2:
        if (names) puts(gname_buf);
        else printf("%u\n", (unsigned int)gid);
        break;
    case 3:
        if (names) puts(gname_buf);
        else printf("%u\n", (unsigned int)gid);
        break;
    case 4: {
        static const char *roles[] = {"guest", "user", "admin", "system"};
        int r = getrole();
        if (r < 0) r = 0;
        if (r > 3) r = 3;
        puts(roles[r]);
        break;
    }
    default:
        printf("uid=%u(%s) gid=%u(%s) groups=%u(%s)\n",
               (unsigned int)uid, uname_buf,
               (unsigned int)gid, gname_buf,
               (unsigned int)gid, gname_buf);
        break;
    }
    sys_exit(0);
}
