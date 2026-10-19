/* A self-hosted server's CA file read for the Account screen, and the pin's hash (engine.h:
 * AfvExtraRoots, afv_host_is_ankiweb). Bridge-free. */
#ifndef AFV_ROOTS_H
#define AFV_ROOTS_H

#include "engine.h"

/* SHA-256 of n bytes as 64 lower-case hex digits. */
void afv_roots_sha256_hex(const void *data, size_t n, char out[65]);
/* What the PEM file's n bytes hold: the certificates counted, the first one's subject and DER
 * fingerprint, the file's SHA-256 (out->present 0 when no certificate decodes). 0, or AFV_E_OOM. */
int afv_roots_info(const char *pem, size_t n, AfvArena *a, AfvExtraRoots *out);

#endif
