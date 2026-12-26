#ifndef PS_PSK_V1_H
#define PS_PSK_V1_H
#include "archive/process_file.h"

int ps_psk_v1_process(HANDLE source, HANDLE destination, int encrypt, uint64_t input_size,
                      const uint8_t *password, size_t password_length,
                      ps_progress_callback progress, void *context, struct ps_job_stages *stages);
int ps_psk_v1_has_magic(const uint8_t *bytes, size_t length);
#endif
