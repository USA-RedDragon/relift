/** @file checkpoint.c
 * @brief Measure the actual draw notification and park its first snapshot across a burst of updates.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/wait.h>
#include <unistd.h>

void __real_rl_vkdev_cache_updated(void);
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static pthread_t owner;
static int phase;

static long long ns(clockid_t clock)
{
    struct timespec t;
    if (clock_gettime(clock, &t))
        abort();
    return 1000000000LL * t.tv_sec + t.tv_nsec;
}

struct rlvk_dev;
void __real_rl_vkdev_cache_init(struct rlvk_dev *, uint32_t, uint32_t, uint32_t, const uint8_t *);
bool __real_rl_at_runtime_finish(void (*fn)(void));
uint64_t __real_rl_clock_ns(void);
static void (*drain)(void);
static _Thread_local bool registering, fork_here;
static pid_t process;

static void measure_exit(void)
{
    if (process != getpid())
        return;
    long long wall = ns(CLOCK_MONOTONIC);
    long long caller = ns(CLOCK_THREAD_CPUTIME_ID);
    long long cpu = ns(CLOCK_PROCESS_CPUTIME_ID);
    drain();
    cpu = ns(CLOCK_PROCESS_CPUTIME_ID) - cpu;
    caller = ns(CLOCK_THREAD_CPUTIME_ID) - caller;
    wall = ns(CLOCK_MONOTONIC) - wall;
    fprintf(stderr, "DRAIN %lld %lld %lld\n", caller, cpu, wall);
}

bool __wrap_rl_at_runtime_finish(void (*fn)(void))
{
    if (registering)
        drain = fn;
    return __real_rl_at_runtime_finish(fn);
}

void __wrap_rl_vkdev_cache_init(struct rlvk_dev *device, uint32_t vendor, uint32_t id, uint32_t driver, const uint8_t *uuid)
{
    registering = true;
    __real_rl_vkdev_cache_init(device, vendor, id, driver, uuid);
    registering = false;
    process = getpid();
    if (!drain || atexit(measure_exit))
        abort();
}

/** @brief Fork inside the locked notification. The child must bypass both update and CRT drain. */
uint64_t __wrap_rl_clock_ns(void)
{
    if (fork_here) {
        fork_here = false;
        pid_t child = fork();
        if (child == 0) {
            alarm(5);
            __real_rl_vkdev_cache_updated();
            exit(43);
        }
        int status;
        if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status) != 43)
            abort();
        fputs("FORK_LOCKED exit=43\n", stderr);
    }
    return __real_rl_clock_ns();
}

__attribute__((visibility("default"))) void observe_writer(unsigned serial)
{
    pthread_mutex_lock(&lock);
    if (!phase || pthread_equal(owner, pthread_self()))
        abort();
    if (serial == 1 && getenv("BURST")) {
        phase = 2;
        pthread_cond_signal(&wake);
        while (phase == 2)
            pthread_cond_wait(&wake, &lock);
    }
    pthread_mutex_unlock(&lock);
    fputs("OFF_THREAD\n", stderr);
}

void __wrap_rl_vkdev_cache_updated(void)
{
    pthread_mutex_lock(&lock);
    int first = !phase;
    if (first) {
        owner = pthread_self();
        phase = 1;
    }
    pthread_mutex_unlock(&lock);
    fork_here = first && getenv("FORK_LOCKED");
    long long wall = ns(CLOCK_MONOTONIC);
    long long thread = ns(CLOCK_THREAD_CPUTIME_ID);
    __real_rl_vkdev_cache_updated();
    thread = ns(CLOCK_THREAD_CPUTIME_ID) - thread;
    wall = ns(CLOCK_MONOTONIC) - wall;
    if (!first)
        return;
    fprintf(stderr, "NOTIFY %lld %lld\n", thread, wall);
    if (getenv("BURST")) {
        pthread_mutex_lock(&lock);
        while (phase != 2)
            pthread_cond_wait(&wake, &lock);
        for (int i = 0; i < 1024; i++)
            __real_rl_vkdev_cache_updated();
        phase = 3;
        pthread_cond_signal(&wake);
        pthread_mutex_unlock(&lock);
    }
}
