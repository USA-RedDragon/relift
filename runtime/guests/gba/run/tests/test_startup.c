#include "cpu.h"
#include "gbamain.h"
#include "runner.h"
#include "crash.h"
#include "temp_posix.h"

#include <sys/wait.h>
#include <unistd.h>

static uint64_t stats_run(rl_ctx *c, uint8_t *mem)
{
    for (;;) {
        rl_gba_cpu_fetch(c, 0x08000000u, 0);
        if (c->time.budget <= 0 && rl_sync(c, mem, 0x08000000u))
            return RL_PENDING;
    }
}

TEST(gba_headless_frame_statistics_follow_guest_frames)
{
    const uint64_t pc = 0x08000000u;
    const rl_fn_entry entry = {pc, 4, 0, stats_run};
    const rl_fn_info info = {pc, pc, 4, 0, stats_run, "entry", "entry"};
    const rl_fn_map map = {RL_FN_MAP_VERSION, 1, &info, "main", "main", pc, NULL, NULL};
    const rl_fn_map *maps[] = {&map};
    const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .image_id = {1},
                          .fn_count = 1, .fns = &entry, .maps = maps, .map_count = 1};
    const rl_unit *units[] = {&unit};
    uint8_t rom[0x400] = {0};
    rl_gba_program p = {.rom = rom, .rom_len = sizeof rom, .units = units, .unit_count = 1};
    char *args[] = {"gba", "--headless", "--frames", "5", "--no-save", "--relift-set", "stats.every=2", NULL};
    char path[4096];
    int fd = rl_posix_mkstemp(path, sizeof path, "gba-stats-XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(unlink(path), 0);
    fflush(NULL);
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        if (dup2(fd, STDERR_FILENO) < 0)
            _exit(125);
        close(fd);
        _exit(rl_gba_main(&p, 7, args));
    }
    int status;
    CHECK_EQ(waitpid(child, &status, 0), child);
    T_CHECK_CHILD(status, "GBA statistics runner");
    CHECK_EQ(lseek(fd, 0, SEEK_SET), 0);
    FILE *log = fdopen(fd, "r");
    CHECK(log);
    char line[512];
    unsigned stats = 0;
    unsigned windows = 0;
    while (fgets(line, sizeof line, log)) {
        if (strstr(line, "info stats] frames ")) {
            stats++;
            if (strstr(line, "frames 1-3: frame time median "))
                windows |= 1;
            if (strstr(line, "frames 3-5: frame time median "))
                windows |= 2;
        }
    }
    fclose(log);
    CHECK_EQ(stats, 4u);
    CHECK_EQ(windows, 3u);
}

#if defined(__linux__)
static bool fail_window, premature_run;
int __real_rl_window_main(int (*body)(void *), void *arg);
int __wrap_rl_window_main(int (*body)(void *), void *arg);
int __wrap_rl_window_main(int (*body)(void *), void *arg)
{
    if (fail_window) {
        premature_run = rl_gba_run_current() != NULL;
        fail_window = false;
        return 1;
    }
    return __real_rl_window_main(body, arg);
}

static uint64_t boot(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return rl_pend_exit_process(c, 23);
}

TEST(gba_start_can_retry_after_window_thread_failure)
{
    const uint64_t pc = 0x08000000u;
    const rl_fn_entry entry = {pc, 4, 0, boot};
    const rl_fn_info info = {pc, pc, 4, 0, boot, "entry", "entry"};
    const rl_fn_map map = {RL_FN_MAP_VERSION, 1, &info, "main", "main", pc, NULL, NULL};
    const rl_fn_map *maps[] = {&map};
    const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .image_id = {1},
                          .fn_count = 1, .fns = &entry, .maps = maps, .map_count = 1};
    const rl_unit *units[] = {&unit};
    uint8_t rom[0x400] = {0};
    rl_gba_program p = {.rom = rom, .rom_len = sizeof rom, .units = units, .unit_count = 1};
    char *args[] = {"gba", "--headless", NULL};
    fail_window = true;
    CHECK_EQ(rl_gba_main(&p, 2, args), 1);
    CHECK(!fail_window && !premature_run && !rl_thread_current());
    rl_fn_hit hit;
    CHECK(!rl_dispatch_find(pc) && !rl_dispatch_image() && !rl_fn_find_guest(pc, &hit));
    CHECK_EQ(rl_dispatch_set(pc, boot), -1);
    CHECK_EQ(rl_gba_main(&p, 2, args), 23);
    CHECK(rl_dispatch_find(pc) == boot && rl_dispatch_image() && rl_fn_find_guest(pc, &hit));
}
#endif
