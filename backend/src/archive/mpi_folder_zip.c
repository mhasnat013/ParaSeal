/* Experimental local MPI folder ZIP64 writer. All ranks process each regular
   file in disjoint ranges; rank zero records directory and central entries. */
#include "archive/mpi_zip_common.h"
#include "archive/output/atomic_publish.h"
#include "filesystem/path.h"
#include <zlib.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <limits.h>

#if defined(_WIN32) && !defined(Z_LARGE64) && !defined(Z_WANT64)
ZEXTERN uLong ZEXPORT crc32_combine64(uLong, uLong, z_off64_t);
#endif

struct entry { char *path, *name; uint64_t size; int directory; };
struct entries { struct entry *items; size_t count, capacity; };

static int ascii(const char *s)
{
    if (!s || !*s) return 0;
    for (; *s; ++s) if ((unsigned char)*s < 32 || (unsigned char)*s > 126) return 0;
    return 1;
}

static WCHAR *join(const WCHAR *left, const WCHAR *right)
{
    size_t a = wcslen(left), b = wcslen(right);
    if (a > 32760 || b > 32760 || a + b + 2 > 32760) return NULL;
    WCHAR *result = malloc((a + b + 2) * sizeof(*result));
    if (!result) return NULL;
    wmemcpy(result, left, a); result[a] = L'\\'; wmemcpy(result + a + 1, right, b + 1);
    return result;
}

static int collect(struct entries *list, const WCHAR *path, const WCHAR *name, unsigned depth, HANDLE cancel)
{
    if (depth > 256 || cancellation_requested(cancel)) return 0;
    HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    BY_HANDLE_FILE_INFORMATION info;
    if (h == INVALID_HANDLE_VALUE) return 0;
    int ok = GetFileType(h) == FILE_TYPE_DISK && GetFileInformationByHandle(h, &info) &&
             !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
    CloseHandle(h);
    if (!ok) return 0;
    int directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    char *disk = ps_utf8_name(path), *relative = ps_utf8_name(name);
    if (!ascii(disk) || !ascii(relative)) { free(disk); free(relative); return 0; }
    for (char *p = relative; *p; ++p) if (*p == '\\') *p = '/';
    size_t n = strlen(relative);
    if (!n || n + (size_t)directory > UINT16_MAX) { free(disk); free(relative); return 0; }
    if (directory) {
        char *extended = realloc(relative, n + 2);
        if (!extended) { free(disk); free(relative); return 0; }
        relative = extended; relative[n] = '/'; relative[n + 1] = 0;
    }
    if (list->count == list->capacity) {
        size_t next = list->capacity ? list->capacity * 2 : 64;
        if (next < list->capacity || next > SIZE_MAX / sizeof(*list->items)) { free(disk); free(relative); return 0; }
        void *grown = realloc(list->items, next * sizeof(*list->items));
        if (!grown) { free(disk); free(relative); return 0; }
        list->items = grown; list->capacity = next;
    }
    uint64_t bytes = directory ? 0 : ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    list->items[list->count++] = (struct entry){ disk, relative, bytes, directory };
    if (!directory) return bytes <= INT64_MAX;
    WCHAR *pattern = join(path, L"*");
    if (!pattern) return 0;
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(pattern, &found);
    free(pattern);
    if (search == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(found.cFileName, L".") || !wcscmp(found.cFileName, L"..")) continue;
        WCHAR *next_path = join(path, found.cFileName), *next_name = join(name, found.cFileName);
        ok = next_path && next_name && collect(list, next_path, next_name, depth + 1, cancel);
        free(next_path); free(next_name);
        if (!ok) break;
    } while (FindNextFileW(search, &found));
    if (ok && GetLastError() != ERROR_NO_MORE_FILES) ok = 0;
    FindClose(search);
    return ok;
}

