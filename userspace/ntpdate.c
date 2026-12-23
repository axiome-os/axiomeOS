/*
 * ntpdate.c - SNTP client.
 *
 *   ntpdate [-s] <server>[:port]
 *
 * Queries the server and prints the clock offset (server - local).
 * With -s the system clock is stepped to the server's time.
 */
#include "libc/syscall.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/time.h"
#include <stddef.h>

int main(int argc, char **argv)
{
    int step = 0;
    const char *target = 0;
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-s") == 0)
            step = 1;
        else
            target = argv[i];
    }
    if (!target)
    {
        printf("usage: ntpdate [-s] <server>[:port]\n");
        return 1;
    }

    char host[64];
    unsigned short port = 123;
    strncpy(host, target, sizeof(host) - 1);
    host[sizeof(host) - 1] = 0;
    char *colon = strchr(host, ':');
    if (colon)
    {
        *colon = 0;
        port = (unsigned short)atoi(colon + 1);
    }

    unsigned int ip = 0;
    if (dns_resolve(host, &ip) != 0)
    {
        printf("ntpdate: cannot resolve %s\n", host);
        return 1;
    }

    long long offset = 0;
    if (ntp_sync(ip, port, 5000, &offset) != 0)
    {
        printf("ntpdate: no reply from %s:%u\n", host, (unsigned)port);
        return 1;
    }

    long long ms = offset / 1000;
    printf("ntpdate: %s offset %lld us (%lld ms)\n", host, offset, ms);

    if (step)
    {
        time_t now = time(0);
        long long target_sec = (long long)now + offset / 1000000LL;
        if (target_sec < 0 || sys_settime((unsigned long long)target_sec) < 0)
        {
            printf("ntpdate: cannot set clock\n");
            return 1;
        }
        printf("ntpdate: clock set to %lld\n", target_sec);
    }
    return 0;
}
