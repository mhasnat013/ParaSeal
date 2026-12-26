#include <mpi.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

enum { CHUNK = 256 * 1024, BINS = 256 };

static int any_failed(int local)
{
    int global = 0;
    if (MPI_Allreduce(&local, &global, 1, MPI_INT, MPI_MAX, MPI_COMM_WORLD) != MPI_SUCCESS)
        MPI_Abort(MPI_COMM_WORLD, 1);
    return global;
}

static int measure(MPI_File file, MPI_Offset length, int rank, int ranks, uint64_t *totals)
{
    /* Distributed decomposition: each rank works on its own byte range and buffer. */
    uint8_t *bytes = malloc(2 * CHUNK);
    int failed = any_failed(bytes == NULL);
    if (failed) {
        free(bytes);
        return 1;
    }

    MPI_Offset quotient = length / ranks;
    MPI_Offset remainder = length % ranks;
    MPI_Offset offset = quotient * rank + (rank < remainder ? rank : remainder);
    MPI_Offset local_length = quotient + (rank < remainder);
    MPI_Offset longest = quotient + (remainder > 0);
    MPI_Offset rounds = longest / CHUNK + (longest % CHUNK != 0);
    uint64_t local[BINS] = { 0 };

    /* Independent nonblocking MPI-IO overlaps the next read with histogram work.
       Every rank makes the same number of error checks, including empty ranges. */
    MPI_Request pending = MPI_REQUEST_NULL;
    int requested = 0;
    if (rounds > 0) {
        requested = local_length > CHUNK ? CHUNK : (int)local_length;
        int result = MPI_File_iread_at(file, offset, bytes, requested, MPI_BYTE, &pending);
        failed = any_failed(result != MPI_SUCCESS);
        if (failed && result == MPI_SUCCESS) MPI_Wait(&pending, MPI_STATUS_IGNORE);
    }
    for (MPI_Offset round = 0; round < rounds && !failed; ++round) {
        MPI_Status status;
        int actual = 0;
        int result = MPI_Wait(&pending, &status);
        if (result == MPI_SUCCESS) result = MPI_Get_count(&status, MPI_BYTE, &actual);
        failed = any_failed(result != MPI_SUCCESS || actual != requested);
        if (failed) break;
        unsigned current = (unsigned)(round % 2);
        if (round + 1 < rounds) {
            MPI_Offset left = local_length - (round + 1) * CHUNK;
            requested = left <= 0 ? 0 : (left > CHUNK ? CHUNK : (int)left);
            MPI_Offset position = requested > 0 ? offset + (round + 1) * CHUNK : offset + local_length;
            result = MPI_File_iread_at(file, position, bytes + (1u - current) * CHUNK, requested, MPI_BYTE, &pending);
            failed = any_failed(result != MPI_SUCCESS);
            if (failed) {
                if (result == MPI_SUCCESS) MPI_Wait(&pending, MPI_STATUS_IGNORE);
                break;
            }
        }
        for (int i = 0; i < actual; ++i) ++local[bytes[current * CHUNK + (unsigned)i]];
    }

    /* Collective reduction merges the independent histograms on rank zero. */
    if (!failed) failed = any_failed(MPI_Reduce(local, totals, BINS, MPI_UINT64_T, MPI_SUM, 0,
                                              MPI_COMM_WORLD) != MPI_SUCCESS);
    free(bytes);
    return failed;
}

int main(int argc, char **argv)
{
    int support;
    if (MPI_Init_thread(&argc, &argv, MPI_THREAD_FUNNELED, &support) != MPI_SUCCESS) return 1;
    int rank, ranks;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &ranks);
    int failed = any_failed(argc != 2 || support < MPI_THREAD_FUNNELED);
    if (failed) {
        if (rank == 0) fputs("Usage: mpiexec -n <ranks> paraseal_mpi_histogram <shared file path>\n", stderr);
        MPI_Finalize();
        return 1;
    }

    MPI_File file;
    int opened = MPI_File_open(MPI_COMM_WORLD, argv[1], MPI_MODE_RDONLY, MPI_INFO_NULL, &file) == MPI_SUCCESS;
    int open_count = 0;
    if (MPI_Allreduce(&opened, &open_count, 1, MPI_INT, MPI_SUM, MPI_COMM_WORLD) != MPI_SUCCESS)
        MPI_Abort(MPI_COMM_WORLD, 1);
    if (open_count != ranks) {
        if (rank == 0) fputs("MPI could not open the shared input file.\n", stderr);
        if (open_count != 0) MPI_Abort(MPI_COMM_WORLD, 1);
        MPI_Finalize();
        return 1;
    }

    MPI_File_set_errhandler(file, MPI_ERRORS_RETURN);
    MPI_Offset length = 0;
    int length_ok = MPI_File_get_size(file, &length) == MPI_SUCCESS && length >= 0;
    MPI_Offset min_length, max_length;
    if (MPI_Allreduce(&length, &min_length, 1, MPI_OFFSET, MPI_MIN, MPI_COMM_WORLD) != MPI_SUCCESS ||
        MPI_Allreduce(&length, &max_length, 1, MPI_OFFSET, MPI_MAX, MPI_COMM_WORLD) != MPI_SUCCESS)
        MPI_Abort(MPI_COMM_WORLD, 1);
    failed = any_failed(!length_ok || min_length != max_length);

    uint64_t totals[BINS];
    if (!failed) failed = measure(file, length, rank, ranks, totals);
    failed |= any_failed(MPI_File_close(&file) != MPI_SUCCESS);
    if (rank == 0) {
        if (failed) fputs("MPI-IO histogram failed.\n", stderr);
        else {
            printf("ranks,%d\nbytes,%" PRIu64 "\n", ranks, (uint64_t)length);
            for (int i = 0; i < BINS; ++i) printf("%d,%" PRIu64 "\n", i, totals[i]);
        }
    }
    MPI_Finalize();
    return failed;
}
