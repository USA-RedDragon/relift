#define _GNU_SOURCE
#include "demo.h"
#include "second.h"
#include <assert.h>
#include <errno.h>
#include <fenv.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

static demo_instance *a, *b;
static second_instance *other;
static pthread_barrier_t racing;
static int events[8];
static unsigned nevents;
static unsigned char alt[131072];

static void handler(int sig) { (void)sig; }

static void check_host(void)
{
    struct sigaction action;
    stack_t stack;
    assert(errno == EDOM && fegetround() == FE_DOWNWARD && fetestexcept(FE_DIVBYZERO));
    assert(!sigaltstack(NULL, &stack) && stack.ss_sp == alt && stack.ss_size == sizeof alt && !stack.ss_flags);
    int signals[] = {SIGSEGV, SIGBUS, SIGILL};
    for (int i = 0; i < 3; ++i)
        assert(!sigaction(signals[i], NULL, &action) && action.sa_handler == handler);
}

static int callback(void *user, uint64_t arg, uint64_t *out)
{
    uint64_t r;
    if (arg == 500) {
        pthread_barrier_wait(&racing);
        pthread_barrier_wait(&racing);
        *out = 0;
        return 0;
    }
    if (arg == 11) {
        check_host();
        assert(user == &a && demo_close(a) == DEMO_BUSY);
        assert(!second_call_reenter(other, 22, &r));
        assert(r == 22 + 44);
        *out = r;
    } else if (arg == 22) {
        check_host();
        assert(user == &other);
        assert(!demo_call_reenter(a, 33, &r) && r == 44);
        *out = r;
    } else if (arg == 33) {
        assert(user == &a);
        assert(!demo_call_bump(a, 1, &r) && r == 42);
        *out = 11;
    } else {
        assert(nevents < sizeof events / sizeof events[0]);
        events[nevents++] = (int)arg;
        *out = 0;
    }
    errno = ERANGE;
    fesetround(FE_UPWARD);
    feclearexcept(FE_ALL_EXCEPT);
    return 0;
}

static void *worker(void *unused)
{
    uint64_t r;
    assert(!demo_call_reenter(b, 500, &r) && r == 500);
    assert(!demo_thread_detach(b));
    return NULL;
}

int main(void)
{
    struct sigaction action = {.sa_handler = handler};
    stack_t stack = {.ss_sp = alt, .ss_size = sizeof alt};
    assert(!sigaltstack(&stack, NULL));
    assert(!sigaction(SIGSEGV, &action, NULL) && !sigaction(SIGBUS, &action, NULL) && !sigaction(SIGILL, &action, NULL));
    assert(!fesetround(FE_DOWNWARD) && !feraiseexcept(FE_DIVBYZERO));
    errno = EDOM;
    demo_config cfg = {sizeof cfg, DEMO_ABI, &a, callback};
    second_config cfg2 = {sizeof cfg2, SECOND_ABI, &other, callback};
    assert(!demo_open(&cfg, &a) && !demo_open(&cfg, &b) && !second_open(&cfg2, &other));
    check_host();
    uint64_t r;
    assert(!demo_call_reenter(a, 11, &r) && r == 11 + 22 + 44);
    check_host();
    pthread_t thread;
    assert(!pthread_barrier_init(&racing, NULL, 2));
    assert(!pthread_create(&thread, NULL, worker, NULL));
    pthread_barrier_wait(&racing);
    assert(demo_close(b) == DEMO_BUSY && demo_call_bump(b, 5, &r) == DEMO_BUSY);
    assert(!demo_call_bump(a, 2, &r) && r == 44);
    pthread_barrier_wait(&racing);
    assert(!pthread_join(thread, NULL));
    assert(!pthread_barrier_destroy(&racing));
    assert(!demo_call_bump(b, 10, &r) && r == 51);
    assert(!second_call_bump(other, 0, &r) && r == 41);
    assert(!demo_close(a) && !demo_close(b) && !second_close(other));
    check_host();
    assert(nevents == 3 && events[0] == 144 && events[1] == 151 && events[2] == 141);
    puts("isolated: recursive A -> host -> B -> A, busy + concurrent calls, host state unchanged");
}
