#include "ctr.h"
#include "ctrmain.h"
#include "runner.h"

#include <relift/window.h>

static rl_window window;
static unsigned opened, closed, presented;
static bool had_backings;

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
    closed++;
}

static void window_present(rl_window *w, const uint8_t *rgb, uint32_t width, uint32_t height, uint32_t sw, uint32_t sh)
{
    (void)w;
    (void)rgb;
    (void)width;
    (void)height;
    (void)sw;
    (void)sh;
    presented++;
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
