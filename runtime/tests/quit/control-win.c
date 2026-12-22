#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static ULONGLONG ticks;
static unsigned writes, disconnects, flushes;
static HANDLE pipe_handle;

static ULONGLONG WINAPI __attribute__((unused)) test_ticks(void) { return ticks; }

static BOOL WINAPI test_write(HANDLE pipe, const void *buf, DWORD n, DWORD *put, OVERLAPPED *overlap)
{
    assert(pipe == pipe_handle && n && buf && !overlap);
    ++writes;
    ticks += 250;
    *put = 1;
    return TRUE;
}

static BOOL WINAPI __attribute__((unused)) test_flush(HANDLE pipe)
{
    assert(pipe == pipe_handle);
    ++flushes;
    return TRUE;
}

static BOOL WINAPI test_disconnect(HANDLE pipe)
{
    assert(pipe == pipe_handle);
    ++disconnects;
    return TRUE;
}

#define GetTickCount64 test_ticks
#define WriteFile test_write
#define FlushFileBuffers test_flush
#define DisconnectNamedPipe test_disconnect
#include "control_win.c"

int main(void)
{
    char data[8] = {0};
    pipe_handle = (HANDLE)(UINT_PTR)1;
    g_pipe[0] = pipe_handle;
    g_conn[0] = true;
    bool short_ok = rl_ctl_io_write(0, data, 2) && writes == 2;
    ticks = writes = 0;
    bool timed_out = !rl_ctl_io_write(0, data, sizeof data) && writes == 4 && ticks == 1000;
    rl_ctl_io_close_client(0);
    bool disconnected = !g_conn[0] && disconnects == 1 && flushes == 0;
    printf("short write=%d, deadline=%d (%u writes, %llu ms), disconnect without flush=%d (%u flushes)\n",
           short_ok, timed_out, writes, (unsigned long long)ticks, disconnected, flushes);
    return !(short_ok && timed_out && disconnected);
}
