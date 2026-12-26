#include "filesystem/path.h"
#include "archive/output/atomic_publish.h"
#include "archive/process_file.h"
#include "archive/zip_single.h"
#include "archive/zip_folder.h"
#include "security/psk_v1.h"
#include <stdlib.h>
#include <string.h>

/* Compare opened paths so junctions or short names cannot place a ZIP inside its input. */
static int output_outside_folder(HANDLE folder, const WCHAR *output)
{
    WCHAR parent[32768], resolved_folder[32768], resolved_parent[32768];
    DWORD length = GetFullPathNameW(output, 32768, parent, NULL);
    if (!length || length >= 32768) return 0;
    WCHAR *slash = wcsrchr(parent, L'\\');
    if (!slash) return 0;
    if (slash == parent + 2 && parent[1] == L':') slash[1] = 0;
    else *slash = 0;
    HANDLE handle = CreateFileW(parent, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (handle == INVALID_HANDLE_VALUE) return 0;
    DWORD a = GetFinalPathNameByHandleW(folder, resolved_folder, 32768, FILE_NAME_NORMALIZED);
    DWORD b = GetFinalPathNameByHandleW(handle, resolved_parent, 32768, FILE_NAME_NORMALIZED);
    CloseHandle(handle);
    if (!a || a >= 32768 || !b || b >= 32768) return 0;
    while (a > 4 && resolved_folder[a - 1] == L'\\') resolved_folder[--a] = 0;
    return !(_wcsnicmp(resolved_folder, resolved_parent, a) == 0 &&
             (resolved_parent[a] == L'\\' || resolved_parent[a] == 0));
}

static int restore_zip_to_file(HANDLE source, HANDLE output, uint64_t size,
                               ps_progress_callback notify, void *context, struct ps_job_stages *stages)
{
    int status = ps_unzip_single_file(source, output, size, notify, context, stages);
    if (status == PS_UNSUPPORTED || status == PS_CORRUPT)
        status = ps_unzip_large_single(source, output, notify, context, stages);
    return status;
}

int PS_CALL ps_is_psk_v1(const char *input)
{
    WCHAR *path = ps_wide_path(input);
    if (!path) return -1;
    HANDLE source = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    free(path);
    if (source == INVALID_HANDLE_VALUE) return -1;
    BY_HANDLE_FILE_INFORMATION info;
    BYTE magic[8]; DWORD got = 0;
    int result = -1;
    if (GetFileInformationByHandle(source, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        ReadFile(source, magic, sizeof(magic), &got, NULL)) result = ps_psk_v1_has_magic(magic, got);
    CloseHandle(source);
    return result;
}

static int run_job(int operation, int provider, const char *input, const char *output,
                   const uint8_t *password, uint32_t password_length,
                   int compression_level, int psk_v1, ps_progress_callback notify, ps_stage_callback stage, void *context)
{
    if (provider < PS_SEQUENTIAL || provider > PS_CUDA) return PS_UNSUPPORTED;
    if (provider == PS_CUDA && ((operation != PS_ENCRYPT && operation != PS_COMPRESS && operation != PS_EXTRACT) || !ps_cuda_available()))
        return PS_UNSUPPORTED;
    WCHAR *input_path = ps_wide_path(input);
    WCHAR *output_path = ps_wide_path(output);
    HANDLE source = INVALID_HANDLE_VALUE;
    struct ps_output staging = { NULL, INVALID_HANDLE_VALUE };
    struct ps_output compressed = { NULL, INVALID_HANDLE_VALUE };
    struct ps_digest digest = { 0 };
    int status = PS_INVALID_PATH;
    if (input_path == NULL || output_path == NULL) goto cleanup;
    source = CreateFileW(input_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (source == INVALID_HANDLE_VALUE) {
        status = ps_windows_status(GetLastError());
        goto cleanup;
    }
    BY_HANDLE_FILE_INFORMATION info;
    if (GetFileType(source) != FILE_TYPE_DISK || !GetFileInformationByHandle(source, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        status = PS_UNSUPPORTED;
        goto cleanup;
    }
    int is_folder = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (is_folder && operation == PS_COMPRESS && provider == PS_CUDA) { status = PS_UNSUPPORTED; goto cleanup; }
    if (is_folder) {
        if (operation != PS_COMPRESS && operation != PS_ENCRYPT) { status = PS_UNSUPPORTED; goto cleanup; }
        WCHAR full_input[32768], full_output[32768];
        DWORD in_length = GetFullPathNameW(input_path, 32768, full_input, NULL);
        DWORD out_length = GetFullPathNameW(output_path, 32768, full_output, NULL);
        if (!in_length || in_length >= 32768 || !out_length || out_length >= 32768) { status = PS_INVALID_PATH; goto cleanup; }
        while (in_length > 3 && full_input[in_length - 1] == L'\\') full_input[--in_length] = 0;
        if (!output_outside_folder(source, full_output)) { status = PS_INVALID_PATH; goto cleanup; }
        free(input_path);
        input_path = _wcsdup(full_input);
        if (!input_path) { status = PS_MEMORY; goto cleanup; }
    }
    status = ps_open_output(output_path, &staging);
    if (status != PS_OK) goto cleanup;
    if (!ps_digest_start(&digest)) {
        status = PS_IO;
        goto cleanup;
    }

    uint64_t total = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    struct ps_job_stages stages = { stage, context, 0 };
    if (operation == PS_COMPRESS)
        status = provider == PS_CUDA ? ps_zip_cuda_file(source, staging.file, input_path, total, notify, context, &stages)
                 : is_folder ? ps_zip_folder(input_path, staging.file, compression_level, notify, context, &stages)
                 : total >= UINT64_C(0xFE000000) ? ps_zip_large_file(source, staging.file, input_path, total, compression_level, notify, context, &stages)
                 : ps_zip_single_file(source, staging.file, input_path, total, compression_level, notify, context, &stages);
    else if (operation == PS_EXTRACT) {
        status = provider == PS_CUDA ? ps_unzip_cuda_file(source, staging.file, total, notify, context, &stages)
                                     : restore_zip_to_file(source, staging.file, total, notify, context, &stages);
        if (status == PS_UNSUPPORTED && provider != PS_CUDA) {
            ps_discard_output(&staging);
            staging.name = NULL; staging.file = INVALID_HANDLE_VALUE;
            status = ps_unzip_folder(source, output_path, notify, context, &stages);
            goto cleanup;
        }
    }
    else if (operation == PS_ENCRYPT) {
        status = ps_open_output(output_path, &compressed);
        if (status == PS_OK) ps_report_stage(&stages, PS_STAGE_ZIP);
        if (status == PS_OK) status = is_folder ? ps_zip_folder(input_path, compressed.file, compression_level, notify, context, NULL)
            : total >= UINT64_C(0xFE000000) ? ps_zip_large_file(source, compressed.file, input_path, total, compression_level, notify, context, NULL)
            : ps_zip_single_file(source, compressed.file, input_path, total, compression_level, notify, context, NULL);
        LARGE_INTEGER zip_size = { 0 }, beginning = { 0 };
        if (status == PS_OK && (!FlushFileBuffers(compressed.file) ||
            !GetFileSizeEx(compressed.file, &zip_size) || !SetFilePointerEx(compressed.file, beginning, NULL, FILE_BEGIN))) status = PS_IO;
        if (status == PS_OK) {
            status = psk_v1 ? ps_psk_v1_process(compressed.file, staging.file, 1, (uint64_t)zip_size.QuadPart,
                                               password, password_length, notify, context, &stages)
                : ps_process_file(compressed.file, staging.file, PS_ENCRYPT, provider,
                                  (uint64_t)zip_size.QuadPart, &digest, password, password_length,
                                  notify, context, &stages);
        }
    } else {
        BYTE archive_magic[8]; DWORD magic_size = 0;
        LARGE_INTEGER source_start = { 0 };
        if (!ReadFile(source, archive_magic, sizeof(archive_magic), &magic_size, NULL) ||
            !SetFilePointerEx(source, source_start, NULL, FILE_BEGIN)) { status = PS_IO; goto cleanup; }
        status = ps_open_output(output_path, &compressed);
        int is_psk_v1 = ps_psk_v1_has_magic(archive_magic, magic_size);
        if (status == PS_OK)
            status = is_psk_v1 ? ps_psk_v1_process(source, compressed.file, 0, total, password,
                                                   password_length, notify, context, &stages)
                : ps_process_file(source, compressed.file, operation, provider, total, &digest,
                                  password, password_length, notify, context, &stages);
        LARGE_INTEGER size = { 0 }, beginning = { 0 };
        if (status == PS_OK && (!FlushFileBuffers(compressed.file) ||
            !GetFileSizeEx(compressed.file, &size) || !SetFilePointerEx(compressed.file, beginning, NULL, FILE_BEGIN))) status = PS_IO;
        if (status == PS_OK) {
            BYTE signature[4]; DWORD got = 0;
            if (!ReadFile(compressed.file, signature, sizeof(signature), &got, NULL) ||
                !SetFilePointerEx(compressed.file, beginning, NULL, FILE_BEGIN)) status = PS_IO;
            else if (is_psk_v1 || (magic_size >= 4 && memcmp(archive_magic, "PSKF", 4) == 0)) {
                ps_report_stage(&stages, PS_STAGE_EXTRACT);
                status = restore_zip_to_file(compressed.file, staging.file, (uint64_t)size.QuadPart, notify, context, NULL);
                if (status == PS_UNSUPPORTED) {
                    ps_discard_output(&staging);
                    staging.name = NULL; staging.file = INVALID_HANDLE_VALUE;
                    status = ps_unzip_folder(compressed.file, output_path, notify, context, &stages);
                    goto cleanup;
                }
            } else {
                BYTE buffer[65536];
                do {
                    DWORD written = 0;
                    if (!ReadFile(compressed.file, buffer, sizeof(buffer), &got, NULL) ||
                        (got && (!WriteFile(staging.file, buffer, got, &written, NULL) || written != got))) {
                        status = PS_IO; break;
                    }
                } while (got);
            }
        }
    }
    if (status == PS_OK && notify && notify(UINT64_MAX, 0, context)) status = PS_CANCELLED;
    if (status == PS_OK) {
        ps_report_stage(&stages, PS_STAGE_PUBLISH);
        status = ps_publish_output(&staging, output_path);
    }

cleanup:
    ps_discard_output(&staging);
    ps_discard_output(&compressed);
    ps_digest_close(&digest);
    if (source != INVALID_HANDLE_VALUE) CloseHandle(source);
    free(input_path);
    free(output_path);
    return status;
}

int PS_CALL ps_archive_file(int operation, const char *input, const char *output,
                            ps_progress_callback notify, void *context)
{
    return ps_archive_file_with_provider(operation, PS_OPENMP, input, output, notify, context);
}

int PS_CALL ps_archive_file_with_provider(int operation, int provider, const char *input,
                                          const char *output, ps_progress_callback notify, void *context)
{
    if (operation != PS_COMPRESS && operation != PS_EXTRACT) return PS_UNSUPPORTED;
    return ps_observed_archive_file(operation, provider, input, output, NULL, 0, notify, NULL, context);
}

int PS_CALL ps_secure_archive_file(int operation, int provider, const char *input,
                                   const char *output, const uint8_t *password, uint32_t password_length,
                                   ps_progress_callback notify, void *context)
{
    if (operation != PS_ENCRYPT && operation != PS_DECRYPT) return PS_UNSUPPORTED;
    return ps_observed_archive_file(operation, provider, input, output, password, password_length, notify, NULL, context);
}

int PS_CALL ps_observed_archive_file(int operation, int provider, const char *input,
                                     const char *output, const uint8_t *password, uint32_t password_length,
                                     ps_progress_callback notify, ps_stage_callback stage, void *context)
{
    if (operation < PS_COMPRESS || operation > PS_DECRYPT) return PS_UNSUPPORTED;
    if ((operation == PS_ENCRYPT || operation == PS_DECRYPT) &&
        (password == NULL || password_length == 0 || password_length > 1024)) return PS_INVALID_PASSWORD;
    return run_job(operation, provider, input, output, password, password_length, 6, 0, notify, stage, context);
}

int PS_CALL ps_observed_archive_configured(int operation, int provider, int compression_level,
                                           const char *input, const char *output,
                                           const uint8_t *password, uint32_t password_length,
                                           ps_progress_callback notify, ps_stage_callback stage, void *context)
{
    if (operation < PS_COMPRESS || operation > PS_DECRYPT || compression_level < 1 || compression_level > 9)
        return PS_UNSUPPORTED;
    if ((operation == PS_ENCRYPT || operation == PS_DECRYPT) &&
        (password == NULL || password_length == 0 || password_length > 1024)) return PS_INVALID_PASSWORD;
    return run_job(operation, provider, input, output, password, password_length,
                   compression_level, 0, notify, stage, context);
}

int PS_CALL ps_observed_psk_v1(int operation, int compression_level, const char *input,
                               const char *output, const uint8_t *password, uint32_t password_length,
                               ps_progress_callback notify, ps_stage_callback stage, void *context)
{
    if ((operation != PS_ENCRYPT && operation != PS_DECRYPT) || compression_level < 1 || compression_level > 9)
        return PS_UNSUPPORTED;
    if (!password || !password_length || password_length > 1024) return PS_INVALID_PASSWORD;
    return run_job(operation, PS_SEQUENTIAL, input, output, password, password_length,
                   compression_level, 1, notify, stage, context);
}
