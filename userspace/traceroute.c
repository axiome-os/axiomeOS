/*
 * traceroute.c — map the routers between this host and a target.
 *
 *   traceroute [-m max_hops] [-w timeout_ms] <host>
 *
 * Sends ICMP Echo requests with the IPv4 TTL forced to 1, 2, 3, ... Each
 * router that decrements TTL to 0 answers with ICMP Time Exceeded (type 11);
 * the final destination answers with an Echo Reply (type 0).  Prints one hop
 * per line until the destination is reached or the hop limit is exhausted.
 *
 * Requires the kernel icmp_probe() syscall (SYS_ICMP_PROBE) and DNS for host
 * name resolution.
 */

#include "libc/syscall.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/stdlib.h"
#include "libc/time.h"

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

static void ip4_ntoa(unsigned int ip, char *out, size_t cap)
{
    snprintf(out, cap, "%d.%d.%d.%d",
             ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF, (ip >> 24) & 0xFF);
}

int main(int argc, char **argv)
{
    int max_hops = 30;
    uint32_t timeout_ms = 3000;

    int i = 1;
    while (i < argc && argv[i][0] == '-')
    {
        if (strcmp(argv[i], "-m") == 0 && i + 1 < argc)
            max_hops = atoi(argv[++i]);
        else if (strcmp(argv[i], "-w") == 0 && i + 1 < argc)
            timeout_ms = (uint32_t)atoi(argv[++i]);
        else
        {
            printf("usage: traceroute [-m max_hops] [-w timeout_ms] <host>\n");
            sys_exit(1);
        }
        i++;
    }
    if (i >= argc)
    {
        printf("usage: traceroute [-m max_hops] [-w timeout_ms] <host>\n");
        sys_exit(1);
    }

    const char *target = argv[i];
    unsigned int ip = 0;
    if (parse_ip4(target, &ip) != 0 && dns_resolve(target, &ip) != 0)
    {
        printf("traceroute: cannot resolve '%s'\n", target);
        sys_exit(1);
    }

    char ipstr[16];
    ip4_ntoa(ip, ipstr, sizeof(ipstr));
    printf("traceroute to %s (%s), %d hops max\n", target, ipstr, max_hops);

    for (int ttl = 1; ttl <= max_hops; ttl++)
    {
        uint32_t src = 0;
        uint32_t rtt = 0;
        printf("%2d  ", ttl);
        int rc = icmp_probe(ip, (unsigned char)ttl, timeout_ms, &src, &rtt);
        char srcstr[16];
        ip4_ntoa(src, srcstr, sizeof(srcstr));
        if (rc == 0)
        {
            printf("%s  rtt %u.%03ums  (destination reached)\n",
                   srcstr, rtt / 1000, rtt % 1000);
            sys_exit(0);
        }
        else if (rc == 1)
        {
            printf("%s  rtt %u.%03ums\n",
                   srcstr, rtt / 1000, rtt % 1000);
        }
        else
        {
            printf("*\n");
        }

        struct timespec delay;
        delay.tv_sec = 0;
        delay.tv_nsec = 100000000L;   /* 100 ms between hops */
        nanosleep(&delay, NULL);
    }

    printf("traceroute: no route to %s within %d hops\n", ipstr, max_hops);
    sys_exit(1);
    return 0;
}
