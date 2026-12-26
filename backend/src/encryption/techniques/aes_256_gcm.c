#include "encryption/encrypt_record.h"

int ps_aes_256_gcm_seal(const uint8_t *key, const uint8_t *nonce, const uint8_t *aad,
                        uint8_t *bytes, int length)
{
    return ps_aead_seal(EVP_aes_256_gcm(), key, nonce, aad, bytes, length);
}
