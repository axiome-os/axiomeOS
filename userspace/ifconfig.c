/*
 * ifconfig.c / ip.c — inspect and configure network interfaces through
 * /Devices/Network/<if>/{ip,netmask,gateway,dns,mac,mtu,up,stats,dhcp}.
 *
 *   ifconfig                       list all interfaces
 *   ifconfig <if>                  show one interface
 *   ifconfig <if> up|down|dhcp     change admin state / restart DHCP
 *   ifconfig <if> ip|netmask|gateway|dns <a.b.c.d>   set an attribute
 *
 * `ip` is an alias with identical behaviour.
 */

#include "libc/syscall.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include <stddef.h>

#define NET_DIR "/Devices/Network"

static void make_path(char *out, size_t cap, const char *ifname,
                      const char *attr)
{
    snprintf(out, cap, "%s/%s/%s", NET_DIR, ifname, attr);
}

static int read_attr(const char *ifname, const char *attr, char *buf, size_t cap)
{
    char path[160];
    make_path(path, sizeof(path), ifname, attr);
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
    make_path(path, sizeof(path), ifname, attr);
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    long n = write(fd, val, strlen(val));
    close(fd);
    return n == (long)strlen(val) ? 0 : -1;
}

static int is_ip(const char *s)
{
    int dots = 0, digits = 0;
    for (const char *c = s; *c; c++)
    {
        if (*c >= '0' && *c <= '9')
            digits = 1;
        else if (*c == '.')
        {
            if (!digits) return 0;
            dots++;
            digits = 0;
        }
        else
        {
            return 0;
        }
    }
    return digits && dots == 3;
}

static void show_iface(const char *name)
{
    char val[128];
    int have_ip = read_attr(name, "ip", val, sizeof(val)) >= 0;
    int have_up = read_attr(name, "up", val, sizeof(val)) >= 0;

    printf("%s: ", name);
    if (have_up)
        printf("flags=%s ", val);
    if (read_attr(name, "mtu", val, sizeof(val)) >= 0)
        printf("mtu=%s ", val);
    printf("\n");

    if (read_attr(name, "mac", val, sizeof(val)) >= 0)
        printf("    ether %s\n", val);
    if (have_ip)
    {
        printf("    inet %s", val);
        if (read_attr(name, "netmask", val, sizeof(val)) >= 0)
            printf(" netmask %s", val);
        if (read_attr(name, "gateway", val, sizeof(val)) >= 0)
            printf(" gateway %s", val);
        if (read_attr(name, "dns", val, sizeof(val)) >= 0 && val[0] &&
            strcmp(val, "0.0.0.0") != 0)
            printf(" dns %s", val);
        printf("\n");
    }
    if (read_attr(name, "stats", val, sizeof(val)) >= 0)
    {
        /* stats file looks like:
           RX packets 1234 bytes 56789 errors 0 dropped 0
           TX packets 432 bytes 9876 errors 0 dropped 0 */
        char line[160];
        const char *p = val;
        while (*p)
        {
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            if (len >= sizeof(line)) len = sizeof(line) - 1;
            memcpy(line, p, len);
            line[len] = 0;
            printf("    %s\n", line);
            if (!nl) break;
            p = nl + 1;
        }
    }
}

static int list_ifaces(void)
{
    struct vfs_dirent ents[32];
    int n = readdir(NET_DIR, ents, 32);
    if (n < 0)
    {
        printf("ifconfig: %s not available\n", NET_DIR);
        return 1;
    }
    int any = 0;
    for (int i = 0; i < n; i++)
    {
        if (strcmp(ents[i].name, ".") == 0 ||
            strcmp(ents[i].name, "..") == 0)
            continue;
        if (ents[i].type != DT_DIR)
            continue;
        show_iface(ents[i].name);
        any = 1;
    }
    if (!any)
        printf("ifconfig: no network interfaces\n");
    return 0;
}

int ifconfig_main(int argc, char **argv)
{
    const char *prog = strrchr(argv[0], '/');
    prog = prog ? prog + 1 : argv[0];

    if (argc <= 1)
        return list_ifaces();

    const char *ifname = argv[1];
    if (argc == 2)
    {
        show_iface(ifname);
        return 0;
    }

    const char *what = argv[2];
    if (strcmp(what, "up") == 0 || strcmp(what, "down") == 0 ||
        strcmp(what, "dhcp") == 0)
    {
        const char *val = (strcmp(what, "dhcp") == 0) ? "start" : what;
        if (write_attr(ifname, "up", val) < 0)
        {
            printf("ifconfig: cannot set %s on %s\n", what, ifname);
            return 1;
        }
        return 0;
    }

    if (strcmp(what, "ip") == 0 || strcmp(what, "netmask") == 0 ||
        strcmp(what, "gateway") == 0 || strcmp(what, "dns") == 0)
    {
        if (argc < 4 || !is_ip(argv[3]))
        {
            printf("ifconfig: %s <a.b.c.d>\n", what);
            return 1;
        }
        if (write_attr(ifname, what, argv[3]) < 0)
        {
            printf("ifconfig: cannot set %s on %s\n", what, ifname);
            return 1;
        }
        return 0;
    }

    printf("usage: %s [<if> [up|down|dhcp|ip|netmask|gateway|dns <addr>]]\n", prog);
    return 1;
}

int main(int argc, char **argv)
{
    return ifconfig_main(argc, argv);
}
