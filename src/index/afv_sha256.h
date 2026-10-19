/* SHA-256 (FIPS 180-4), small and portable: the duplicate index's keys and checks
 * (src/index/afv_index.h). Written for this project from the standard; its test
 * vectors are in tests/test_afv_index.c. */
#ifndef AFV_SHA256_H
#define AFV_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t bytes;   /* bytes hashed so far */
    uint8_t buf[64];  /* the block being filled */
} AfvSha256;

void afv_sha256_init(AfvSha256 *c);
void afv_sha256_update(AfvSha256 *c, const void *data, size_t n);
void afv_sha256_final(AfvSha256 *c, uint8_t out[32]);

#endif
