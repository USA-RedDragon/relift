#include <stdio.h>
#include <string.h>
#include <windows.h>

static unsigned char *page;
static HANDLE start_writes;
static HANDLE all_ready;
static volatile LONG writers_ready;

static const unsigned int ret_const[] = { 0x52800000, 0xd65f03c0 };

static DWORD WINAPI writer(void *arg)
{
    unsigned index = (unsigned)(uintptr_t)arg;
    volatile unsigned *slot = (volatile unsigned *)(page + 0x800 + 64 * index);
    if (InterlockedIncrement(&writers_ready) == 4 && !SetEvent(all_ready))
        return 1;
    if (WaitForSingleObject(start_writes, 10000) != WAIT_OBJECT_0)
        return 2;
    for (unsigned i = 0; i < 16; ++i)
        slot[i] += index + 1;
    return 0;
}

int main(void)
{
    page = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!page)
        return 1;
    start_writes = CreateEventW(NULL, TRUE, FALSE, NULL);
    all_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!start_writes || !all_ready)
        return 2;
    long long calls = 0;
    for (int round = 0; round < 200; ++round) {
        unsigned int words[2] = { ret_const[0] | (unsigned)round << 5, ret_const[1] };
        memcpy(page, words, sizeof words);
        FlushInstructionCache(GetCurrentProcess(), page, sizeof words);
        int value = ((int (*)(void))(void *)page)();
        if (value != round)
            return 3;
        calls += value;
        if (!ResetEvent(start_writes) || !ResetEvent(all_ready))
            return 4;
        InterlockedExchange(&writers_ready, 0);
        HANDLE workers[4];
        for (unsigned k = 0; k < 4; ++k) {
            workers[k] = CreateThread(NULL, 0, writer, (void *)(uintptr_t)k, 0, NULL);
            if (!workers[k])
                return 5;
        }
        if (WaitForSingleObject(all_ready, 10000) != WAIT_OBJECT_0 || !SetEvent(start_writes) ||
            WaitForMultipleObjects(4, workers, TRUE, 10000) != WAIT_OBJECT_0)
            return 6;
        for (unsigned k = 0; k < 4; ++k) {
            DWORD status;
            if (!GetExitCodeThread(workers[k], &status) || status != 0 || !CloseHandle(workers[k]))
                return 7;
        }
    }
    unsigned long long stores = 0;
    for (unsigned k = 0; k < 4; ++k) {
        const unsigned *slot = (const unsigned *)(page + 0x800 + 64 * k);
        for (unsigned i = 0; i < 16; ++i) {
            if (slot[i] != 200 * (k + 1))
                return 8;
            stores += slot[i];
        }
    }
    printf("calls: %lld, stores: %llu\n", calls, stores);
    return 0;
}
