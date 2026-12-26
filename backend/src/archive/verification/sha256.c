#include "archive/verification/sha256.h"

int ps_digest_start(struct ps_digest *digest)
{
    return BCryptOpenAlgorithmProvider(&digest->algorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 &&
           BCryptCreateHash(digest->algorithm, &digest->hash, NULL, 0, NULL, 0, 0) == 0;
}

int ps_digest_update(struct ps_digest *digest, uint8_t *bytes, uint32_t length)
{
    return BCryptHashData(digest->hash, bytes, length, 0) == 0;
}

int ps_digest_finish(struct ps_digest *digest, uint8_t result[PS_SHA256_SIZE])
{
    return BCryptFinishHash(digest->hash, result, PS_SHA256_SIZE, 0) == 0;
}

void ps_digest_close(struct ps_digest *digest)
{
    if (digest->hash != NULL) BCryptDestroyHash(digest->hash);
    if (digest->algorithm != NULL) BCryptCloseAlgorithmProvider(digest->algorithm, 0);
}
