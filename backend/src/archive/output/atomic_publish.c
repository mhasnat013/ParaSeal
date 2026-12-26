#include "archive/output/atomic_publish.h"
#include "filesystem/path.h"
#include <bcrypt.h>
#include <stdlib.h>
#include <wchar.h>

int ps_open_output(const WCHAR *destination, struct ps_output *output)
{
    const WCHAR *slash = wcsrchr(destination, L'\\');
    if (slash == NULL || slash[1] == 0) return PS_INVALID_PATH;
    DWORD attributes = GetFileAttributesW(destination);
    if (attributes != INVALID_FILE_ATTRIBUTES) return PS_EXISTS;
    DWORD error = GetLastError();
    if (error != ERROR_FILE_NOT_FOUND) return ps_windows_status(error);

    size_t prefix = (size_t)(slash - destination + 1);
    size_t capacity = prefix + 32;
    WCHAR *name = malloc(capacity * sizeof(*name));
    if (name == NULL) return PS_MEMORY;
    wmemcpy(name, destination, prefix);
    unsigned long long random;
    for (int i = 0; i < 8; ++i) {
        if (BCryptGenRandom(NULL, (PUCHAR)&random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            free(name);
            return PS_IO;
        }
        if (swprintf(name + prefix, capacity - prefix, L".ps-%016llx.part", random) < 0) {
            free(name);
            return PS_IO;
        }
        HANDLE file = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE) {
            output->name = name;
            output->file = file;
            return PS_OK;
        }
        error = GetLastError();
        if (ps_windows_status(error) != PS_EXISTS) break;
    }
    free(name);
    return ps_windows_status(error);
}

int ps_publish_output(struct ps_output *output, const WCHAR *destination)
{
    if (!FlushFileBuffers(output->file)) return PS_IO;
    if (!CloseHandle(output->file)) return PS_IO;
    output->file = INVALID_HANDLE_VALUE;
    if (!MoveFileExW(output->name, destination, MOVEFILE_WRITE_THROUGH)) return ps_windows_status(GetLastError());
    free(output->name);
    output->name = NULL;
    return PS_OK;
}

void ps_discard_output(struct ps_output *output)
{
    if (output->file != INVALID_HANDLE_VALUE) CloseHandle(output->file);
    if (output->name != NULL) DeleteFileW(output->name);
    free(output->name);
}
