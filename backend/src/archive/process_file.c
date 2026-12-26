#include "monitoring/activity.h"
#include "archive/process_file.h"
#include "archive/processing/worker_pool.h"
#include "compression/compression.h"
#include "compression/techniques/delta_cuda.h"
#include "decompression/decompression.h"
#include "encryption/encrypt_record.h"
#include "decryption/decrypt_record.h"
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t psc_signature[8] = { 'P', 'S', 'C', 'F', 1, 0, 0, 0 };
static const uint8_t pse_signature[8] = { 'P', 'S', 'E', 'F', 1, 0, 0, 0 };
static const uint8_t psk_signature[8] = { 'P', 'S', 'K', 'F', 1, 0, 0, 0 };

struct block {
    uint8_t plain[PS_BLOCK_SIZE];
    uint8_t delta[PS_BLOCK_SIZE];
    uint8_t encoded[PS_BLOCK_SIZE];
    uint32_t size;
    uint32_t packed;
    int valid;
};

struct block_batch {
    struct block *blocks;
    int writing_archive;
};

static void compute_block(int index, void *context)
{
    struct block_batch *batch = context;
    struct block *block = &batch->blocks[index];
    ps_worker_enter();
    if (batch->writing_archive)
        block->packed = (uint32_t)ps_compress_block(block->plain, block->size, block->delta, block->encoded);
    else
        block->valid = ps_decompress_block(block->encoded, block->packed, block->plain, block->size);
    ps_worker_leave();
}

static int read_block(HANDLE source, struct block *block, uint64_t index,
                      int writing_archive, struct ps_record_security *security)
{
    if (writing_archive) return ps_read_exact(source, block->plain, block->size);
    uint8_t field[4];
    int status = ps_read_exact(source, field, sizeof(field));
    if (status != PS_OK) return status;
    block->packed = (uint32_t)ps_load_le(field, sizeof(field));
    if (block->packed >= block->size) return PS_CORRUPT;
    uint8_t *data = block->packed ? block->encoded : block->plain;
    uint32_t length = block->packed ? block->packed : block->size;
    return security ? ps_decrypt_record(source, security, index, block->packed, 0, data, length)
                    : ps_read_exact(source, data, length);
}

static int write_block(HANDLE destination, const struct block *block, uint64_t index,
                       int writing_archive, struct ps_record_security *security)
{
    if (!writing_archive)
        return ps_write_exact(destination, block->plain, block->size) ? PS_OK : PS_IO;
    uint8_t field[4];
    ps_store_le(field, block->packed, sizeof(field));
    if (!ps_write_exact(destination, field, sizeof(field))) return PS_IO;
    const uint8_t *data = block->packed ? block->encoded : block->plain;
    uint32_t length = block->packed ? block->packed : block->size;
    return security ? ps_encrypt_record(destination, security, index, block->packed, 0, data, length)
                    : ps_write_exact(destination, data, length) ? PS_OK : PS_IO;
}

static int transfer_blocks(HANDLE source, HANDLE destination, int writing_archive, int provider,
                           uint64_t total, struct ps_digest *digest,
                           struct ps_record_security *security, ps_progress_callback notify, void *context, struct ps_job_stages *stages)
{
    if (notify && notify(0, total, context)) return PS_CANCELLED;
    if (total == 0) return PS_OK;
    struct block *blocks = malloc(PS_POOL_WORKERS * sizeof(*blocks));
    if (blocks == NULL) return PS_MEMORY;
    struct ps_batch_pool pool = { 0 };
    int use_pool = provider == PS_PTHREADS && total > PS_BLOCK_SIZE;
    if (use_pool && !ps_batch_pool_start(&pool)) {
        free(blocks);
        return PS_IO;
    }

    struct ps_cuda_delta *gpu = provider == PS_CUDA ? ps_cuda_open(PS_BLOCK_SIZE) : NULL;
    if (provider == PS_CUDA && !gpu) {
        free(blocks);
        return PS_IO;
    }

    struct block_batch batch = { blocks, writing_archive };
    uint64_t completed = 0;
    uint64_t index = 0;
    int status = PS_OK;
    ps_report_stage(stages, PS_STAGE_READ);
    if (!writing_archive && security) ps_report_stage(stages, PS_STAGE_AUTHENTICATE);
    while (completed < total) {
        uint64_t remaining = total - completed;
        int count = 0;
        for (; remaining > 0 && count < PS_POOL_WORKERS; ++count) {
            struct block *block = &blocks[count];
            block->size = remaining < PS_BLOCK_SIZE ? (uint32_t)remaining : PS_BLOCK_SIZE;
            remaining -= block->size;
            status = read_block(source, block, index + (uint64_t)count, writing_archive, security);
            if (status != PS_OK) break;
        }
        if (status != PS_OK) break;

        ps_report_stage(stages, PS_STAGE_TRANSFORM);
        /* Data parallelism: every worker owns one block slot at a time. The join
           or semaphore handoff completes before the caller writes in archive order. */
        if (gpu) {
            for (int i = 0; i < count; ++i) {
                struct block *block = &blocks[i];
                if (!ps_cuda_encode_rle(gpu, block->plain, block->encoded, block->size, &block->packed)) {
                    /* Older CUDA drivers may run Delta but cannot load the newer RLE kernel. */
                    if (!ps_cuda_encode(gpu, block->plain, block->delta, block->size)) {
                        status = PS_IO;
                        break;
                    }
                    block->packed = (uint32_t)ps_rle_encode(block->delta, block->size, block->encoded, block->size - 1u);
                }
            }
            if (status != PS_OK) break;
        } else if (use_pool && count > 1) {
            ps_batch_pool_run(&pool, count, compute_block, &batch);
        } else if (provider == PS_OPENMP && count > 1) {
            /* OpenMP dynamic scheduling lets an idle thread take the next block. */
            #pragma omp parallel for schedule(dynamic, 1) num_threads(PS_POOL_WORKERS)
            for (int i = 0; i < count; ++i) compute_block(i, &batch);
        } else {
            for (int i = 0; i < count; ++i) compute_block(i, &batch);
        }

        /* The caller owns disk I/O, ordered AEAD records, SHA-256 and callbacks. */
        for (int i = 0; i < count; ++i) {
            struct block *block = &blocks[i];
            if (!writing_archive && !block->valid) {
                status = PS_CORRUPT;
                break;
            }
            if (!ps_digest_update(digest, block->plain, block->size)) {
                status = PS_IO;
                break;
            }
            if (writing_archive && security) ps_report_stage(stages, PS_STAGE_SEAL);
            ps_report_stage(stages, PS_STAGE_WRITE);
            status = write_block(destination, block, index++, writing_archive, security);
            if (status != PS_OK) break;
            completed += block->size;
            if (notify && notify(completed, total, context)) {
                status = PS_CANCELLED;
                break;
            }
        }
        if (status != PS_OK) break;
    }

