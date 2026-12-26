#include "security/record_security.h"
#include "paraseal/engine.h"
#include <openssl/crypto.h>
#include <string.h>

int ps_record_security_start(struct ps_record_security *security, const uint8_t *password, size_t length)
{
    uint8_t master[PS_KEY_SIZE];
    const uint8_t *salt = security->header + PS_ARCHIVE_HEADER_SIZE;
    int ok = ps_argon2id(password, length, salt, master) &&
             ps_hkdf(master, salt, "ParaSeal/PSE1/AES-256-GCM", security->aes_key) &&
             ps_hkdf(master, salt, "ParaSeal/PSE1/ChaCha20-Poly1305", security->chacha_key);
    OPENSSL_cleanse(master, sizeof(master));
    if (!ok) return PS_IO;
    security->scratch = OPENSSL_malloc(PS_BLOCK_SIZE + PS_RECORD_OVERHEAD);
    return security->scratch ? PS_OK : PS_MEMORY;
}

void ps_record_security_end(struct ps_record_security *security)
{
    OPENSSL_clear_free(security->scratch, PS_BLOCK_SIZE + PS_RECORD_OVERHEAD);
    OPENSSL_cleanse(security, sizeof(*security));
}

void ps_record_parameters(const struct ps_record_security *security, uint64_t index, uint32_t field,
                          int footer, uint8_t *nonce, uint8_t *aad)
{
    /* A fresh random salt derives fresh keys for each archive. Within an archive
       each consecutive record, including the footer, has a distinct nonce. */
    memcpy(nonce, "PSE1", 4);
    ps_store_le(nonce + 4, index, 8);
    memcpy(aad, security->header, PS_SECURE_HEADER_SIZE);
    ps_store_le(aad + PS_SECURE_HEADER_SIZE, index, 8);
    ps_store_le(aad + PS_SECURE_HEADER_SIZE + 8, field, 4);
    aad[PS_AAD_SIZE - 1] = (uint8_t)footer;
}
