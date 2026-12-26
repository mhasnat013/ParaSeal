#include "compression/techniques/deflate_cuda.h"
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "cuda_deflate_image.h"

typedef int CUresult;
typedef uint64_t CUdeviceptr;
typedef void *CUhandle;
enum { CHUNK = 1024, STRIDE = 1184 };

struct ps_deflate_gpu {
    HMODULE driver;
    CUhandle context, kernel, inflate_kernel;
    CUdeviceptr input, chunks, lengths;
    uint8_t *host_chunks;
    uint32_t *host_lengths;
    size_t capacity, count;
    CUresult (WINAPI *destroy)(CUhandle);
    CUresult (WINAPI *upload)(CUdeviceptr, const void *, size_t);
    CUresult (WINAPI *download)(void *, CUdeviceptr, size_t);
    CUresult (WINAPI *launch)(CUhandle, unsigned, unsigned, unsigned, unsigned, unsigned,
                              unsigned, unsigned, CUhandle, void **, void **);
};

#define RESOLVE(target, library, symbol) do { \
    FARPROC address = GetProcAddress(library, symbol); \
    _Static_assert(sizeof(target) == sizeof(address), "CUDA function pointer size"); \
    memcpy(&(target), &address, sizeof(target)); \
} while (0)

void ps_deflate_gpu_close(struct ps_deflate_gpu *gpu)
{
    if (!gpu) return;
    if (gpu->context && gpu->destroy) gpu->destroy(gpu->context);
    if (gpu->driver) FreeLibrary(gpu->driver);
    if (gpu->host_chunks) SecureZeroMemory(gpu->host_chunks, gpu->count * STRIDE);
    free(gpu->host_chunks);
    free(gpu->host_lengths);
    free(gpu);
}

