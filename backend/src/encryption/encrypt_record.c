#include "encryption/encrypt_record.h"
#include "paraseal/engine.h"
#include <openssl/crypto.h>
#include <string.h>

int ps_encrypt_record(HANDLE file, struct ps_record_security *security, uint64_t index,
                      uint32_t field, int footer, const uint8_t *plain, uint32_t length)
{
    uint8_t nonce[PS_NONCE_SIZE], aad[PS_AAD_SIZE];
    uint8_t *scratch = security->scratch;
    ps_record_parameters(security, index, field, footer, nonce, aad);
    memcpy(scratch, plain, length);
    /* Seal the compressed bytes with AES-GCM, then seal its ciphertext and tag together. */
    int ok = ps_aes_256_gcm_seal(security->aes_key, nonce, aad, scratch, (int)length) &&
             ps_chacha20_poly1305_seal(security->chacha_key, nonce, aad,
                          scratch, (int)length + PS_TAG_SIZE) &&
             ps_write_exact(file, scratch, length + PS_RECORD_OVERHEAD);
    OPENSSL_cleanse(scratch, length + PS_RECORD_OVERHEAD);
    return ok ? PS_OK : PS_IO;
}
