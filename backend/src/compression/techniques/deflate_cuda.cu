/* Experimental raw Deflate encoder. Each thread emits a byte-aligned sequence
   of independent fixed-Huffman blocks; the caller appends the final block. */
enum { PS_DEFLATE_CHUNK = 1024, PS_DEFLATE_STRIDE = 1184, PS_DEFLATE_PREFIX = 15 };

struct ps_bits { unsigned char *out; unsigned int position; };

__device__ static void ps_put(struct ps_bits *w, unsigned int value, unsigned int count)
{
    for (unsigned int i = 0; i < count; ++i) {
        unsigned int byte = w->position >> 3, bit = w->position & 7u;
        if (!bit) w->out[byte] = 0;
        w->out[byte] |= (unsigned char)(((value >> i) & 1u) << bit);
        ++w->position;
    }
}

__device__ static unsigned int ps_reverse(unsigned int value, unsigned int bits)
{
    unsigned int result = 0;
    while (bits--) { result = (result << 1) | (value & 1u); value >>= 1; }
    return result;
}

__device__ static void ps_symbol(struct ps_bits *w, unsigned int symbol)
{
    unsigned int code, bits;
    if (symbol <= 143u) { code = 0x30u + symbol; bits = 8; }
    else if (symbol <= 255u) { code = 0x190u + symbol - 144u; bits = 9; }
    else if (symbol <= 279u) { code = symbol - 256u; bits = 7; }
    else { code = 0xc0u + symbol - 280u; bits = 8; }
    ps_put(w, ps_reverse(code, bits), bits);
}

__device__ static void ps_repeat(struct ps_bits *w, unsigned int length)
{
    const unsigned short bases[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,
                                       35,43,51,59,67,83,99,115,131,163,195,227,258 };
    const unsigned char extra[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,
                                      3,3,3,3,4,4,4,4,5,5,5,5,0 };
    unsigned int index = 28;
    while (index && length < bases[index]) --index;
    ps_symbol(w, 257u + index);
    ps_put(w, length - bases[index], extra[index]);
    ps_put(w, 0, 5); /* Fixed distance code 0 means distance one. */
}

extern "C" __global__ void paraseal_deflate_chunks(const unsigned char *input,
                                                    unsigned char *output,
                                                    unsigned int *sizes,
                                                    unsigned int length)
{
    unsigned int chunk = blockIdx.x * blockDim.x + threadIdx.x;
    unsigned int start = chunk * PS_DEFLATE_CHUNK;
    if (start >= length) return;
    unsigned int end = start + PS_DEFLATE_CHUNK < length ? start + PS_DEFLATE_CHUNK : length;
    struct ps_bits w = { output + chunk * PS_DEFLATE_STRIDE, PS_DEFLATE_PREFIX * 8u };
    ps_put(&w, 2, 3); /* Non-final fixed-Huffman block. */
    unsigned int pos = start;
    while (pos < end) {
        unsigned int run = 0;
        if (pos > start && input[pos] == input[pos - 1])
            while (pos + run < end && run < 258u && input[pos + run] == input[pos - 1]) ++run;
        if (run >= 3u) { ps_repeat(&w, run); pos += run; }
        else { ps_symbol(&w, input[pos]); ++pos; }
    }
    ps_symbol(&w, 256); /* End of fixed-Huffman block. */
    ps_put(&w, 0, 3); /* Empty non-final stored block aligns the next chunk. */
    ps_put(&w, 0, (8u - (w.position & 7u)) & 7u);
    ps_put(&w, 0, 16);
    ps_put(&w, 0xffffu, 16);
    unsigned int size = w.position / 8u;
    /* Three standards-compliant empty stored blocks encode this chunk's size
       in ignored padding bits, enabling bounded parallel GPU restoration. */
    for (unsigned int i = 0; i < 3; ++i) {
        unsigned char *prefix = w.out + 5u * i;
        prefix[0] = (unsigned char)(((size >> (i * 5u)) & 31u) << 3);
        prefix[1] = prefix[2] = 0; prefix[3] = prefix[4] = 0xff;
    }
    sizes[chunk] = size;
}

struct ps_reader { const unsigned char *input; unsigned int bits, position; int valid; };

