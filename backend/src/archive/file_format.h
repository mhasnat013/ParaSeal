#ifndef PS_FILE_FORMAT_H
#define PS_FILE_FORMAT_H
#include <stddef.h>
#include <stdint.h>
#include <windows.h>

enum { PS_BLOCK_SIZE = 256 * 1024, PS_ARCHIVE_HEADER_SIZE = 16 };
int ps_read_exact(HANDLE file, void *buffer, uint32_t size);
int ps_write_exact(HANDLE file, const void *buffer, uint32_t size);
void ps_store_le(uint8_t *output, uint64_t value, size_t size);
uint64_t ps_load_le(const uint8_t *input, size_t size);
#endif
