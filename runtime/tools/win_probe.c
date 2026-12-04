/**
 * @file win_probe.c
 * @brief A Windows program that exercises two host paths of the core against the real OS: `ws` starts the working-set
 * floor and prints the process's working-set minimum before and after; `control <name>` opens the control bridge on
 * the named pipe, publishes `probe` = 42 and keeps the bridge up for 30 seconds so a client can read it.
 *
 * Build (from runtime/): make CC="zig cc" AR="zig ar" TARGET=x86_64-windows-gnu BUILD=build/win libs, then
 * zig cc -target x86_64-windows-gnu -DRL_STATIC_RUNTIME -Icore/include tools/win_probe.c build/win/librelift_core.a -lws2_32 -o win_probe.exe
 */
#include <relift/control.h>
#include <relift/settings.h>

#include <stdio.h>
#include <string.h>

#include <windows.h>

int rl_ws_floor_start(void);

static void print_ws(const char *when)
{
    SIZE_T lo = 0, hi = 0;
    DWORD flags = 0;
    GetProcessWorkingSetSizeEx(GetCurrentProcess(), &lo, &hi, &flags);
    printf("working set %s: min %llu MB, max %llu MB, flags 0x%lx\n", when, (unsigned long long)(lo >> 20),
           (unsigned long long)(hi >> 20), (unsigned long)flags);
    fflush(stdout);
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "ws")) {
        MEMORYSTATUSEX ms;
        ms.dwLength = sizeof ms;
        GlobalMemoryStatusEx(&ms);
        printf("physical memory %llu MB\n", (unsigned long long)(ms.ullTotalPhys >> 20));
        print_ws("before");
        int r = rl_ws_floor_start();
        printf("rl_ws_floor_start returned %d\n", r);
        print_ws("after");
        return r > 0 ? 0 : 1;
    }
    if (argc >= 3 && !strcmp(argv[1], "control")) {
        rl_settings_declare_runtime();
        if (rl_settings_set("control.socket", argv[2]) != RL_SETTING_OK) {
            printf("control.socket refused\n");
            return 1;
        }
        rl_control_start();
        printf("control path: %s\n", rl_control_path());
        fflush(stdout);
        for (int i = 0; i < 300; i++) {
            relift_publish("probe", "42");
            Sleep(100);
        }
        rl_control_stop();
        return 0;
    }
    printf("usage: win_probe ws | control <pipe name>\n");
    return 2;
}
