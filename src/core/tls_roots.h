/* The Anki sync client's compiled-in TLS roots: Mozilla's CA set as certifi 2026.7.22 ships it,
 * generated into src/core/tls_roots.c by tools/gen_tls_roots.py (which checks the bundle's SHA-256).
 * A self-hosted server's own CA is added at run time from a PEM file (src/core/tls.h). */
#ifndef AFV_TLS_ROOTS_H
#define AFV_TLS_ROOTS_H

#include <stddef.h>

#include "bearssl.h"

extern const br_x509_trust_anchor afv_tls_roots[];
extern const size_t afv_tls_roots_num;

#endif
