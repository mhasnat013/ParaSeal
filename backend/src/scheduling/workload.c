#include "filesystem/path.h"
#include <stdlib.h>
#include <wchar.h>

struct workload {
    uint64_t bytes, files, visited;
    int ascii;
    ps_progress_callback notify;
    void *context;
};

static void inspect_name(struct workload *work, const WCHAR *name)
{
    for (; *name; ++name) if (*name < 32 || *name > 126) { work->ascii = 0; break; }
}

static WCHAR *join(const WCHAR *left, const WCHAR *right)
{
    size_t a = wcslen(left), b = wcslen(right);
    if (a > 32760 || b > 32760 || a + b + 2 > 32760) return NULL;
    WCHAR *out = malloc((a + b + 2) * sizeof(*out));
    if (!out) return NULL;
    wmemcpy(out, left, a); out[a] = L'\\'; wmemcpy(out + a + 1, right, b + 1);
    return out;
}

static int measure(struct workload *work, const WCHAR *directory, unsigned depth)
{
    if (depth > 256) return PS_UNSUPPORTED;
    WCHAR *pattern = join(directory, L"*");
    if (!pattern) return PS_MEMORY;
    WIN32_FIND_DATAW data;
    HANDLE search = FindFirstFileW(pattern, &data);
    DWORD error = GetLastError(); free(pattern);
    if (search == INVALID_HANDLE_VALUE) return error == ERROR_FILE_NOT_FOUND ? PS_OK : ps_windows_status(error);
    int status = PS_OK;
    do {
        if (!wcscmp(data.cFileName, L".") || !wcscmp(data.cFileName, L"..")) continue;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { status = PS_UNSUPPORTED; break; }
        inspect_name(work, data.cFileName);
        if (work->visited == UINT64_MAX) { status = PS_UNSUPPORTED; break; }
        ++work->visited;
        if (work->notify && (work->visited % 128u) == 0 && work->notify(work->bytes, 0, work->context)) { status = PS_CANCELLED; break; }
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            WCHAR *child = join(directory, data.cFileName);
            if (!child) { status = PS_MEMORY; break; }
            status = measure(work, child, depth + 1);
            free(child);
            if (status != PS_OK) break;
        } else {
            uint64_t bytes = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
            if (work->bytes > UINT64_MAX - bytes || work->files == UINT64_MAX) { status = PS_UNSUPPORTED; break; }
            work->bytes += bytes; ++work->files;
        }
    } while (FindNextFileW(search, &data));
    if (status == PS_OK && GetLastError() != ERROR_NO_MORE_FILES) status = PS_IO;
    FindClose(search);
    return status;
}

int PS_CALL ps_measure_folder(const char *path, uint64_t *bytes, uint64_t *files, int *ascii_paths,
                              ps_progress_callback notify, void *context)
{
    if (!bytes || !files || !ascii_paths) return PS_INVALID_PATH;
    WCHAR *wide = ps_wide_path(path);
    if (!wide) return PS_INVALID_PATH;
    HANDLE root = CreateFileW(wide, FILE_READ_ATTRIBUTES, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (root == INVALID_HANDLE_VALUE) { int result = ps_windows_status(GetLastError()); free(wide); return result; }
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(root, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        CloseHandle(root); free(wide); return PS_UNSUPPORTED;
    }
    struct workload work = { 0, 0, 0, 1, notify, context };
    inspect_name(&work, wide);
    int status = notify && notify(0, 0, context) ? PS_CANCELLED : measure(&work, wide, 0);
    if (status == PS_OK && notify && notify(work.bytes, 0, context)) status = PS_CANCELLED;
    if (status == PS_OK) { *bytes = work.bytes; *files = work.files; *ascii_paths = work.ascii; }
    CloseHandle(root); free(wide);
    return status;
}
