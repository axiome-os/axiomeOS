/*
 * netconfig.c - inspect and configure network interfaces through
 * /Devices/Network/<if>/{ip,netmask,gateway,dns,mac,mtu,up,stats,dhcp}.
 *
 * Usage:
 *   netconfig                       list interfaces and their addresses
 *   netconfig <if>                  show one interface
 *   netconfig <if> stats            show RX/TX counters
 *   netconfig <if> up|down          bring the interface up or down
 *   netconfig <if> dhcp             (re)start the DHCP client
 *   netconfig <if> ip|netmask|gateway|dns <a.b.c.d>
 */
#include "libc/syscall.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include <stddef.h>

#define NET_DIR "/Devices/Network"

static void make_path(char *out, const char *ifname, const char *attr)
{
    out[0] = 0;
    strcat(out, NET_DIR);
    strcat(out, "/");
    strcat(out, ifname);
    strcat(out, "/");
    strcat(out, attr);
}

static int read_attr(const char *ifname, const char *attr, char *buf, size_t cap)
{
    char path[160];
    make_path(path, ifname, attr);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    long n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = 0;
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
        buf[--n] = 0;
    return (int)n;
}

static int write_attr(const char *ifname, const char *attr, const char *val)
{
    char path[160];
    make_path(path, ifname, attr);
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    long n = write(fd, val, strlen(val));
    close(fd);
    return n == (long)strlen(val) ? 0 : -1;
}

static void show_iface(const char *name)
{
    char val[128];
    printf("%s", name);
    if (read_attr(name, "up", val, sizeof(val)) >= 0)
        printf("  %s", val);
    if (read_attr(name, "mac", val, sizeof(val)) >= 0)
        printf("  mac %s", val);
    printf("\n");
    if (read_attr(name, "ip", val, sizeof(val)) >= 0)
        printf("    ip      %s\n", val);
    if (read_attr(name, "netmask", val, sizeof(val)) >= 0)
        printf("    netmask %s\n", val);
    if (read_attr(name, "gateway", val, sizeof(val)) >= 0)
        printf("    gateway %s\n", val);
    if (read_attr(name, "dns", val, sizeof(val)) >= 0)
        printf("    dns     %s\n", val);
    if (read_attr(name, "mtu", val, sizeof(val)) >= 0)
        printf("    mtu     %s\n", val);
}

static int list_ifaces(void)
{
    struct vfs_dirent ents[32];
    int n = readdir(NET_DIR, ents, 32);
    if (n < 0)
    {
        printf("netconfig: %s not available\n", NET_DIR);
        return 1;
    }
    for (int i = 0; i < n; i++)
    {
        if (strcmp(ents[i].name, ".") == 0 ||
            strcmp(ents[i].name, "..") == 0)
            continue;
        if (ents[i].type != DT_DIR)
            continue;
        show_iface(ents[i].name);
    }
    return 0;
}

static void usage(void)
{
    printf("usage: netconfig [<if> [stats|up|down|dhcp|"
           "ip|netmask|gateway|dns <addr>]]\n");
}

int main(int argc, char **argv)
{
    if (argc <= 1)
        return list_ifaces();

    const char *ifname = argv[1];
    if (argc == 2)
    {
        show_iface(ifname);
        return 0;
    }

    const char *what = argv[2];
    char val[128];
    if (strcmp(what, "stats") == 0)
    {
        if (read_attr(ifname, "stats", val, sizeof(val)) < 0)
        {
            printf("netconfig: no stats for %s\n", ifname);
            return 1;
        }
        printf("%s:\n%s\n", ifname, val);
        return 0;
    }
    if (strcmp(what, "dhcp") == 0)
    {
        if (write_attr(ifname, "dhcp", "start") < 0)
        {
            printf("netconfig: cannot start DHCP on %s\n", ifname);
            return 1;
        }
        printf("netconfig: DHCP started on %s\n", ifname);
        return 0;
    }
    if (strcmp(what, "up") == 0 || strcmp(what, "down") == 0)
    {
        if (write_attr(ifname, "up", what) < 0)
        {
            printf("netconfig: cannot bring %s %s\n", ifname, what);
            return 1;
        }
        return 0;
    }
    if (argc >= 4)
    {
        if (write_attr(ifname, what, argv[3]) < 0)
        {
            printf("netconfig: cannot set %s on %s\n", what, ifname);
            return 1;
        }
        return 0;
    }

    usage();
    return 1;
}
