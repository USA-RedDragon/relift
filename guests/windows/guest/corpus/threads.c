/* Threads from kernel32 and the C runtime, thread-local storage, locks. */
#include <process.h>
#include <stdio.h>
#include <windows.h>

static __thread int tls_counter = 5;
static DWORD tls_slot;
static SRWLOCK lock = SRWLOCK_INIT;
static CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
static long shared;
static int ready;
static volatile LONG atomic_sum;

static DWORD WINAPI worker(LPVOID arg)
{
    int id = (int)(INT_PTR)arg;
    TlsSetValue(tls_slot, (LPVOID)(INT_PTR)(id * 100));
    for (int i = 0; i < 1000; i++) {
        tls_counter++;
        InterlockedIncrement(&atomic_sum);
        AcquireSRWLockExclusive(&lock);
        shared += id;
        ReleaseSRWLockExclusive(&lock);
    }
    return (DWORD)(tls_counter + (int)(INT_PTR)TlsGetValue(tls_slot));
}

static unsigned __stdcall crt_worker(void *arg)
{
    AcquireSRWLockExclusive(&lock);
    while (!ready)
        SleepConditionVariableSRW(&cv, &lock, INFINITE, 0);
    shared += 1000;
    ReleaseSRWLockExclusive(&lock);
    return (unsigned)(INT_PTR)arg;
}

int main(void)
{
    /* coverage: windows/runtime tls.api */
    tls_slot = TlsAlloc();
    HANDLE t[4];
    for (int i = 0; i < 4; i++)
        t[i] = CreateThread(NULL, 0, worker, (LPVOID)(INT_PTR)(i + 1), 0, NULL);
    WaitForMultipleObjects(4, t, TRUE, INFINITE);
    for (int i = 0; i < 4; i++) {
        DWORD code = 0;
        GetExitCodeThread(t[i], &code);
        printf("thread %d exit %lu\n", i + 1, code);
        CloseHandle(t[i]);
    }
    HANDLE c = (HANDLE)_beginthreadex(NULL, 0, crt_worker, (void *)77, 0, NULL);
    Sleep(10);
    AcquireSRWLockExclusive(&lock);
    ready = 1;
    WakeAllConditionVariable(&cv);
    ReleaseSRWLockExclusive(&lock);
    WaitForSingleObject(c, INFINITE);
    DWORD code = 0;
    GetExitCodeThread(c, &code);
    CloseHandle(c);
    printf("crt thread exit %lu\n", code);
    printf("shared %ld atomic %ld main tls %d\n", shared, (long)atomic_sum, tls_counter);
    return 0;
}
