#include "archive/zip_single.h"
#include "archive/process_file.h"
#include "filesystem/path.h"
#include <zlib.h>
#include <stdlib.h>
#include <string.h>

static int put(HANDLE out, const void *p, DWORD n)
{
    DWORD written = 0;
    return WriteFile(out, p, n, &written, NULL) && written == n;
}

static void le(uint8_t *p, uint32_t v, unsigned n)
{
    for (unsigned i = 0; i < n; ++i) p[i] = (uint8_t)(v >> (8u * i));
}

static uint32_t rdle(const uint8_t *p, unsigned n)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < n; ++i) value |= (uint32_t)p[i] << (8u * i);
    return value;
}

static int seek_to(HANDLE h, uint64_t offset)
{
    LARGE_INTEGER where; where.QuadPart = (LONGLONG)offset;
    return SetFilePointerEx(h, where, NULL, FILE_BEGIN) != 0;
}

static int read_exact(HANDLE h, void *p, DWORD n)
{
    DWORD got = 0;
    return ReadFile(h, p, n, &got, NULL) && got == n;
}

int ps_unzip_single_file(HANDLE source, HANDLE destination, uint64_t archive_size,
                         ps_progress_callback progress, void *context, struct ps_job_stages *stages)
{
    if (archive_size < 22 || archive_size > UINT32_MAX) return PS_CORRUPT;
    uint32_t tail_size = archive_size > 65557 ? 65557u : (uint32_t)archive_size;
    uint8_t *tail = malloc(tail_size);
    if (!tail) return PS_MEMORY;
    int status = PS_CORRUPT;
    if (!seek_to(source, archive_size - tail_size) || !read_exact(source, tail, tail_size)) { free(tail); return PS_IO; }
    int eocd = -1;
    for (int i = (int)tail_size - 22; i >= 0; --i)
        if (rdle(tail + i, 4) == 0x06054b50u && (uint32_t)i + 22u + rdle(tail + i + 20, 2) == tail_size) { eocd = i; break; }
    if (eocd < 0) { free(tail); return PS_CORRUPT; }
    const uint8_t *end = tail + eocd;
    uint16_t entries = (uint16_t)rdle(end + 10, 2);
    uint32_t csize = rdle(end + 12, 4), coff = rdle(end + 16, 4);
    if (entries != 1 || rdle(end + 4, 2) || rdle(end + 6, 2) || csize < 46 ||
        (uint64_t)coff + csize > archive_size - tail_size + (uint32_t)eocd) { free(tail); return PS_UNSUPPORTED; }
    free(tail);
    if (!seek_to(source, coff)) return PS_IO;
    uint8_t cd[46];
    if (!read_exact(source, cd, sizeof(cd))) return PS_CORRUPT;
    if (rdle(cd, 4) != 0x02014b50u || (rdle(cd + 8, 2) & 1u)) return PS_CORRUPT;
    uint16_t method = (uint16_t)rdle(cd + 10, 2), name_n = (uint16_t)rdle(cd + 28, 2);
    uint16_t extra_n = (uint16_t)rdle(cd + 30, 2), comment_n = (uint16_t)rdle(cd + 32, 2);
    uint32_t crc_expected = rdle(cd + 16, 4), packed = rdle(cd + 20, 4), plain_size = rdle(cd + 24, 4);
    uint32_t local = rdle(cd + 42, 4);
    if ((method != 0 && method != 8) || plain_size > 0x7fffffffu || packed > archive_size || name_n == 0) return PS_UNSUPPORTED;
    if ((uint64_t)coff + 46u + name_n + extra_n + comment_n > archive_size ||
        !seek_to(source, (uint64_t)coff + 46u + name_n - 1u)) return PS_CORRUPT;
    BYTE last_name_char;
    if (!read_exact(source, &last_name_char, 1)) return PS_CORRUPT;
    if (last_name_char == '/' || last_name_char == '\\') return PS_UNSUPPORTED;
    if (!seek_to(source, local)) return PS_IO;
    uint8_t lh[30];
    if (!read_exact(source, lh, sizeof(lh)) || rdle(lh, 4) != 0x04034b50u) return PS_CORRUPT;
    uint16_t local_name = (uint16_t)rdle(lh + 26, 2), local_extra = (uint16_t)rdle(lh + 28, 2);
    uint64_t data_at = (uint64_t)local + 30u + local_name + local_extra;
    if (data_at + packed > archive_size || !seek_to(source, data_at)) return PS_CORRUPT;
    uint8_t *in = malloc(65536), *out = malloc(65536);
    if (!in || !out) { free(in); free(out); return PS_MEMORY; }
    z_stream z = { 0 };
    if (method == 8 && inflateInit2(&z, -MAX_WBITS) != Z_OK) { free(in); free(out); return PS_IO; }
    uint32_t remaining = packed, crc = crc32(0L, Z_NULL, 0), emitted = 0;
    int zr = Z_OK;
    if (progress && progress(0, plain_size, context)) status = PS_CANCELLED;
    else status = PS_OK;
    if (status == PS_OK && stages) {
        ps_report_stage(stages, PS_STAGE_READ);
        ps_report_stage(stages, PS_STAGE_TRANSFORM);
        ps_report_stage(stages, PS_STAGE_WRITE);
    }
    while (status == PS_OK && (remaining || (method == 8 && zr != Z_STREAM_END))) {
        DWORD take = remaining > 65536u ? 65536u : remaining;
        if (take && !read_exact(source, in, take)) { status = PS_IO; break; }
        remaining -= take;
        if (method == 0) {
            if (take && !put(destination, in, take)) { status = PS_IO; break; }
            crc = crc32(crc, in, take); emitted += take;
        } else {
            z.next_in = in; z.avail_in = take;
            do {
                z.next_out = out; z.avail_out = 65536;
                zr = inflate(&z, Z_NO_FLUSH);
                DWORD made = 65536u - z.avail_out;
                if (zr != Z_OK && zr != Z_STREAM_END) { status = PS_CORRUPT; break; }
                if ((uint64_t)emitted + made > plain_size) { status = PS_CORRUPT; break; }
                if (made && !put(destination, out, made)) { status = PS_IO; break; }
                crc = crc32(crc, out, made); emitted += made;
                if (!made && !z.avail_in && zr != Z_STREAM_END && remaining == 0) { status = PS_CORRUPT; break; }
            } while (z.avail_in || (z.avail_out == 0 && zr != Z_STREAM_END));
            if (status != PS_OK || (zr == Z_STREAM_END && (z.avail_in || remaining))) { if (status == PS_OK) status = PS_CORRUPT; break; }
        }
        if (progress && progress(emitted, plain_size, context)) { status = PS_CANCELLED; break; }
    }
    if (method == 8) inflateEnd(&z);
    free(in); free(out);
    if (status == PS_OK && stages) ps_report_stage(stages, PS_STAGE_VERIFY);
    if (status == PS_OK && (emitted != plain_size || crc != crc_expected)) status = PS_CORRUPT;
    (void)extra_n; (void)comment_n;
    return status;
}

