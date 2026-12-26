#include "monitoring/activity.h"
#include "paraseal/engine.h"
#include <windows.h>
#include <tlhelp32.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <stdlib.h>
#include <wchar.h>

struct ps_core_activity {
    PDH_HQUERY query;
    PDH_HCOUNTER counter;
};

static volatile LONG active_workers;
static volatile LONG peak_workers;

void ps_worker_enter(void)
{
    LONG active = InterlockedIncrement(&active_workers);
    LONG peak = InterlockedCompareExchange(&peak_workers, 0, 0);
    while (peak < active) {
        LONG previous = InterlockedCompareExchange(&peak_workers, active, peak);
        if (previous == peak) break;
        peak = previous;
    }
}

void ps_worker_leave(void)
{
    InterlockedDecrement(&active_workers);
}

static uint64_t ticks(FILETIME time)
{
    return ((uint64_t)time.dwHighDateTime << 32) | time.dwLowDateTime;
}

int PS_CALL ps_read_activity(struct ps_activity *out)
{
    if (!out) return PS_IO;
    FILETIME idle, kernel, user, created, exited, process_kernel, process_user;
    if (!GetSystemTimes(&idle, &kernel, &user) ||
        !GetProcessTimes(GetCurrentProcess(), &created, &exited, &process_kernel, &process_user))
        return PS_IO;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return PS_IO;
    THREADENTRY32 thread = { .dwSize = sizeof(thread) };
    if (!Thread32First(snapshot, &thread)) {
        CloseHandle(snapshot);
        return PS_IO;
    }
    uint32_t count = 0;
    DWORD pid = GetCurrentProcessId();
    do {
        if (thread.th32OwnerProcessID == pid) ++count;
        thread.dwSize = sizeof(thread);
    } while (Thread32Next(snapshot, &thread));
    CloseHandle(snapshot);
    out->system_total = ticks(kernel) + ticks(user);
    out->system_idle = ticks(idle);
    out->process_cpu = ticks(process_kernel) + ticks(process_user);
    out->logical_processors = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    out->process_threads = count;
    out->active_workers = (uint32_t)InterlockedCompareExchange(&active_workers, 0, 0);
    out->peak_workers = (uint32_t)InterlockedCompareExchange(&peak_workers, 0, 0);
    return PS_OK;
}
int PS_CALL ps_memory_activity(uint64_t *total, uint64_t *available)
{
    MEMORYSTATUSEX memory = { .dwLength = sizeof(memory) };
    if (!total || !available || !GlobalMemoryStatusEx(&memory)) return PS_IO;
    *total = memory.ullTotalPhys;
    *available = memory.ullAvailPhys;
    return PS_OK;
}

void *PS_CALL ps_core_activity_open(void)
{
    struct ps_core_activity *sample = calloc(1, sizeof(*sample));
    if (!sample) return NULL;
    if (PdhOpenQueryW(NULL, 0, &sample->query) != ERROR_SUCCESS ||
        PdhAddEnglishCounterW(sample->query, L"\\Processor Information(*)\\% Processor Time", 0,
                              &sample->counter) != ERROR_SUCCESS ||
        PdhCollectQueryData(sample->query) != ERROR_SUCCESS) {
        if (sample->query) PdhCloseQuery(sample->query);
        free(sample);
        return NULL;
    }
    return sample;
}

uint32_t PS_CALL ps_core_activity_read(void *handle, double *values, uint32_t capacity)
{
    struct ps_core_activity *sample = handle;
    if (!sample || !values || capacity == 0 || PdhCollectQueryData(sample->query) != ERROR_SUCCESS) return 0;
    DWORD bytes = 0, count = 0;
    if (PdhGetFormattedCounterArrayW(sample->counter, PDH_FMT_DOUBLE, &bytes, &count, NULL) != (PDH_STATUS)PDH_MORE_DATA)
        return 0;
    PDH_FMT_COUNTERVALUE_ITEM_W *items = malloc(bytes);
    if (!items) return 0;
    uint32_t written = 0;
    if (PdhGetFormattedCounterArrayW(sample->counter, PDH_FMT_DOUBLE, &bytes, &count, items) == ERROR_SUCCESS) {
        for (DWORD i = 0; i < count && written < capacity; ++i) {
            if (wcsstr(items[i].szName, L"_Total")) continue;
            DWORD status = items[i].FmtValue.CStatus;
            if (status == PDH_CSTATUS_VALID_DATA || status == PDH_CSTATUS_NEW_DATA)
                values[written++] = items[i].FmtValue.doubleValue;
        }
    }
    free(items);
    return written;
}

void PS_CALL ps_core_activity_close(void *handle)
{
    struct ps_core_activity *sample = handle;
    if (!sample) return;
    PdhCloseQuery(sample->query);
    free(sample);
}
