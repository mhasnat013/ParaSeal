#include "paraseal/engine.h"

int PS_CALL ps_recommend_provider(int operation, uint64_t input_bytes,
                                  uint32_t logical_processors, uint64_t available_memory,
                                  int cuda_available)
{
    /* ZIP/Deflate and extraction currently execute on a single CPU path. */
    if (operation == PS_COMPRESS || operation == PS_EXTRACT) return PS_SEQUENTIAL;
    if (operation != PS_ENCRYPT && operation != PS_DECRYPT) return -1;

    /* The actual record pipeline uses bounded blocks; large files need not fit in RAM. */
    if ((available_memory && available_memory < UINT64_C(64) * 1024 * 1024) ||
        input_bytes < UINT64_C(512) * 1024 || logical_processors < 2) return PS_SEQUENTIAL;
    if (operation == PS_ENCRYPT && cuda_available && input_bytes >= UINT64_C(8) * 1024 * 1024)
        return PS_CUDA;
    if (logical_processors >= 4 && input_bytes >= UINT64_C(16) * 1024 * 1024)
        return PS_PTHREADS;
    return PS_OPENMP;
}

int PS_CALL ps_recommend_zip_provider(uint64_t input_bytes, uint32_t logical_processors,
                                      uint64_t available_memory, uint64_t available_storage,
                                      int mpi_available)
{
    const uint64_t mib = UINT64_C(1024) * 1024;
    const uint64_t headroom = UINT64_C(512) * 1024 * 1024;
    /* MPI has startup and temporary-storage costs; choose it only with a conservative budget. */
    if (!mpi_available || logical_processors < 4 || input_bytes < 128 * mib ||
        available_memory < 256 * mib || input_bytes > (UINT64_MAX - headroom) / 2 ||
        available_storage < 2 * input_bytes + headroom) return PS_SEQUENTIAL;
    return PS_MPI;
}

int PS_CALL ps_recommend_zip_provider_with_load(uint64_t input_bytes, uint32_t logical_processors,
                                                uint64_t available_memory, uint64_t available_storage,
                                                int mpi_available, uint32_t cpu_basis_points)
{
    /* Avoid starting several ranks on a saturated host or with no recent CPU sample. */
    if (cpu_basis_points > 10000 || cpu_basis_points >= 8000) return PS_SEQUENTIAL;
    return ps_recommend_zip_provider(input_bytes, logical_processors, available_memory,
                                     available_storage, mpi_available);
}
