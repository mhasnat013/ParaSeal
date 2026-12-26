#include "security/record_security.h"

int ps_aead_seal(const EVP_CIPHER *cipher, const uint8_t *key, const uint8_t *nonce,
                 const uint8_t *aad, uint8_t *bytes, int length)
{
    EVP_CIPHER_CTX *context = EVP_CIPHER_CTX_new();
    uint8_t final[EVP_MAX_BLOCK_LENGTH];
    int written;
    int ok = context &&
             EVP_EncryptInit_ex2(context, cipher, key, nonce, NULL) == 1 &&
             EVP_EncryptUpdate(context, NULL, &written, aad, PS_AAD_SIZE) == 1 &&
             EVP_EncryptUpdate(context, bytes, &written, bytes, length) == 1 &&
             written == length &&
             EVP_EncryptFinal_ex(context, final, &written) == 1 && written == 0 &&
             EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_AEAD_GET_TAG, PS_TAG_SIZE, bytes + length) == 1;
    EVP_CIPHER_CTX_free(context);
    return ok;
}
