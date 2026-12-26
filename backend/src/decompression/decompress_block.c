#include "decompression/decompression.h"

int ps_decompress_block(const uint8_t *encoded, size_t packed, uint8_t *plain, size_t size)
{
    if (packed == 0) return 1;
    if (!ps_rle_decode(encoded, packed, plain, size)) return 0;
    ps_delta_decode(plain, size);
    return 1;
}
