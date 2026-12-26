#include "filesystem/path.h"
#include <stdlib.h>
#include <wchar.h>

static int file_kind(DWORD attributes)
{
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) return PS_LINK;
    return attributes & FILE_ATTRIBUTE_DIRECTORY ? PS_DIRECTORY : PS_FILE;
}

static uint64_t file_size(DWORD high, DWORD low, int kind)
{
    return kind == PS_FILE ? ((uint64_t)high << 32) | low : 0;
}

uint32_t PS_CALL ps_abi_version(void)
{
    return 1;
}

int PS_CALL ps_inspect(const char *path, uint64_t *bytes, int *kind)
{
    if (bytes == NULL || kind == NULL) return PS_INVALID_PATH;
    WCHAR *wide = ps_wide_path(path);
    if (wide == NULL) return PS_INVALID_PATH;
    WIN32_FILE_ATTRIBUTE_DATA data;
    BOOL found = GetFileAttributesExW(wide, GetFileExInfoStandard, &data);
    DWORD error = GetLastError();
    free(wide);
    if (!found) return ps_windows_status(error);
    *kind = file_kind(data.dwFileAttributes);
    *bytes = file_size(data.nFileSizeHigh, data.nFileSizeLow, *kind);
    return PS_OK;
}

int PS_CALL ps_list_directory(const char *path, ps_entry_callback callback, void *context)
{
    uint64_t ignored;
    int kind;
    if (callback == NULL) return PS_INVALID_PATH;
    int status = ps_inspect(path, &ignored, &kind);
    if (status != PS_OK) return status;
    if (kind != PS_DIRECTORY) return PS_UNSUPPORTED;

    WCHAR *wide = ps_wide_path(path);
    if (wide == NULL) return PS_INVALID_PATH;
    size_t length = wcslen(wide);
    WCHAR *pattern = realloc(wide, (length + 3) * sizeof(*wide));
    if (pattern == NULL) {
        free(wide);
        return PS_MEMORY;
    }
    wcscpy(pattern + length, pattern[length - 1] == L'\\' ? L"*" : L"\\*");
    WIN32_FIND_DATAW entry;
    HANDLE search = FindFirstFileW(pattern, &entry);
    DWORD error = GetLastError();
    free(pattern);
    if (search == INVALID_HANDLE_VALUE) return error == ERROR_FILE_NOT_FOUND ? PS_OK : ps_windows_status(error);

    do {
        if (wcscmp(entry.cFileName, L".") == 0 || wcscmp(entry.cFileName, L"..") == 0) continue;
        char *name = ps_utf8_name(entry.cFileName);
        if (name == NULL) {
            status = PS_MEMORY;
            break;
        }
        kind = file_kind(entry.dwFileAttributes);
        int stop = callback(name, file_size(entry.nFileSizeHigh, entry.nFileSizeLow, kind), kind, context);
        free(name);
        if (stop) {
            status = PS_CANCELLED;
            break;
        }
    } while (FindNextFileW(search, &entry));
    if (status == PS_OK && GetLastError() != ERROR_NO_MORE_FILES) status = PS_IO;
    FindClose(search);
    return status;
}
