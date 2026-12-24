/*
 * nc.c — netcat: raw TCP/UDP pipe between stdin/stdout and a remote host.
 *
 *   nc [-u] <host> <port>
 *
 * Without -u a TCP connection is opened.  After connecting, the process
 * forks: one half relays stdin -> socket, the other socket -> stdout, so data
 * flows in both directions without needing poll()/select().  Ctrl-D on stdin
 * half-closes the TCP connection (shutdown write); Ctrl-C kills both halves.
 */

#include "libc/syscall.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/stdlib.h"
#include <stddef.h>

static unsigned int parse_ip4(const char *s, unsigned int *out)
{
    unsigned parts[4] = { 0, 0, 0, 0 };
    int p = 0;
    unsigned v = 0;
    int any = 0;
    for (const char *c = s; *c; c++)
    {
        if (*c >= '0' && *c <= '9')
        {
            v = v * 10 + (unsigned)(*c - '0');
            if (v > 255) return -1;
            any = 1;
        }
        else if (*c == '.')
        {
            if (!any || p >= 3) return -1;
            parts[p++] = v;
            v = 0;
            any = 0;
        }
        else
        {
            return -1;
        }
    }
    if (!any || p != 3) return -1;
    parts[p] = v;
    *out = parts[0] | (parts[1] << 8) | (parts[2] << 16) | (parts[3] << 24);
    return 0;
}

static long write_all(int out, const void *buf, size_t n)
{
    const char *p = (const char *)buf;
    size_t done = 0;
    while (done < n)
    {
        long w = write(out, p + done, n - done);
        if (w <= 0)
            return -1;
        done += (size_t)w;
    }
    return 0;
}

/* socket -> stdout */
static void relay_sock_out(int fd)
{
    char buf[2048];
    for (;;)
    {
        long n = sock_recv(fd, buf, sizeof(buf));
        if (n <= 0)
            break;
        if (write_all(1, buf, (size_t)n) != 0)
            break;
    }
}

/* stdin -> socket, then half-close so the peer sees EOF */
static void relay_stdin_sock(int fd)
{
    char buf[2048];
    for (;;)
    {
        long n = read(0, buf, sizeof(buf));
        if (n <= 0)
            break;
        if (sock_send(fd, buf, (size_t)n) != n)
            break;
    }
    sock_shutdown(fd, SHUT_WR);
}

int main(int argc, char **argv)
{
    int udp = 0;
    int i = 1;
    while (i < argc && argv[i][0] == '-')
    {
        if (strcmp(argv[i], "-u") == 0)
            udp = 1;
        else
        {
            printf("usage: nc [-u] <host> <port>\n");
            sys_exit(1);
        }
        i++;
    }
    if (argc - i < 2)
    {
        printf("usage: nc [-u] <host> <port>\n");
        sys_exit(1);
    }

    const char *host = argv[i];
    int port = atoi(argv[i + 1]);

    unsigned int ip = 0;
    if (parse_ip4(host, &ip) != 0 && dns_resolve(host, &ip) != 0)
    {
        printf("nc: cannot resolve %s\n", host);
        sys_exit(1);
    }

    int type = udp ? SOCK_DGRAM : SOCK_STREAM;
    int fd = sock_create(AF_INET, type, 0);
    if (fd < 0)
    {
        printf("nc: socket_create failed\n");
        sys_exit(1);
    }

    struct sockaddr_in sa;
    sa.sin_family = AF_INET;
    sa.sin_port = (unsigned short)((port >> 8) | ((port & 0xFF) << 8));
    sa.sin_addr = ip;
    for (int k = 0; k < 8; k++) sa.sin_zero[k] = 0;

    if (sock_connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0)
    {
        printf("nc: connect to %s:%d failed\n", host, port);
        sock_close(fd);
        sys_exit(1);
    }

    long pid = sys_fork();
    if (pid < 0)
    {
        printf("nc: fork failed\n");
        sock_close(fd);
        sys_exit(1);
    }

    if (pid == 0)
    {
        relay_sock_out(fd);
        sys_exit(0);
    }

    relay_stdin_sock(fd);
    sys_waitpid((int)pid, NULL);
    sock_close(fd);
    sys_exit(0);
    return 0;
}
