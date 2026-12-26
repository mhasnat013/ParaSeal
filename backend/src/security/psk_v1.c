#include "security/psk_v1.h"
#include "security/record_security.h"
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <string.h>

enum { HEADER_SIZE = 80, RECORD_SIZE = 17, AAD_SIZE = HEADER_SIZE + RECORD_SIZE };
static const uint8_t psk_magic[8] = { 'P', 'S', 'K', 0, '\r', '\n', 0x1a, '\n' };

int ps_psk_v1_has_magic(const uint8_t *bytes, size_t length)
{
    return bytes && length >= sizeof(psk_magic) && memcmp(bytes, psk_magic, sizeof(psk_magic)) == 0;
}

static int cipher_record(const EVP_CIPHER *cipher, int encrypt, const uint8_t *key,
                         const uint8_t *nonce, const uint8_t *aad, uint8_t *bytes, int length)
{
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    uint8_t final[EVP_MAX_BLOCK_LENGTH];
    int written = 0;
    int ok = ctx && (encrypt ? EVP_EncryptInit_ex2(ctx, cipher, key, nonce, NULL)
                            : EVP_DecryptInit_ex2(ctx, cipher, key, nonce, NULL)) == 1;
    if (ok) ok = (encrypt ? EVP_EncryptUpdate(ctx, NULL, &written, aad, AAD_SIZE)
                          : EVP_DecryptUpdate(ctx, NULL, &written, aad, AAD_SIZE)) == 1;
    if (ok) ok = (encrypt ? EVP_EncryptUpdate(ctx, bytes, &written, bytes, length)
                          : EVP_DecryptUpdate(ctx, bytes, &written, bytes, length)) == 1 && written == length;
    if (ok && !encrypt) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, PS_TAG_SIZE, bytes + length) == 1;
    if (ok) ok = (encrypt ? EVP_EncryptFinal_ex(ctx, final, &written)
                          : EVP_DecryptFinal_ex(ctx, final, &written)) == 1 && written == 0;
    if (ok && encrypt) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, PS_TAG_SIZE, bytes + length) == 1;
    OPENSSL_cleanse(final, sizeof(final));
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}

static int nonce_for(const uint8_t *prefix, uint64_t index, uint8_t *nonce)
{
    static const char label[] = "ParaSeal/PSK1/nonce";
    uint8_t input[sizeof(label) - 1 + 8], digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    memcpy(input, label, sizeof(label) - 1);
    ps_store_le(input + sizeof(label) - 1, index, 8);
    int ok = HMAC(EVP_sha256(), prefix, 16, input, sizeof(input), digest, &length) != NULL && length >= PS_NONCE_SIZE;
    if (ok) memcpy(nonce, digest, PS_NONCE_SIZE);
    OPENSSL_cleanse(digest, sizeof(digest));
    return ok;
}

static int protect_record(int encrypt, HANDLE file, const uint8_t *header, const uint8_t *aes,
                          const uint8_t *chacha, uint64_t index, uint32_t length, int final,
                          uint8_t *bytes)
{
    uint8_t record[RECORD_SIZE] = { 0 }, aad[AAD_SIZE], nonce[PS_NONCE_SIZE];
    ps_store_le(record, index, 8);
    ps_store_le(record + 8, length, 4);
    record[12] = (uint8_t)final;
    ps_store_le(record + 13, (uint64_t)length + PS_RECORD_OVERHEAD, 4);
    memcpy(aad, header, HEADER_SIZE);
    memcpy(aad + HEADER_SIZE, record, RECORD_SIZE);
    if (!nonce_for(header + 48, index, nonce)) return PS_IO;
    if (encrypt) {
        if (!cipher_record(EVP_aes_256_gcm(), 1, aes, nonce, aad, bytes, (int)length) ||
            !cipher_record(EVP_chacha20_poly1305(), 1, chacha, nonce, aad, bytes, (int)length + PS_TAG_SIZE)) return PS_IO;
        return ps_write_exact(file, record, sizeof(record)) &&
               ps_write_exact(file, bytes, length + PS_RECORD_OVERHEAD) ? PS_OK : PS_IO;
    }
    int status = ps_read_exact(file, bytes, length + PS_RECORD_OVERHEAD);
    if (status != PS_OK) return status;
    if (!cipher_record(EVP_chacha20_poly1305(), 0, chacha, nonce, aad, bytes, (int)length + PS_TAG_SIZE) ||
        !cipher_record(EVP_aes_256_gcm(), 0, aes, nonce, aad, bytes, (int)length)) return PS_AUTH;
    return PS_OK;
}

