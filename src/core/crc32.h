/* CRC-32 (the IEEE 802.3 polynomial, as ZIP files use it). */
#ifndef AFV_CRC32_H
#define AFV_CRC32_H

#include <stddef.h>
#include <stdint.h>

uint32_t afv_crc32(uint32_t crc, const void *p, size_t n);

#endif
