#include "gcmain.h"
#include "gxvk.h"
#include "runner.h"

#include <relift/input.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>

#define ENTRY 0x80010000u

static unsigned opened, closed, frames;
static uint8_t first_pixels[6];
static uint32_t shown_width, shown_height;
static rl_window window;

static int player_init(void) { return 0; }
static void player_run(bool (*done)(void *), void *user)
{
    while (!done(user))
        sched_yield();
}
static void player_wake(void) {}
static void player_close(rl_window *w)
{
    CHECK(w == &window);
    closed++;
}
static rl_window *player_open(const char *title, uint32_t w, uint32_t h)
{
    if (strcmp(title, "GameCube") || w != 640 || h != 480)
        return NULL;
    rl_input_snapshot input = {0};
    input.pads[0].connected = true;
    input.pads[0].buttons = 1u << RL_BTN_SOUTH;
    rl_input_publish(&input);
    opened++;
    return &window;
}
static void player_present(rl_window *win, const uint8_t *rgb, uint32_t w, uint32_t h, uint32_t sw, uint32_t sh)
{
    CHECK(win == &window);
    CHECK_EQ(w, 16);
    CHECK_EQ(h, 1);
    shown_width = sw;
    shown_height = sh;
    memcpy(first_pixels, rgb, sizeof first_pixels);
    frames++;
}
static const rl_window_backend player = {.name = "gc test", .init = player_init, .run = player_run, .wake = player_wake,
                                         .open = player_open, .close = player_close, .present_rgb = player_present};

static uint64_t input_fixture(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_input_snapshot input;
    rl_input_sample(&input);
    return rl_pend_exit_process(c, input.pads[0].buttons & (1u << RL_BTN_SOUTH) ? 23 : 24);
}

static uint64_t picture_fixture(rl_ctx *c, uint8_t *mem)
{
    static const uint8_t white_black[] = {235, 128, 16, 128};
    memcpy(mem + RL_GC_MEM1_CACHED + 0x20, white_black, sizeof white_black);
    rl_gc *m = rl_gc_run_machine();
    rl_gc_write(m, 0xcc002000u, 2, 0x0010);
    rl_gc_write(m, 0xcc002002u, 2, 0x0005);
    rl_gc_write(m, 0xcc002048u, 2, 0x0101);
    rl_gc_write(m, 0xcc00201cu, 4, 0x00000020);
    rl_gc_set_now(m, RL_GC_VI_FIELD);
    return rl_pend_exit_process(c, 23);
}

static int run_fixture(rl_fn fn, const char *option)
{
    static const uint8_t dol[260] = {[2] = 1, [0x48] = 0x80, [0x49] = 1, [0x93] = 4, [0xe0] = 0x80, [0xe1] = 1};
    const rl_fn_entry entry = {ENTRY, 4, 0, fn};
    const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1,
                          .fns = &entry, .name = "GC player fixture"};
    const rl_unit *units[] = {&unit};
    const rl_gc_program program = {.units = units, .unit_count = 1, .dol = dol, .dol_len = sizeof dol};
    window.b = &player;
    rl_window_set_backend(&player);
    if (setenv(RL_WINDOW_ENV, "sdl3", 1))
        return 125;
    char arg[64];
    if (option)
        strcpy(arg, option);
    char *argv[] = {"gc-fixture", arg, NULL};
    int status = rl_gc_main(&program, option ? 2 : 1, argv);
    rl_window_set_backend(NULL);
    return status;
}

TEST(gc_player_opens_window_and_guest_reads_backend_input)
{
    CHECK_EQ(setenv("RELIFT_GC_NO_GPU", "1", 1), 0);
    CHECK_EQ(run_fixture(input_fixture, NULL), 23);
    CHECK_EQ(opened, 1);
    CHECK_EQ(closed, 1);
}

TEST(gc_player_headless_does_not_open_a_window)
{
    CHECK_EQ(setenv("RELIFT_GC_NO_GPU", "1", 1), 0);
    CHECK_EQ(run_fixture(input_fixture, "--headless"), 24);
    CHECK_EQ(opened, 0);
}

TEST(gc_player_loads_forced_msaa_from_startup_arguments)
{
    CHECK_EQ(setenv("RELIFT_GC_NO_GPU", "1", 1), 0);
    CHECK_EQ(run_fixture(input_fixture, "--relift-set=picture.aa=msaa4x"), 23);
    CHECK_EQ(rl_setting_enum("picture.aa"), RL_POST_AA_MSAA4X);
}

TEST(gc_player_raw_capture_does_not_open_a_window)
{
    CHECK_EQ(setenv("RELIFT_GC_NO_GPU", "1", 1), 0);
    CHECK_EQ(run_fixture(input_fixture, "--raw-efb"), 24);
    CHECK_EQ(opened, 0);
}

TEST(gc_player_presents_vi_selected_pixels)
{
    rl_gxvk_require();
    rl_gxvk *probe = rl_gxvk_create();
    if (!probe) {
        CHECK(!getenv("RELIFT_VK_DEVICE"));
        return;
    }
    rl_gxvk_destroy(probe);
    CHECK_EQ(run_fixture(picture_fixture, NULL), 23);
    CHECK_EQ(frames, 1);
    CHECK_EQ(3 * shown_width, 4 * shown_height);
    static const uint8_t expected[] = {254, 254, 254, 0, 0, 0};
    CHECK(!memcmp(first_pixels, expected, sizeof expected));
}

TEST(gc_player_aspect_override_preserves_native_pixels_and_tags_vi_png)
{
    rl_gxvk_require();
    rl_gxvk *probe = rl_gxvk_create();
    if (!probe) {
        CHECK(!getenv("RELIFT_VK_DEVICE"));
        return;
    }
    rl_gxvk_destroy(probe);
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "gc-aspect-XXXXXX"));
    char dump[PATH_MAX + 4], path[PATH_MAX + 32];
    snprintf(dump, sizeof dump, "%s:1", dir.path);
    CHECK_EQ(setenv("RELIFT_GC_DUMP", dump, 1), 0);
    CHECK_EQ(run_fixture(picture_fixture, "--relift-set=picture.aspect=16:9"), 23);
    CHECK_EQ(unsetenv("RELIFT_GC_DUMP"), 0);
    CHECK_EQ(frames, 1);
    CHECK_EQ(9 * shown_width, 16 * shown_height);
    static const uint8_t expected[] = {254, 254, 254, 0, 0, 0};
    CHECK(!memcmp(first_pixels, expected, sizeof expected));
    snprintf(path, sizeof path, "%s/gc-frame-1.png", dir.path);
    uint8_t png[54];
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL);
    CHECK_EQ(fread(png, 1, sizeof png, file), sizeof png);
    CHECK_EQ(fclose(file), 0);
    CHECK(!memcmp(png + 16, "\0\0\0\x10\0\0\0\x01", 8));
    const uint8_t phys[] = {0, 0, 0, 9, 'p', 'H', 'Y', 's', 0, 0, 0, 144, 0, 0, 0, 16, 0};
    CHECK(!memcmp(png + 33, phys, sizeof phys));
}
