#include "security/record_security.h"
#include <openssl/crypto.h>

int ps_aead_open(const EVP_CIPHER *cipher, const uint8_t *key, const uint8_t *nonce,
                 const uint8_t *aad, uint8_t *bytes, int length)
{
    EVP_CIPHER_CTX *context = EVP_CIPHER_CTX_new();
    uint8_t final[EVP_MAX_BLOCK_LENGTH];
    int written;
    int ok = context &&
             EVP_DecryptInit_ex2(context, cipher, key, nonce, NULL) == 1 &&
             EVP_DecryptUpdate(context, NULL, &written, aad, PS_AAD_SIZE) == 1 &&
             EVP_DecryptUpdate(context, bytes, &written, bytes, length) == 1 &&
             written == length &&
             EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_AEAD_SET_TAG, PS_TAG_SIZE, bytes + length) == 1 &&
             EVP_DecryptFinal_ex(context, final, &written) == 1 && written == 0;
    OPENSSL_cleanse(final, sizeof(final));
    EVP_CIPHER_CTX_free(context);
    return ok;
}
