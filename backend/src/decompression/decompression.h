#ifndef PS_DECOMPRESSION_H
#define PS_DECOMPRESSION_H
#include <stddef.h>
#include <stdint.h>

int ps_decompress_block(const uint8_t *encoded, size_t packed, uint8_t *plain, size_t size);
void ps_delta_decode(uint8_t *bytes, size_t length);
int ps_rle_decode(const uint8_t *encoded, size_t length, uint8_t *destination, size_t expected);
#endif
