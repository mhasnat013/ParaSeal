#include "decompression/decompression.h"

void ps_delta_decode(uint8_t *bytes, size_t length)
{
    uint8_t previous = 0;
    for (size_t i = 0; i < length; ++i) {
        previous = (uint8_t)(bytes[i] + previous);
        bytes[i] = previous;
    }
}
