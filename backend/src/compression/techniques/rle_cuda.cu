/* Each thread writes one independently decodable segment. Host code joins the
   segments in input order; the existing RLE decoder reads the combined stream. */
extern "C" __global__ void paraseal_rle_segments(const unsigned char *source,
                                                  unsigned char *segments,
                                                  unsigned int *sizes,
                                                  unsigned int length)
{
    unsigned int chunk = blockIdx.x * blockDim.x + threadIdx.x;
    unsigned int start = chunk * 128u;
    if (start >= length) return;
    unsigned int end = start + 128u < length ? start + 128u : length;
    unsigned char *out = segments + chunk * 129u;
    unsigned int consumed = start, written = 0;
    while (consumed < end) {
        unsigned int run = 1;
        while (consumed + run < end && run < 128u && source[consumed + run] == source[consumed]) ++run;
        if (run >= 3u) {
            out[written++] = (unsigned char)(0x80u | (run - 1u));
            out[written++] = source[consumed];
            consumed += run;
        } else {
            unsigned int literal = consumed;
            do {
                ++consumed;
                if (consumed >= end || consumed - literal >= 128u) break;
                run = 1;
                while (consumed + run < end && run < 3u && source[consumed + run] == source[consumed]) ++run;
            } while (run < 3u);
            unsigned int count = consumed - literal;
            out[written++] = (unsigned char)(count - 1u);
            for (unsigned int i = 0; i < count; ++i) out[written++] = source[literal + i];
        }
    }
    sizes[chunk] = written;
}
