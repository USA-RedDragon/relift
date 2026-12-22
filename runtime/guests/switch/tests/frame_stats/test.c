#include "am.h"
#include "hos_mods.h"
#include "vi.h"

#include <relift/frame.h>
#include <relift/input.h>
#include <relift/ports.h>
#include <relift/settings.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>

static uint64_t wall = 1000000000, process, thread, frame;
static int64_t cadence;
static unsigned setting_reads;
static unsigned clocks;

int64_t rl_setting_int(const char *key)
{
    assert(!strcmp(key, "stats.every"));
    setting_reads++;
    return cadence;
}

uint64_t rl_clock_ns(void)
{
    clocks++;
    return wall;
}

int __wrap_clock_gettime(clockid_t id, struct timespec *out);
int __wrap_clock_gettime(clockid_t id, struct timespec *out)
{
    assert(id == CLOCK_PROCESS_CPUTIME_ID || id == CLOCK_THREAD_CPUTIME_ID);
    uint64_t ns = id == CLOCK_PROCESS_CPUTIME_ID ? process : thread;
    *out = (struct timespec){ .tv_sec = ns / 1000000000, .tv_nsec = ns % 1000000000 };
    clocks++;
    return 0;
}

uint64_t rl_os_memory_bytes(void) { return 12 * 1048576 + 7; }
uint64_t rl_input_host_events(enum rl_input_host_kind kind)
{
    assert(kind == RL_INPUT_HOST_KINDS);
    return 34;
}

void rl_log(int level, const char *tag, const char *fmt, ...)
{
    assert(level == RL_LOG_INFO && !strcmp(tag, "stats"));
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    putchar('\n');
}

void rl_frame_presented(void) {}
void rl_am_guest_tick(void) {}
void rl_hos_mods_frame(void) {}
bool rl_ports_script_wanted(void) { return false; }
hos_revent *vi_vsync_event(bool start)
{
    (void)start;
    abort();
}
void vi_present_tick(uint32_t interval) { assert(interval == 1); }

static void tick(unsigned ms)
{
    wall += ms * 1000000ull;
    process += ms * 2000000ull;
    thread += 500000;
    vi_guest_frame(1);
    assert(vi_guest_frames() == ++frame);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    if (!strcmp(argv[1], "regular")) {
        cadence = 100;
        tick(0);
        for (unsigned i = 0; i < 100; i++)
            tick(i < 94 ? 2 : i < 98 ? 10 : i == 98 ? 20 : 30);
        cadence = 1;
        for (unsigned i = 0; i < 100; i++)
            tick(i < 50 ? 2 : 4);
    } else if (!strcmp(argv[1], "ranks")) {
        cadence = 200;
        tick(0);
        for (unsigned ms = 200; ms > 0; ms--)
            tick(ms);
    } else if (!strcmp(argv[1], "capacity")) {
        cadence = 1000000;
        tick(0);
        for (unsigned i = 0; i < 65536; i++)
            tick(0);
        for (unsigned i = 0; i < 65536; i++)
            tick(1);
        for (unsigned i = 0; i < 65536; i++)
            tick(2);
    } else {
        assert(!strcmp(argv[1], "disabled"));
        tick(0);
        cadence = 1;
        tick(1);
        tick(1);
    }
    assert(setting_reads == 1);
    assert(clocks == (!strcmp(argv[1], "disabled") ? 0 : 3 * frame));
    return 0;
}
