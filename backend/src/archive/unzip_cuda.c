#include "archive/zip_single.h"
#include "archive/process_file.h"
#include "compression/techniques/deflate_cuda.h"
#include <zlib.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

enum { CHUNK = 1024, STRIDE = 1184, BATCH = 1024, READ_BUFFER = 65536 };

static uint64_t rd(const uint8_t *p, unsigned bytes)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) value |= (uint64_t)p[i] << (8u * i);
    return value;
}

static int seek(HANDLE input, uint64_t offset)
{
    if (offset > INT64_MAX) return 0;
    LARGE_INTEGER where; where.QuadPart = (LONGLONG)offset;
    return SetFilePointerEx(input, where, NULL, FILE_BEGIN) != 0;
}

static int read_exact(HANDLE input, void *buffer, DWORD length)
{
    DWORD got = 0;
    return ReadFile(input, buffer, length, &got, NULL) && got == length;
}

struct reader { HANDLE file; uint64_t remaining; uint8_t buffer[READ_BUFFER]; size_t position, length; };

static int take(struct reader *r, void *output, size_t length)
{
    uint8_t *dst = output;
    while (length) {
        if (r->position == r->length) {
            if (!r->remaining) return 0;
            DWORD want = r->remaining > sizeof(r->buffer) ? sizeof(r->buffer) : (DWORD)r->remaining, got = 0;
            if (!ReadFile(r->file, r->buffer, want, &got, NULL) || got != want) return 0;
            r->remaining -= got; r->position = 0; r->length = got;
        }
        size_t available = r->length - r->position;
        size_t copy = length < available ? length : available;
        memcpy(dst, r->buffer + r->position, copy);
        dst += copy; r->position += copy; length -= copy;
    }
    return 1;
}

