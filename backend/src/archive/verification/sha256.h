#ifndef PS_SHA256_H
#define PS_SHA256_H
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>

#define PS_SHA256_SIZE 32
struct ps_digest {
    BCRYPT_ALG_HANDLE algorithm;
    BCRYPT_HASH_HANDLE hash;
};

int ps_digest_start(struct ps_digest *digest);
int ps_digest_update(struct ps_digest *digest, uint8_t *bytes, uint32_t length);
int ps_digest_finish(struct ps_digest *digest, uint8_t result[PS_SHA256_SIZE]);
void ps_digest_close(struct ps_digest *digest);
#endif
