/* A million calls into system DLLs: a critical section entered and left (kernel32's entries forward to ntdll's) and
 * GetCurrentThreadId. Lifted, each call reaches the system through the runtime's miss path; the number of address
 * queries the runtime makes for them must not grow with the number of calls (expected/syscalls.query). */
#include <stdio.h>
#include <windows.h>

int main(void)
{
    CRITICAL_SECTION cs;
    InitializeCriticalSection(&cs);
    DWORD tid = GetCurrentThreadId();
    unsigned long same = 0;
    for (int i = 0; i < 1000000; i++) {
        EnterCriticalSection(&cs);
        same += GetCurrentThreadId() == tid;
        LeaveCriticalSection(&cs);
    }
    DeleteCriticalSection(&cs);
    printf("calls: %lu of 1000000 on this thread\n", same);
    return 0;
}
