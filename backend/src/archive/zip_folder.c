#include "archive/zip_folder.h"
#include "archive/process_file.h"
#include "filesystem/path.h"
#include <archive.h>
#include <archive_entry.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

struct folder_writer {
    struct archive *archive;
    HANDLE output;
    ps_progress_callback progress;
    void *context;
    uint64_t completed;
};

static la_ssize_t write_archive(struct archive *archive, void *context, const void *buffer, size_t length)
{
    (void)archive;
    struct folder_writer *writer = context;
    const BYTE *bytes = buffer;
    size_t done = 0;
    while (done < length) {
        DWORD amount = length - done > 65536 ? 65536 : (DWORD)(length - done), written = 0;
        if (!WriteFile(writer->output, bytes + done, amount, &written, NULL) || written != amount) return -1;
        done += written;
    }
    return (la_ssize_t)done;
}

static WCHAR *join(const WCHAR *left, const WCHAR *right)
{
    size_t a = wcslen(left), b = wcslen(right);
    if (a > 32760 || b > 32760 || a + b + 2 > 32760) return NULL;
    WCHAR *result = malloc((a + b + 2) * sizeof(*result));
    if (!result) return NULL;
    wmemcpy(result, left, a);
    result[a] = L'\\';
    wmemcpy(result + a + 1, right, b + 1);
    return result;
}

static int add_tree(struct folder_writer *writer, const WCHAR *disk_path, const WCHAR *archive_path, int depth)
{
    if (depth > 256) return PS_UNSUPPORTED;
    DWORD attributes = GetFileAttributesW(disk_path);
    if (attributes == INVALID_FILE_ATTRIBUTES) return ps_windows_status(GetLastError());
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) return PS_UNSUPPORTED;
    int directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    HANDLE input = INVALID_HANDLE_VALUE;
    LARGE_INTEGER size = { 0 };
    if (!directory) {
        input = CreateFileW(disk_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        BY_HANDLE_FILE_INFORMATION info;
        if (input == INVALID_HANDLE_VALUE) return ps_windows_status(GetLastError());
        if (!GetFileInformationByHandle(input, &info) || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            !GetFileSizeEx(input, &size) || size.QuadPart < 0) { CloseHandle(input); return PS_UNSUPPORTED; }
    }
    char *name = ps_utf8_name(archive_path);
    struct archive_entry *entry = archive_entry_new();
    if (!name || !entry) { free(name); if (entry) archive_entry_free(entry); if (input != INVALID_HANDLE_VALUE) CloseHandle(input); return PS_MEMORY; }
    for (char *p = name; *p; ++p) if (*p == '\\') *p = '/';
    archive_entry_set_pathname_utf8(entry, name);
    archive_entry_set_filetype(entry, directory ? AE_IFDIR : AE_IFREG);
    archive_entry_set_perm(entry, directory ? 0755 : 0644);
    archive_entry_set_size(entry, directory ? 0 : size.QuadPart);
    int status = archive_write_header(writer->archive, entry) == ARCHIVE_OK ? PS_OK : PS_IO;
    archive_entry_free(entry);
    free(name);
    if (!directory && status == PS_OK) {
        BYTE buffer[65536];
        uint64_t remaining = (uint64_t)size.QuadPart;
        while (remaining && status == PS_OK) {
            DWORD want = remaining > sizeof(buffer) ? sizeof(buffer) : (DWORD)remaining, got = 0;
            if (!ReadFile(input, buffer, want, &got, NULL) || got != want ||
                archive_write_data(writer->archive, buffer, got) != (la_ssize_t)got) { status = PS_IO; break; }
            remaining -= got;
            writer->completed += got;
            if (writer->progress && writer->progress(writer->completed, 0, writer->context)) status = PS_CANCELLED;
        }
    }
    if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
    if (!directory || status != PS_OK) return status;
    WCHAR *pattern = join(disk_path, L"*");
    if (!pattern) return PS_MEMORY;
    WIN32_FIND_DATAW data;
    HANDLE search = FindFirstFileW(pattern, &data);
    free(pattern);
    if (search == INVALID_HANDLE_VALUE) return ps_windows_status(GetLastError());
    do {
        if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;
        WCHAR *next_disk = join(disk_path, data.cFileName), *next_entry = join(archive_path, data.cFileName);
        status = next_disk && next_entry ? add_tree(writer, next_disk, next_entry, depth + 1) : PS_MEMORY;
        free(next_disk); free(next_entry);
        if (status != PS_OK) break;
    } while (FindNextFileW(search, &data));
    if (status == PS_OK && GetLastError() != ERROR_NO_MORE_FILES) status = PS_IO;
    FindClose(search);
    return status;
}

