#ifndef TLS_PEM_H
#define TLS_PEM_H

#include "bearssl_x509.h"

/*
 * Load TLS trust anchors from a PEM CA bundle at runtime.
 *
 * Reads `path` (a PEM bundle such as Mozilla's cacert.pem), decodes each
 * certificate, and returns a cached br_x509_trust_anchor array suitable
 * for br_ssl_client_init_full().  Returns NULL and sets *num_out to 0 on
 * failure (e.g. file missing).
 *
 * The result is cached: subsequent calls return the same array.
 */
br_x509_trust_anchor *
tls_get_trust_anchors(const char *path, size_t *num_out);

#endif