    ps_cuda_close(gpu);
    if (use_pool) ps_batch_pool_stop(&pool);
    if (security) OPENSSL_cleanse(blocks, PS_POOL_WORKERS * sizeof(*blocks));
    free(blocks);
    return status;
}

static int process_records(HANDLE source, HANDLE destination, int writing_archive, int provider,
                            uint64_t total, uint64_t block_count, struct ps_digest *digest,
                            struct ps_record_security *security, ps_progress_callback notify, void *context, struct ps_job_stages *stages)
{
    int status = transfer_blocks(source, destination, writing_archive, provider, total,
                                 digest, security, notify, context, stages);
    if (status != PS_OK) return status;
    ps_report_stage(stages, PS_STAGE_VERIFY);
    uint8_t calculated[PS_SHA256_SIZE];
    if (!ps_digest_finish(digest, calculated)) return PS_IO;
    if (writing_archive) {
        if (security) ps_report_stage(stages, PS_STAGE_SEAL);
        return security ? ps_encrypt_record(destination, security, block_count, 0, 1, calculated, sizeof(calculated))
                        : ps_write_exact(destination, calculated, sizeof(calculated)) ? PS_OK : PS_IO;
    }

    if (security) ps_report_stage(stages, PS_STAGE_AUTHENTICATE);
    uint8_t expected[PS_SHA256_SIZE];
    status = security ? ps_decrypt_record(source, security, block_count, 0, 1, expected, sizeof(expected))
                      : ps_read_exact(source, expected, sizeof(expected));
    if (status != PS_OK) return status;
    ps_report_stage(stages, PS_STAGE_VERIFY);
    if (memcmp(expected, calculated, sizeof(expected)) != 0) return PS_CORRUPT;
    uint8_t trailing;
    DWORD read;
    if (!ReadFile(source, &trailing, sizeof(trailing), &read, NULL)) return PS_IO;
    return read == 0 ? PS_OK : PS_CORRUPT;
}

int ps_process_file(HANDLE source, HANDLE destination, int operation, int provider,
                    uint64_t input_size, struct ps_digest *digest, const uint8_t *password,
                    size_t password_length, ps_progress_callback notify, void *context, struct ps_job_stages *stages)
{
    int writing_archive = operation == PS_COMPRESS || operation == PS_ENCRYPT;
    int encrypted = operation == PS_ENCRYPT || operation == PS_DECRYPT;
    struct ps_record_security security = { 0 };
    uint8_t *header = security.header;
    uint32_t header_size = encrypted ? PS_SECURE_HEADER_SIZE : PS_ARCHIVE_HEADER_SIZE;
    uint32_t overhead = encrypted ? PS_RECORD_OVERHEAD : 0;
    const uint8_t *signature = encrypted ? (operation == PS_ENCRYPT ? psk_signature : pse_signature) : psc_signature;
    uint64_t total = input_size;

    if (writing_archive) {
        memcpy(header, signature, sizeof(psc_signature));
        ps_store_le(header + sizeof(psc_signature), total, 8);
        if (encrypted && RAND_bytes(header + PS_ARCHIVE_HEADER_SIZE, PS_SALT_SIZE) != 1) return PS_IO;
        if (!ps_write_exact(destination, header, header_size)) return PS_IO;
    } else {
        if (input_size < header_size + PS_SHA256_SIZE + overhead) return PS_CORRUPT;
        int status = ps_read_exact(source, header, header_size);
        if (status != PS_OK) return status;
        if (encrypted && operation == PS_DECRYPT) {
            if (memcmp(header, psk_signature, sizeof(psc_signature)) != 0 &&
                memcmp(header, pse_signature, sizeof(psc_signature)) != 0) return PS_CORRUPT;
        } else if (memcmp(header, signature, sizeof(psc_signature)) != 0) return PS_CORRUPT;
        total = ps_load_le(header + sizeof(psc_signature), 8);
    }

    uint64_t block_count = total / PS_BLOCK_SIZE + (total % PS_BLOCK_SIZE != 0);
    if (!writing_archive && block_count > (input_size - header_size - PS_SHA256_SIZE - overhead) / (5 + overhead))
        return PS_CORRUPT;

    int status = PS_OK;
    if (encrypted) {
        ps_report_stage(stages, PS_STAGE_KEYS);
        status = ps_record_security_start(&security, password, password_length);
    }
    if (status == PS_OK) {
        status = process_records(source, destination, writing_archive, provider, total, block_count,
                                 digest, encrypted ? &security : NULL, notify, context, stages);
    }
    if (encrypted) ps_record_security_end(&security);
    return status;
}
