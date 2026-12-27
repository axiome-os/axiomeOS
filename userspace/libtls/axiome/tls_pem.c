/*
 * tls_pem.c — Load TLS trust anchors from a PEM bundle at runtime.
 *
 * Reads a PEM CA bundle (e.g. Mozilla's cacert.pem) from the axiomeOS
 * filesystem, decodes each certificate with BearSSL's PEM + X.509
 * decoders, and builds a br_x509_trust_anchor array usable with
 * br_ssl_client_init_full().
 *
 * The array is built once and cached statically; callers use
 * tls_get_trust_anchors() to obtain it.
 *
 * Format expected: one or more PEM certificates:
 *   -----BEGIN CERTIFICATE-----
 *   <base64 DER>
 *   -----END CERTIFICATE-----
 */

#include "tls_pem.h"
#include "bearssl_pem.h"
#include "bearssl_x509.h"

#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/syscall.h"

#include <stddef.h>

/* ---- Current PEM certificate being decoded ---- */

struct pem_cert {
	unsigned char *der;
	size_t der_len;
	struct pem_cert *next;
};

/* ---- PEM decoder context ---- */

struct pem_ctx {
	struct pem_cert *head;   /* completed certs */
	struct pem_cert *cur;    /* cert currently being decoded */
};

/* Data callback: append decoded base64 bytes to the current cert. */
static void
pem_data_cb(void *ctx, const void *data, size_t len)
{
	struct pem_ctx *pc = (struct pem_ctx *)ctx;
	struct pem_cert *c = pc->cur;
	if (!c || len == 0)
		return;
	unsigned char *nd = realloc(c->der, c->der_len + len);
	if (!nd)
		return;
	memcpy(nd + c->der_len, data, len);
	c->der = nd;
	c->der_len += len;
}

/* Duplicate a byte array (or return NULL on failure). */
static unsigned char *
dup_bytes(const unsigned char *src, size_t len)
{
	if (!src || len == 0)
		return 0;
	unsigned char *p = malloc(len);
	if (!p)
		return 0;
	memcpy(p, src, len);
	return p;
}

/* ---- X.509 decoder: extract subject DN + public key from one DER cert ---- */

struct x509_cert_info {
	br_x509_trust_anchor ta;
	unsigned char *dn;
	size_t dn_len;
};

/* DN callback: accumulate the subject DN. */
static void
x509_dn_cb(void *ctx, const void *buf, size_t len)
{
	struct x509_cert_info *ci = (struct x509_cert_info *)ctx;
	unsigned char *nd = realloc(ci->dn, ci->dn_len + len);
	if (!nd)
		return;
	memcpy(nd + ci->dn_len, buf, len);
	ci->dn = nd;
	ci->dn_len += len;
}

/* Decode one DER certificate into a trust anchor. Returns 1 on success. */
static int
decode_cert(const unsigned char *der, size_t der_len,
	    br_x509_trust_anchor *ta_out)
{
	struct x509_cert_info ci;
	memset(&ci, 0, sizeof ci);

	br_x509_decoder_context dec;
	br_x509_decoder_init(&dec, x509_dn_cb, &ci);
	br_x509_decoder_push(&dec, der, der_len);

	if (!dec.decoded || !ci.dn || ci.dn_len == 0)
	{
		free(ci.dn);
		return 0;
	}

	/* Copy the public key out of the decoder before it goes out of scope. */
	const br_x509_pkey *pk = br_x509_decoder_get_pkey(&dec);
	if (!pk)
	{
		free(ci.dn);
		return 0;
	}

	ta_out->dn.data = ci.dn;
	ta_out->dn.len = ci.dn_len;
	ta_out->flags = BR_X509_TA_CA;
	ta_out->pkey.key_type = pk->key_type;
	if (pk->key_type == BR_KEYTYPE_RSA)
	{
		ta_out->pkey.key.rsa.n = dup_bytes(pk->key.rsa.n, pk->key.rsa.nlen);
		ta_out->pkey.key.rsa.nlen = pk->key.rsa.nlen;
		ta_out->pkey.key.rsa.e = dup_bytes(pk->key.rsa.e, pk->key.rsa.elen);
		ta_out->pkey.key.rsa.elen = pk->key.rsa.elen;
		if (!ta_out->pkey.key.rsa.n || !ta_out->pkey.key.rsa.e)
		{
			free(ta_out->pkey.key.rsa.n);
			free(ta_out->pkey.key.rsa.e);
			free(ci.dn);
			return 0;
		}
	}
	else if (pk->key_type == BR_KEYTYPE_EC)
	{
		ta_out->pkey.key.ec.curve = pk->key.ec.curve;
		ta_out->pkey.key.ec.q = dup_bytes(pk->key.ec.q, pk->key.ec.qlen);
		ta_out->pkey.key.ec.qlen = pk->key.ec.qlen;
		if (!ta_out->pkey.key.ec.q)
		{
			free(ci.dn);
			return 0;
		}
	}
	else
	{
		free(ci.dn);
		return 0;
	}
	return 1;
}

