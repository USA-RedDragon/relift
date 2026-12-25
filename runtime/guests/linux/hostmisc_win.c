/**
 * @file hostmisc_win.c
 * @brief hostmisc.h on Windows: VirtualLock, FlushViewOfFile,
 * QueryWorkingSetEx for residency, FlushProcessWriteBuffers for the process
 * barrier, and read-ahead by reading the range.
 */
#if defined(_WIN32)
#include "hostmisc.h"
#include "linux_priv.h"

#include <io.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <psapi.h>

size_t hmx_page(void)
{
    static size_t page;
    if (!page) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        page = si.dwPageSize ? si.dwPageSize : 4096;
    }
    return page;
}

/** @brief The Linux errno of the calling thread's last Windows error, for the memory calls. */
static int64_t win_fail(void)
{
    switch (GetLastError()) {
    case ERROR_WORKING_SET_QUOTA:
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_NO_SYSTEM_RESOURCES:
        return -L_ENOMEM;
    case ERROR_PRIVILEGE_NOT_HELD:
    case ERROR_ACCESS_DENIED:
        return -L_EPERM;
    case ERROR_INVALID_HANDLE:
        return -L_EBADF;
    default:
        return -L_EINVAL;
    }
}

int64_t hmx_lock(void *p, size_t n, bool on)
{
    if (n == 0)
        return 0;
    if (on) {
        if (VirtualLock(p, n))
            return 0;
        SIZE_T lo, hi;
        if (GetLastError() == ERROR_WORKING_SET_QUOTA && GetProcessWorkingSetSize(GetCurrentProcess(), &lo, &hi) &&
            SetProcessWorkingSetSize(GetCurrentProcess(), lo + n, hi + n) && VirtualLock(p, n))
            return 0;
        return win_fail();
    }
    if (VirtualUnlock(p, n) || GetLastError() == ERROR_NOT_LOCKED)
        return 0;
    return win_fail();
}

int64_t hmx_sync(void *p, size_t n, bool sync)
{
    (void)sync;
    if (n == 0)
        return 0;
    FlushViewOfFile(p, n);
    return 0;
}

int64_t hmx_resident(void *p, size_t n, uint8_t *out)
{
    size_t hp = hmx_page();
    size_t pages = (n + hp - 1) / hp;
    if (pages == 0)
        return 0;
    PSAPI_WORKING_SET_EX_INFORMATION *ws = calloc(pages, sizeof *ws);
    if (!ws)
        return -L_ENOMEM;
    for (size_t i = 0; i < pages; i++)
        ws[i].VirtualAddress = (char *)p + i * hp;
    BOOL ok = QueryWorkingSetEx(GetCurrentProcess(), ws, (DWORD)(pages * sizeof *ws));
    if (ok)
        for (size_t i = 0; i < pages; i++)
            out[i] = (uint8_t)(ws[i].VirtualAttributes.Valid & 1);
    free(ws);
    return ok ? 0 : win_fail();
}

bool hmx_has_barrier(void) { return true; }

int64_t hmx_barrier(void)
{
    FlushProcessWriteBuffers();
    return 0;
}

bool hmx_has_global(void) { return false; }

int64_t hmx_barrier_global(bool reg)
{
    (void)reg;
    return -L_EINVAL;
}

bool hmx_has_system(void) { return false; }

int64_t hmx_barrier_system(void) { return -L_EINVAL; }

int64_t hmx_fadvise(int fd, int64_t off, int64_t len, int advice)
{
    if (advice < 0 || advice > 5)
        return -L_EINVAL;
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -L_EBADF;
    if (advice != 3)
        return 0;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size))
        return 0;
    int64_t end = len ? off + len : size.QuadPart;
    if (end > size.QuadPart)
        end = size.QuadPart;
    if (end <= off)
        return 0;
    WIN32_MEMORY_RANGE_ENTRY e;
    HANDLE map = CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!map)
        return 0;
    int64_t gran = 65536;
    int64_t from = off / gran * gran;
    void *v = MapViewOfFile(map, FILE_MAP_READ, (DWORD)((uint64_t)from >> 32), (DWORD)from, (SIZE_T)(end - from));
    if (v) {
        e.VirtualAddress = v;
        e.NumberOfBytes = (SIZE_T)(end - from);
        PrefetchVirtualMemory(GetCurrentProcess(), 1, &e, 0);
        UnmapViewOfFile(v);
    }
    CloseHandle(map);
    return 0;
}

