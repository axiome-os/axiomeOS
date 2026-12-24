/*
 * arping.c — Address Resolution Tester: ping a neighbor by ARP, not ICMP.
 *
 *   arping [-c count] [-i interval_sec] [-I iface] <ipv4>
 *
 * Sends an ARP "who-has <ipv4>" request on `iface` (default: the first
 * non-loopback interface, or "eth0") and waits for the ARP reply, proving the
 * NIC's TX queue, interrupts and RX path work end to end on the local subnet.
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

static void mac_ntoa(const uint8_t *m, char *out, size_t cap)
{
    snprintf(out, cap, "%02x:%02x:%02x:%02x:%02x:%02x",
             m[0], m[1], m[2], m[3], m[4], m[5]);
}

/* First non-loopback interface registered in /Devices/Network, or "eth0". */
static void default_iface(char *out, size_t cap)
{
    struct vfs_dirent ents[32];
    int n = readdir("/Devices/Network", ents, 32);
    if (n > 0)
    {
        for (int i = 0; i < n; i++)
        {
            if (strcmp(ents[i].name, ".") == 0 ||
                strcmp(ents[i].name, "..") == 0 ||
                ents[i].type != DT_DIR)
                continue;
            if (strcmp(ents[i].name, "lo") != 0)
            {
                snprintf(out, cap, "%s", ents[i].name);
                return;
            }
        }
    }
    snprintf(out, cap, "eth0");
}

int main(int argc, char **argv)
{
    int count = 4;
    unsigned interval_ms = 1000;
    char iface[32];
    default_iface(iface, sizeof(iface));

    int i = 1;
    while (i < argc && argv[i][0] == '-')
    {
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc)
            count = atoi(argv[++i]);
        else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc)
            interval_ms = (unsigned)atoi(argv[++i]) * 1000u;
        else if (strcmp(argv[i], "-I") == 0 && i + 1 < argc)
        {
            snprintf(iface, sizeof(iface), "%s", argv[++i]);
        }
        else
        {
            printf("usage: arping [-c count] [-i interval] [-I iface] <ipv4>\n");
            sys_exit(1);
        }
        i++;
    }
    if (i >= argc)
    {
        printf("usage: arping [-c count] [-i interval] [-I iface] <ipv4>\n");
        sys_exit(1);
    }

    unsigned int ip = 0;
    if (parse_ip4(argv[i], &ip) != 0)
    {
        printf("arping: bad address '%s'\n", argv[i]);
        sys_exit(1);
    }

    char ipstr[16];
    ip4_ntoa(ip, ipstr, sizeof(ipstr));
    printf("ARPING %s from %s\n", ipstr, iface);

    int sent = 0, received = 0;
    for (int n = 0; count <= 0 || n < count; n++)
    {
        uint8_t mac[6];
        int rc = arp_resolve_if(iface, ip, mac);
        sent++;
        if (rc == 0)
        {
            char macstr[32];
            mac_ntoa(mac, macstr, sizeof(macstr));
            printf("60 bytes from %s (%s): ...\n", ipstr, macstr);
            received++;
        }
        else
        {
            printf("no reply from %s\n", ipstr);
        }

        if (count > 0 && n + 1 >= count)
            break;
        struct timespec delay;
        delay.tv_sec = (long)(interval_ms / 1000);
        delay.tv_nsec = (long)((interval_ms % 1000) * 1000000);
        if (delay.tv_sec > 0 || delay.tv_nsec > 0)
            nanosleep(&delay, NULL);
    }

    if (sent)
        printf("%d packets transmitted, %d received\n", sent, received);
    sys_exit(received > 0 ? 0 : 1);
    return 0;
}
