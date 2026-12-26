#ifndef PS_MPI_ZIP_COMMON_H
#define PS_MPI_ZIP_COMMON_H
#include <windows.h>
#include <mpi.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

enum { BUFFER_SIZE = 65536 };
int cancellation_requested(HANDLE event);
int any_failed(int local);
void store_le(uint8_t *out, uint64_t value, size_t length);
int compress_segment(MPI_File source, MPI_Offset offset, uint64_t length, int final,
                     int level, FILE *part, uint64_t *packed, uint32_t *checksum,
                     HANDLE cancel, int rank, uint64_t progress_base, uint64_t progress_total, int report_start);
int mpi_write(MPI_File output, MPI_Offset offset, const void *bytes, int length);
#endif
