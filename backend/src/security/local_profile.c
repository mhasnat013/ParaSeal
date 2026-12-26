#include "archive/file_format.h"
#include "archive/output/atomic_publish.h"
#include "filesystem/path.h"
#include "security/record_security.h"
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t signature[] = { 'P', 'S', 'I', 'N', 1, 0, 0, 0 };

int PS_CALL ps_local_profile(const char *path, const uint8_t *password, uint32_t length, int create)
{
    if (!password || length == 0 || length > 1024) return PS_INVALID_PASSWORD;
    WCHAR *wide = ps_wide_path(path);
    if (!wide) return PS_INVALID_PATH;
    uint8_t record[sizeof(signature) + PS_SALT_SIZE + PS_KEY_SIZE];
    uint8_t *salt = record + sizeof(signature);
    uint8_t *digest = salt + PS_SALT_SIZE;
    uint8_t candidate[PS_KEY_SIZE] = { 0 };
    int status = PS_IO;

    if (create) {
        struct ps_output out = { NULL, INVALID_HANDLE_VALUE };
        status = ps_open_output(wide, &out);
        if (status == PS_OK) {
            memcpy(record, signature, sizeof(signature));
            if (RAND_bytes(salt, PS_SALT_SIZE) != 1 ||
                !ps_argon2id(password, length, salt, digest) ||
                !ps_write_exact(out.file, record, sizeof(record)))
                status = PS_IO;
            else
                status = ps_publish_output(&out, wide);
            ps_discard_output(&out);
        }
    } else {
        HANDLE handle = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                    FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (handle == INVALID_HANDLE_VALUE) status = ps_windows_status(GetLastError());
        else {
            LARGE_INTEGER size;
            status = GetFileSizeEx(handle, &size) && size.QuadPart == sizeof(record)
                ? ps_read_exact(handle, record, sizeof(record)) : PS_CORRUPT;
            CloseHandle(handle);
            if (status == PS_OK && memcmp(record, signature, sizeof(signature))) status = PS_CORRUPT;
            if (status == PS_OK && !ps_argon2id(password, length, salt, candidate)) status = PS_IO;
            if (status == PS_OK && CRYPTO_memcmp(digest, candidate, sizeof(candidate))) status = PS_AUTH;
        }
    }

    OPENSSL_cleanse(record, sizeof(record));
    OPENSSL_cleanse(candidate, sizeof(candidate));
    free(wide);
    return status;
}
