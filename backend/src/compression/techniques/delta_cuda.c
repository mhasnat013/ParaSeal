#include "compression/techniques/delta_cuda.h"
#include "compression/techniques/deflate_cuda.h"
#include "paraseal/engine.h"
#include "cuda_delta_image.h"
#include "cuda_rle_image.h"
#include <stdlib.h>
#include <string.h>
#include <windows.h>

typedef int CUresult;
typedef uint64_t CUdeviceptr;
typedef void *CUhandle;

struct ps_cuda_delta {
    HMODULE driver;
    CUhandle context, kernel, rle_kernel;
    CUdeviceptr input, output, segments, sizes;
    uint8_t *host_segments;
    uint32_t *host_sizes;
    size_t capacity, chunks;
    CUresult (WINAPI *destroy)(CUhandle);
    CUresult (WINAPI *upload)(CUdeviceptr, const void *, size_t);
    CUresult (WINAPI *download)(void *, CUdeviceptr, size_t);
    CUresult (WINAPI *launch)(CUhandle, unsigned, unsigned, unsigned, unsigned, unsigned,
                              unsigned, unsigned, CUhandle, void **, void **);
};

static volatile LONG64 finished_blocks;
static volatile LONG64 finished_rle_blocks;
static volatile LONG64 uploaded_bytes, downloaded_bytes;
static volatile LONG64 finished_deflate_chunks;
static volatile LONG64 finished_inflate_chunks;

/* Win64 uses the same representation for every function pointer returned by GetProcAddress. */
#define RESOLVE(target, library, symbol) do { \
    FARPROC address = GetProcAddress(library, symbol); \
    _Static_assert(sizeof(target) == sizeof(address), "CUDA function pointer size"); \
    memcpy(&(target), &address, sizeof(target)); \
} while (0)

static int first_device(HMODULE driver, int *device)
{
    if (!driver) return 0;
    CUresult (WINAPI *init)(unsigned);
    RESOLVE(init, driver, "cuInit");
    CUresult (WINAPI *count)(int *);
    RESOLVE(count, driver, "cuDeviceGetCount");
    CUresult (WINAPI *get_device)(int *, int);
    RESOLVE(get_device, driver, "cuDeviceGet");
    CUresult (WINAPI *attribute)(int *, int, int);
    RESOLVE(attribute, driver, "cuDeviceGetAttribute");
    int total, major;
    if (!init || !count || !get_device || !attribute || init(0) || count(&total)) return 0;
    for (int index = 0; index < total; ++index)
        if (!get_device(device, index) && !attribute(&major, 75, *device) && major >= 5) return 1;
    return 0;
}

