/* Guest functions the system calls: comparators, exit handlers, fiber-local destructors, timers. */
#include <search.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

static int cmp_int(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

static void first_exit(void) { printf("exit handler 1\n"); }
static void second_exit(void) { printf("exit handler 2\n"); }

static void NTAPI fls_done(PVOID v) { printf("fls destructor %d\n", (int)(INT_PTR)v); }

static volatile LONG timer_hits;
static void CALLBACK on_timer(PVOID arg, BOOLEAN fired)
{
    (void)fired;
    InterlockedAdd(&timer_hits, (LONG)(INT_PTR)arg);
}

static DWORD WINAPI fls_thread(LPVOID arg)
{
    FlsSetValue((DWORD)(INT_PTR)arg, (PVOID)42);
    return 0;
}

int main(void)
{
    int v[20];
    for (int i = 0; i < 20; i++)
        v[i] = (i * 7919) % 101 - 50;
    qsort(v, 20, sizeof v[0], cmp_int);
    for (int i = 0; i < 20; i++)
        printf("%d ", v[i]);
    printf("\n");
    int key = v[13];
    int *hit = bsearch(&key, v, 20, sizeof v[0], cmp_int);
    printf("found %d at %d\n", key, hit ? (int)(hit - v) : -1);
    atexit(first_exit);
    atexit(second_exit);
    DWORD fls = FlsAlloc(fls_done);
    HANDLE t = CreateThread(NULL, 0, fls_thread, (LPVOID)(INT_PTR)fls, 0, NULL);
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    HANDLE timer = NULL;
    CreateTimerQueueTimer(&timer, NULL, on_timer, (PVOID)5, 1, 0, WT_EXECUTEONLYONCE);
    for (int i = 0; i < 200 && timer_hits == 0; i++)
        Sleep(5);
    DeleteTimerQueueTimer(NULL, timer, INVALID_HANDLE_VALUE);
    printf("timer hits %ld\n", (long)timer_hits);
    return 0;
}
