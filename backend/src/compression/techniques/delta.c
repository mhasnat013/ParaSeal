#include "compression/compression.h"

void ps_delta_encode(const uint8_t *source, uint8_t *destination, size_t length)
{
    uint8_t previous = 0;
    for (size_t i = 0; i < length; ++i) {
        destination[i] = (uint8_t)(source[i] - previous);
        previous = source[i];
    }
}