/* First ZIP implementation: interoperable single-file ZIP/Deflate, bounded memory. */
int ps_zip_single_file(HANDLE source, HANDLE destination, const WCHAR *source_path,
                       uint64_t source_size, int level, ps_progress_callback progress, void *context,
                       struct ps_job_stages *stages)
{
    if (source_size > UINT32_MAX || level < 1 || level > 9) return PS_UNSUPPORTED;
    const WCHAR *base = wcsrchr(source_path, L'\\');
    base = base ? base + 1 : source_path;
    char *name = ps_utf8_name(base);
    if (!name) return PS_MEMORY;
    size_t name_size = strlen(name);
    if (name_size == 0 || name_size > UINT16_MAX) { free(name); return PS_UNSUPPORTED; }

    LARGE_INTEGER start = { 0 };
    if (!SetFilePointerEx(destination, start, &start, FILE_CURRENT)) { free(name); return PS_IO; }
    uint32_t local_offset = (uint32_t)start.QuadPart;
    uint8_t header[30] = { 0 };
    le(header, 0x04034b50u, 4); le(header + 4, 20, 2); le(header + 6, 0x0800, 2);
    le(header + 8, 8, 2); le(header + 26, (uint32_t)name_size, 2);
    if (!put(destination, header, sizeof(header)) || !put(destination, name, (DWORD)name_size)) {
        free(name); return PS_IO;
    }

