#ifndef PARASEAL_ENGINE_H
#define PARASEAL_ENGINE_H

#include <stdint.h>

#ifdef _WIN32
#ifdef PS_BUILD_DLL
#define PS_API __declspec(dllexport)
#else
#define PS_API __declspec(dllimport)
#endif
#define PS_CALL __cdecl
#endif

enum ps_status {
    PS_OK, PS_INVALID_PATH, PS_IO, PS_EXISTS, PS_UNSUPPORTED,
    PS_CORRUPT, PS_CANCELLED, PS_MEMORY, PS_AUTH, PS_INVALID_PASSWORD
};

enum ps_kind { PS_FILE = 1, PS_DIRECTORY, PS_LINK };
enum ps_operation { PS_COMPRESS = 1, PS_EXTRACT, PS_ENCRYPT, PS_DECRYPT };
enum ps_provider { PS_SEQUENTIAL = 0, PS_OPENMP, PS_PTHREADS, PS_CUDA, PS_MPI };

/* Recommend only providers supported by the requested operation. */
PS_API int PS_CALL ps_recommend_provider(int operation, uint64_t input_bytes,
                                         uint32_t logical_processors, uint64_t available_memory,
                                         int cuda_available);
PS_API int PS_CALL ps_recommend_zip_provider(uint64_t input_bytes, uint32_t logical_processors,
                                             uint64_t available_memory, uint64_t available_storage,
                                             int mpi_available);
/* cpu_basis_points is 0..10000, or UINT32_MAX when no recent sample exists. */
PS_API int PS_CALL ps_recommend_zip_provider_with_load(uint64_t input_bytes, uint32_t logical_processors,
                                                       uint64_t available_memory, uint64_t available_storage,
                                                       int mpi_available, uint32_t cpu_basis_points);

typedef int (PS_CALL *ps_entry_callback)(const char *name, uint64_t bytes, int kind, void *context);
typedef int (PS_CALL *ps_progress_callback)(uint64_t completed, uint64_t total, void *context);
PS_API int PS_CALL ps_measure_folder(const char *path, uint64_t *bytes, uint64_t *files, int *ascii_paths,
                                    ps_progress_callback notify, void *context);

enum ps_job_stage {
    PS_STAGE_KEYS, PS_STAGE_READ, PS_STAGE_AUTHENTICATE, PS_STAGE_TRANSFORM,
    PS_STAGE_SEAL, PS_STAGE_WRITE, PS_STAGE_VERIFY, PS_STAGE_PUBLISH,
    PS_STAGE_ZIP, PS_STAGE_EXTRACT
};
typedef void (PS_CALL *ps_stage_callback)(int stage, void *context);
PS_API int PS_CALL ps_observed_archive_file(int operation, int provider, const char *input,
                                            const char *output, const uint8_t *password, uint32_t password_length,
                                            ps_progress_callback notify, ps_stage_callback stage, void *context);
PS_API int PS_CALL ps_observed_archive_configured(int operation, int provider, int compression_level,
                                                  const char *input, const char *output,
                                                  const uint8_t *password, uint32_t password_length,
                                                  ps_progress_callback notify, ps_stage_callback stage,
                                                  void *context);
PS_API int PS_CALL ps_observed_psk_v1(int operation, int compression_level,
                                      const char *input, const char *output,
                                      const uint8_t *password, uint32_t password_length,
                                      ps_progress_callback notify, ps_stage_callback stage,
                                      void *context);
PS_API int PS_CALL ps_is_psk_v1(const char *input);

struct ps_activity {
    uint64_t system_total, system_idle, process_cpu;
    uint32_t logical_processors, process_threads, active_workers, peak_workers;
};
PS_API int PS_CALL ps_local_profile(const char *path, const uint8_t *password, uint32_t length, int create);
PS_API int PS_CALL ps_cuda_available(void);
PS_API uint64_t PS_CALL ps_cuda_completed_blocks(void);
PS_API uint64_t PS_CALL ps_cuda_rle_completed_blocks(void);
PS_API uint64_t PS_CALL ps_cuda_deflate_completed_chunks(void);
PS_API uint64_t PS_CALL ps_cuda_inflate_completed_chunks(void);
PS_API uint64_t PS_CALL ps_cuda_uploaded_bytes(void);
PS_API uint64_t PS_CALL ps_cuda_downloaded_bytes(void);
PS_API int PS_CALL ps_memory_activity(uint64_t *total, uint64_t *available);
PS_API void *PS_CALL ps_core_activity_open(void);
PS_API uint32_t PS_CALL ps_core_activity_read(void *handle, double *values, uint32_t capacity);
PS_API void PS_CALL ps_core_activity_close(void *handle);
PS_API int PS_CALL ps_read_activity(struct ps_activity *out);
PS_API uint32_t PS_CALL ps_abi_version(void);
PS_API int PS_CALL ps_inspect(const char *path, uint64_t *bytes, int *kind);
PS_API int PS_CALL ps_list_directory(const char *path, ps_entry_callback callback, void *context);
PS_API int PS_CALL ps_archive_file(int operation, const char *input, const char *output,
                                    ps_progress_callback callback, void *context);
PS_API int PS_CALL ps_archive_file_with_provider(int operation, int provider, const char *input,
                                                  const char *output, ps_progress_callback callback,
                                                  void *context);
PS_API int PS_CALL ps_secure_archive_file(int operation, int provider, const char *input,
                                          const char *output, const uint8_t *password, uint32_t password_length,
                                          ps_progress_callback callback, void *context);

#endif
