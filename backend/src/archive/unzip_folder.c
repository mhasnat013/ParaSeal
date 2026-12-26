#include "archive/zip_folder.h"
#include "archive/process_file.h"
#include "filesystem/path.h"
#include <archive.h>
#include <archive_entry.h>
#include <bcrypt.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

struct folder_reader { HANDLE input; BYTE buffer[65536]; };

static la_ssize_t read_archive(struct archive *archive, void *context, const void **buffer)
{
    (void)archive;
    struct folder_reader *reader = context;
    DWORD got = 0;
    if (!ReadFile(reader->input, reader->buffer, sizeof(reader->buffer), &got, NULL)) return -1;
    *buffer = reader->buffer;
    return (la_ssize_t)got;
}

static la_int64_t seek_archive(struct archive *archive, void *context, la_int64_t offset, int whence)
{
    (void)archive;
    struct folder_reader *reader = context;
    LARGE_INTEGER position, result;
    position.QuadPart = offset;
    DWORD origin = whence == SEEK_SET ? FILE_BEGIN : whence == SEEK_CUR ? FILE_CURRENT : FILE_END;
    if (!SetFilePointerEx(reader->input, position, &result, origin)) return ARCHIVE_FATAL;
    return result.QuadPart;
}

static WCHAR *path_join(const WCHAR *left, const WCHAR *right)
{
    size_t a = wcslen(left), b = wcslen(right);
    if (a + b + 2 > 32760) return NULL;
    WCHAR *result = malloc((a + b + 2) * sizeof(*result));
    if (!result) return NULL;
    wmemcpy(result, left, a);
    result[a] = L'\\';
    wmemcpy(result + a + 1, right, b + 1);
    return result;
}

/* Only relative, unambiguous Windows paths are accepted from an archive. */
static WCHAR *safe_name(const char *name)
{
    if (!name || !*name || *name == '/' || strchr(name, '\\')) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, NULL, 0);
    if (n <= 1 || n > 32700) return NULL;
    WCHAR *result = malloc((size_t)n * sizeof(*result));
    if (!result) return NULL;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, result, n)) { free(result); return NULL; }
    size_t len = wcslen(result);
    while (len && result[len - 1] == L'/') result[--len] = 0;
    if (!len) { free(result); return NULL; }
    WCHAR *part = result;
    for (WCHAR *p = result;; ++p) {
        if (*p && *p != L'/') {
            if (*p < 32 || wcschr(L"\\:*?\"<>|", *p)) { free(result); return NULL; }
            continue;
        }
        size_t size = (size_t)(p - part);
        if (!size || size > 255 || part[size - 1] == L'.' || part[size - 1] == L' ' ||
            (size == 1 && part[0] == L'.') || (size == 2 && part[0] == L'.' && part[1] == L'.')) { free(result); return NULL; }
        size_t stem = 0;
        while (stem < size && part[stem] != L'.') ++stem;
        if ((stem == 3 && (_wcsnicmp(part, L"CON", 3) == 0 || _wcsnicmp(part, L"PRN", 3) == 0 ||
                           _wcsnicmp(part, L"AUX", 3) == 0 || _wcsnicmp(part, L"NUL", 3) == 0)) ||
            (stem == 4 && (_wcsnicmp(part, L"COM", 3) == 0 || _wcsnicmp(part, L"LPT", 3) == 0) &&
             part[3] >= L'1' && part[3] <= L'9')) { free(result); return NULL; }
        if (!*p) break;
        *p = L'\\'; part = p + 1;
    }
    return result;
}

static int ensure_directories(WCHAR *path, size_t root_length, int include_last)
{
    for (WCHAR *p = path + root_length + 1;; ++p) {
        if (*p && *p != L'\\') continue;
        if (!*p && !include_last) break;
        WCHAR saved = *p; *p = 0;
        if (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) { *p = saved; return 0; }
        DWORD attrs = GetFileAttributesW(path);
        *p = saved;
        if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
        if (!saved) break;
    }
    return 1;
}

static void remove_tree(const WCHAR *path)
{
    WCHAR *pattern = path_join(path, L"*");
    if (!pattern) return;
    WIN32_FIND_DATAW data;
    HANDLE search = FindFirstFileW(pattern, &data);
    free(pattern);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(data.cFileName, L".") || !wcscmp(data.cFileName, L"..")) continue;
            WCHAR *child = path_join(path, data.cFileName);
            if (!child) continue;
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) remove_tree(child);
            else if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(child);
            else DeleteFileW(child);
            free(child);
        } while (FindNextFileW(search, &data));
        FindClose(search);
    }
    RemoveDirectoryW(path);
}

