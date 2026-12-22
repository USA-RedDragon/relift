#include "timed_wake.h"

#if defined(_WIN32)
#include <stdlib.h>
#include <windows.h>

struct rl_timed_wake {
    HANDLE event;
    HANDLE timer;
};

rl_timed_wake *rl_timed_wake_new(void)
{
    rl_timed_wake *wake = malloc(sizeof *wake);
    if (!wake)
        return NULL;
    wake->event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!wake->event) {
        free(wake);
        return NULL;
    }
    wake->timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    return wake;
}

void rl_timed_wake_free(rl_timed_wake *wake)
{
    if (wake) {
        if (wake->timer)
            CloseHandle(wake->timer);
        CloseHandle(wake->event);
        free(wake);
    }
}

void rl_timed_wake_signal(rl_timed_wake *wake)
{
    if (wake)
        SetEvent(wake->event);
}

void rl_timed_wake_wait(rl_timed_wake *wake, uint64_t ns)
{
    LARGE_INTEGER due = { .QuadPart = -(LONGLONG)(ns / 100 + (ns % 100 != 0)) };
    if (wake->timer && SetWaitableTimer(wake->timer, &due, 0, NULL, NULL, FALSE)) {
        HANDLE handles[] = { wake->event, wake->timer };
        DWORD result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (result == WAIT_OBJECT_0)
            CancelWaitableTimer(wake->timer);
        if (result == WAIT_OBJECT_0 || result == WAIT_OBJECT_0 + 1)
            return;
    }
    uint64_t ms = ns / 1000000 + (ns % 1000000 != 0);
    WaitForSingleObject(wake->event, ms < INFINITE ? (DWORD)ms : INFINITE - 1);
}
#endif
