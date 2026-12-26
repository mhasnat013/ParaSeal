#include "compression/compression.h"
#include <string.h>

static size_t run_length(const uint8_t *source, size_t length)
{
    size_t run = 1;
    while (run < length && run < 128 && source[run] == source[0]) ++run;
    return run;
}

size_t ps_rle_encode(const uint8_t *source, size_t length, uint8_t *encoded, size_t capacity)
{
    size_t consumed = 0;
    size_t written = 0;
    while (consumed < length) {
        size_t run = run_length(source + consumed, length - consumed);
        if (run >= 3) {
            if (capacity - written < 2) return 0;
            encoded[written++] = (uint8_t)(0x80 | (run - 1));
            encoded[written++] = source[consumed];
            consumed += run;
            continue;
        }

        size_t start = consumed;
        do {
            ++consumed;
        } while (consumed < length && consumed - start < 128 &&
                 run_length(source + consumed, length - consumed) < 3);
        size_t count = consumed - start;
        if (capacity - written < count + 1) return 0;
        encoded[written++] = (uint8_t)(count - 1);
        memcpy(encoded + written, source + start, count);
        written += count;
    }
    return written;
}