int ps_unzip_large_single(HANDLE source, HANDLE destination, ps_progress_callback progress,
                          void *context, struct ps_job_stages *stages)
{
    LARGE_INTEGER start = { 0 };
    if (!SetFilePointerEx(source, start, NULL, FILE_BEGIN) ||
        !SetFilePointerEx(destination, start, NULL, FILE_BEGIN) || !SetEndOfFile(destination)) return PS_IO;
    struct folder_reader reader = { source, { 0 } };
    struct archive *archive = archive_read_new();
    if (!archive) return PS_MEMORY;
    int status = PS_CORRUPT;
    struct archive_entry *entry = NULL;
    if (archive_read_support_format_zip_seekable(archive) != ARCHIVE_OK ||
        archive_read_set_callback_data(archive, &reader) != ARCHIVE_OK ||
        archive_read_set_read_callback(archive, read_archive) != ARCHIVE_OK ||
        archive_read_set_seek_callback(archive, seek_archive) != ARCHIVE_OK ||
        archive_read_open1(archive) != ARCHIVE_OK || archive_read_next_header(archive, &entry) != ARCHIVE_OK) goto done;
    if (archive_entry_filetype(entry) != AE_IFREG || archive_entry_symlink(entry) ||
        archive_entry_hardlink(entry) || archive_entry_is_encrypted(entry)) { status = PS_UNSUPPORTED; goto done; }
    WCHAR *name = safe_name(archive_entry_pathname_utf8(entry));
    if (!name) goto done;
    free(name);
    la_int64_t declared = archive_entry_size(entry);
    if (declared < 0) { status = PS_UNSUPPORTED; goto done; }
    if (progress && progress(0, (uint64_t)declared, context)) { status = PS_CANCELLED; goto done; }
    if (stages) { ps_report_stage(stages, PS_STAGE_READ); ps_report_stage(stages, PS_STAGE_TRANSFORM); ps_report_stage(stages, PS_STAGE_WRITE); }
    BYTE buffer[65536]; uint64_t completed = 0; la_ssize_t got;
    status = PS_OK;
    while ((got = archive_read_data(archive, buffer, sizeof(buffer))) > 0) {
        DWORD written = 0;
        if (completed > (uint64_t)declared || (uint64_t)got > (uint64_t)declared - completed) { status = PS_CORRUPT; break; }
        if (!WriteFile(destination, buffer, (DWORD)got, &written, NULL) || written != (DWORD)got) { status = PS_IO; break; }
        completed += (uint64_t)got;
        if (progress && progress(completed, (uint64_t)declared, context)) { status = PS_CANCELLED; break; }
    }
    if (status == PS_OK && (got < 0 || completed != (uint64_t)declared)) status = PS_CORRUPT;
    if (status == PS_OK) {
        int next = archive_read_next_header(archive, &entry);
        if (next == ARCHIVE_OK) status = PS_UNSUPPORTED;
        else if (next != ARCHIVE_EOF) status = PS_CORRUPT;
    }
    if (status == PS_OK && stages) ps_report_stage(stages, PS_STAGE_VERIFY);
done:
    if (archive_read_free(archive) != ARCHIVE_OK && status == PS_OK) status = PS_CORRUPT;
    return status;
}

