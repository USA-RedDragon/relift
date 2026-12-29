#include "../present.c"
#include "../trace.c"

#include <assert.h>
#include <unistd.h>

static const char *stats_path, *present_path;

const char *rl_setting_str(const char *key)
{
    if (!strcmp(key, "stats.trace"))
        return stats_path;
    if (!strcmp(key, "video.present_trace"))
        return present_path;
    return "";
}

void rl_log(int level, const char *tag, const char *fmt, ...)
{
    (void)level;
    (void)tag;
    (void)fmt;
}

uint64_t rl_clock_ns(void) { return 303; }
void rl_sleep_ns(uint64_t ns) { nanosleep(&(struct timespec){ .tv_nsec = (long)ns }, NULL); }
rlvk_result rl_vkdev_result(rlvk_result result) { return result; }

static rlvk_result RLVK_CALL shown(rlvk_handle device, rlvk_handle swapchain, uint64_t id, uint64_t timeout)
{
    (void)device;
    (void)swapchain;
    (void)timeout;
    assert(id == 71);
    return RLVK_SUCCESS;
}

static pthread_mutex_t *held_lock;
static int ready[2];

static void *hold_lock(void *unused)
{
    (void)unused;
    assert(!pthread_mutex_lock(held_lock));
    assert(write(ready[1], "L", 1) == 1);
    for (;;)
        pause();
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    stats_path = argv[1];
    present_path = argv[2];
    assert(rl_trace_on());
    rl_trace('A', 0xabc, 0xdef, 0x123);
    const rlvk_dev dev = { .present_wait = true, .checked_WaitForPresentKHR = shown };
    rl_present p = { .d = &dev };
    assert(trace_on(&dev, false));
    trace_queue(&p, 71, 101, 202, false);
    trace_drain(&p);
    if (strcmp(argv[3], "ordinary")) {
        held_lock = !strncmp(argv[3], "stats", 5) ? &g_lock : &g_trace_lock;
        alarm(2);
        if (strstr(argv[3], "self")) {
            assert(!pthread_mutex_lock(held_lock));
        } else {
            pthread_t holder;
            char byte = 0;
            assert(!pipe(ready));
            assert(!pthread_create(&holder, NULL, hold_lock, NULL));
            assert(read(ready[0], &byte, 1) == 1 && byte == 'L');
        }
    }
    rl_process_exit(37);
    return 99;
}
