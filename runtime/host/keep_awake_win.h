#ifndef RL_KEEP_AWAKE_WIN_H
#define RL_KEEP_AWAKE_WIN_H

#include <stdbool.h>
#include <windows.h>

static inline bool rl_win_keep_awake(HANDLE *request, bool on)
{
    if (!on) {
        if (!*request)
            return true;
        (void)PowerClearRequest(*request, PowerRequestSystemRequired);
        if (!CloseHandle(*request))
            return false;
        *request = NULL;
        return true;
    }
    if (*request)
        return true;
    REASON_CONTEXT reason = {
        .Version = POWER_REQUEST_CONTEXT_VERSION,
        .Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING,
        .Reason.SimpleReasonString = L"Playing a relift game",
    };
    HANDLE h = PowerCreateRequest(&reason);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    if (!PowerSetRequest(h, PowerRequestSystemRequired)) {
        CloseHandle(h);
        return false;
    }
    *request = h;
    return true;
}
#endif
