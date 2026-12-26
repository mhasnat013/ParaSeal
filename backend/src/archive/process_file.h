#ifndef PS_PROCESS_FILE_H
#define PS_PROCESS_FILE_H
#include "archive/verification/sha256.h"
#include "paraseal/engine.h"

struct ps_job_stages {
    ps_stage_callback callback;
    void *context;
    uint32_t reported;
};

static inline void ps_report_stage(struct ps_job_stages *stages, enum ps_job_stage stage)
{
    uint32_t flag = UINT32_C(1) << stage;
    if (stages->callback && !(stages->reported & flag)) {
        stages->reported |= flag;
        stages->callback(stage, stages->context);
    }
}

int ps_process_file(HANDLE source, HANDLE destination, int operation, int provider,
                    uint64_t input_size, struct ps_digest *digest, const uint8_t *password,
                    size_t password_length, ps_progress_callback notify, void *context, struct ps_job_stages *stages);
#endif
