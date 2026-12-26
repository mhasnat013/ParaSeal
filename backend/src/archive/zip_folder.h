#ifndef PS_ZIP_FOLDER_H
#define PS_ZIP_FOLDER_H
#include <windows.h>
#include "paraseal/engine.h"
struct ps_job_stages;
int ps_zip_folder(const WCHAR *root, HANDLE destination, int level, ps_progress_callback progress,
                  void *context, struct ps_job_stages *stages);
int ps_unzip_folder(HANDLE source, const WCHAR *destination, ps_progress_callback progress,
                    void *context, struct ps_job_stages *stages);
int ps_zip_large_file(HANDLE source, HANDLE destination, const WCHAR *source_path, uint64_t size, int level,
                      ps_progress_callback progress, void *context, struct ps_job_stages *stages);
int ps_unzip_large_single(HANDLE source, HANDLE destination, ps_progress_callback progress,
                          void *context, struct ps_job_stages *stages);
#endif
