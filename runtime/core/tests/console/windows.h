#pragma once

#include <stdint.h>

typedef int BOOL;
typedef uint32_t DWORD;
typedef void *HANDLE;
#define WINAPI
#define TRUE 1
#define FALSE 0
#define CTRL_C_EVENT 0
#define CTRL_BREAK_EVENT 1
#define CTRL_CLOSE_EVENT 2
#define WAIT_FAILED UINT32_MAX

BOOL SetConsoleCtrlHandler(BOOL (*callback)(DWORD), BOOL add);
HANDLE GetCurrentProcess(void);
DWORD GetCurrentProcessId(void);
uint64_t GetTickCount64(void);
DWORD WaitForSingleObject(HANDLE process, DWORD ms);
void Sleep(DWORD ms);
BOOL TerminateProcess(HANDLE process, DWORD code);
