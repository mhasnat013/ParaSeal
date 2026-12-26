#ifndef PS_CUDA_DELTA_H
#define PS_CUDA_DELTA_H
#include <stddef.h>
#include <stdint.h>

struct ps_cuda_delta;
struct ps_cuda_delta *ps_cuda_open(size_t capacity);
void ps_cuda_close(struct ps_cuda_delta *gpu);
int ps_cuda_encode(struct ps_cuda_delta *gpu, const uint8_t *plain, uint8_t *encoded, uint32_t length);
int ps_cuda_encode_rle(struct ps_cuda_delta *gpu, const uint8_t *plain, uint8_t *encoded,
                       uint32_t length, uint32_t *packed);
#endif
