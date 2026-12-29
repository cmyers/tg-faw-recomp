/* bytes.h: little-endian numbers in a byte buffer (EXE headers, zips, pictures) */
#ifndef TG_BYTES_H
#define TG_BYTES_H
#include <stdint.h>
#include <stddef.h>
static inline uint16_t rd16(const uint8_t *b, size_t o) { return b[o] | b[o + 1] << 8; }
static inline uint32_t rd32(const uint8_t *b, size_t o) { return b[o] | b[o + 1] << 8 | b[o + 2] << 16 | (uint32_t)b[o + 3] << 24; }
#endif
