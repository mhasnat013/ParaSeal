#include "archive/zip_single.h"
#include "archive/process_file.h"
#include "compression/techniques/deflate_cuda.h"
#include "filesystem/path.h"
#include <zlib.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

enum { GPU_BATCH = 1024 * 1024, GPU_CHUNK = 1024, GPU_STRIDE = 1184 };

static void le(uint8_t *p, uint64_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) p[i] = (uint8_t)(value >> (8u * i));
}

static int put(HANDLE output, const void *data, DWORD length)
{
    DWORD written = 0;
    return WriteFile(output, data, length, &written, NULL) && written == length;
}

static int seek(HANDLE output, uint64_t offset)
{
    if (offset > INT64_MAX) return 0;
    LARGE_INTEGER position; position.QuadPart = (LONGLONG)offset;
    return SetFilePointerEx(output, position, NULL, FILE_BEGIN) != 0;
}

int ps_zip_cuda_file(HANDLE source, HANDLE output, const WCHAR *source_path, uint64_t source_size,
                     ps_progress_callback progress, void *context, struct ps_job_stages *stages)
{
    if (source_size > INT64_MAX) return PS_UNSUPPORTED;
    const WCHAR *base = wcsrchr(source_path, L'\\');
    char *name = ps_utf8_name(base ? base + 1 : source_path);
    if (!name) return PS_MEMORY;
    size_t name_size = strlen(name);
    if (!name_size || name_size > UINT16_MAX) { free(name); return PS_UNSUPPORTED; }
    struct ps_deflate_gpu *gpu = ps_deflate_gpu_open(GPU_BATCH);
    if (!gpu) { free(name); return PS_UNSUPPORTED; }
    size_t output_capacity = (GPU_BATCH / GPU_CHUNK) * GPU_STRIDE;
    uint8_t *input = malloc(GPU_BATCH), *encoded = malloc(output_capacity), *verified = malloc(GPU_BATCH + 1u);
    if (!input || !encoded || !verified) { free(input); free(encoded); free(verified); ps_deflate_gpu_close(gpu); free(name); return PS_MEMORY; }
    z_stream verifier = { 0 };
    int verifier_ready = inflateInit2(&verifier, -MAX_WBITS) == Z_OK;
    LARGE_INTEGER position = { 0 };
    int status = PS_IO;
    if (!verifier_ready) goto done;
    if (!SetFilePointerEx(output, position, &position, FILE_CURRENT) || position.QuadPart < 0) goto done;
    uint64_t local_offset = (uint64_t)position.QuadPart;
    uint8_t header[30] = { 0 }, extra[28] = { 0 };
    le(header, 0x04034b50u, 4); le(header + 4, 45, 2); le(header + 6, 0x0800, 2); le(header + 8, 8, 2);
    le(header + 18, UINT32_MAX, 4); le(header + 22, UINT32_MAX, 4);
    le(header + 26, name_size, 2); le(header + 28, sizeof(extra), 2);
    le(extra, 1, 2); le(extra + 2, 16, 2); le(extra + 4, source_size, 8);
    le(extra + 20, 0x5350u, 2); le(extra + 22, 4, 2); memcpy(extra + 24, "PSG1", 4);
    if (!put(output, header, sizeof(header)) || !put(output, name, (DWORD)name_size) || !put(output, extra, sizeof(extra))) goto done;
    uint64_t done_bytes = 0, packed = 0;
    uint32_t crc = (uint32_t)crc32(0L, Z_NULL, 0);
    if (progress && progress(0, source_size, context)) { status = PS_CANCELLED; goto done; }
    if (stages) { ps_report_stage(stages, PS_STAGE_READ); ps_report_stage(stages, PS_STAGE_TRANSFORM); ps_report_stage(stages, PS_STAGE_WRITE); }
    while (done_bytes < source_size) {
        DWORD want = source_size - done_bytes > GPU_BATCH ? GPU_BATCH : (DWORD)(source_size - done_bytes), got = 0;
        if (!ReadFile(source, input, want, &got, NULL) || got != want) goto done;
        crc = (uint32_t)crc32(crc, input, got);
        size_t made = 0;
        if (!ps_deflate_gpu_run(gpu, input, got, encoded, output_capacity, &made) || made > UINT32_MAX ||
            packed > (uint64_t)INT64_MAX - made) goto done;
        /* Do not publish experimental GPU output unless the CPU decoder reproduces the input. */
        verifier.next_in = encoded; verifier.avail_in = (uInt)made;
        verifier.next_out = verified; verifier.avail_out = got + 1u;
        while (verifier.avail_in) {
            uInt old_in = verifier.avail_in, old_out = verifier.avail_out;
            if (inflate(&verifier, Z_NO_FLUSH) != Z_OK ||
                (old_in == verifier.avail_in && old_out == verifier.avail_out)) goto done;
        }
        if ((size_t)(verifier.next_out - verified) != got || memcmp(input, verified, got) != 0 ||
            !put(output, encoded, (DWORD)made)) goto done;
        packed += made; done_bytes += got;
        if (progress && progress(done_bytes, source_size, context)) { status = PS_CANCELLED; goto done; }
    }
    const uint8_t final_block[5] = { 1, 0, 0, 0xff, 0xff };
    verifier.next_in = (Bytef *)final_block; verifier.avail_in = sizeof(final_block);
    verifier.next_out = verified; verifier.avail_out = GPU_BATCH + 1u;
    if (inflate(&verifier, Z_FINISH) != Z_STREAM_END || verifier.avail_in || verifier.next_out != verified) goto done;
    if (packed > (uint64_t)INT64_MAX - sizeof(final_block) || !put(output, final_block, sizeof(final_block))) goto done;
    packed += sizeof(final_block);
    if (stages) ps_report_stage(stages, PS_STAGE_VERIFY);
    position.QuadPart = 0;
    if (!SetFilePointerEx(output, position, &position, FILE_CURRENT) || position.QuadPart < 0) goto done;
    uint64_t central_offset = (uint64_t)position.QuadPart;
    uint8_t central[46] = { 0 }, central_extra[36] = { 0 };
    le(central, 0x02014b50u, 4); le(central + 4, 45, 2); le(central + 6, 45, 2);
    le(central + 8, 0x0800, 2); le(central + 10, 8, 2); le(central + 16, crc, 4);
    le(central + 20, UINT32_MAX, 4); le(central + 24, UINT32_MAX, 4);
    le(central + 28, name_size, 2); le(central + 30, sizeof(central_extra), 2); le(central + 42, UINT32_MAX, 4);
    le(central_extra, 1, 2); le(central_extra + 2, 24, 2); le(central_extra + 4, source_size, 8);
    le(central_extra + 12, packed, 8); le(central_extra + 20, local_offset, 8);
    le(central_extra + 28, 0x5350u, 2); le(central_extra + 30, 4, 2); memcpy(central_extra + 32, "PSG1", 4);
    uint64_t central_size = sizeof(central) + name_size + sizeof(central_extra);
    if (!put(output, central, sizeof(central)) || !put(output, name, (DWORD)name_size) ||
        !put(output, central_extra, sizeof(central_extra)) || central_offset > (uint64_t)INT64_MAX - central_size) goto done;
    uint8_t end64[56] = { 0 }, locator[20] = { 0 }, end[22] = { 0 };
    le(end64, 0x06064b50u, 4); le(end64 + 4, 44, 8); le(end64 + 12, 45, 2); le(end64 + 14, 45, 2);
    le(end64 + 24, 1, 8); le(end64 + 32, 1, 8); le(end64 + 40, central_size, 8); le(end64 + 48, central_offset, 8);
    le(locator, 0x07064b50u, 4); le(locator + 8, central_offset + central_size, 8); le(locator + 16, 1, 4);
    le(end, 0x06054b50u, 4); le(end + 8, UINT16_MAX, 2); le(end + 10, UINT16_MAX, 2);
    le(end + 12, UINT32_MAX, 4); le(end + 16, UINT32_MAX, 4);
    if (!put(output, end64, sizeof(end64)) || !put(output, locator, sizeof(locator)) || !put(output, end, sizeof(end))) goto done;
    position.QuadPart = 0;
    if (!SetFilePointerEx(output, position, &position, FILE_CURRENT) || position.QuadPart < 0) goto done;
    uint64_t finish = (uint64_t)position.QuadPart;
    uint8_t checksum[4]; le(checksum, crc, sizeof(checksum));
    le(extra + 12, packed, 8);
    if (!seek(output, local_offset + 14) || !put(output, checksum, sizeof(checksum)) ||
        !seek(output, local_offset + sizeof(header) + name_size) || !put(output, extra, sizeof(extra)) || !seek(output, finish)) goto done;
    status = PS_OK;
done:
    if (verifier_ready) inflateEnd(&verifier);
    SecureZeroMemory(input, GPU_BATCH); SecureZeroMemory(encoded, output_capacity); SecureZeroMemory(verified, GPU_BATCH + 1u);
    free(input); free(encoded); free(verified); ps_deflate_gpu_close(gpu); free(name);
    return status;
}
