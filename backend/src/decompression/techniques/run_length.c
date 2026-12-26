#include "decompression/decompression.h"
#include <string.h>

int ps_rle_decode(const uint8_t *encoded, size_t length, uint8_t *destination, size_t expected)
{
    size_t consumed = 0;
    size_t written = 0;
    while (consumed < length) {
        uint8_t token = encoded[consumed++];
        size_t count = (token & 127u) + 1u;
        if (count > expected - written) return 0;
        if (token & 128u) {
            if (consumed == length) return 0;
            memset(destination + written, encoded[consumed++], count);
        } else {
            if (count > length - consumed) return 0;
            memcpy(destination + written, encoded + consumed, count);
            consumed += count;
        }
        written += count;
    }
    return written == expected;
}