/* ---- public API ---- */

static br_x509_trust_anchor *g_ta = 0;
static size_t g_ta_num = 0;
static int g_ta_loaded = 0;

br_x509_trust_anchor *
tls_get_trust_anchors(const char *path, size_t *num_out)
{
	if (g_ta_loaded)
	{
		*num_out = g_ta_num;
		return g_ta;
	}
	g_ta_loaded = 1;

	int fd = open(path, O_RDONLY);
	if (fd < 0)
	{
		printf("tls: cannot open root bundle '%s'\n", path);
		*num_out = 0;
		return 0;
	}

	struct pem_ctx pc;
	memset(&pc, 0, sizeof pc);
	br_pem_decoder_context pem;
	br_pem_decoder_init(&pem);
	br_pem_decoder_setdest(&pem, pem_data_cb, &pc);

	int extra_nl = 1;
	unsigned char chunk[4096];
	for (;;)
	{
		long n = read(fd, chunk, sizeof(chunk));
		if (n < 0)
			break;
		if (n == 0)
		{
			if (!extra_nl)
				break;
			extra_nl = 0;
			chunk[0] = '\n';
			n = 1;
		}

		const unsigned char *p = chunk;
		size_t left = (size_t)n;
		while (left > 0)
		{
			size_t used = br_pem_decoder_push(&pem, p, left);
			p += used;
			left -= used;

			int ev = br_pem_decoder_event(&pem);
			if (ev == BR_PEM_BEGIN_OBJ)
			{
				pc.cur = calloc(1, sizeof(*pc.cur));
				if (!pc.cur)
				{
					close(fd);
					*num_out = 0;
					return 0;
				}
			}
			else if (ev == BR_PEM_END_OBJ)
			{
				struct pem_cert *c = pc.cur;
				pc.cur = 0;
				if (c && c->der_len > 0)
				{
					c->next = pc.head;
					pc.head = c;
				}
				else if (c)
				{
					free(c->der);
					free(c);
				}
			}
		}
	}
	close(fd);

	/* Discard any partial final certificate. */
	if (pc.cur)
	{
		free(pc.cur->der);
		free(pc.cur);
		pc.cur = 0;
	}

	/* Count completed certs. */
	size_t ncerts = 0;
	for (struct pem_cert *c = pc.head; c; c = c->next)
		ncerts++;

	/* Decode each cert into a trust anchor. */
	br_x509_trust_anchor *tas = calloc(ncerts ? ncerts : 1,
					   sizeof(*tas));
	if (!tas)
	{
		*num_out = 0;
		return 0;
	}
	size_t n = 0;
	for (struct pem_cert *c = pc.head; c; c = c->next)
	{
		if (decode_cert(c->der, c->der_len, &tas[n]))
			n++;
		free(c->der);
		free(c);
	}

	g_ta = tas;
	g_ta_num = n;
	*num_out = n;
	printf("tls: loaded %zu trust anchors from '%s'\n", n, path);
	return tas;
}