int PS_CALL ps_cuda_available(void)
{
    HMODULE driver = LoadLibraryExW(L"nvcuda.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    int device;
    int available = first_device(driver, &device);
    if (driver) FreeLibrary(driver);
    return available;
}

uint64_t PS_CALL ps_cuda_completed_blocks(void)
{
    return (uint64_t)InterlockedCompareExchange64(&finished_blocks, 0, 0);
}

uint64_t PS_CALL ps_cuda_rle_completed_blocks(void)
{
    return (uint64_t)InterlockedCompareExchange64(&finished_rle_blocks, 0, 0);
}

uint64_t PS_CALL ps_cuda_uploaded_bytes(void)
{
    return (uint64_t)InterlockedCompareExchange64(&uploaded_bytes, 0, 0);
}

uint64_t PS_CALL ps_cuda_downloaded_bytes(void)
{
    return (uint64_t)InterlockedCompareExchange64(&downloaded_bytes, 0, 0);
}

uint64_t PS_CALL ps_cuda_deflate_completed_chunks(void)
{
    return (uint64_t)InterlockedCompareExchange64(&finished_deflate_chunks, 0, 0);
}

void ps_cuda_note_deflate(size_t uploaded, size_t downloaded, uint32_t chunks)
{
    InterlockedAdd64(&uploaded_bytes, (LONG64)uploaded);
    InterlockedAdd64(&downloaded_bytes, (LONG64)downloaded);
    InterlockedAdd64(&finished_deflate_chunks, (LONG64)chunks);
}

uint64_t PS_CALL ps_cuda_inflate_completed_chunks(void)
{
    return (uint64_t)InterlockedCompareExchange64(&finished_inflate_chunks, 0, 0);
}

void ps_cuda_note_inflate(size_t uploaded, size_t downloaded, uint32_t chunks)
{
    InterlockedAdd64(&uploaded_bytes, (LONG64)uploaded);
    InterlockedAdd64(&downloaded_bytes, (LONG64)downloaded);
    InterlockedAdd64(&finished_inflate_chunks, (LONG64)chunks);
}

static CUresult upload_counted(struct ps_cuda_delta *gpu, CUdeviceptr dst, const void *src, size_t length)
{
    CUresult result = gpu->upload(dst, src, length);
    if (!result) InterlockedAdd64(&uploaded_bytes, (LONG64)length);
    return result;
}

static CUresult download_counted(struct ps_cuda_delta *gpu, void *dst, CUdeviceptr src, size_t length)
{
    CUresult result = gpu->download(dst, src, length);
    if (!result) InterlockedAdd64(&downloaded_bytes, (LONG64)length);
    return result;
}

struct ps_cuda_delta *ps_cuda_open(size_t capacity)
{
    struct ps_cuda_delta *gpu = calloc(1, sizeof(*gpu));
    if (!gpu) return NULL;
    gpu->driver = LoadLibraryExW(L"nvcuda.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    int device;
    if (!first_device(gpu->driver, &device)) goto fail;
    CUresult (WINAPI *create)(CUhandle *, unsigned, int);
    RESOLVE(create, gpu->driver, "cuCtxCreate_v2");
    CUresult (WINAPI *load)(CUhandle *, const void *);
    RESOLVE(load, gpu->driver, "cuModuleLoadData");
    CUresult (WINAPI *function)(CUhandle *, CUhandle, const char *);
    RESOLVE(function, gpu->driver, "cuModuleGetFunction");
    CUresult (WINAPI *allocate)(CUdeviceptr *, size_t);
    RESOLVE(allocate, gpu->driver, "cuMemAlloc_v2");
    RESOLVE(gpu->destroy, gpu->driver, "cuCtxDestroy_v2");
    RESOLVE(gpu->upload, gpu->driver, "cuMemcpyHtoD_v2");
    RESOLVE(gpu->download, gpu->driver, "cuMemcpyDtoH_v2");
    RESOLVE(gpu->launch, gpu->driver, "cuLaunchKernel");
    CUhandle module;
    if (!create || !load || !function || !allocate || !gpu->destroy ||
        !gpu->upload || !gpu->download || !gpu->launch ||
        create(&gpu->context, 0, device) || load(&module, ps_cuda_delta_image) ||
        function(&gpu->kernel, module, "paraseal_delta") ||
        allocate(&gpu->input, capacity) || allocate(&gpu->output, capacity)) goto fail;
    gpu->capacity = capacity;
    gpu->chunks = (capacity + 127u) / 128u;
    CUhandle rle_module = NULL;
    char rle_image[sizeof(ps_cuda_rle_image_1) + sizeof(ps_cuda_rle_image_2) - 1u];
    memcpy(rle_image, ps_cuda_rle_image_1, sizeof(ps_cuda_rle_image_1) - 1u);
    memcpy(rle_image + sizeof(ps_cuda_rle_image_1) - 1u, ps_cuda_rle_image_2, sizeof(ps_cuda_rle_image_2));
    if (gpu->chunks && !load(&rle_module, rle_image) &&
        !function(&gpu->rle_kernel, rle_module, "paraseal_rle_segments") &&
        !allocate(&gpu->segments, gpu->chunks * 129u) &&
        !allocate(&gpu->sizes, gpu->chunks * sizeof(uint32_t))) {
        gpu->host_segments = malloc(gpu->chunks * 129u);
        gpu->host_sizes = malloc(gpu->chunks * sizeof(uint32_t));
        if (!gpu->host_segments || !gpu->host_sizes) gpu->rle_kernel = NULL;
    } else gpu->rle_kernel = NULL;
    return gpu;

fail:
    ps_cuda_close(gpu);
    return NULL;
}

void ps_cuda_close(struct ps_cuda_delta *gpu)
{
    if (!gpu) return;
    if (gpu->context) gpu->destroy(gpu->context);
    if (gpu->driver) FreeLibrary(gpu->driver);
    if (gpu->host_segments) SecureZeroMemory(gpu->host_segments, gpu->chunks * 129u);
    if (gpu->host_sizes) SecureZeroMemory(gpu->host_sizes, gpu->chunks * sizeof(uint32_t));
    free(gpu->host_segments);
    free(gpu->host_sizes);
    free(gpu);
}

int ps_cuda_encode_rle(struct ps_cuda_delta *gpu, const uint8_t *plain, uint8_t *encoded,
                       uint32_t length, uint32_t *packed)
{
    if (!gpu || !gpu->rle_kernel || !plain || !encoded || !packed || !length || length > gpu->capacity) return 0;
    uint32_t chunks = (length + 127u) / 128u;
    void *delta_args[] = { &gpu->input, &gpu->output, &length };
    void *rle_args[] = { &gpu->output, &gpu->segments, &gpu->sizes, &length };
    if (upload_counted(gpu, gpu->input, plain, length) ||
        gpu->launch(gpu->kernel, (length + 127u) / 128u, 1, 1, 128, 1, 1, 0, NULL, delta_args, NULL) ||
        gpu->launch(gpu->rle_kernel, (chunks + 127u) / 128u, 1, 1, 128, 1, 1, 0, NULL, rle_args, NULL) ||
        download_counted(gpu, gpu->host_sizes, gpu->sizes, (size_t)chunks * sizeof(uint32_t)) ||
        download_counted(gpu, gpu->host_segments, gpu->segments, (size_t)chunks * 129u)) return 0;
    uint32_t total = 0;
    for (uint32_t i = 0; i < chunks; ++i) {
        if (gpu->host_sizes[i] == 0 || gpu->host_sizes[i] > 129u) return 0;
        total += gpu->host_sizes[i];
    }
    *packed = total < length ? total : 0;
    if (*packed) {
        uint32_t position = 0;
        for (uint32_t i = 0; i < chunks; ++i) {
            memcpy(encoded + position, gpu->host_segments + (size_t)i * 129u, gpu->host_sizes[i]);
            position += gpu->host_sizes[i];
        }
    }
    InterlockedIncrement64(&finished_blocks);
    InterlockedIncrement64(&finished_rle_blocks);
    return 1;
}

int ps_cuda_encode(struct ps_cuda_delta *gpu, const uint8_t *plain, uint8_t *encoded, uint32_t length)
{
    void *arguments[] = { &gpu->input, &gpu->output, &length };
    if (upload_counted(gpu, gpu->input, plain, length) ||
        gpu->launch(gpu->kernel, (length + 127) / 128, 1, 1, 128, 1, 1, 0, NULL, arguments, NULL) ||
        download_counted(gpu, encoded, gpu->output, length)) return 0;
    InterlockedIncrement64(&finished_blocks);
    return 1;
}
