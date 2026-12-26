#include "decryption/decrypt_record.h"

int ps_aes_256_gcm_open(const uint8_t *key, const uint8_t *nonce, const uint8_t *aad,
                        uint8_t *bytes, int length)
{
    return ps_aead_open(EVP_aes_256_gcm(), key, nonce, aad, bytes, length);
}
