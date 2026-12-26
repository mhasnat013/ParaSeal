#include "archive/mpi_zip_common.h"
#include <zlib.h>
#include <stdlib.h>

int cancellation_requested(HANDLE event)
{
    return event && WaitForSingleObject(event, 0) == WAIT_OBJECT_0;
}

int any_failed(int local)
{
    int global = 0;
    if (MPI_Allreduce(&local, &global, 1, MPI_INT, MPI_MAX, MPI_COMM_WORLD) != MPI_SUCCESS)
        MPI_Abort(MPI_COMM_WORLD, 1);
    return global;
}

void store_le(uint8_t *out, uint64_t value, size_t length)
{
    for (size_t i = 0; i < length; ++i) out[i] = (uint8_t)(value >> (8u * i));
}

static int emit_deflate(z_stream *stream, FILE *part, int flush, uint64_t *written)
{
    uint8_t output[BUFFER_SIZE];
    int code;
    do {
        stream->next_out = output;
        stream->avail_out = sizeof(output);
        code = deflate(stream, flush);
        if (code != Z_OK && code != Z_STREAM_END) return 0;
        size_t count = sizeof(output) - stream->avail_out;
        if (count > UINT64_MAX - *written || (count && fwrite(output, 1, count, part) != count)) return 0;
        *written += count;
    } while (stream->avail_in || stream->avail_out == 0 || (flush == Z_FINISH && code != Z_STREAM_END));
    return 1;
}

int compress_segment(MPI_File source, MPI_Offset offset, uint64_t length, int final,
                            int level, FILE *part, uint64_t *packed, uint32_t *checksum,
                            HANDLE cancel, int rank, uint64_t progress_base, uint64_t progress_total, int report_start)
{
    *packed = 0;
    *checksum = (uint32_t)crc32(0L, Z_NULL, 0);
    if (report_start) {
        printf("PSMPI,PROGRESS,%d,%llu,%llu\n", rank, (unsigned long long)progress_base, (unsigned long long)progress_total);
        fflush(stdout);
    }
    if (cancellation_requested(cancel)) return 2;
    if (!length && !final) return 1;
    z_stream stream = { 0 };
    if (deflateInit2(&stream, level, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) return 0;
    uint8_t *buffers = malloc(2 * BUFFER_SIZE);
    if (!buffers) { deflateEnd(&stream); return 0; }
    uint64_t done = 0, last_report = 0;
    MPI_Request request = MPI_REQUEST_NULL;
    unsigned slot = 0;
    int wanted = length > BUFFER_SIZE ? BUFFER_SIZE : (int)length;
    int ok = !wanted || MPI_File_iread_at(source, offset, buffers, wanted, MPI_BYTE, &request) == MPI_SUCCESS;
    while (ok && done < length) {
        MPI_Status status; int got = 0;
        if (MPI_Wait(&request, &status) != MPI_SUCCESS || MPI_Get_count(&status, MPI_BYTE, &got) != MPI_SUCCESS || got != wanted) { ok = 0; break; }
        if (cancellation_requested(cancel)) { ok = 2; break; }
        done += (uint64_t)got;
        int next = length - done > BUFFER_SIZE ? BUFFER_SIZE : (int)(length - done);
        if (next && MPI_File_iread_at(source, offset + (MPI_Offset)done,
                                     buffers + (1u - slot) * BUFFER_SIZE, next, MPI_BYTE, &request) != MPI_SUCCESS) { ok = 0; break; }
        *checksum = (uint32_t)crc32(*checksum, buffers + slot * BUFFER_SIZE, (uInt)got);
        stream.next_in = buffers + slot * BUFFER_SIZE;
        stream.avail_in = (uInt)got;
        if (!emit_deflate(&stream, part, Z_NO_FLUSH, packed)) {
            if (next) MPI_Wait(&request, MPI_STATUS_IGNORE);
            ok = 0; break;
        }
        slot = 1u - slot;
        wanted = next;
        if ((progress_base + done) / (4u * 1024u * 1024u) > (progress_base + last_report) / (4u * 1024u * 1024u) ||
            progress_base + done == progress_total) {
            printf("PSMPI,PROGRESS,%d,%llu,%llu\n", rank, (unsigned long long)(progress_base + done), (unsigned long long)progress_total);
            fflush(stdout); last_report = done;
        }
    }
    if (ok == 1) ok = emit_deflate(&stream, part, final ? Z_FINISH : Z_SYNC_FLUSH, packed);
    deflateEnd(&stream);
    free(buffers);
    return ok == 2 ? 2 : ok && fflush(part) == 0 && _fseeki64(part, 0, SEEK_SET) == 0;
}

int mpi_write(MPI_File output, MPI_Offset offset, const void *bytes, int length)
{
    MPI_Request request = MPI_REQUEST_NULL;
    MPI_Status status; int actual = 0;
    return MPI_File_iwrite_at(output, offset, (void *)bytes, length, MPI_BYTE, &request) == MPI_SUCCESS &&
           MPI_Wait(&request, &status) == MPI_SUCCESS && MPI_Get_count(&status, MPI_BYTE, &actual) == MPI_SUCCESS && actual == length;
}

