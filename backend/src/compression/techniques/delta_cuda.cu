extern "C" __global__ void paraseal_delta(const unsigned char *source,
                                           unsigned char *encoded,
                                           unsigned int length)
{
    unsigned int index = blockIdx.x * blockDim.x + threadIdx.x;
    if (index < length) {
        unsigned char previous = index == 0 ? 0 : source[index - 1];
        encoded[index] = (unsigned char)(source[index] - previous);
    }
}
