/*
 * sysrng.c — BearSSL system entropy seeder for axiomeOS.
 *
 * Seeds the BearSSL PRNG using the kernel getrandom() syscall.
 * This replaces BearSSL's src/rand/sysrng.c, which relies on /dev/urandom,
 * x86 RDRAND or Win32 CryptoAPI — none of which exist in axiomeOS userspace.
 *
 * br_prng_seeder_system() is invoked by the SSL engine during the
 * handshake (src/ssl/ssl_engine.c br_ssl_engine_init_rand) to obtain
 * initial entropy for the HMAC_DRBG PRNG.  If it returns NULL, the
 * engine fails with BR_ERR_NO_RANDOM, so providing a working seeder is
 * mandatory for any TLS connection.
 */

#include "bearssl.h"
#include "bearssl_rand.h"

#include <syscall.h>        /* getrandom() */

/*
 * seeder_getrandom — fill 32 bytes from getrandom() and inject them as
 * entropy into the PRNG context.  Returns 1 on success, 0 on failure.
 */
static int
seeder_getrandom(const br_prng_class **ctx)
{
	unsigned char tmp[32];
	int n;

	n = getrandom(tmp, sizeof tmp);
	if (n < 0 || (size_t)n != sizeof tmp)
		return 0;
	(*ctx)->update(ctx, tmp, sizeof tmp);
	return 1;
}

/* see bearssl_rand.h */
br_prng_seeder
br_prng_seeder_system(const char **name)
{
	if (name != NULL)
		*name = "getrandom";
	return &seeder_getrandom;
}
