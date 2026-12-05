/* Guest functions the system calls: comparators, exit handlers, fiber-local destructors, timers; and a guest
 * function the system hands back (the previous unhandled-exception filter), called and passed back by the guest. */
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

static LONG WINAPI filter_one(EXCEPTION_POINTERS *e)
{
    DWORD err = GetLastError();
    printf("filter one called with %s, last error %lu\n", e ? "a record" : "none", (unsigned long)err);
    return 7;
}

/* The guest's last error must reach guest code unchanged through every path the runtime sits on: a callback from a
 * system function, a computed call within the image, and a call through a stub the system handed back. */
static DWORD err_in_cmp;
static int cmp_err(const void *a, const void *b)
{
    err_in_cmp = GetLastError();
    return cmp_int(a, b);
}

static DWORD read_err(void) { return GetLastError(); }

static LONG WINAPI filter_two(EXCEPTION_POINTERS *e)
{
    (void)e;
    return 0;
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
    LPTOP_LEVEL_EXCEPTION_FILTER crt = SetUnhandledExceptionFilter(filter_one);
    LPTOP_LEVEL_EXCEPTION_FILTER prev = SetUnhandledExceptionFilter(filter_two);
    SetLastError(5555);
    printf("previous filter returns %ld\n", (long)prev(NULL));
    int w[5] = { 4, 1, 3, 5, 2 };
    SetLastError(4321);
    qsort(w, 5, sizeof w[0], cmp_err);
    DWORD after_qsort = GetLastError();
    printf("last error in a comparator %lu, after qsort %lu\n", (unsigned long)err_in_cmp, (unsigned long)after_qsort);
    DWORD (*volatile fp)(void) = read_err;
    SetLastError(6789);
    printf("last error through a function pointer %lu\n", (unsigned long)fp());
    SetUnhandledExceptionFilter(prev);
    printf("filter given back is %s\n", SetUnhandledExceptionFilter(crt) == prev ? "the same" : "another");
    return 0;
}