int ps_zip_folder(const WCHAR *root, HANDLE destination, int level, ps_progress_callback progress,
                  void *context, struct ps_job_stages *stages)
{
    if (level < 1 || level > 9) return PS_UNSUPPORTED;
    if (progress && progress(0, 0, context)) return PS_CANCELLED;
    const WCHAR *base = wcsrchr(root, L'\\');
    base = base ? base + 1 : root;
    if (!*base) return PS_INVALID_PATH;
    struct folder_writer writer = { archive_write_new(), destination, progress, context, 0 };
    if (!writer.archive) return PS_MEMORY;
    int status = PS_IO;
    char level_option[] = { (char)('0' + level), 0 };
    if (archive_write_set_format_zip(writer.archive) == ARCHIVE_OK &&
        archive_write_set_options(writer.archive, "zip:compression=deflate") == ARCHIVE_OK &&
        archive_write_set_format_option(writer.archive, "zip", "compression-level", level_option) == ARCHIVE_OK &&
        archive_write_open(writer.archive, &writer, NULL, write_archive, NULL) == ARCHIVE_OK) {
        if (stages) { ps_report_stage(stages, PS_STAGE_READ); ps_report_stage(stages, PS_STAGE_TRANSFORM); ps_report_stage(stages, PS_STAGE_WRITE); }
        status = add_tree(&writer, root, base, 0);
        if (status == PS_OK && stages) ps_report_stage(stages, PS_STAGE_VERIFY);
        if (archive_write_close(writer.archive) != ARCHIVE_OK && status == PS_OK) status = PS_IO;
    }
    if (archive_write_free(writer.archive) != ARCHIVE_OK && status == PS_OK) status = PS_IO;
    return status;
}

int ps_zip_large_file(HANDLE source, HANDLE destination, const WCHAR *source_path, uint64_t size, int level,
                      ps_progress_callback progress, void *context, struct ps_job_stages *stages)
{
    if (level < 1 || level > 9 || size > INT64_MAX) return PS_UNSUPPORTED;
    if (progress && progress(0, size, context)) return PS_CANCELLED;
    const WCHAR *base = wcsrchr(source_path, L'\\');
    char *name = ps_utf8_name(base ? base + 1 : source_path);
    if (!name || !*name) { free(name); return PS_INVALID_PATH; }
    struct folder_writer writer = { archive_write_new(), destination, progress, context, 0 };
    struct archive_entry *entry = archive_entry_new();
    if (!writer.archive || !entry) {
        free(name); if (entry) archive_entry_free(entry); if (writer.archive) archive_write_free(writer.archive);
        return PS_MEMORY;
    }
    int status = PS_IO;
    char level_option[] = { (char)('0' + level), 0 };
    if (archive_write_set_format_zip(writer.archive) == ARCHIVE_OK &&
        archive_write_set_options(writer.archive, "zip:compression=deflate") == ARCHIVE_OK &&
        archive_write_set_format_option(writer.archive, "zip", "compression-level", level_option) == ARCHIVE_OK &&
        archive_write_open(writer.archive, &writer, NULL, write_archive, NULL) == ARCHIVE_OK) {
        archive_entry_set_pathname_utf8(entry, name);
        archive_entry_set_filetype(entry, AE_IFREG);
        archive_entry_set_perm(entry, 0644);
        archive_entry_set_size(entry, (la_int64_t)size);
        if (archive_write_header(writer.archive, entry) == ARCHIVE_OK) {
            status = PS_OK;
            if (stages) { ps_report_stage(stages, PS_STAGE_READ); ps_report_stage(stages, PS_STAGE_TRANSFORM); ps_report_stage(stages, PS_STAGE_WRITE); }
            BYTE buffer[65536]; uint64_t completed = 0;
            while (completed < size && status == PS_OK) {
                DWORD want = size - completed > sizeof(buffer) ? sizeof(buffer) : (DWORD)(size - completed), got = 0;
                if (!ReadFile(source, buffer, want, &got, NULL) || got != want ||
                    archive_write_data(writer.archive, buffer, got) != (la_ssize_t)got) { status = PS_IO; break; }
                completed += got;
                if (progress && progress(completed, size, context)) status = PS_CANCELLED;
            }
            if (status == PS_OK && stages) ps_report_stage(stages, PS_STAGE_VERIFY);
        }
        if (archive_write_close(writer.archive) != ARCHIVE_OK && status == PS_OK) status = PS_IO;
    }
    archive_entry_free(entry); free(name);
    if (archive_write_free(writer.archive) != ARCHIVE_OK && status == PS_OK) status = PS_IO;
    return status;
}
