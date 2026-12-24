/*
 * telnet.c — interactive TCP terminal with minimal TELNET option negotiation.
 *
 *   telnet <host> <port>
 *
 * Connects to a TCP service and relays stdin <-> socket in both directions
 * (forked halves like nc).  Every 0xFF (IAC) byte from the server opens a
 * 3-byte control sequence; the client answers DONT to WILL/WONT and WONT to
 * DO so the server falls back to plain ASCII, and the control bytes are never
 * printed to the terminal.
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

/* TELNET commands (RFC 854) */
#define IAC   0xFF
#define DONT  0xFE
#define DO    0xFD
#define WONT  0xFC
#define WILL  0xFB
#define SB    0xFA
#define SE    0xF0

enum telnet_state { TEL_NORMAL, TEL_GOT_IAC, TEL_GOT_CMD, TEL_SUBNEG, TEL_SUB_IAC };

static void reply_option(int fd, unsigned char cmd, unsigned char opt)
{
    /* Server DO <opt>  ->  we WONT <opt>
       Server WILL <opt> -> we DONT <opt>
       anything else    ->  we DONT <opt> */
    unsigned char reply = (cmd == DO) ? WONT : DONT;
    unsigned char seq[3] = { IAC, reply, opt };
    sock_send(fd, seq, 3);
}

/* socket -> stdout, stripping/answering TELNET control sequences. */
static void relay_sock_out(int fd)
{
    char buf[2048];
    enum telnet_state state = TEL_NORMAL;
    unsigned char cmd = 0;
    for (;;)
    {
        long n = sock_recv(fd, buf, sizeof(buf));
        if (n <= 0)
            break;
        for (long i = 0; i < n; i++)
        {
            unsigned char c = buf[i];
            switch (state)
            {
            case TEL_NORMAL:
                if (c == IAC) { state = TEL_GOT_IAC; break; }
                write(1, &c, 1);
                break;
            case TEL_GOT_IAC:
                if (c == IAC)
                {
                    write(1, "\377", 1);  /* escaped IAC */
                    state = TEL_NORMAL;
                }
                else if (c == SB)
                {
                    state = TEL_SUBNEG;
                }
                else if (c != SE)
                {
                    cmd = c;
                    state = TEL_GOT_CMD;
                }
                else
                    state = TEL_NORMAL;   /* stray SE */
                break;
            case TEL_GOT_CMD:
                reply_option(fd, cmd, c);  /* answer DO/WILL with WONT/DONT */
                state = TEL_NORMAL;
                break;
            case TEL_SUBNEG:
                if (c == IAC) state = TEL_SUB_IAC;
                break;
            case TEL_SUB_IAC:
                if (c == SE) state = TEL_NORMAL;
                else state = TEL_SUBNEG;   /* stray IAC inside subnegotiation */
                break;
            }
        }
    }
}

/* stdin -> socket, then half-close. */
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
    if (argc < 3)
    {
        printf("usage: telnet <host> <port>\n");
        sys_exit(1);
    }

    const char *host = argv[1];
    int port = atoi(argv[2]);

    unsigned int ip = 0;
    if (parse_ip4(host, &ip) != 0 && dns_resolve(host, &ip) != 0)
    {
        printf("telnet: cannot resolve %s\n", host);
        sys_exit(1);
    }

    int fd = sock_create(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
    {
        printf("telnet: socket_create failed\n");
        sys_exit(1);
    }

    struct sockaddr_in sa;
    sa.sin_family = AF_INET;
    sa.sin_port = (unsigned short)((port >> 8) | ((port & 0xFF) << 8));
    sa.sin_addr = ip;
    for (int k = 0; k < 8; k++) sa.sin_zero[k] = 0;

    if (sock_connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0)
    {
        printf("telnet: connect to %s:%d failed\n", host, port);
        sock_close(fd);
        sys_exit(1);
    }

    long pid = sys_fork();
    if (pid < 0)
    {
        printf("telnet: fork failed\n");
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