int ps_psk_v1_process(HANDLE source, HANDLE destination, int encrypt, uint64_t input_size,
                      const uint8_t *password, size_t password_length,
                      ps_progress_callback progress, void *context, struct ps_job_stages *stages)
{
    uint8_t header[HEADER_SIZE] = { 0 }, master[PS_KEY_SIZE] = { 0 }, aes[PS_KEY_SIZE] = { 0 },
            chacha[PS_KEY_SIZE] = { 0 }, expected[PS_SHA256_SIZE] = { 0 }, actual[PS_SHA256_SIZE] = { 0 };
    uint8_t *bytes = NULL;
    struct ps_digest digest = { 0 };
    int status = PS_CORRUPT;
    uint64_t total = input_size, completed = 0, index = 0;
    if (encrypt) {
        memcpy(header, psk_magic, sizeof(psk_magic));
        ps_store_le(header + 8, 1, 2); ps_store_le(header + 10, HEADER_SIZE, 2);
        ps_store_le(header + 16, 1, 4); ps_store_le(header + 20, 65536, 4);
        ps_store_le(header + 24, 3, 4); ps_store_le(header + 28, 1, 4);
        ps_store_le(header + 64, input_size, 8); ps_store_le(header + 72, PS_BLOCK_SIZE, 4);
        if (RAND_bytes(header + 32, 32) != 1) { status = PS_IO; goto cleanup; }
    } else {
        if (input_size < HEADER_SIZE + RECORD_SIZE + PS_SHA256_SIZE + PS_RECORD_OVERHEAD ||
            ps_read_exact(source, header, HEADER_SIZE) != PS_OK || !ps_psk_v1_has_magic(header, HEADER_SIZE) ||
            ps_load_le(header + 8, 2) != 1 || ps_load_le(header + 10, 2) != HEADER_SIZE ||
            ps_load_le(header + 12, 4) != 0 || ps_load_le(header + 16, 4) != 1 ||
            ps_load_le(header + 20, 4) != 65536 || ps_load_le(header + 24, 4) != 3 ||
            ps_load_le(header + 28, 4) != 1 || ps_load_le(header + 72, 4) != PS_BLOCK_SIZE ||
            ps_load_le(header + 76, 4) != 0) goto cleanup;
        total = ps_load_le(header + 64, 8);
        if (total > input_size - HEADER_SIZE - RECORD_SIZE - PS_SHA256_SIZE - PS_RECORD_OVERHEAD) goto cleanup;
    }
    if (progress && progress(0, total, context)) { status = PS_CANCELLED; goto cleanup; }
    if (stages) ps_report_stage(stages, PS_STAGE_KEYS);
    if (!ps_argon2id(password, password_length, header + 32, master) ||
        !ps_hkdf(master, header + 32, "ParaSeal/PSK1/AES-256-GCM", aes) ||
        !ps_hkdf(master, header + 32, "ParaSeal/PSK1/ChaCha20-Poly1305", chacha) ||
        !ps_digest_start(&digest)) { status = PS_IO; goto cleanup; }
    bytes = OPENSSL_malloc(PS_BLOCK_SIZE + PS_RECORD_OVERHEAD);
    if (!bytes) { status = PS_MEMORY; goto cleanup; }
    if (encrypt && !ps_write_exact(destination, header, HEADER_SIZE)) { status = PS_IO; goto cleanup; }
    if (stages) ps_report_stage(stages, PS_STAGE_READ);
    status = PS_OK;
    while (status == PS_OK && completed < total) {
        uint32_t length;
        if (encrypt) {
            length = total - completed > PS_BLOCK_SIZE ? PS_BLOCK_SIZE : (uint32_t)(total - completed);
            status = ps_read_exact(source, bytes, length);
            if (status == PS_OK && !ps_digest_update(&digest, bytes, length)) status = PS_IO;
            if (stages) ps_report_stage(stages, PS_STAGE_SEAL);
            if (status == PS_OK) status = protect_record(1, destination, header, aes, chacha, index, length, 0, bytes);
        } else {
            uint8_t record[RECORD_SIZE];
            status = ps_read_exact(source, record, sizeof(record));
            if (status != PS_OK) break;
            length = (uint32_t)ps_load_le(record + 8, 4);
            if (ps_load_le(record, 8) != index || record[12] != 0 || !length || length > PS_BLOCK_SIZE ||
                length > total - completed || ps_load_le(record + 13, 4) != (uint64_t)length + PS_RECORD_OVERHEAD) { status = PS_CORRUPT; break; }
            if (stages) ps_report_stage(stages, PS_STAGE_AUTHENTICATE);
            status = protect_record(0, source, header, aes, chacha, index, length, 0, bytes);
            if (status == PS_OK && (!ps_digest_update(&digest, bytes, length) || !ps_write_exact(destination, bytes, length))) status = PS_IO;
        }
        if (status != PS_OK) break;
        if (stages) ps_report_stage(stages, PS_STAGE_WRITE);
        completed += length; ++index;
        if (progress && progress(completed, total, context)) status = PS_CANCELLED;
    }
    if (status != PS_OK) goto cleanup;
    if (!ps_digest_finish(&digest, actual)) { status = PS_IO; goto cleanup; }
    if (stages) ps_report_stage(stages, PS_STAGE_VERIFY);
    if (encrypt) {
        memcpy(bytes, actual, PS_SHA256_SIZE);
        status = protect_record(1, destination, header, aes, chacha, index, PS_SHA256_SIZE, 1, bytes);
    } else {
        uint8_t record[RECORD_SIZE], trailing;
        DWORD got = 0;
        status = ps_read_exact(source, record, sizeof(record));
        if (status == PS_OK && (ps_load_le(record, 8) != index || ps_load_le(record + 8, 4) != PS_SHA256_SIZE ||
            record[12] != 1 || ps_load_le(record + 13, 4) != PS_SHA256_SIZE + PS_RECORD_OVERHEAD)) status = PS_CORRUPT;
        if (status == PS_OK) status = protect_record(0, source, header, aes, chacha, index, PS_SHA256_SIZE, 1, bytes);
        if (status == PS_OK) memcpy(expected, bytes, PS_SHA256_SIZE);
        if (status == PS_OK && CRYPTO_memcmp(expected, actual, PS_SHA256_SIZE) != 0) status = PS_CORRUPT;
        if (status == PS_OK && (!ReadFile(source, &trailing, 1, &got, NULL) || got != 0)) status = PS_CORRUPT;
    }
cleanup:
    OPENSSL_clear_free(bytes, PS_BLOCK_SIZE + PS_RECORD_OVERHEAD);
    OPENSSL_cleanse(master, sizeof(master)); OPENSSL_cleanse(aes, sizeof(aes));
    OPENSSL_cleanse(chacha, sizeof(chacha)); OPENSSL_cleanse(expected, sizeof(expected));
    OPENSSL_cleanse(actual, sizeof(actual));
    ps_digest_close(&digest);
    return status;
}