int ps_unzip_cuda_file(HANDLE source, HANDLE output, uint64_t archive_size,
                       ps_progress_callback progress, void *context, struct ps_job_stages *stages)
{
    if (archive_size < 98 || archive_size > INT64_MAX || !seek(source, archive_size - 98)) return PS_UNSUPPORTED;
    uint8_t tail[98];
    if (!read_exact(source, tail, sizeof(tail))) return PS_CORRUPT;
    const uint8_t *loc = tail + 56, *end = loc + 20;
    if (rd(tail, 4) != 0x06064b50u || rd(tail + 4, 8) != 44 || rd(tail + 16, 4) || rd(tail + 20, 4) ||
        rd(tail + 24, 8) != 1 || rd(tail + 32, 8) != 1 || rd(loc, 4) != 0x07064b50u ||
        rd(loc + 4, 4) || rd(loc + 8, 8) != archive_size - 98 || rd(loc + 16, 4) != 1 ||
        rd(end, 4) != 0x06054b50u || rd(end + 4, 2) || rd(end + 6, 2) || rd(end + 20, 2)) return PS_UNSUPPORTED;
    uint64_t central_size = rd(tail + 40, 8), central_offset = rd(tail + 48, 8);
    if (central_offset > archive_size - 98 || central_size != archive_size - 98 - central_offset ||
        central_size < 82 || central_size > 46u + UINT16_MAX + 36u || !seek(source, central_offset)) return PS_CORRUPT;
    uint8_t central[46];
    if (!read_exact(source, central, sizeof(central))) return PS_CORRUPT;
    size_t name_size = (size_t)rd(central + 28, 2);
    if (rd(central, 4) != 0x02014b50u || rd(central + 8, 2) != 0x0800 || rd(central + 10, 2) != 8 ||
        rd(central + 20, 4) != UINT32_MAX || rd(central + 24, 4) != UINT32_MAX || !name_size ||
        rd(central + 30, 2) != 36 || rd(central + 32, 2) || rd(central + 34, 2) || rd(central + 42, 4) != UINT32_MAX ||
        central_size != sizeof(central) + name_size + 36u) return PS_UNSUPPORTED;
    uint8_t *name = malloc(name_size), *local_name = malloc(name_size);
    if (!name || !local_name) { free(name); free(local_name); return PS_MEMORY; }
    uint8_t cextra[36], local[30], lextra[28];
    int status = PS_CORRUPT;
    if (!read_exact(source, name, (DWORD)name_size) || !read_exact(source, cextra, sizeof(cextra))) goto names_done;
    for (size_t i = 0; i < name_size; ++i) if (!name[i] || name[i] == '/' || name[i] == '\\') goto names_done;
    if (rd(cextra, 2) != 1 || rd(cextra + 2, 2) != 24 || rd(cextra + 20, 8) != 0 ||
        rd(cextra + 28, 2) != 0x5350 || rd(cextra + 30, 2) != 4 || memcmp(cextra + 32, "PSG1", 4)) { status = PS_UNSUPPORTED; goto names_done; }
    uint64_t plain_size = rd(cextra + 4, 8), packed = rd(cextra + 12, 8);
    uint32_t expected_crc = (uint32_t)rd(central + 16, 4);
    if (plain_size > INT64_MAX || packed < 5 || !seek(source, 0) || !read_exact(source, local, sizeof(local)) ||
        rd(local, 4) != 0x04034b50u || rd(local + 6, 2) != 0x0800 || rd(local + 8, 2) != 8 ||
        rd(local + 14, 4) != expected_crc || rd(local + 18, 4) != UINT32_MAX || rd(local + 22, 4) != UINT32_MAX ||
        rd(local + 26, 2) != name_size || rd(local + 28, 2) != sizeof(lextra) ||
        !read_exact(source, local_name, (DWORD)name_size) || memcmp(name, local_name, name_size) ||
        !read_exact(source, lextra, sizeof(lextra)) || rd(lextra, 2) != 1 || rd(lextra + 2, 2) != 16 ||
        rd(lextra + 4, 8) != plain_size || rd(lextra + 12, 8) != packed ||
        rd(lextra + 20, 2) != 0x5350 || rd(lextra + 22, 2) != 4 || memcmp(lextra + 24, "PSG1", 4)) goto names_done;
    uint64_t data_offset = 30u + name_size + sizeof(lextra);
    if (data_offset > central_offset || packed != central_offset - data_offset || !seek(source, data_offset)) goto names_done;
    struct ps_deflate_gpu *gpu = ps_deflate_gpu_open(BATCH * CHUNK);
    if (!gpu) { status = PS_UNSUPPORTED; goto names_done; }
    uint8_t *slots = calloc(BATCH, STRIDE), *plain = malloc(BATCH * CHUNK);
    uint32_t *sizes = malloc(BATCH * sizeof(*sizes)), *decoded = malloc(BATCH * sizeof(*decoded));
    if (!slots || !plain || !sizes || !decoded) { status = PS_MEMORY; goto cleanup; }
    struct reader reader = { source, packed, {0}, 0, 0 };
    uint64_t done = 0, chunks_left = plain_size / CHUNK + (plain_size % CHUNK != 0);
    uint32_t crc = (uint32_t)crc32(0L, Z_NULL, 0);
    if (progress && progress(0, plain_size, context)) { status = PS_CANCELLED; goto cleanup; }
    if (stages) { ps_report_stage(stages, PS_STAGE_READ); ps_report_stage(stages, PS_STAGE_TRANSFORM); ps_report_stage(stages, PS_STAGE_WRITE); }
    while (chunks_left) {
        uint32_t count = chunks_left > BATCH ? BATCH : (uint32_t)chunks_left;
        for (uint32_t i = 0; i < count; ++i) {
            uint8_t *chunk = slots + (size_t)i * STRIDE;
            if (!take(&reader, chunk, 15)) goto cleanup;
            uint32_t length = 0;
            for (unsigned j = 0; j < 3; ++j) {
                uint8_t *p = chunk + j * 5u;
                if ((p[0] & 7u) || p[1] || p[2] || p[3] != 0xff || p[4] != 0xff) goto cleanup;
                length |= (uint32_t)(p[0] >> 3) << (j * 5u);
            }
            if (length < 21 || length > STRIDE || !take(&reader, chunk + 15, length - 15)) goto cleanup;
            sizes[i] = length;
        }
        if (!ps_inflate_gpu_run(gpu, slots, sizes, count, plain, BATCH * CHUNK, decoded)) goto cleanup;
        for (uint32_t i = 0; i < count; ++i) {
            uint64_t remaining = plain_size - done;
            DWORD expected = remaining > CHUNK ? CHUNK : (DWORD)remaining;
            if (!expected || decoded[i] != expected) goto cleanup;
            DWORD written = 0;
            if (!WriteFile(output, plain + (size_t)i * CHUNK, expected, &written, NULL) || written != expected) { status = PS_IO; goto cleanup; }
            crc = (uint32_t)crc32(crc, plain + (size_t)i * CHUNK, expected);
            done += expected;
        }
        chunks_left -= count;
        if (progress && progress(done, plain_size, context)) { status = PS_CANCELLED; goto cleanup; }
    }
    uint8_t final[5];
    if (!take(&reader, final, sizeof(final)) || memcmp(final, "\x01\x00\x00\xff\xff", sizeof(final)) ||
        reader.remaining || reader.position != reader.length || done != plain_size || crc != expected_crc) goto cleanup;
    if (stages) ps_report_stage(stages, PS_STAGE_VERIFY);
    status = PS_OK;
cleanup:
    if (plain) SecureZeroMemory(plain, BATCH * CHUNK);
    if (slots) SecureZeroMemory(slots, BATCH * STRIDE);
    free(slots); free(plain); free(sizes); free(decoded); ps_deflate_gpu_close(gpu);
names_done:
    free(name); free(local_name); return status;
}
