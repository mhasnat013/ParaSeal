#ifndef PS_ENCRYPT_RECORD_H
#define PS_ENCRYPT_RECORD_H
#include "security/record_security.h"

int ps_encrypt_record(HANDLE file, struct ps_record_security *security, uint64_t index,
                      uint32_t field, int footer, const uint8_t *plain, uint32_t length);
int ps_aes_256_gcm_seal(const uint8_t *key, const uint8_t *nonce, const uint8_t *aad,
                        uint8_t *bytes, int length);
int ps_chacha20_poly1305_seal(const uint8_t *key, const uint8_t *nonce, const uint8_t *aad,
                              uint8_t *bytes, int length);
#endif
