/*
 * dig.c — short DNS A-record lookup ("dig +short" style).
 *
 *   dig <name> [...]
 */

#include "dns_lookup.h"

int main(int argc, char **argv)
{
    return dns_lookup_run(argc, argv, 1);
}
