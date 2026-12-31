#include "ctr.h"
#include "ctrmain.h"
#include "gsp.h"
#include "runner.h"

#include <relift/window.h>
#include <stdlib.h>
#include <time.h>

static rl_window window;
static unsigned opened, closed, presented;
static bool had_backings;
static pthread_cond_t close_cv = PTHREAD_COND_INITIALIZER;
static bool watch_close, normal_exit, saw_exit, closed_after_exit;
static unsigned presented_during_exit;

static int window_init(void) { return 0; }
static void window_wake(void) {}

static void window_run(bool (*done)(void *), void *user)
{
    (void)done;
    (void)user;
}

static rl_window *window_open(const char *title, uint32_t width, uint32_t height)
{
    (void)title;
    (void)width;
    (void)height;
    opened++;
    had_backings = ctr_p.private_backings != NULL;
    return &window;
}

static void window_close(rl_window *w)
{
    CHECK(w == &window);
    ctr_lock();
    closed++;
    if (watch_close) {
        closed_after_exit = ctr_p.exited && ctr_p.live == 0;
        pthread_cond_signal(&close_cv);
    }
    ctr_unlock();
}

static void window_present(rl_window *w, const uint8_t *rgb, uint32_t width, uint32_t height, uint32_t sw, uint32_t sh)
{
    (void)w;
    (void)rgb;
    (void)width;
    (void)height;
    (void)sw;
    (void)sh;
    ctr_lock();
    presented++;
    if (watch_close && ctr_p.exiting)
        presented_during_exit++;
    ctr_unlock();
}

TEST(failed_main_thread_start_closes_the_window_and_stops_the_process)
{
    static const rl_window_backend backend = {
        .name = "3ds startup fixture", .init = window_init, .run = window_run, .wake = window_wake,
        .open = window_open, .close = window_close, .present_rgb = window_present,
    };
    static const rl_3ds_segment data = {
        .addr = 0x00100000u, .size = CTR_PAGE, .perm = CTR_PERM_R | CTR_PERM_W,
    };
    static const rl_3ds_program program = {
        .title = "3ds startup fixture", .project = "3ds-startup-fixture",
        .segments = &data, .segment_count = 1, .priority = -1, .stack_size = CTR_PAGE,
    };
    char arg0[] = "3ds-startup-fixture", option[] = "--relift-set=video=sdl3";
    char *argv[] = { arg0, option, NULL };
    opened = closed = presented = 0;
    CHECK_EQ(unsetenv(RL_WINDOW_ENV), 0);
    window.b = &backend;
    rl_window_set_backend(&backend);
    int rc = rl_3ds_main(&program, 2, argv);
    rl_window_set_backend(NULL);
    CHECK_EQ(rc, 1);
    CHECK_EQ(opened, 1u);
    CHECK_EQ(closed, 1u);
    CHECK_EQ(presented, 0u);
    ctr_lock();
    bool exited = ctr_p.exited && ctr_p.exiting;
    bool expect_backing = ctr_p.vm.host_page == CTR_PAGE;
    bool has_backings = ctr_p.private_backings != NULL;
    unsigned live = ctr_p.live;
    uint32_t code = ctr_p.exit_code;
    ctr_unlock();
    CHECK(exited);
    CHECK_EQ(had_backings, expect_backing);
    CHECK(!has_backings);
    CHECK_EQ(live, 0u);
    CHECK_EQ(code, 1u);
}

static uint64_t entry_end_display(rl_ctx *c, uint8_t *mem)
{
    uint64_t pending = normal_exit ? (uint64_t)rl_3ds_svc(c, mem, 0x03) : RL_OK;
    ctr_lock();
    if (!normal_exit) {
        ctr_gsp_reg_write(CTR_GX_REGS + 0x400u, UINT32_MAX);
        ctr_gsp_reg_write(CTR_GX_REGS + 0x424u, UINT32_MAX);
        while (!ctr_p.exiting)
            pthread_cond_wait(&ctr_p.exit_cv, &ctr_p.lock);
    }
    saw_exit = ctr_p.exiting;
    if (saw_exit) {
        struct timespec deadline;
        timespec_get(&deadline, TIME_UTC);
        deadline.tv_sec++;
        while (!closed && pthread_cond_timedwait(&close_cv, &ctr_p.lock, &deadline) == 0) {}
    }
    ctr_unlock();
    return pending;
}

static void run_display_exit(bool through_svc)
{
    static const rl_window_backend backend = {
        .name = "3ds display exit fixture", .init = window_init, .run = window_run, .wake = window_wake,
        .open = window_open, .close = window_close, .present_rgb = window_present,
    };
    static const rl_3ds_segment text = {
        .addr = 0x00100000u, .size = CTR_PAGE, .perm = CTR_PERM_R | CTR_PERM_X,
    };
    static const rl_fn_entry fn[] = { { 0x00100000u, 4, RL_FN_MAY_UNWIND, entry_end_display } };
    static const rl_unit unit = {
        .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1,
        .fns = fn, .name = "3ds-display-exit",
    };
    static const rl_unit *const units[] = { &unit };
    static const rl_3ds_program program = {
        .title = "3ds display exit fixture", .project = "3ds-display-exit",
        .segments = &text, .segment_count = 1, .priority = 0x30, .stack_size = CTR_PAGE,
        .entry = 0x00100000u, .units = units, .unit_count = 1,
    };
    char arg0[] = "3ds-display-exit", option[] = "--relift-set=video=sdl3";
    char *argv[] = { arg0, option, NULL };
    opened = closed = presented = presented_during_exit = 0;
    watch_close = true;
    normal_exit = through_svc;
    saw_exit = closed_after_exit = false;
    CHECK_EQ(unsetenv(RL_WINDOW_ENV), 0);
    window.b = &backend;
    rl_window_set_backend(&backend);
    int rc = rl_3ds_main(&program, 2, argv);
    rl_window_set_backend(NULL);
    ctr_lock();
    struct timespec deadline;
    timespec_get(&deadline, TIME_UTC);
    deadline.tv_sec++;
    while (ctr_p.live && pthread_cond_timedwait(&ctr_p.exit_cv, &ctr_p.lock, &deadline) == 0) {}
    bool saw_the_exit = saw_exit;
    ctr_unlock();
    CHECK_EQ(rc, through_svc ? 0 : 1);
    CHECK_EQ(opened, 1u);
    CHECK_EQ(closed, 1u);
    CHECK(saw_the_exit);
    CHECK(closed_after_exit);
    CHECK_EQ(presented_during_exit, 0u);
}

TEST(display_exit_waits_for_worker_after_invalid_pacing) { run_display_exit(false); }
TEST(display_exit_presents_no_frames_while_guest_is_stopping) { run_display_exit(true); }