struct ps_deflate_gpu *ps_deflate_gpu_open(size_t capacity)
{
    if (!capacity || capacity > UINT32_MAX || capacity > SIZE_MAX - (CHUNK - 1)) return NULL;
    struct ps_deflate_gpu *gpu = calloc(1, sizeof(*gpu));
    if (!gpu) return NULL;
    gpu->capacity = capacity;
    gpu->count = (capacity + CHUNK - 1) / CHUNK;
    if (gpu->count > SIZE_MAX / STRIDE || gpu->count > SIZE_MAX / sizeof(uint32_t)) goto fail;
    gpu->driver = LoadLibraryExW(L"nvcuda.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!gpu->driver) goto fail;
    CUresult (WINAPI *init)(unsigned), (WINAPI *count)(int *), (WINAPI *device_get)(int *, int);
    CUresult (WINAPI *attribute)(int *, int, int), (WINAPI *create)(CUhandle *, unsigned, int);
    CUresult (WINAPI *load)(CUhandle *, const void *), (WINAPI *function)(CUhandle *, CUhandle, const char *);
    CUresult (WINAPI *allocate)(CUdeviceptr *, size_t);
    RESOLVE(init, gpu->driver, "cuInit"); RESOLVE(count, gpu->driver, "cuDeviceGetCount");
    RESOLVE(device_get, gpu->driver, "cuDeviceGet"); RESOLVE(attribute, gpu->driver, "cuDeviceGetAttribute");
    RESOLVE(create, gpu->driver, "cuCtxCreate_v2"); RESOLVE(load, gpu->driver, "cuModuleLoadData");
    RESOLVE(function, gpu->driver, "cuModuleGetFunction"); RESOLVE(allocate, gpu->driver, "cuMemAlloc_v2");
    RESOLVE(gpu->destroy, gpu->driver, "cuCtxDestroy_v2"); RESOLVE(gpu->upload, gpu->driver, "cuMemcpyHtoD_v2");
    RESOLVE(gpu->download, gpu->driver, "cuMemcpyDtoH_v2"); RESOLVE(gpu->launch, gpu->driver, "cuLaunchKernel");
    if (!init || !count || !device_get || !attribute || !create || !load || !function || !allocate ||
        !gpu->destroy || !gpu->upload || !gpu->download || !gpu->launch) goto fail;
    int total = 0, device = -1, major = 0;
    if (init(0) || count(&total)) goto fail;
    for (int index = 0; index < total; ++index) {
        int candidate;
        if (!device_get(&candidate, index) && !attribute(&major, 75, candidate) && major >= 5) { device = candidate; break; }
    }
    if (device < 0 || create(&gpu->context, 0, device)) goto fail;
    size_t image_size = 1;
    for (size_t i = 0; ps_deflate_image[i]; ++i) image_size += strlen(ps_deflate_image[i]);
    char *image = malloc(image_size);
    if (!image) goto fail;
    size_t position = 0;
    for (size_t i = 0; ps_deflate_image[i]; ++i) {
        size_t length = strlen(ps_deflate_image[i]);
        memcpy(image + position, ps_deflate_image[i], length); position += length;
    }
    image[position] = 0;
    CUhandle module = NULL;
    int loaded = !load(&module, image) && !function(&gpu->kernel, module, "paraseal_deflate_chunks") &&
                 !function(&gpu->inflate_kernel, module, "paraseal_inflate_chunks");
    free(image);
    if (!loaded || allocate(&gpu->input, capacity) || allocate(&gpu->chunks, gpu->count * STRIDE) ||
        allocate(&gpu->lengths, gpu->count * sizeof(uint32_t))) goto fail;
    gpu->host_chunks = malloc(gpu->count * STRIDE);
    gpu->host_lengths = malloc(gpu->count * sizeof(uint32_t));
    if (!gpu->host_chunks || !gpu->host_lengths) goto fail;
    return gpu;
fail:
    ps_deflate_gpu_close(gpu);
    return NULL;
}

int ps_deflate_gpu_run(struct ps_deflate_gpu *gpu, const uint8_t *source, uint32_t length,
                       uint8_t *output, size_t output_capacity, size_t *written)
{
    if (!gpu || !source || !output || !written || !length || length > gpu->capacity) return 0;
    uint32_t count = (length - 1u) / CHUNK + 1u;
    void *args[] = { &gpu->input, &gpu->chunks, &gpu->lengths, &length };
    size_t chunk_bytes = (size_t)count * STRIDE, length_bytes = (size_t)count * sizeof(uint32_t);
    if (gpu->upload(gpu->input, source, length) ||
        gpu->launch(gpu->kernel, (count + 127u) / 128u, 1, 1, 128, 1, 1, 0, NULL, args, NULL) ||
        gpu->download(gpu->host_lengths, gpu->lengths, length_bytes) ||
        gpu->download(gpu->host_chunks, gpu->chunks, chunk_bytes)) return 0;
    size_t position = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t amount = gpu->host_lengths[i];
        if (!amount || amount > STRIDE || amount > output_capacity - position) return 0;
        memcpy(output + position, gpu->host_chunks + (size_t)i * STRIDE, amount);
        position += amount;
    }
    *written = position;
    ps_cuda_note_deflate(length, chunk_bytes + length_bytes, count);
    return 1;
}

int ps_inflate_gpu_run(struct ps_deflate_gpu *gpu, const uint8_t *chunks, const uint32_t *sizes,
                       uint32_t count, uint8_t *output, size_t output_capacity, uint32_t *decoded_sizes)
{
    if (!gpu || !chunks || !sizes || !output || !decoded_sizes || !count || count > gpu->count ||
        (size_t)count * CHUNK > output_capacity || (size_t)count * CHUNK > gpu->capacity) return 0;
    size_t input_bytes = (size_t)count * STRIDE, size_bytes = (size_t)count * sizeof(uint32_t);
    size_t output_bytes = (size_t)count * CHUNK;
    void *args[] = { &gpu->chunks, &gpu->lengths, &gpu->input, &count };
    if (gpu->upload(gpu->chunks, chunks, input_bytes) || gpu->upload(gpu->lengths, sizes, size_bytes) ||
        gpu->launch(gpu->inflate_kernel, (count + 127u) / 128u, 1, 1, 128, 1, 1, 0, NULL, args, NULL) ||
        gpu->download(decoded_sizes, gpu->lengths, size_bytes) || gpu->download(output, gpu->input, output_bytes)) return 0;
    for (uint32_t i = 0; i < count; ++i) if (decoded_sizes[i] == UINT32_MAX || decoded_sizes[i] > CHUNK) return 0;
    ps_cuda_note_inflate(input_bytes + size_bytes, output_bytes + size_bytes, count);
    return 1;
}
