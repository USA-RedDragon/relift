#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void rl_sleep_ns(uint64_t ns);
_Noreturn void rl_stop(const char *kind, const char *fmt, ...);

_Noreturn void rl_stop(const char *kind, const char *fmt, ...)
{
    (void)kind;
    (void)fmt;
    _Exit(14);
}

#ifdef SLEEP_JSPI
__attribute__((import_module("relift_fiber"), import_name("drop"))) void drop_fiber(int id);
__attribute__((export_name("relift_fiber_start"))) void start_fiber(int id) { drop_fiber(id); }
#endif

static uint64_t now_ns(clockid_t clock)
{
    struct timespec ts;
    if (clock_gettime(clock, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static int sleep_until(clockid_t clock, uint64_t delay)
{
    uint64_t deadline = now_ns(clock) + delay;
    struct timespec ts = { (time_t)(deadline / UINT64_C(1000000000)),
                           (long)(deadline % UINT64_C(1000000000)) };
    return clock_nanosleep(clock, TIMER_ABSTIME, &ts, NULL) || now_ns(clock) < deadline;
}

int main(int argc, char **argv)
{
    const uint64_t delay = UINT64_C(25000000);
    if (argc > 1 && strcmp(argv[1], "append") == 0) {
        int fd = open("/w/file", O_RDWR);
        FILE *f = fd < 0 ? NULL : fdopen(fd, "a");
        if (!f)
            return 21;
        if (fputs("X", f) < 0 || fclose(f) != 0)
            return 22;
        return 0;
    }
    if (argc > 1) {
        rl_sleep_ns(delay);
        return 15;
    }
    const struct timespec ts = {0, (long)delay};
    uint64_t a = now_ns(CLOCK_MONOTONIC);
    if (nanosleep(&ts, NULL) != 0)
        return 11;
    uint64_t b = now_ns(CLOCK_MONOTONIC);
    if (!a || b < a || b - a < delay)
        return 12;
    rl_sleep_ns(delay);
    uint64_t c = now_ns(CLOCK_MONOTONIC);
    if (c < b || c - b < delay)
        return 13;
    if (sleep_until(CLOCK_MONOTONIC, delay))
        return 16;
    if (sleep_until(CLOCK_REALTIME, delay))
        return 17;
    printf("sleep ns: %" PRIu64 " %" PRIu64 "\n", b - a, c - b);
    return 0;
}
