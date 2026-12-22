#include <assert.h>
#include <pthread.h>
#include <semaphore.h>
#include <unistd.h>
#include <windows.h>

static int capture_watchdog(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
#define pthread_create capture_watchdog
#include "../../window.c"
#undef pthread_create

static BOOL (*dispatch)(DWORD);
static void *(*watchdog)(void *);
static void *watchdog_arg;
static sem_t armed, release;
static bool overlap, waited;
static unsigned closes;
static uint64_t now;

BOOL SetConsoleCtrlHandler(BOOL (*callback)(DWORD), BOOL add)
{
    assert(add && !dispatch);
    dispatch = callback;
    return TRUE;
}

HANDLE GetCurrentProcess(void) { return &now; }
DWORD GetCurrentProcessId(void) { return (DWORD)getpid(); }
uint64_t GetTickCount64(void) { return now; }

DWORD WaitForSingleObject(HANDLE process, DWORD ms)
{
    assert(process == GetCurrentProcess() && ms == 321 && !waited);
    assert(watchdog && closes == (overlap ? 0u : 1u));
    waited = true;
    if (overlap) {
        now = 100;
        watchdog(watchdog_arg);
        abort();
    }
    return WAIT_FAILED;
}

void Sleep(DWORD ms)
{
    assert(overlap && waited && now == 100 && ms == 221);
    now += ms;
}

BOOL TerminateProcess(HANDLE process, DWORD code)
{
    assert(process == GetCurrentProcess() && waited);
    assert(code == (overlap ? 130u : 143u));
    assert(now == (overlap ? 321u : 0u));
    _Exit(0);
}

static int capture_watchdog(pthread_t *t, const pthread_attr_t *attr, void *(*entry)(void *), void *arg)
{
    int state;
    assert(!watchdog && pthread_attr_getdetachstate(attr, &state) == 0 && state == PTHREAD_CREATE_DETACHED);
    *t = pthread_self();
    watchdog = entry;
    watchdog_arg = arg;
    if (overlap) {
        assert(sem_post(&armed) == 0);
        assert(sem_wait(&release) == 0);
    }
    return 0;
}

static void listener(void *user, rl_window *window, int event)
{
    assert(!user && !window && event == RL_WINDOW_CLOSE && watchdog && !waited);
    ++closes;
}

static void *start_interrupt(void *unused)
{
    (void)unused;
    assert(dispatch(CTRL_C_EVENT) == TRUE);
    return NULL;
}

int main(int argc, char **argv)
{
    overlap = argc == 2 && !strcmp(argv[1], "overlap");
    assert(argc == 1 || overlap);
    alarm(3);
    rl_window_set_quit_grace(321);
    rl_window_set_events(listener, NULL);
    rl_window_quit_on_signals();
    assert(dispatch && dispatch(99) == FALSE);
    if (overlap) {
        pthread_t interrupt;
        assert(sem_init(&armed, 0, 0) == 0 && sem_init(&release, 0, 0) == 0);
        assert(pthread_create(&interrupt, NULL, start_interrupt, NULL) == 0);
        assert(sem_wait(&armed) == 0);
    }
    dispatch(CTRL_CLOSE_EVENT);
    return 1;
}
