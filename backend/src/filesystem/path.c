#include "filesystem/path.h"
#include <stdlib.h>
#include <wchar.h>

WCHAR *ps_wide_path(const char *path)
{
    if (path == NULL || *path == '\0') return NULL;
    int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (units == 0) return NULL;
    WCHAR *result = malloc((size_t)units * sizeof(*result));
    if (result == NULL) return NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, result, units) == 0) {
        free(result);
        return NULL;
    }
    /* Accept ordinary drive and UNC paths only. Exclude device namespaces and streams. */
    int drive = units >= 4 && ((result[0] >= L'A' && result[0] <= L'Z') ||
                               (result[0] >= L'a' && result[0] <= L'z')) &&
                               result[1] == L':' && result[2] == L'\\';
    int unc = units >= 5 && result[0] == L'\\' && result[1] == L'\\' &&
              result[2] != L'.' && result[2] != L'?' && result[2] != L'\\';
    if ((!drive && !unc) || wcschr(result + (drive ? 2 : 0), L':') != NULL ||
        wcspbrk(result, L"*?\"<>|/") != NULL) {
        free(result);
        return NULL;
    }
    return result;
}

char *ps_utf8_name(const WCHAR *name)
{
    int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, -1, NULL, 0, NULL, NULL);
    if (bytes == 0) return NULL;
    char *result = malloc((size_t)bytes);
    if (result == NULL) return NULL;
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, -1, result, bytes, NULL, NULL) == 0) {
        free(result);
        return NULL;
    }
    return result;
}

int ps_windows_status(DWORD error)
{
    switch (error) {
        case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME:
            return PS_INVALID_PATH;
        case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS:
            return PS_EXISTS;
        default:
            return PS_IO;
    }
}
