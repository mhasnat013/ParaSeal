/* Standalone experimental MPI ZIP worker. Each rank produces a raw Deflate
   segment for one disjoint input range; ordered segments form one ZIP entry. */
#include "archive/output/atomic_publish.h"
#include "filesystem/path.h"
#include <mpi.h>
#include <zlib.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#if defined(_WIN32) && !defined(Z_LARGE64) && !defined(Z_WANT64)
ZEXTERN uLong ZEXPORT crc32_combine64(uLong, uLong, z_off64_t);
#endif

#include "archive/mpi_zip_common.h"

int main(int argc, char **argv)
{
    if (MPI_Init(&argc, &argv) != MPI_SUCCESS) return 1;
    MPI_Comm_set_errhandler(MPI_COMM_WORLD, MPI_ERRORS_RETURN);
    int rank, ranks;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank); MPI_Comm_size(MPI_COMM_WORLD, &ranks);
    int failed = any_failed((argc != 3 && argc != 5) || ranks < 1);
    if (failed) { if (!rank) fputs("Usage: mpiexec -n <ranks> paraseal_mpi_zip <absolute file> <absolute output.zip> [level cancel-event]\n", stderr); MPI_Finalize(); return 1; }
    int level = 6;
    HANDLE cancel = NULL;
    if (argc == 5) {
        char *end = NULL;
        long parsed = strtol(argv[3], &end, 10);
        if (!end || *end || parsed < 1 || parsed > 9) failed = 1;
        else level = (int)parsed;
        cancel = OpenEventA(SYNCHRONIZE, FALSE, argv[4]);
        if (!cancel) failed = 1;
    }
    failed = any_failed(failed);
    if (failed) { if (cancel) CloseHandle(cancel); MPI_Finalize(); return 1; }
    WCHAR *input_path = ps_wide_path(argv[1]), *output_path = ps_wide_path(argv[2]);
    HANDLE guard = input_path ? CreateFileW(input_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, NULL) : INVALID_HANDLE_VALUE;
    BY_HANDLE_FILE_INFORMATION input_info;
    int valid_input = guard != INVALID_HANDLE_VALUE && GetFileType(guard) == FILE_TYPE_DISK &&
                      GetFileInformationByHandle(guard, &input_info) &&
                      !(input_info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
    failed = any_failed(!valid_input || !output_path);
    free(input_path);
    if (failed) { if (!rank) fputs("Input must be an existing regular local file; output must be an absolute path.\n", stderr); if (guard != INVALID_HANDLE_VALUE) CloseHandle(guard); if (cancel) CloseHandle(cancel); free(output_path); MPI_Finalize(); return 1; }
    const char *name = strrchr(argv[1], '\\'), *forward = strrchr(argv[1], '/');
    if (!name || (forward && forward > name)) name = forward;
    name = name ? name + 1 : argv[1];
    size_t name_length = strlen(name);
    failed = any_failed(!name_length || name_length > UINT16_MAX);
    if (failed) { CloseHandle(guard); if (cancel) CloseHandle(cancel); free(output_path); MPI_Finalize(); return 1; }

    MPI_File source;
    int opened = MPI_File_open(MPI_COMM_WORLD, argv[1], MPI_MODE_RDONLY, MPI_INFO_NULL, &source) == MPI_SUCCESS;
    int opened_count = 0;
    MPI_Allreduce(&opened, &opened_count, 1, MPI_INT, MPI_SUM, MPI_COMM_WORLD);
    if (opened_count != ranks) {
        if (!rank) fputs("MPI could not open the input on every rank.\n", stderr);
        if (opened_count) MPI_Abort(MPI_COMM_WORLD, 1);
        CloseHandle(guard); if (cancel) CloseHandle(cancel); free(output_path); MPI_Finalize(); return 1;
    }
    MPI_File_set_errhandler(source, MPI_ERRORS_RETURN);
    MPI_Offset source_length = 0, minimum = 0, maximum = 0;
    int size_ok = MPI_File_get_size(source, &source_length) == MPI_SUCCESS && source_length >= 0;
    MPI_Allreduce(&source_length, &minimum, 1, MPI_OFFSET, MPI_MIN, MPI_COMM_WORLD);
    MPI_Allreduce(&source_length, &maximum, 1, MPI_OFFSET, MPI_MAX, MPI_COMM_WORLD);
    failed = any_failed(!size_ok || minimum != maximum);
    uint64_t size = source_length >= 0 ? (uint64_t)source_length : 0;
    uint64_t quotient = size / (uint64_t)ranks, remainder = size % (uint64_t)ranks;
    uint64_t local_size = quotient + ((uint64_t)rank < remainder);
    uint64_t offset = quotient * (uint64_t)rank + ((uint64_t)rank < remainder ? (uint64_t)rank : remainder);
    int final_rank = size == 0 ? 0 : size < (uint64_t)ranks ? (int)size - 1 : ranks - 1;
    FILE *part = tmpfile();
    failed |= any_failed(part == NULL);
    uint64_t packed = 0; uint32_t checksum = 0;
    int cancelled = 0;
    if (!failed) {
        int segment = compress_segment(source, (MPI_Offset)offset, local_size,
                                       rank == final_rank, level, part, &packed, &checksum, cancel, rank, 0, local_size, 1);
        cancelled = any_failed(segment == 2);
        failed = any_failed(segment == 0 || cancelled);
    }
    MPI_Offset final_length = 0;
    failed |= any_failed(MPI_File_get_size(source, &final_length) != MPI_SUCCESS || final_length != source_length);
    failed |= any_failed(MPI_File_close(&source) != MPI_SUCCESS);
    CloseHandle(guard);
    uint64_t *sizes = calloc((size_t)ranks, sizeof(*sizes));
    uint64_t *original = calloc((size_t)ranks, sizeof(*original));
    uint32_t *checksums = calloc((size_t)ranks, sizeof(*checksums));
    failed |= any_failed(!sizes || !original || !checksums);
    if (!failed) {
        failed |= any_failed(MPI_Allgather(&packed, 1, MPI_UINT64_T, sizes, 1, MPI_UINT64_T, MPI_COMM_WORLD) != MPI_SUCCESS);
        failed |= any_failed(MPI_Allgather(&local_size, 1, MPI_UINT64_T, original, 1, MPI_UINT64_T, MPI_COMM_WORLD) != MPI_SUCCESS);
        failed |= any_failed(MPI_Allgather(&checksum, 1, MPI_UINT32_T, checksums, 1, MPI_UINT32_T, MPI_COMM_WORLD) != MPI_SUCCESS);
    }
    uint64_t total_packed = 0, part_offset = 0;
    uLong crc = crc32(0L, Z_NULL, 0);
    if (!failed) for (int i = 0; i < ranks; ++i) {
        if (sizes[i] > INT64_MAX || total_packed > (uint64_t)INT64_MAX - sizes[i]) { failed = 1; break; }
        if (i == rank) part_offset = total_packed;
        total_packed += sizes[i];
        crc = crc32_combine64(crc, checksums[i], (z_off64_t)original[i]);
    }
    failed = any_failed(failed);
    if (!failed && !rank) {
        for (int i = 0; i < ranks; ++i)
            printf("rank %d: %llu input bytes, %llu compressed bytes\n", i,
                   (unsigned long long)original[i], (unsigned long long)sizes[i]);
        fflush(stdout);
    }
    struct ps_output staging = { NULL, INVALID_HANDLE_VALUE };
    char *temp_path = NULL;
    int temp_length = 0;
    if (!failed && !rank) {
        if (ps_open_output(output_path, &staging) != PS_OK || !CloseHandle(staging.file)) failed = 1;
        else { staging.file = INVALID_HANDLE_VALUE; temp_path = ps_utf8_name(staging.name); if (!temp_path) failed = 1; else temp_length = (int)strlen(temp_path) + 1; }
    }
    failed = any_failed(failed);
    if (!failed) {
        MPI_Bcast(&temp_length, 1, MPI_INT, 0, MPI_COMM_WORLD);
        if (rank) temp_path = malloc((size_t)temp_length);
        failed = any_failed(!temp_path || temp_length <= 0 || temp_length > 131072);
        if (!failed) MPI_Bcast(temp_path, temp_length, MPI_CHAR, 0, MPI_COMM_WORLD);
    }
    MPI_File output = MPI_FILE_NULL;
    int output_open = 0;
    if (!failed) {
        output_open = MPI_File_open(MPI_COMM_WORLD, temp_path, MPI_MODE_WRONLY, MPI_INFO_NULL, &output) == MPI_SUCCESS;
        int count = 0; MPI_Allreduce(&output_open, &count, 1, MPI_INT, MPI_SUM, MPI_COMM_WORLD);
        if (count != ranks) { if (count) MPI_Abort(MPI_COMM_WORLD, 1); failed = 1; }
        else MPI_File_set_errhandler(output, MPI_ERRORS_RETURN);
    }
    uint64_t header_length = 30u + name_length + 20u;
    if (!failed && total_packed > INT64_MAX - header_length - name_length - 256u) failed = 1;
    failed = any_failed(failed);
    if (!failed && !rank) {
        size_t n = (size_t)header_length;
        uint8_t *header = calloc(n, 1);
        if (!header) failed = 1;
        else {
            store_le(header, 0x04034b50u, 4); store_le(header + 4, 45, 2); store_le(header + 6, 0x0800, 2); store_le(header + 8, 8, 2);
            store_le(header + 14, crc, 4); store_le(header + 18, UINT32_MAX, 4); store_le(header + 22, UINT32_MAX, 4);
            store_le(header + 26, name_length, 2); store_le(header + 28, 20, 2); memcpy(header + 30, name, name_length);
            uint8_t *extra = header + 30 + name_length;
            store_le(extra, 1, 2); store_le(extra + 2, 16, 2); store_le(extra + 4, size, 8); store_le(extra + 12, total_packed, 8);
            failed = !mpi_write(output, 0, header, (int)n); free(header);
        }
    }
    failed = any_failed(failed);
    if (!failed) {
        if (!rank) { puts("PSMPI,STAGE,ASSEMBLE"); fflush(stdout); }
        uint8_t buffer[BUFFER_SIZE]; uint64_t done = 0;
        while (done < packed) {
            if (cancellation_requested(cancel)) { cancelled = 1; break; }
            size_t want = packed - done > sizeof(buffer) ? sizeof(buffer) : (size_t)(packed - done);
            if (fread(buffer, 1, want, part) != want || !mpi_write(output, (MPI_Offset)(header_length + part_offset + done), buffer, (int)want)) { failed = 1; break; }
            done += want;
        }
    }
    cancelled = any_failed(cancelled || cancellation_requested(cancel));
    failed |= cancelled;
    failed = any_failed(failed);
    if (!failed && !rank) {
        size_t central_length = 46u + name_length + 20u;
        size_t footer_length = central_length + 56u + 20u + 22u;
        uint8_t *footer = calloc(footer_length, 1);
        if (!footer) failed = 1;
        else {
            uint64_t central_offset = header_length + total_packed;
            store_le(footer, 0x02014b50u, 4); store_le(footer + 4, 45, 2); store_le(footer + 6, 45, 2);
            store_le(footer + 8, 0x0800, 2); store_le(footer + 10, 8, 2); store_le(footer + 16, crc, 4);
            store_le(footer + 20, UINT32_MAX, 4); store_le(footer + 24, UINT32_MAX, 4);
            store_le(footer + 28, name_length, 2); store_le(footer + 30, 20, 2); memcpy(footer + 46, name, name_length);
            uint8_t *extra = footer + 46 + name_length;
            store_le(extra, 1, 2); store_le(extra + 2, 16, 2); store_le(extra + 4, size, 8); store_le(extra + 12, total_packed, 8);
            uint8_t *end64 = footer + central_length;
            store_le(end64, 0x06064b50u, 4); store_le(end64 + 4, 44, 8); store_le(end64 + 12, 45, 2); store_le(end64 + 14, 45, 2);
            store_le(end64 + 24, 1, 8); store_le(end64 + 32, 1, 8); store_le(end64 + 40, central_length, 8); store_le(end64 + 48, central_offset, 8);
            uint8_t *locator = end64 + 56;
            store_le(locator, 0x07064b50u, 4); store_le(locator + 8, central_offset + central_length, 8); store_le(locator + 16, 1, 4);
            uint8_t *end = locator + 20;
            store_le(end, 0x06054b50u, 4); store_le(end + 8, UINT16_MAX, 2); store_le(end + 10, UINT16_MAX, 2);
            store_le(end + 12, UINT32_MAX, 4); store_le(end + 16, UINT32_MAX, 4);
            failed = !mpi_write(output, (MPI_Offset)central_offset, footer, (int)footer_length); free(footer);
        }
    }
    failed = any_failed(failed);
    if (output_open) {
        if (!failed) failed |= any_failed(MPI_File_sync(output) != MPI_SUCCESS);
        failed |= any_failed(MPI_File_close(&output) != MPI_SUCCESS);
    }
    cancelled = any_failed(cancelled || cancellation_requested(cancel));
    failed |= cancelled;
    if (!rank && !failed) {
        puts("PSMPI,STAGE,PUBLISH"); fflush(stdout);
        staging.file = CreateFileW(staging.name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (staging.file == INVALID_HANDLE_VALUE || ps_publish_output(&staging, output_path) != PS_OK) failed = 1;
    }
    failed = any_failed(failed);
    if (!rank) {
        if (cancelled) fputs("MPI ZIP job cancelled; no output was published.\n", stderr);
        else if (failed) fputs("MPI ZIP job failed; no output was published.\n", stderr);
        else printf("MPI ZIP completed using %d ranks.\n", ranks);
        ps_discard_output(&staging);
    }
    free(temp_path); free(output_path); free(sizes); free(original); free(checksums);
    if (part) fclose(part);
    if (cancel) CloseHandle(cancel);
    MPI_Finalize();
    return cancelled ? 2 : failed ? 1 : 0;
}
