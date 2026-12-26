#include "filesystem/path.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static volatile LONG stop_requested;

static BOOL WINAPI handle_console_event(DWORD event)
{
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) return FALSE;
    InterlockedExchange(&stop_requested, 1);
    return TRUE;
}

static int PS_CALL display_progress(uint64_t completed, uint64_t total, void *context)
{
    (void)context;
    if (completed == UINT64_MAX) fputs("Publishing output...\n", stderr);
    else if (completed == 0 || completed == total) fprintf(stderr, "%" PRIu64 " / %" PRIu64 " bytes\n", completed, total);
    return InterlockedCompareExchange(&stop_requested, 0, 0) != 0;
}

static int PS_CALL print_entry(const char *name, uint64_t bytes, int kind, void *context)
{
    (void)context;
    printf("%d\t%" PRIu64 "\t%s\n", kind, bytes, name);
    return InterlockedCompareExchange(&stop_requested, 0, 0) != 0;
}

static void usage(void)
{
    fputs("Usage:\n"
          "  paraseal list <absolute folder path>\n"
          "  paraseal compress <absolute source path> <absolute output.zip path> [sequential|openmp|pthreads|cuda]\n"
          "  paraseal extract <absolute source.zip path> <absolute output path> [sequential|openmp|pthreads|cuda]\n", stderr);
}

int wmain(int argc, WCHAR **argv)
{
    int list = argc == 3 && wcscmp(argv[1], L"list") == 0;
    int operation = 0;
    if (argc == 4 || argc == 5) {
        if (wcscmp(argv[1], L"compress") == 0) operation = PS_COMPRESS;
        if (wcscmp(argv[1], L"extract") == 0) operation = PS_EXTRACT;
    }
    int provider = PS_OPENMP;
    if (argc == 5) {
        if (wcscmp(argv[4], L"sequential") == 0) provider = PS_SEQUENTIAL;
        else if (wcscmp(argv[4], L"pthreads") == 0) provider = PS_PTHREADS;
        else if (wcscmp(argv[4], L"cuda") == 0) provider = PS_CUDA;
        else if (wcscmp(argv[4], L"openmp") != 0) operation = 0;
    }
    if (!list && !operation) {
        usage();
        return PS_INVALID_PATH;
    }

    SetConsoleOutputCP(CP_UTF8);
    if (!SetConsoleCtrlHandler(handle_console_event, TRUE)) return PS_IO;
    char *source = ps_utf8_name(argv[2]);
    char *destination = operation ? ps_utf8_name(argv[3]) : NULL;
    int status = PS_INVALID_PATH;
    if (source && list) status = ps_list_directory(source, print_entry, NULL);
    if (source && destination) {
        status = ps_archive_file_with_provider(operation, provider, source, destination, display_progress, NULL);
    }

    if (status != PS_OK) fprintf(stderr, "ParaSeal returned status %d. See contracts/abi.md.\n", status);
    free(source);
    free(destination);
    return status;
}
