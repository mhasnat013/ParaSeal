#include "archive/file_format.h"
#include "paraseal/engine.h"

int ps_read_exact(HANDLE file, void *buffer, uint32_t size)
{
    DWORD actual;
    if (!ReadFile(file, buffer, size, &actual, NULL)) return PS_IO;
    return actual == size ? PS_OK : PS_CORRUPT;
}

int ps_write_exact(HANDLE file, const void *buffer, uint32_t size)
{
    DWORD actual;
    return WriteFile(file, buffer, size, &actual, NULL) && actual == size;
}

void ps_store_le(uint8_t *output, uint64_t value, size_t size)
{
    for (size_t i = 0; i < size; ++i) output[i] = (uint8_t)(value >> (8 * i));
}

uint64_t ps_load_le(const uint8_t *input, size_t size)
{
    uint64_t value = 0;
    for (size_t i = 0; i < size; ++i) value |= (uint64_t)input[i] << (8 * i);
    return value;
}
