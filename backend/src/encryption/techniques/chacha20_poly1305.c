#include "encryption/encrypt_record.h"

int ps_chacha20_poly1305_seal(const uint8_t *key, const uint8_t *nonce, const uint8_t *aad,
                              uint8_t *bytes, int length)
{
    return ps_aead_seal(EVP_chacha20_poly1305(), key, nonce, aad, bytes, length);
}
