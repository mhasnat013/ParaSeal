#include "decryption/decrypt_record.h"

int ps_chacha20_poly1305_open(const uint8_t *key, const uint8_t *nonce, const uint8_t *aad,
                              uint8_t *bytes, int length)
{
    return ps_aead_open(EVP_chacha20_poly1305(), key, nonce, aad, bytes, length);
}