int64_t hmx_timex(bool adjtime_left, int64_t v[HMX_TIMEX_FIELDS])
{
    (void)adjtime_left;
    memset(v, 0, HMX_TIMEX_FIELDS * sizeof v[0]);
    v[HMX_TIMEX_MAXERROR] = 16000000;
    v[HMX_TIMEX_ESTERROR] = 16000000;
    v[HMX_TIMEX_STATUS] = 0x40;
    v[HMX_TIMEX_CONSTANT] = 2;
    v[HMX_TIMEX_PRECISION] = 1;
    v[HMX_TIMEX_TOLERANCE] = 32768000;
    v[HMX_TIMEX_TICK] = 10000;
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    uint64_t t = (((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 116444736000000000ull;
    v[HMX_TIMEX_SEC] = (int64_t)(t / 10000000);
    v[HMX_TIMEX_USEC] = (int64_t)(t % 10000000 / 10);
    return 5;
}

void hmx_times(int64_t ns[4])
{
    FILETIME c, e, k, u;
    ns[0] = ns[1] = ns[2] = ns[3] = 0;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u))
        return;
    ns[0] = (int64_t)((((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime) * 100);
    ns[1] = (int64_t)((((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime) * 100);
}

static int64_t ft_ns(FILETIME f) { return (int64_t)((((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime) * 100); }

uint64_t hmx_thread_self(void)
{
    HANDLE h = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h, THREAD_QUERY_LIMITED_INFORMATION, FALSE, 0))
        return 0;
    return (uint64_t)(uintptr_t)h;
}

int64_t hmx_thread_cpu_ns(const void *host, uint64_t handle, bool user, int64_t *ns)
{
    HANDLE h = host ? (HANDLE)host : handle ? (HANDLE)(uintptr_t)handle : GetCurrentThread();
    FILETIME c, e, k, u;
    if (!GetThreadTimes(h, &c, &e, &k, &u))
        return -L_EINVAL;
    *ns = user && !host && !handle ? ft_ns(u) : ft_ns(u) + ft_ns(k);
    return 0;
}

int64_t hmx_proc_cpu_ns(int32_t pid, bool user, int64_t *ns)
{
    bool self = pid == 0 || (DWORD)pid == GetCurrentProcessId();
    HANDLE h = self ? GetCurrentProcess() : OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h)
        return -L_EINVAL;
    FILETIME c, e, k, u;
    BOOL ok = GetProcessTimes(h, &c, &e, &k, &u);
    if (!self)
        CloseHandle(h);
    if (!ok)
        return -L_EINVAL;
    *ns = user ? ft_ns(u) : ft_ns(u) + ft_ns(k);
    return 0;
}

int64_t hmx_tick_ns(void) { return 15625000; }

int64_t hmx_proc_peer(int32_t pid)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h)
        return GetLastError() == ERROR_ACCESS_DENIED ? -L_EACCES : -L_ESRCH;
    DWORD code = 0;
    BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return ok && code == STILL_ACTIVE ? 0 : -L_ESRCH;
}

int64_t hmx_punch(int fd, uint64_t off, uint64_t len)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -L_EBADF;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size))
        return win_fail();
    if (off >= (uint64_t)size.QuadPart)
        return 0;
    if (len > (uint64_t)size.QuadPart - off)
        len = (uint64_t)size.QuadPart - off;
    static const char zero[4096];
    while (len) {
        DWORD n = len < sizeof zero ? (DWORD)len : (DWORD)sizeof zero, done = 0;
        OVERLAPPED ov;
        memset(&ov, 0, sizeof ov);
        ov.Offset = (DWORD)off;
        ov.OffsetHigh = (DWORD)(off >> 32);
        if (!WriteFile(h, zero, n, &done, &ov))
            return win_fail();
        off += done;
        len -= done;
    }
    return 0;
}

int64_t hmx_cachestat(int fd, uint64_t off, uint64_t len, uint64_t page, uint64_t out[5])
{
    memset(out, 0, 5 * sizeof out[0]);
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -L_EBADF;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size) || size.QuadPart == 0)
        return 0;
    uint64_t file_pages = ((uint64_t)size.QuadPart + page - 1) / page;
    uint64_t first = off / page;
    uint64_t last = len == 0 ? UINT64_MAX : (off + len - 1) / page;
    if (first >= file_pages)
        return 0;
    if (last >= file_pages)
        last = file_pages - 1;
    HANDLE map = CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!map)
        return 0;
    uint64_t gran = 65536;
    uint64_t from = first * page / gran * gran;
    uint64_t to = (last + 1) * page;
    if (to > (uint64_t)size.QuadPart)
        to = (uint64_t)size.QuadPart;
    void *v = MapViewOfFile(map, FILE_MAP_READ, (DWORD)(from >> 32), (DWORD)from, (SIZE_T)(to - from));
    int64_t r = 0;
    if (v) {
        size_t hp = hmx_page();
        size_t hpages = (size_t)((to - from + hp - 1) / hp);
        uint8_t *res = malloc(hpages ? hpages : 1);
        r = res ? hmx_resident(v, (size_t)(to - from), res) : -L_ENOMEM;
        if (r == 0)
            for (uint64_t pg = first; pg <= last; pg++)
                out[0] += res[(pg * page - from) / hp] & 1;
        free(res);
        UnmapViewOfFile(v);
    }
    CloseHandle(map);
    return r;
}
#endif