__device__ static unsigned int ps_get(struct ps_reader *r, unsigned int count)
{
    if (!r->valid || r->position > r->bits || count > r->bits - r->position) { r->valid = 0; return 0; }
    unsigned int value = 0;
    for (unsigned int i = 0; i < count; ++i, ++r->position)
        value |= ((r->input[r->position >> 3] >> (r->position & 7u)) & 1u) << i;
    return value;
}

__device__ static unsigned int ps_read_symbol(struct ps_reader *r)
{
    unsigned int code = 0;
    for (unsigned int n = 1; n <= 9; ++n) {
        code = (code << 1) | ps_get(r, 1);
        if (!r->valid) return 999;
        if (n == 7 && code <= 23u) return 256u + code;
        if (n == 8 && code >= 0x30u && code <= 0xbfu) return code - 0x30u;
        if (n == 8 && code >= 0xc0u && code <= 0xc7u) return 280u + code - 0xc0u;
        if (n == 9 && code >= 0x190u && code <= 0x1ffu) return 144u + code - 0x190u;
    }
    r->valid = 0; return 999;
}

extern "C" __global__ void paraseal_inflate_chunks(const unsigned char *chunks,
                                                    unsigned int *sizes,
                                                    unsigned char *output,
                                                    unsigned int count)
{
    unsigned int chunk = blockIdx.x * blockDim.x + threadIdx.x;
    if (chunk >= count) return;
    unsigned int size = sizes[chunk], produced = 0;
    const unsigned char *input = chunks + chunk * PS_DEFLATE_STRIDE;
    unsigned char *plain = output + chunk * PS_DEFLATE_CHUNK;
    if (size < PS_DEFLATE_PREFIX + 6u || size > PS_DEFLATE_STRIDE) { sizes[chunk] = 0xffffffffu; return; }
    unsigned int encoded_size = 0;
    for (unsigned int i = 0; i < 3; ++i) {
        const unsigned char *prefix = input + i * 5u;
        if ((prefix[0] & 7u) || prefix[1] || prefix[2] || prefix[3] != 0xff || prefix[4] != 0xff) { sizes[chunk] = 0xffffffffu; return; }
        encoded_size |= (unsigned int)(prefix[0] >> 3) << (i * 5u);
    }
    if (encoded_size != size) { sizes[chunk] = 0xffffffffu; return; }
    struct ps_reader r = { input, size * 8u, PS_DEFLATE_PREFIX * 8u, 1 };
    if (ps_get(&r, 3) != 2u) { sizes[chunk] = 0xffffffffu; return; }
    const unsigned short bases[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,
                                       35,43,51,59,67,83,99,115,131,163,195,227,258 };
    const unsigned char extra[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,
                                      3,3,3,3,4,4,4,4,5,5,5,5,0 };
    for (;;) {
        unsigned int symbol = ps_read_symbol(&r);
        if (!r.valid) { sizes[chunk] = 0xffffffffu; return; }
        if (symbol == 256u) break;
        if (symbol < 256u) {
            if (produced >= PS_DEFLATE_CHUNK) { sizes[chunk] = 0xffffffffu; return; }
            plain[produced++] = (unsigned char)symbol;
        } else {
            if (symbol > 285u || !produced) { sizes[chunk] = 0xffffffffu; return; }
            unsigned int index = symbol - 257u, repeat = bases[index] + ps_get(&r, extra[index]);
            if (!r.valid || ps_get(&r, 5) != 0 || !r.valid || repeat > PS_DEFLATE_CHUNK - produced) { sizes[chunk] = 0xffffffffu; return; }
            unsigned char previous = plain[produced - 1];
            while (repeat--) plain[produced++] = previous;
        }
    }
    if (ps_get(&r, 3) != 0 || !r.valid) { sizes[chunk] = 0xffffffffu; return; }
    unsigned int padding = (8u - (r.position & 7u)) & 7u;
    ps_get(&r, padding);
    if (ps_get(&r, 16) != 0 || ps_get(&r, 16) != 0xffffu || !r.valid || r.position != r.bits)
        sizes[chunk] = 0xffffffffu;
    else sizes[chunk] = produced;
}
