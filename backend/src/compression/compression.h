#ifndef PS_COMPRESSION_H
#define PS_COMPRESSION_H
#include <stddef.h>
#include <stdint.h>

size_t ps_compress_block(const uint8_t *plain, size_t size, uint8_t *delta, uint8_t *encoded);
void ps_delta_encode(const uint8_t *source, uint8_t *destination, size_t length);
size_t ps_rle_encode(const uint8_t *source, size_t length, uint8_t *encoded, size_t capacity);
#endif
