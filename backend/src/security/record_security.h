#ifndef PS_RECORD_SECURITY_H
#define PS_RECORD_SECURITY_H
#include "archive/file_format.h"
#include <openssl/evp.h>

enum {
    PS_SALT_SIZE = 16, PS_KEY_SIZE = 32, PS_NONCE_SIZE = 12, PS_TAG_SIZE = 16,
    PS_SECURE_HEADER_SIZE = PS_ARCHIVE_HEADER_SIZE + PS_SALT_SIZE,
    PS_AAD_SIZE = PS_SECURE_HEADER_SIZE + 13,
    PS_RECORD_OVERHEAD = 2 * PS_TAG_SIZE
};

struct ps_record_security {
    uint8_t aes_key[PS_KEY_SIZE];
    uint8_t chacha_key[PS_KEY_SIZE];
    uint8_t header[PS_SECURE_HEADER_SIZE];
    uint8_t *scratch;
};

int ps_record_security_start(struct ps_record_security *security, const uint8_t *password, size_t length);
void ps_record_security_end(struct ps_record_security *security);
int ps_argon2id(const uint8_t *password, size_t length, const uint8_t *salt, uint8_t *master);
int ps_hkdf(const uint8_t *master, const uint8_t *salt, const char *label, uint8_t *key);
void ps_record_parameters(const struct ps_record_security *security, uint64_t index, uint32_t field,
                          int footer, uint8_t *nonce, uint8_t *aad);

int ps_aead_seal(const EVP_CIPHER *cipher, const uint8_t *key, const uint8_t *nonce,
                 const uint8_t *aad, uint8_t *bytes, int length);
int ps_aead_open(const EVP_CIPHER *cipher, const uint8_t *key, const uint8_t *nonce,
                 const uint8_t *aad, uint8_t *bytes, int length);
#endif
