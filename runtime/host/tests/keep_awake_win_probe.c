#include "../keep_awake_win.h"

#include <stdio.h>
#include <wchar.h>

static bool show_requests(const char *stage)
{
    wchar_t path[MAX_PATH];
    const wchar_t name[] = L"\\powercfg.exe";
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n >= MAX_PATH || sizeof name / sizeof *name > MAX_PATH - n)
        return false;
    wmemcpy(path + n, name, sizeof name / sizeof *name);
    wchar_t args[] = L"powercfg.exe /requests";
    STARTUPINFOW startup = { .cb = sizeof startup };
    PROCESS_INFORMATION child;
    puts(stage);
    fflush(stdout);
    if (!CreateProcessW(path, args, NULL, NULL, TRUE, 0, NULL, NULL, &startup, &child))
        return false;
    DWORD status = 1;
    bool ok = WaitForSingleObject(child.hProcess, INFINITE) == WAIT_OBJECT_0 &&
              GetExitCodeProcess(child.hProcess, &status) && status == 0;
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    return ok;
}

int main(void)
{
    HANDLE request = NULL;
    if (!rl_win_keep_awake(&request, true)) {
        fputs("SystemRequired request failed\n", stderr);
        return 1;
    }
    const bool visible = show_requests("While the request is held:");
    const bool cleared = rl_win_keep_awake(&request, false);
    const bool gone = show_requests("After clearing the request:");
    if (!visible || !cleared || !gone) {
        fputs("Could not verify the request; run in an elevated console\n", stderr);
        return 1;
    }
    return 0;
}