static int output_outside(HANDLE folder, const WCHAR *output)
{
    WCHAR parent[32768], resolved_folder[32768], resolved_parent[32768];
    DWORD length = GetFullPathNameW(output, 32768, parent, NULL);
    if (!length || length >= 32768) return 0;
    WCHAR *slash = wcsrchr(parent, L'\\');
    if (!slash) return 0;
    if (slash == parent + 2 && parent[1] == L':') slash[1] = 0; else *slash = 0;
    HANDLE h = CreateFileW(parent, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD a = GetFinalPathNameByHandleW(folder, resolved_folder, 32768, FILE_NAME_NORMALIZED);
    DWORD b = GetFinalPathNameByHandleW(h, resolved_parent, 32768, FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (!a || a >= 32768 || !b || b >= 32768) return 0;
    while (a > 4 && resolved_folder[a - 1] == L'\\') resolved_folder[--a] = 0;
    return !(_wcsnicmp(resolved_folder, resolved_parent, a) == 0 &&
             (resolved_parent[a] == L'\\' || resolved_parent[a] == 0));
}

static void free_entries(struct entries *list)
{
    for (size_t i = 0; i < list->count; ++i) { free(list->items[i].path); free(list->items[i].name); }
    free(list->items);
}

static int write_local(MPI_File output, uint64_t offset, const char *name, int directory,
                       uint64_t original, uint64_t packed, uint32_t crc)
{
    size_t n = strlen(name), length = 30u + n + 20u;
    uint8_t *record = calloc(length, 1);
    if (!record) return 0;
    store_le(record, 0x04034b50u, 4); store_le(record + 4, 45, 2); store_le(record + 6, 0x0800, 2);
    store_le(record + 8, directory ? 0 : 8, 2); store_le(record + 14, crc, 4);
    store_le(record + 18, UINT32_MAX, 4); store_le(record + 22, UINT32_MAX, 4);
    store_le(record + 26, n, 2); store_le(record + 28, 20, 2); memcpy(record + 30, name, n);
    uint8_t *extra = record + 30 + n;
    store_le(extra, 1, 2); store_le(extra + 2, 16, 2); store_le(extra + 4, original, 8); store_le(extra + 12, packed, 8);
    int ok = mpi_write(output, (MPI_Offset)offset, record, (int)length);
    free(record); return ok;
}

static int write_central(FILE *central, const char *name, int directory, uint64_t offset,
                         uint64_t original, uint64_t packed, uint32_t crc)
{
    size_t n = strlen(name), length = 46u + n + 28u;
    uint8_t *record = calloc(length, 1);
    if (!record) return 0;
    store_le(record, 0x02014b50u, 4); store_le(record + 4, 45, 2); store_le(record + 6, 45, 2);
    store_le(record + 8, 0x0800, 2); store_le(record + 10, directory ? 0 : 8, 2); store_le(record + 16, crc, 4);
    store_le(record + 20, UINT32_MAX, 4); store_le(record + 24, UINT32_MAX, 4);
    store_le(record + 28, n, 2); store_le(record + 30, 28, 2); store_le(record + 38, directory ? 0x10 : 0, 4);
    store_le(record + 42, UINT32_MAX, 4); memcpy(record + 46, name, n);
    uint8_t *extra = record + 46 + n;
    store_le(extra, 1, 2); store_le(extra + 2, 24, 2); store_le(extra + 4, original, 8);
    store_le(extra + 12, packed, 8); store_le(extra + 20, offset, 8);
    int ok = fwrite(record, 1, length, central) == length;
    free(record); return ok;
}

int main(int argc, char **argv)
{
    if (MPI_Init(&argc, &argv) != MPI_SUCCESS) return 1;
    MPI_Comm_set_errhandler(MPI_COMM_WORLD, MPI_ERRORS_RETURN);
    int rank, ranks; MPI_Comm_rank(MPI_COMM_WORLD, &rank); MPI_Comm_size(MPI_COMM_WORLD, &ranks);
    int failed = any_failed((argc != 3 && argc != 5) || ranks < 1 || !ascii(argv[1]) || !ascii(argv[2]));
    if (failed) { if (!rank) fputs("Usage: mpiexec -n ranks paraseal_mpi_folder_zip <ASCII folder> <ASCII output.zip> [level cancel-event]\n", stderr); MPI_Finalize(); return 1; }
    int level = 6; HANDLE cancel = NULL;
    if (argc == 5) {
        char *end = NULL; long value = strtol(argv[3], &end, 10);
        if (!end || *end || value < 1 || value > 9 || !(cancel = OpenEventA(SYNCHRONIZE, FALSE, argv[4]))) failed = 1;
        else level = (int)value;
    }
    failed = any_failed(failed);
    if (failed) { if (cancel) CloseHandle(cancel); MPI_Finalize(); return 1; }
    WCHAR *input = ps_wide_path(argv[1]), *destination = ps_wide_path(argv[2]);
    int cancelled = 0;
    struct entries list = { 0 };
    uint64_t count = 0, *totals = NULL, rank_total = 0;
    FILE *central = NULL;
    if (!rank) {
        HANDLE folder = input ? CreateFileW(input, FILE_READ_ATTRIBUTES, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                             FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL) : INVALID_HANDLE_VALUE;
        BY_HANDLE_FILE_INFORMATION info;
        WCHAR full[32768]; DWORD n = input ? GetFullPathNameW(input, 32768, full, NULL) : 0;
        if (!n || n >= 32768 || folder == INVALID_HANDLE_VALUE || !destination ||
            !GetFileInformationByHandle(folder, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !output_outside(folder, destination)) failed = 1;
        if (folder != INVALID_HANDLE_VALUE) CloseHandle(folder);
        if (!failed) {
            while (n > 3 && full[n - 1] == L'\\') full[--n] = 0;
            const WCHAR *base = wcsrchr(full, L'\\'); base = base ? base + 1 : full;
            if (!*base || !collect(&list, full, base, 0, cancel)) failed = 1;
        }
        count = (uint64_t)list.count;
        totals = calloc((size_t)ranks, sizeof(*totals)); central = tmpfile();
        if (!totals || !central) failed = 1;
        if (!failed) for (size_t i = 0; i < list.count; ++i) if (!list.items[i].directory) {
            uint64_t q = list.items[i].size / (uint64_t)ranks, rem = list.items[i].size % (uint64_t)ranks;
            for (int r = 0; r < ranks; ++r) {
                uint64_t part = q + ((uint64_t)r < rem);
                if (totals[r] > UINT64_MAX - part) { failed = 1; break; }
                totals[r] += part;
            }
            if (failed) break;
        }
    }
    cancelled = any_failed(cancellation_requested(cancel));
    failed = any_failed(failed || cancelled || !input || !destination);
    if (!failed) {
        MPI_Bcast(&count, 1, MPI_UINT64_T, 0, MPI_COMM_WORLD);
        MPI_Scatter(totals, 1, MPI_UINT64_T, &rank_total, 1, MPI_UINT64_T, 0, MPI_COMM_WORLD);
        printf("PSMPI,PROGRESS,%d,0,%llu\n", rank, (unsigned long long)rank_total); fflush(stdout);
    }
    struct ps_output staging = { NULL, INVALID_HANDLE_VALUE };
    char *temp_path = NULL; int temp_length = 0;
    if (!failed && !rank) {
        if (ps_open_output(destination, &staging) != PS_OK || !CloseHandle(staging.file)) failed = 1;
        else { staging.file = INVALID_HANDLE_VALUE; temp_path = ps_utf8_name(staging.name); if (!temp_path) failed = 1; else temp_length = (int)strlen(temp_path) + 1; }
    }
    failed = any_failed(failed);
    if (!failed) {
        MPI_Bcast(&temp_length, 1, MPI_INT, 0, MPI_COMM_WORLD);
        if (rank && temp_length > 0 && temp_length <= 131072) temp_path = malloc((size_t)temp_length);
        failed = any_failed(!temp_path || temp_length <= 0 || temp_length > 131072);
        if (!failed) MPI_Bcast(temp_path, temp_length, MPI_CHAR, 0, MPI_COMM_WORLD);
    }
    MPI_File output = MPI_FILE_NULL; int output_open = 0;
    if (!failed) {
        output_open = MPI_File_open(MPI_COMM_WORLD, temp_path, MPI_MODE_WRONLY, MPI_INFO_NULL, &output) == MPI_SUCCESS;
        int opened = 0; MPI_Allreduce(&output_open, &opened, 1, MPI_INT, MPI_SUM, MPI_COMM_WORLD);
        if (opened != ranks) { if (opened) MPI_Abort(MPI_COMM_WORLD, 1); failed = 1; }
        else MPI_File_set_errhandler(output, MPI_ERRORS_RETURN);
    }
    uint64_t *sizes = calloc((size_t)ranks, sizeof(*sizes)), *originals = calloc((size_t)ranks, sizeof(*originals));
    uint32_t *checksums = calloc((size_t)ranks, sizeof(*checksums));
    failed = any_failed(failed || !sizes || !originals || !checksums);
    uint64_t offset = 0, progress_base = 0, central_size = 0;
    for (uint64_t i = 0; i < count && !failed; ++i) {
        uint64_t metadata[4] = { 0, 0, 0, 0 };
        struct entry *item = !rank ? &list.items[(size_t)i] : NULL;
        if (!rank) { metadata[0] = item->size; metadata[1] = (uint64_t)item->directory;
                     metadata[2] = strlen(item->path) + 1; metadata[3] = strlen(item->name) + 1; }
        MPI_Bcast(metadata, 4, MPI_UINT64_T, 0, MPI_COMM_WORLD);
        char *path = !rank ? item->path : metadata[2] <= 131072 ? malloc((size_t)metadata[2]) : NULL;
        char *name = !rank ? item->name : metadata[3] <= 65536 ? malloc((size_t)metadata[3]) : NULL;
        failed = any_failed(!path || !name || !metadata[2] || metadata[2] > 131072 || !metadata[3] || metadata[3] > 65536);
        if (failed) { if (rank) { free(path); free(name); } break; }
        MPI_Bcast(path, (int)metadata[2], MPI_CHAR, 0, MPI_COMM_WORLD);
        MPI_Bcast(name, (int)metadata[3], MPI_CHAR, 0, MPI_COMM_WORLD);
        uint64_t file_size = metadata[0], packed = 0, part_offset = 0, local_size = 0;
        uint32_t crc = 0; int directory = metadata[1] != 0;
        FILE *part = NULL; MPI_File source = MPI_FILE_NULL; HANDLE guard = INVALID_HANDLE_VALUE;
        if (!directory) {
            WCHAR *wide = ps_wide_path(path);
            guard = wide ? CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                       FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, NULL) : INVALID_HANDLE_VALUE;
            free(wide); BY_HANDLE_FILE_INFORMATION info;
            int valid = guard != INVALID_HANDLE_VALUE && GetFileType(guard) == FILE_TYPE_DISK &&
                        GetFileInformationByHandle(guard, &info) && !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
                        (((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow) == file_size;
            failed = any_failed(!valid);
            if (!failed) {
                int opened = MPI_File_open(MPI_COMM_WORLD, path, MPI_MODE_RDONLY, MPI_INFO_NULL, &source) == MPI_SUCCESS, total = 0;
                MPI_Allreduce(&opened, &total, 1, MPI_INT, MPI_SUM, MPI_COMM_WORLD);
                if (total != ranks) { if (total) MPI_Abort(MPI_COMM_WORLD, 1); failed = 1; }
                else {
                    MPI_File_set_errhandler(source, MPI_ERRORS_RETURN);
                    MPI_Offset observed = 0;
                    failed = any_failed(MPI_File_get_size(source, &observed) != MPI_SUCCESS || observed < 0 || (uint64_t)observed != file_size);
                }
            }
            part = !failed ? tmpfile() : NULL;
            failed = any_failed(failed || !part);
            uint64_t q = file_size / (uint64_t)ranks, rem = file_size % (uint64_t)ranks;
            local_size = q + ((uint64_t)rank < rem);
            uint64_t source_offset = q * (uint64_t)rank + ((uint64_t)rank < rem ? (uint64_t)rank : rem);
            int final = file_size == 0 ? 0 : file_size < (uint64_t)ranks ? (int)file_size - 1 : ranks - 1;
            uint64_t local_packed = 0; uint32_t local_crc = 0;
            if (!failed) {
                int result = compress_segment(source, (MPI_Offset)source_offset, local_size, rank == final, level,
                                              part, &local_packed, &local_crc, cancel, rank, progress_base, rank_total, 0);
                cancelled = any_failed(result == 2);
                failed = any_failed(result == 0 || cancelled);
            }
            if (source != MPI_FILE_NULL) {
                MPI_Offset observed = 0;
                failed |= any_failed(MPI_File_get_size(source, &observed) != MPI_SUCCESS || observed < 0 || (uint64_t)observed != file_size);
                failed |= any_failed(MPI_File_close(&source) != MPI_SUCCESS);
            }
            if (guard != INVALID_HANDLE_VALUE) CloseHandle(guard);
            if (!failed) {
                failed |= any_failed(MPI_Allgather(&local_packed, 1, MPI_UINT64_T, sizes, 1, MPI_UINT64_T, MPI_COMM_WORLD) != MPI_SUCCESS);
                failed |= any_failed(MPI_Allgather(&local_size, 1, MPI_UINT64_T, originals, 1, MPI_UINT64_T, MPI_COMM_WORLD) != MPI_SUCCESS);
                failed |= any_failed(MPI_Allgather(&local_crc, 1, MPI_UINT32_T, checksums, 1, MPI_UINT32_T, MPI_COMM_WORLD) != MPI_SUCCESS);
                uLong combined = crc32(0L, Z_NULL, 0);
                for (int r = 0; r < ranks; ++r) {
                    if (sizes[r] > INT64_MAX || packed > (uint64_t)INT64_MAX - sizes[r]) { failed = 1; break; }
                    if (r == rank) part_offset = packed;
                    packed += sizes[r]; combined = crc32_combine64(combined, checksums[r], (z_off64_t)originals[r]);
                }
                crc = (uint32_t)combined;
            }
        }
        cancelled = any_failed(cancelled || cancellation_requested(cancel));
        failed = any_failed(failed || cancelled);
        uint64_t header_size = 30u + strlen(name) + 20u;
        if (offset > (uint64_t)INT64_MAX - header_size || packed > (uint64_t)INT64_MAX - offset - header_size) failed = 1;
        failed = any_failed(failed);
        if (!failed && !rank && !write_local(output, offset, name, directory, file_size, packed, crc)) failed = 1;
        failed = any_failed(failed);
        if (!failed && !directory) {
            uint8_t buffer[BUFFER_SIZE]; uint64_t written = 0;
            while (written < sizes[rank]) {
                if (cancellation_requested(cancel)) { cancelled = 1; break; }
                size_t want = sizes[rank] - written > sizeof(buffer) ? sizeof(buffer) : (size_t)(sizes[rank] - written);
                if (fread(buffer, 1, want, part) != want || !mpi_write(output, (MPI_Offset)(offset + header_size + part_offset + written), buffer, (int)want)) { failed = 1; break; }
                written += want;
            }
        }
        cancelled = any_failed(cancelled || cancellation_requested(cancel));
        failed = any_failed(failed || cancelled);
        if (central_size > UINT64_MAX - (46u + strlen(name) + 28u)) failed = 1;
        if (!failed && !rank && !write_central(central, name, directory, offset, file_size, packed, crc)) failed = 1;
        failed = any_failed(failed);
        if (!failed) { offset += header_size + packed; central_size += 46u + strlen(name) + 28u; progress_base += local_size; }
        if (part) fclose(part);
        if (rank) { free(path); free(name); }
    }
    if (!failed && !rank) {
        puts("PSMPI,STAGE,ASSEMBLE"); fflush(stdout);
        if (fflush(central) || _fseeki64(central, 0, SEEK_SET) || central_size > (uint64_t)INT64_MAX - offset) failed = 1;
        uint8_t buffer[BUFFER_SIZE]; uint64_t copied = 0;
        while (!failed && copied < central_size) {
            size_t want = central_size - copied > sizeof(buffer) ? sizeof(buffer) : (size_t)(central_size - copied);
            if (cancellation_requested(cancel)) { cancelled = 1; break; }
            if (fread(buffer, 1, want, central) != want || !mpi_write(output, (MPI_Offset)(offset + copied), buffer, (int)want)) failed = 1;
            copied += want;
        }
        if (!failed && !cancelled) {
            uint8_t end64[56] = {0}, locator[20] = {0}, end[22] = {0};
            store_le(end64, 0x06064b50u, 4); store_le(end64 + 4, 44, 8); store_le(end64 + 12, 45, 2); store_le(end64 + 14, 45, 2);
            store_le(end64 + 24, count, 8); store_le(end64 + 32, count, 8); store_le(end64 + 40, central_size, 8); store_le(end64 + 48, offset, 8);
            store_le(locator, 0x07064b50u, 4); store_le(locator + 8, offset + central_size, 8); store_le(locator + 16, 1, 4);
            store_le(end, 0x06054b50u, 4); store_le(end + 8, UINT16_MAX, 2); store_le(end + 10, UINT16_MAX, 2);
            store_le(end + 12, UINT32_MAX, 4); store_le(end + 16, UINT32_MAX, 4);
            uint64_t end_offset = offset + central_size;
            if (end_offset > (uint64_t)INT64_MAX - 98u || !mpi_write(output, (MPI_Offset)end_offset, end64, sizeof(end64)) ||
                !mpi_write(output, (MPI_Offset)(end_offset + sizeof(end64)), locator, sizeof(locator)) ||
                !mpi_write(output, (MPI_Offset)(end_offset + sizeof(end64) + sizeof(locator)), end, sizeof(end))) failed = 1;
        }
    }
    cancelled = any_failed(cancelled || cancellation_requested(cancel));
    failed = any_failed(failed || cancelled);
    if (output_open) {
        if (!failed) failed |= any_failed(MPI_File_sync(output) != MPI_SUCCESS);
        failed |= any_failed(MPI_File_close(&output) != MPI_SUCCESS);
    }
    cancelled = any_failed(cancelled || cancellation_requested(cancel)); failed |= cancelled;
    if (!rank && !failed) {
        puts("PSMPI,STAGE,PUBLISH"); fflush(stdout);
        staging.file = CreateFileW(staging.name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (staging.file == INVALID_HANDLE_VALUE || ps_publish_output(&staging, destination) != PS_OK) failed = 1;
    }
    failed = any_failed(failed);
    if (!rank) {
        if (cancelled) fputs("MPI folder ZIP cancelled; no output was published.\n", stderr);
        else if (failed) fputs("MPI folder ZIP failed; use an ASCII folder with regular files and an output outside the folder.\n", stderr);
        else printf("MPI folder ZIP completed using %d ranks.\n", ranks);
        ps_discard_output(&staging);
    }
    if (central) fclose(central);
    free(totals); free_entries(&list); free(temp_path); free(input); free(destination); free(sizes); free(originals); free(checksums);
    if (cancel) CloseHandle(cancel);
    MPI_Finalize();
    return cancelled ? 2 : failed ? 1 : 0;
}
