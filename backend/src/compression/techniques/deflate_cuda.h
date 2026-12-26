#ifndef PS_DEFLATE_CUDA_H
#define PS_DEFLATE_CUDA_H
#include <stddef.h>
#include <stdint.h>

struct ps_deflate_gpu;
struct ps_deflate_gpu *ps_deflate_gpu_open(size_t capacity);
void ps_deflate_gpu_close(struct ps_deflate_gpu *gpu);
int ps_deflate_gpu_run(struct ps_deflate_gpu *gpu, const uint8_t *source, uint32_t length,
                       uint8_t *output, size_t output_capacity, size_t *written);
int ps_inflate_gpu_run(struct ps_deflate_gpu *gpu, const uint8_t *chunks, const uint32_t *sizes,
                       uint32_t count, uint8_t *output, size_t output_capacity, uint32_t *decoded_sizes);
void ps_cuda_note_deflate(size_t uploaded, size_t downloaded, uint32_t chunks);
void ps_cuda_note_inflate(size_t uploaded, size_t downloaded, uint32_t chunks);
#endif
