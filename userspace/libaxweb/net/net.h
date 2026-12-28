#ifndef AXWEB_NET_H
#define AXWEB_NET_H

#include <stddef.h>

/*
 * net.h — resource loading for libaxweb.
 *
 * The engine-facing network interface. It performs an HTTP/1.0 GET
 * (https:// supported) following redirects and returns the body. The actual
 * wire/OS work is delegated to the platform backend (aw_http_get), which is
 * what must be ported to another OS.
 */

/* Fetch `url` and write the NUL-terminated body into `out` (cap `cap`,
 * including the NUL). Returns 0 on success, -1 on failure. */
int ax_net_fetch(const char *url, char *out, size_t cap);

/* Resolve `ref` against `base` into `out` (cap `outcap`). Returns 0 on
 * success, -1 if the result would not fit. */
int ax_net_join_url(const char *base, const char *ref, char *out, size_t outcap);

#endif /* AXWEB_NET_H */