    z_stream z = { 0 };
    if (deflateInit2(&z, level, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        free(name); return PS_IO;
    }
    uint8_t input[65536], output[65536];
    uint64_t done = 0;
    uint32_t crc = crc32(0L, Z_NULL, 0), compressed = 0;
    int result = PS_OK;
    if (progress && progress(0, source_size, context)) { deflateEnd(&z); free(name); return PS_CANCELLED; }
    if (stages) {
        ps_report_stage(stages, PS_STAGE_READ);
        ps_report_stage(stages, PS_STAGE_TRANSFORM);
        ps_report_stage(stages, PS_STAGE_WRITE);
    }
    do {
        DWORD got = 0;
        DWORD want = source_size - done > sizeof(input) ? (DWORD)sizeof(input) : (DWORD)(source_size - done);
        if (want && (!ReadFile(source, input, want, &got, NULL) || got != want)) { result = PS_IO; break; }
        done += got;
        crc = crc32(crc, input, got);
        z.next_in = input; z.avail_in = got;
        int flush = done == source_size ? Z_FINISH : Z_NO_FLUSH;
        do {
            z.next_out = output; z.avail_out = sizeof(output);
            int zr = deflate(&z, flush);
            if (zr != Z_OK && zr != Z_STREAM_END) { result = PS_IO; break; }
            DWORD made = (DWORD)(sizeof(output) - z.avail_out);
            if (made && (!put(destination, output, made) || UINT32_MAX - compressed < made)) { result = PS_IO; break; }
            compressed += made;
            if (zr == Z_STREAM_END) break;
        } while (z.avail_in || z.avail_out == 0 || flush == Z_FINISH);
        if (result != PS_OK) break;
        if (progress && progress(done, source_size, context)) { result = PS_CANCELLED; break; }
    } while (done < source_size || (source_size == 0 && z.total_out == 0));
    deflateEnd(&z);
    if (result != PS_OK) { free(name); return result; }
    if (stages) ps_report_stage(stages, PS_STAGE_VERIFY);

    LARGE_INTEGER end = { 0 };
    if (!SetFilePointerEx(destination, end, &end, FILE_CURRENT) || end.QuadPart > UINT32_MAX) { free(name); return PS_UNSUPPORTED; }
    uint32_t central_offset = (uint32_t)end.QuadPart;
    uint8_t central[46] = { 0 };
    le(central, 0x02014b50u, 4); le(central + 4, 20, 2); le(central + 6, 20, 2);
    le(central + 8, 0x0800, 2); le(central + 10, 8, 2); le(central + 16, crc, 4);
    le(central + 20, compressed, 4); le(central + 24, (uint32_t)source_size, 4);
    le(central + 28, (uint32_t)name_size, 2); le(central + 42, local_offset, 4);
    if (!put(destination, central, sizeof(central)) || !put(destination, name, (DWORD)name_size)) { free(name); return PS_IO; }
    LARGE_INTEGER finish = { 0 };
    if (!SetFilePointerEx(destination, finish, &finish, FILE_CURRENT) || finish.QuadPart > UINT32_MAX) { free(name); return PS_UNSUPPORTED; }
    uint8_t endrec[22] = { 0 };
    le(endrec, 0x06054b50u, 4); le(endrec + 8, 1, 2); le(endrec + 10, 1, 2);
    le(endrec + 12, (uint32_t)(finish.QuadPart - central_offset), 4); le(endrec + 16, central_offset, 4);
    int ok = put(destination, endrec, sizeof(endrec));
    if (ok) {
        LARGE_INTEGER patch_at = { .QuadPart = (LONGLONG)local_offset + 14 };
        LARGE_INTEGER ignored;
        uint8_t fields[12]; le(fields, crc, 4); le(fields + 4, compressed, 4); le(fields + 8, (uint32_t)source_size, 4);
        ok = SetFilePointerEx(destination, patch_at, &ignored, FILE_BEGIN) && put(destination, fields, sizeof(fields)) &&
             SetFilePointerEx(destination, finish, &ignored, FILE_BEGIN);
    }
    free(name);
    return ok ? PS_OK : PS_IO;
}
