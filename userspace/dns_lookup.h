#ifndef AXIOME_DNS_LOOKUP_H
#define AXIOME_DNS_LOOKUP_H

#include "libc/syscall.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include <stddef.h>

/* Shared logic for nslookup(1)/dig(1).  `short_output` prints just the
   address(es), suitable for scripts.  Returns 0 if at least one name
   resolved, 1 otherwise.  `dns_resolve` returns a single A record per call. */
static int dns_lookup_run(int argc, char **argv, int short_output)
{
    if (argc < 2)
    {
        if (short_output)
            printf("usage: dig <name>\n");
        else
            printf("usage: nslookup <name>\n");
        return 1;
    }

    int rc = 0;
    for (int i = 1; i < argc; i++)
    {
        const char *name = argv[i];
        unsigned int ip = 0;
        if (dns_resolve(name, &ip) != 0)
        {
            if (!short_output)
                printf("nslookup: cannot resolve '%s'\n", name);
            rc = 1;
            continue;
        }

        char ipstr[16];
        snprintf(ipstr, sizeof(ipstr), "%d.%d.%d.%d",
                 ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF, ip >> 24);
        if (short_output)
            printf("%s\n", ipstr);
        else
            printf("Name: %s\nAddress: %s\n", name, ipstr);
    }
    return rc;
}

#endif
