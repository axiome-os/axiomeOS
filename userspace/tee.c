#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: tee [OPTION]... [FILE]...");
    puts("Copy standard input to each FILE, and also to standard output.");
    puts("");
    puts("  -a, --append   append to the given FILEs, do not overwrite");
    puts("  -i, --ignore-interrupts  ignore SIGINT/SIGQUIT signals");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

static int write_all_fd(int fd, const char *buf, size_t len)
{
    while (len > 0)
    {
        long w = write(fd, buf, len);
        if (w < 0)
        {
            if (errno == EINTR)
                continue;
            return -1;
        }
        buf += w;
        len -= (size_t)w;
    }
    return 0;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"append", no_argument, 0, 'a'},
        {"ignore-interrupts", no_argument, 0, 'i'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int append = 0;
    int c;
    while ((c = getopt_long(argc, argv, "ai", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'a': append = 1; break;
        case 'i': break;   /* signal disposition: lsh default SIGINT kills; -i unsupported distinction here */
        case 'h': usage(); sys_exit(0);
        case 1000: puts("tee (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'tee --help' for more information.\n");
            sys_exit(1);
        }
    }
    int fds[32];
    int nfds = 0;
    int status = 0;
    for (int i = optind; i < argc && nfds < 31; i++)
    {
        const char *name = argv[i];
        int flags = O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC);
        int fd = open(name, flags);
        if (fd < 0)
        {
            fprintf(stderr, "tee: %s: %s\n", name, ax_strerror(errno));
            status = 1;
            continue;
        }
        fds[nfds++] = fd;
    }
    char buf[8192];
    for (;;)
    {
        long r = read(0, buf, sizeof(buf));
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "tee: read error: %s\n", ax_strerror(errno));
            status = 1;
            break;
        }
        if (r == 0)
            break;
        if (write_all_fd(1, buf, (size_t)r) < 0)
            status = 1;
        for (int i = 0; i < nfds; i++)
        {
            if (write_all_fd(fds[i], buf, (size_t)r) < 0)
            {
                fprintf(stderr, "tee: write error: %s\n", ax_strerror(errno));
                status = 1;
            }
        }
    }
    for (int i = 0; i < nfds; i++)
        close(fds[i]);
    sys_exit(status);
}
