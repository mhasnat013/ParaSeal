#include "compression/compression.h"

size_t ps_compress_block(const uint8_t *plain, size_t size, uint8_t *delta, uint8_t *encoded)
{
    if (size == 0) return 0;
    ps_delta_encode(plain, delta, size);
    /* A zero result tells the archive writer to store the intact original block. */
    return ps_rle_encode(delta, size, encoded, size - 1);
}
