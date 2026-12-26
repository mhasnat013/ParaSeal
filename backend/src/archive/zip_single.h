#ifndef PS_ZIP_SINGLE_H
#define PS_ZIP_SINGLE_H
#include <windows.h>
#include "paraseal/engine.h"
struct ps_job_stages;

int ps_zip_single_file(HANDLE source, HANDLE destination, const WCHAR *source_path,
                       uint64_t source_size, int level, ps_progress_callback progress, void *context,
                       struct ps_job_stages *stages);
int ps_zip_cuda_file(HANDLE source, HANDLE destination, const WCHAR *source_path, uint64_t source_size,
                     ps_progress_callback progress, void *context, struct ps_job_stages *stages);
int ps_unzip_cuda_file(HANDLE source, HANDLE destination, uint64_t archive_size,
                       ps_progress_callback progress, void *context, struct ps_job_stages *stages);
int ps_unzip_single_file(HANDLE source, HANDLE destination, uint64_t archive_size,
                         ps_progress_callback progress, void *context, struct ps_job_stages *stages);
#endif
