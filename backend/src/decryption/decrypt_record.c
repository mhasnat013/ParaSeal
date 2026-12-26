#include "decryption/decrypt_record.h"
#include "paraseal/engine.h"
#include <openssl/crypto.h>
#include <string.h>

int ps_decrypt_record(HANDLE file, struct ps_record_security *security, uint64_t index,
                      uint32_t field, int footer, uint8_t *plain, uint32_t length)
{
    uint8_t nonce[PS_NONCE_SIZE], aad[PS_AAD_SIZE];
    uint8_t *scratch = security->scratch;
    int status = ps_read_exact(file, scratch, length + PS_RECORD_OVERHEAD);
    if (status != PS_OK) return status;
    ps_record_parameters(security, index, field, footer, nonce, aad);
    /* Only the private scratch buffer holds unauthenticated EVP output. Release
       a record to the decompressor after both authentication checks succeed. */
    int ok = ps_chacha20_poly1305_open(security->chacha_key, nonce, aad,
                          scratch, (int)length + PS_TAG_SIZE) &&
             ps_aes_256_gcm_open(security->aes_key, nonce, aad, scratch, (int)length);
    if (ok) memcpy(plain, scratch, length);
    OPENSSL_cleanse(scratch, length + PS_RECORD_OVERHEAD);
    return ok ? PS_OK : PS_AUTH;
}
