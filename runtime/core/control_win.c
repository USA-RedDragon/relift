/**
 * @file control_win.c
 * @brief The control bridge's transport on Windows: a named pipe, `\\.\pipe\<name>` (a bare name gets the prefix).
 * The pipe refuses remote clients, claims its name first (FILE_FLAG_FIRST_PIPE_INSTANCE, so a pipe another process
 * made is never joined) and carries a protected security descriptor that gives the creating user and the system
 * access and no one else. Instances are polled without blocking (PIPE_NOWAIT) from the bridge's thread.
 */
#if defined(_WIN32)

#include "control_int.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <sddl.h>

#include <stdio.h>
#include <string.h>

#ifndef PIPE_REJECT_REMOTE_CLIENTS
#define PIPE_REJECT_REMOTE_CLIENTS 0x00000008
#endif

static HANDLE g_pipe[RL_CTL_CLIENTS];
static bool g_conn[RL_CTL_CLIENTS], g_made;
static char g_name[300];
static SECURITY_ATTRIBUTES g_sa;
static PSECURITY_DESCRIPTOR g_sd;

static HANDLE make_instance(bool first)
{
    DWORD flags = PIPE_ACCESS_DUPLEX | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
    return CreateNamedPipeA(g_name, flags, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
                            RL_CTL_CLIENTS, 65536, 65536, 0, &g_sa);
}

bool rl_ctl_io_open(const char *path, char *err, size_t err_size)
{
    if (!path || !*path || strchr(path, '/') || strlen(path) > 200) {
        snprintf(err, err_size, "the pipe name %s is not usable", path ? path : "");
        return false;
    }
    if (!strncmp(path, "\\\\.\\pipe\\", 9))
        snprintf(g_name, sizeof g_name, "%s", path);
    else
        snprintf(g_name, sizeof g_name, "\\\\.\\pipe\\%s", path);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorA("D:P(A;;GA;;;OW)(A;;GA;;;SY)", SDDL_REVISION_1, &g_sd, NULL)) {
        snprintf(err, err_size, "no security descriptor (error %lu)", GetLastError());
        return false;
    }
    g_sa.nLength = sizeof g_sa;
    g_sa.lpSecurityDescriptor = g_sd;
    g_sa.bInheritHandle = FALSE;
    for (int i = 0; i < RL_CTL_CLIENTS; i++) {
        g_pipe[i] = INVALID_HANDLE_VALUE;
        g_conn[i] = false;
    }
    g_pipe[0] = make_instance(true);
    if (g_pipe[0] == INVALID_HANDLE_VALUE) {
        snprintf(err, err_size, "cannot make the pipe %s (error %lu)", g_name, GetLastError());
        LocalFree(g_sd);
        g_sd = NULL;
        return false;
    }
    g_made = true;
    return true;
}

/** @brief Whether instance i has a client now, after one try to connect it. */
static bool connected(int i)
{
    if (g_conn[i])
        return true;
    if (g_pipe[i] == INVALID_HANDLE_VALUE)
        return false;
    if (ConnectNamedPipe(g_pipe[i], NULL)) {
        g_conn[i] = true;
        return true;
    }
    switch (GetLastError()) {
    case ERROR_PIPE_CONNECTED:
        g_conn[i] = true;
        return true;
    case ERROR_NO_DATA:
        DisconnectNamedPipe(g_pipe[i]);
        return false;
    default:
        return false;
    }
}

int rl_ctl_io_accept(void)
{
    if (!g_made)
        return -1;
    for (int i = 0; i < RL_CTL_CLIENTS; i++) {
        if (g_pipe[i] == INVALID_HANDLE_VALUE)
            g_pipe[i] = make_instance(false);
        bool was = g_conn[i];
        if (g_pipe[i] != INVALID_HANDLE_VALUE && !was && connected(i))
            return i;
    }
    return -1;
}

long rl_ctl_io_read(int id, void *buf, size_t n)
{
    if (id < 0 || id >= RL_CTL_CLIENTS || !g_conn[id])
        return -1;
    DWORD avail = 0;
    if (!PeekNamedPipe(g_pipe[id], NULL, 0, NULL, &avail, NULL))
        return -1;
    if (!avail)
        return 0;
    DWORD got = 0;
    if (!ReadFile(g_pipe[id], buf, avail < n ? avail : (DWORD)n, &got, NULL))
        return GetLastError() == ERROR_NO_DATA ? 0 : -1;
    return (long)got;
}

bool rl_ctl_io_write(int id, const void *buf, size_t n)
{
    if (id < 0 || id >= RL_CTL_CLIENTS || !g_conn[id])
        return false;
    const char *p = buf;
    ULONGLONG started = GetTickCount64();
    while (n) {
        if (GetTickCount64() - started >= 1000)
            return false;
        DWORD put = 0;
        if (!WriteFile(g_pipe[id], p, (DWORD)(n > 65536 ? 65536 : n), &put, NULL))
            return false;
        if (put) {
            p += put;
            n -= put;
            continue;
        }
        Sleep(1);
    }
    return true;
}

void rl_ctl_io_close_client(int id)
{
    if (id < 0 || id >= RL_CTL_CLIENTS || g_pipe[id] == INVALID_HANDLE_VALUE)
        return;
    if (g_conn[id]) {
        DisconnectNamedPipe(g_pipe[id]);
        g_conn[id] = false;
    }
}

void rl_ctl_io_close(void)
{
    for (int i = 0; i < RL_CTL_CLIENTS; i++)
        if (g_pipe[i] != INVALID_HANDLE_VALUE) {
            rl_ctl_io_close_client(i);
            CloseHandle(g_pipe[i]);
            g_pipe[i] = INVALID_HANDLE_VALUE;
        }
    if (g_sd) {
        LocalFree(g_sd);
        g_sd = NULL;
    }
    g_made = false;
}

void rl_ctl_io_wait(unsigned ms) { Sleep(ms); }

#endif