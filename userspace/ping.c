/*
 * ping.c — send ICMP echo requests and report round-trip times.
 *
 *   ping [-c count] [-i interval_sec] [-W timeout_ms] [-q] <host>
 *
 * <host> may be a dotted-quad IPv4 address or a host name resolved through
 * the kernel DNS resolver (dns_resolve / SYS_DNS_RESOLVE).  Without -c the
 * default is 4 echoes.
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
    int count = 4;
    unsigned interval_ms = 1000;
    uint32_t timeout_ms = 3000;
    int quiet = 0;

    int i = 1;
    while (i < argc && argv[i][0] == '-')
    {
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc)
            count = atoi(argv[++i]);
        else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc)
            interval_ms = (unsigned)atoi(argv[++i]) * 1000u;
        else if (strcmp(argv[i], "-W") == 0 && i + 1 < argc)
            timeout_ms = (uint32_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "-q") == 0)
            quiet = 1;
        else
        {
            printf("usage: ping [-c count] [-i interval] [-W timeout] [-q] <host>\n");
            sys_exit(1);
        }
        i++;
    }
    if (i >= argc)
    {
        printf("usage: ping [-c count] [-i interval] [-W timeout] [-q] <host>\n");
        sys_exit(1);
    }
    const char *target = argv[i];

    unsigned int ip = 0;
    if (parse_ip4(target, &ip) != 0)
    {
        if (dns_resolve(target, &ip) != 0)
        {
            printf("ping: cannot resolve '%s'\n", target);
            sys_exit(1);
        }
    }

    char ipstr[16];
    ip4_ntoa(ip, ipstr, sizeof(ipstr));
    if (!quiet)
        printf("PING %s (%s): %d data bytes\n", target, ipstr, 0);

    int sent = 0, received = 0;
    uint32_t rtt_min = 0xFFFFFFFFu, rtt_max = 0, rtt_sum = 0;

    for (int n = 0; count <= 0 || n < count; n++)
    {
        struct timespec delay;
        delay.tv_sec = (long)(interval_ms / 1000);
        delay.tv_nsec = (long)((interval_ms % 1000) * 1000000);

        uint32_t rtt = 0;
        int rc = ping(ip, timeout_ms, &rtt);
        sent++;
        if (rc == 0)
        {
            received++;
            if (rtt < rtt_min) rtt_min = rtt;
            if (rtt > rtt_max) rtt_max = rtt;
            rtt_sum += rtt;
            if (!quiet)
                printf("64 bytes from %s: icmp_seq=%d ttl=64 time=%u.%03u ms\n",
                       ipstr, n, rtt / 1000, rtt % 1000);
        }
        else if (!quiet)
        {
            printf("64 bytes from %s: icmp_seq=%d timeout\n", ipstr, n);
        }

        if (count > 0 && n + 1 >= count)
            break;
        if (delay.tv_sec > 0 || delay.tv_nsec > 0)
            nanosleep(&delay, NULL);
    }

    if (!quiet || received == 0)
    {
        unsigned loss = sent ? (unsigned)((sent - received) * 100 / sent) : 100;
        printf("%d packets transmitted, %d received, %u%% packet loss\n",
               sent, received, loss);
        if (received > 0)
        {
            printf("round-trip min/avg/max = %u.%03u/%u.%03u/%u.%03u ms\n",
                   rtt_min / 1000, rtt_min % 1000,
                   rtt_sum / received / 1000, (rtt_sum / received) % 1000,
                   rtt_max / 1000, rtt_max % 1000);
        }
    }

    sys_exit(received > 0 ? 0 : 1);
    return 0;
}
