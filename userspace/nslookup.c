/*
 * nslookup.c — DNS A-record lookup through the kernel resolver.
 *
 *   nslookup <name> [...]
 */

#include "dns_lookup.h"

int main(int argc, char **argv)
{
    return dns_lookup_run(argc, argv, 0);
}
