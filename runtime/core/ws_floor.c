/**
 * @file ws_floor.c
 * @brief The working-set minimum (ws_floor.h).
 */
#include "ws_floor.h"

#include "core.h"
#include "number.h"

#include <stdlib.h>
#include <string.h>

uint64_t rl_ws_floor_mb(uint64_t ram_mb, const char *env)
{
    uint64_t mb = ram_mb / 4 < 4096 ? ram_mb / 4 : 4096;
    if (env) {
        if (!strcmp(env, "off") || !strcmp(env, "no") || !strcmp(env, "false"))
            mb = 0;
        else {
            char error[160];
            if (!rl_number_u64("RELIFT_WS_FLOOR_MB", env, 10, 0, UINT64_MAX, &mb, error, sizeof error)) {
                fprintf(stderr, "relift: %s\n", error);
                exit(2);
            }
        }
    }
    return mb;
}

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

int rl_ws_floor_start(void)
{
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof ms;
    if (!GlobalMemoryStatusEx(&ms))
        return -1;
    uint64_t ram_mb = ms.ullTotalPhys >> 20;
    uint64_t mb = rl_ws_floor_mb(ram_mb, getenv("RELIFT_WS_FLOOR_MB"));
    if (!mb) {
        rl_log(RL_LOG_INFO, "mem", "the working set's minimum is Windows' own (RELIFT_WS_FLOOR_MB=0)");
        return 0;
    }
    HANDLE tok;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
        TOKEN_PRIVILEGES tp;
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        if (LookupPrivilegeValueA(NULL, "SeIncreaseWorkingSetPrivilege", &tp.Privileges[0].Luid))
            AdjustTokenPrivileges(tok, FALSE, &tp, 0, NULL, NULL);
        CloseHandle(tok);
    }
    SIZE_T lo = 0, hi = 0;
    DWORD flags = 0;
    GetProcessWorkingSetSizeEx(GetCurrentProcess(), &lo, &hi, &flags);
    SIZE_T room = (SIZE_T)256 << 20;
    uint64_t max_mb = (uint64_t)((SIZE_MAX - room) >> 20);
    if (mb > max_mb) {
        fprintf(stderr, "relift: invalid RELIFT_WS_FLOOR_MB (expected 0..%llu on this host)\n",
                (unsigned long long)max_mb);
        exit(2);
    }
    SIZE_T want = (SIZE_T)mb << 20;
    SIZE_T top = hi > want + room ? hi : want + room;
    if (SetProcessWorkingSetSizeEx(GetCurrentProcess(), want, top,
                                   QUOTA_LIMITS_HARDWS_MIN_DISABLE | QUOTA_LIMITS_HARDWS_MAX_DISABLE)) {
        rl_log(RL_LOG_INFO, "mem",
               "the working set's minimum is %llu MB of the PC's %llu MB: Windows keeps that much in RAM before it trims below it "
               "(RELIFT_WS_FLOOR_MB=0: Windows' own)",
               (unsigned long long)mb, (unsigned long long)ram_mb);
        return 1;
    }
    rl_log(RL_LOG_WARN, "mem", "a working set minimum of %llu MB was refused (error %lu): Windows' own stays",
           (unsigned long long)mb, (unsigned long)GetLastError());
    return -1;
}
#else
int rl_ws_floor_start(void)
{
    return 0;
}
#endif
