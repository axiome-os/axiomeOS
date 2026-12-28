/*
 * net.c — resource loading for libaxweb (axiomeOS backend via platform).
 */

#include "net/net.h"

#include "platform/platform.h"

#include <string.h>

int ax_net_fetch(const char *url, char *out, size_t cap)
{
    if (!url || !out || cap == 0)
        return -1;
    return aw_http_get(url, out, cap);
}

int ax_net_join_url(const char *base, const char *ref, char *out, size_t outcap)
{
    if (!base || !ref || !out || outcap == 0)
        return -1;

    char t[1024];
    const char *h = strstr(base, "://"), *root, *cut;
    h = h ? h + 3 : base;
    root = strchr(h, '/');
    if (strstr(ref, "://"))
        cut = base;
    else if (ref[0] == '/' && ref[1] == '/')
        cut = h - 2;
    else if (ref[0] == '/')
        cut = root ? root : base + strlen(base);
    else if (ref[0] == '?')
        cut = base + strcspn(base, "?");
    else
        cut = root ? strrchr(h, '/') + 1 : base + strlen(base);
    size_t n = (size_t)(cut - base);
    if (n >= sizeof(t))
        return -1;
    memcpy(t, base, n);
    t[n] = 0;
    if (!root && ref[0] != '/' && !strstr(ref, "://") && n + 1 < sizeof(t))
        strcat(t, "/");
    size_t reflen = strlen(ref);
    if (n + reflen + 1 > sizeof(t))
        return -1;
    strncat(t, ref, sizeof(t) - 1 - n);
    if (strlen(t) + 1 > outcap)
        return -1;
    strcpy(out, t);
    return 0;
}
