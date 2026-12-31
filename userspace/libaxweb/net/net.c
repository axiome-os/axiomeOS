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
    size_t tlen = 0;
    size_t reflen = strlen(ref);

    if (strstr(ref, "://")) {
        if (reflen + 1 > sizeof(t))
            return -1;
        memcpy(t, ref, reflen + 1);
        tlen = reflen;
    } else {
        const char *scheme = strstr(base, "://");
        const char *h = scheme ? scheme + 3 : base;
        const char *host_end = base + strcspn(base, "?#");
        const char *root = strchr(h, '/');
        if (root && root >= host_end)
            root = NULL;
        const char *auth_end = root ? root : host_end;

        if (ref[0] == '/' && ref[1] == '/') {
            size_t slen = scheme ? (size_t)(h - base) - 2 : 0;
            if (slen + reflen + 1 > sizeof(t))
                return -1;
            memcpy(t, base, slen);
            memcpy(t + slen, ref, reflen + 1);
            tlen = slen + reflen;
        } else if (ref[0] == '/') {
            size_t n = (size_t)(auth_end - base);
            if (n + reflen + 1 > sizeof(t))
                return -1;
            memcpy(t, base, n);
            memcpy(t + n, ref, reflen + 1);
            tlen = n + reflen;
        } else if (ref[0] == '?') {
            size_t n = strcspn(base, "?#");
            if (n + reflen + 1 > sizeof(t))
                return -1;
            memcpy(t, base, n);
            memcpy(t + n, ref, reflen + 1);
            tlen = n + reflen;
        } else if (ref[0] == '#') {
            size_t n = strcspn(base, "#");
            if (n + reflen + 1 > sizeof(t))
                return -1;
            memcpy(t, base, n);
            memcpy(t + n, ref, reflen + 1);
            tlen = n + reflen;
        } else {
            /* Relative reference: resolve against the base's directory. */
            const char *path_end = base + strcspn(base, "?#");
            const char *last = NULL;
            if (root && root < path_end) {
                for (const char *q = root; q < path_end; q++)
                    if (*q == '/')
                        last = q;
            }
            size_t n;
            if (last)
                n = (size_t)(last - base) + 1;
            else if (root)
                n = (size_t)(root - base) + 1;
            else
                n = (size_t)(auth_end - base);
            if (n + reflen + 2 > sizeof(t))
                return -1;
            memcpy(t, base, n);
            if (!root)
                t[n++] = '/';
            memcpy(t + n, ref, reflen + 1);
            tlen = n + reflen;
        }
    }
    if (tlen + 1 > outcap)
        return -1;
    memcpy(out, t, tlen + 1);
    return 0;
}