int ps_unzip_folder(HANDLE source, const WCHAR *destination, ps_progress_callback progress,
                    void *context, struct ps_job_stages *stages)
{
    DWORD attrs = GetFileAttributesW(destination);
    if (attrs != INVALID_FILE_ATTRIBUTES) return PS_EXISTS;
    if (GetLastError() != ERROR_FILE_NOT_FOUND) return ps_windows_status(GetLastError());
    const WCHAR *slash = wcsrchr(destination, L'\\');
    if (!slash || !slash[1]) return PS_INVALID_PATH;
    size_t prefix = (size_t)(slash - destination + 1);
    WCHAR *temp = malloc((prefix + 40) * sizeof(*temp));
    if (!temp) return PS_MEMORY;
    wmemcpy(temp, destination, prefix);
    int created = 0;
    for (int i = 0; i < 8; ++i) {
        unsigned long long nonce;
        if (BCryptGenRandom(NULL, (PUCHAR)&nonce, sizeof(nonce), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) break;
        if (swprintf(temp + prefix, 40, L".ps-dir-%016llx", nonce) < 0) break;
        if (CreateDirectoryW(temp, NULL)) { created = 1; break; }
        if (GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    if (!created) { free(temp); return PS_IO; }
    int status = PS_OK;
    if (progress && progress(0, 0, context)) status = PS_CANCELLED;
    LARGE_INTEGER start = { 0 };
    if (status == PS_OK && !SetFilePointerEx(source, start, NULL, FILE_BEGIN)) status = PS_IO;
    struct folder_reader reader = { source, { 0 } };
    struct archive *archive = archive_read_new();
    if (!archive) status = PS_MEMORY;
    if (status == PS_OK && (archive_read_support_format_zip_seekable(archive) != ARCHIVE_OK ||
                            archive_read_set_callback_data(archive, &reader) != ARCHIVE_OK ||
                            archive_read_set_read_callback(archive, read_archive) != ARCHIVE_OK ||
                            archive_read_set_seek_callback(archive, seek_archive) != ARCHIVE_OK ||
                            archive_read_open1(archive) != ARCHIVE_OK)) status = PS_CORRUPT;
    if (status == PS_OK && stages) { ps_report_stage(stages, PS_STAGE_READ); ps_report_stage(stages, PS_STAGE_TRANSFORM); ps_report_stage(stages, PS_STAGE_WRITE); }
    uint64_t completed = 0, entries = 0;
    struct archive_entry *entry = NULL;
    int next = ARCHIVE_EOF;
    while (status == PS_OK && (next = archive_read_next_header(archive, &entry)) == ARCHIVE_OK) {
        if (++entries > 10000000 || archive_entry_symlink(entry) || archive_entry_hardlink(entry) ||
            archive_entry_is_encrypted(entry)) { status = PS_UNSUPPORTED; break; }
        mode_t type = archive_entry_filetype(entry);
        if (type != AE_IFDIR && type != AE_IFREG) { status = PS_UNSUPPORTED; break; }
        la_int64_t declared = archive_entry_size(entry);
        if (type == AE_IFREG && declared < 0) { status = PS_UNSUPPORTED; break; }
        WCHAR *relative = safe_name(archive_entry_pathname_utf8(entry));
        WCHAR *path = relative ? path_join(temp, relative) : NULL;
        free(relative);
        if (!path) { status = PS_CORRUPT; break; }
        if (!ensure_directories(path, wcslen(temp), type == AE_IFDIR)) status = PS_CORRUPT;
        HANDLE file = INVALID_HANDLE_VALUE;
        if (status == PS_OK && type == AE_IFREG) {
            file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
            if (file == INVALID_HANDLE_VALUE) status = PS_CORRUPT;
        }
        free(path);
        if (file != INVALID_HANDLE_VALUE) {
            BYTE buffer[65536]; la_ssize_t got; uint64_t entry_bytes = 0;
            while (status == PS_OK && (got = archive_read_data(archive, buffer, sizeof(buffer))) > 0) {
                DWORD written = 0;
                if (completed > UINT64_MAX - (uint64_t)got || entry_bytes > (uint64_t)declared ||
                    (uint64_t)got > (uint64_t)declared - entry_bytes ||
                    !WriteFile(file, buffer, (DWORD)got, &written, NULL) || written != (DWORD)got) { status = PS_IO; break; }
                completed += (uint64_t)got;
                entry_bytes += (uint64_t)got;
                if (progress && progress(completed, 0, context)) status = PS_CANCELLED;
            }
            if (status == PS_OK && (got < 0 || entry_bytes != (uint64_t)declared)) status = PS_CORRUPT;
            if (!CloseHandle(file) && status == PS_OK) status = PS_IO;
        }
        if (status == PS_OK && progress && progress(completed, 0, context)) status = PS_CANCELLED;
    }
    if (status == PS_OK && (next != ARCHIVE_EOF || entries == 0)) status = PS_CORRUPT;
    if (archive && archive_read_free(archive) != ARCHIVE_OK && status == PS_OK) status = PS_CORRUPT;
    if (status == PS_OK && stages) ps_report_stage(stages, PS_STAGE_VERIFY);
    if (status == PS_OK && progress && progress(UINT64_MAX, 0, context)) status = PS_CANCELLED;
    if (status == PS_OK) {
        if (stages) ps_report_stage(stages, PS_STAGE_PUBLISH);
        if (!MoveFileExW(temp, destination, MOVEFILE_WRITE_THROUGH)) status = ps_windows_status(GetLastError());
    }
    if (status != PS_OK) remove_tree(temp);
    free(temp);
    return status;
}
