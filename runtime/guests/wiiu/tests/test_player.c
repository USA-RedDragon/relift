#include "gx2.h"
#include "runner.h"
#include "wiiu.h"

#include <relift/audio.h>
#include <relift/input.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>
#include <sched.h>
#include <stdlib.h>
#include <unistd.h>

static rl_window tv, drc;
static unsigned seen[2];
static bool touching;

static int video_init(void) { return 0; }
static void video_run(bool (*done)(void *), void *user)
{
    while (!done(user))
        sched_yield();
}
static void video_wake(void) {}
static void video_close(rl_window *w) { (void)w; }
static rl_window *video_open(const char *title, uint32_t w, uint32_t h)
{
    (void)title;
    (void)w;
    (void)h;
    return &tv;
}
static uint32_t video_displays(void) { return 1; }
static rl_window *video_open_display(uint32_t index) { return index == 0 ? &drc : NULL; }
static uint32_t video_touches(rl_window *w, rl_window_touch *out, uint32_t max)
{
    if (w != &drc || !touching || !max)
        return 0;
    out[0] = (rl_window_touch){.id = 1, .x = 853, .y = 479};
    return 1;
}

static void video_present(rl_window *win, const uint8_t *rgb, uint32_t w, uint32_t h, uint32_t sw, uint32_t sh)
{
    CHECK(win == &tv || win == &drc);
    unsigned i = win == &drc;
    CHECK_EQ(w, i ? 854 : 640);
    CHECK_EQ(h, 480);
    CHECK_EQ(sw, w);
    CHECK_EQ(sh, h);
    const uint8_t end[] = {29, 73, 211};
    const uint8_t start[2][3] = {{97, 37, 12}, {63, 61, 43}};
    CHECK(!memcmp(rgb, start[i], 3));
    CHECK(!memcmp(rgb + ((size_t)w * h - 1) * 3, end, 3));
    ++seen[i];
}
static const rl_window_backend video = {.name = "wiiu test", .init = video_init, .run = video_run, .wake = video_wake,
                                        .open = video_open, .close = video_close,
                                        .display_count = video_displays, .open_display = video_open_display, .present_rgb = video_present,
                                        .touches = video_touches};

static void gx(rl_ctx *c, uint8_t *mem, const char *name, uint32_t a, uint32_t b, uint32_t d, uint32_t e, uint32_t f)
{
    c->r[3] = a;
    c->r[4] = b;
    c->r[5] = d;
    c->r[6] = e;
    c->r[7] = f;
    rl_fn call = rl_wiiu_gx2_find(name);
    CHECK(call != NULL);
    CHECK_EQ(call(c, mem), c->lr);
}

static void put_pixels(rl_ctx *c, uint8_t *mem, bool handheld, uint32_t addr, uint32_t w, uint32_t rgba)
{
    rl_wiiu_surf_in layout = {.width = w, .height = 480, .slices = 1, .bpp = 32, .samples = 1, .tile_mode = 4};
    rl_wiiu_surf_info info;
    CHECK_EQ(rl_wiiu_surface_info(&layout, &info), 0);
    gx(c, mem, handheld ? "GX2SetDRCBuffer" : "GX2SetTVBuffer", addr, (uint32_t)info.size, 1, 0x1a, 1);
    gx(c, mem, handheld ? "GX2SetDRCEnable" : "GX2SetTVEnable", 1, 0, 0, 0, 0);
    gx(c, mem, handheld ? "GX2SetDRCBuffer" : "GX2SetTVBuffer", addr, (uint32_t)info.size, 1, 0x1a, 1);
    rl_wiiu_st32(mem, addr, rgba);
    uint64_t last = rl_wiiu_surface_addr(w - 1, 479, 0, 0, &info, 1, 0, 0, 0);
    rl_wiiu_st32(mem, addr + (uint32_t)last, 0x1d49d3ff);
}

static uint64_t flip_fixture(rl_ctx *c, uint8_t *mem)
{
    gx(c, mem, "GX2Init", 0, 0, 0, 0, 0);
    gx(c, mem, "GX2SetSwapInterval", 0, 0, 0, 0, 0);
    put_pixels(c, mem, false, 0x20000000u, 640, 0x61250cff);
    put_pixels(c, mem, true, 0x20200000u, 854, 0x3f3d2bff);
    gx(c, mem, "GX2SwapScanBuffers", 0, 0, 0, 0, 0);
    return c->lr;
}

static uint32_t read_vpad(rl_ctx *c, uint8_t *mem, uint32_t channel, int32_t n, uint32_t at, uint32_t error)
{
    c->r[3] = channel;
    c->r[4] = at;
    c->r[5] = (uint32_t)n;
    c->r[6] = error;
    rl_fn read = rl_wiiu_sys_find("VPADRead");
    if (!read || read(c, mem) != c->lr) {
        t_fail(__FILE__, __LINE__, "VPADRead returned to the caller", 0, 0, 0);
        return UINT32_MAX;
    }
    return (uint32_t)c->r[3];
}

static void test_gamepad(rl_ctx *c, uint8_t *mem)
{
    const uint32_t status = 0x20400000, error = status + 0xac;
    flip_fixture(c, mem);
    rl_input_snapshot input = {0};
    input.pads[0].connected = true;
    input.pads[0].buttons = 1u << RL_BTN_EAST | 1u << RL_BTN_START;
    input.pads[0].lx = 32767;
    input.pads[0].ry = -32767;
    rl_input_publish(&input);
    touching = true;
    CHECK_EQ(read_vpad(c, mem, 0, 1, status, error), 1);
    CHECK_EQ(rl_wiiu_ld32(mem, error), 0);
    CHECK_EQ(rl_wiiu_ld32(mem, status), 0x8008);
    CHECK_EQ(rl_wiiu_ld32(mem, status + 4), 0x8008);
    CHECK_EQ(rl_wiiu_ld32(mem, status + 8), 0);
    CHECK(rl_wiiu_ldf(mem, status + 0x0c) == 1.0f);
    CHECK(rl_wiiu_ldf(mem, status + 0x18) == -1.0f);
    for (unsigned i = 0; i < 3; ++i) {
        CHECK_EQ(rl_wiiu_ld32(mem, status + 0x52 + 8 * i), 0x0f83009a);
        CHECK_EQ(rl_wiiu_ld32(mem, status + 0x56 + 8 * i), 0x00010000);
    }
    rl_fn calibrate = rl_wiiu_sys_find("VPADGetTPCalibratedPointEx");
    CHECK(calibrate != NULL);
    c->r[3] = 0;
    c->r[4] = 2;
    c->r[5] = c->r[6] = status + 0x52;
    CHECK_EQ(calibrate(c, mem), c->lr);
    CHECK_EQ(rl_wiiu_ld16(mem, status + 0x52), 853);
    CHECK_EQ(rl_wiiu_ld16(mem, status + 0x54), 479);
    CHECK_EQ(rl_wiiu_ld32(mem, status + 0x56), 0x00010000);
    input.pads[0].buttons = 0;
    touching = false;
    rl_input_publish(&input);
    CHECK_EQ(read_vpad(c, mem, 0, 1, status, error), 1);
    CHECK_EQ(rl_wiiu_ld32(mem, status + 4), 0);
    CHECK_EQ(rl_wiiu_ld32(mem, status + 8), 0x8008);
    CHECK_EQ(rl_wiiu_ld16(mem, status + 0x56), 0);
    CHECK_EQ(read_vpad(c, mem, 0, -1, status, error), 0);
    CHECK_EQ(rl_wiiu_ld32(mem, error), UINT32_MAX);
    CHECK_EQ(read_vpad(c, mem, 1, 1, status, error), 0);
    CHECK_EQ(rl_wiiu_ld32(mem, error), UINT32_MAX - 1);
    memset(&input, 0, sizeof input);
    rl_input_publish(&input);
    rl_wiiu_st32(mem, status, 0xfeedface);
    CHECK_EQ(read_vpad(c, mem, 0, 1, status, error), 0);
    CHECK_EQ(rl_wiiu_ld32(mem, error), UINT32_MAX - 1);
    CHECK_EQ(rl_wiiu_ld32(mem, status), 0xfeedface);
}

static uint64_t gamepad_fixture(rl_ctx *c, uint8_t *mem)
{
    test_gamepad(c, mem);
    return c->lr;
}

static void test_gamepad_keyboard(rl_ctx *c, uint8_t *mem)
{
    const uint32_t status = 0x20400000, error = status + 0xac;
    rl_input_snapshot input = {0};
    rl_input_publish(&input);
    CHECK_EQ(read_vpad(c, mem, 0, 1, status, error), 0);
    input.keys[0] = UINT64_C(1) << 27;
    rl_input_publish(&input);
    CHECK_EQ(read_vpad(c, mem, 0, 1, status, error), 1);
    CHECK_EQ(rl_wiiu_ld32(mem, status + 4), 0x8000);
    input.keys[0] = 0;
    rl_input_publish(&input);
    CHECK_EQ(read_vpad(c, mem, 0, 1, status, error), 1);
    CHECK_EQ(rl_wiiu_ld32(mem, error), 0);
    CHECK_EQ(rl_wiiu_ld32(mem, status), 0);
    CHECK_EQ(rl_wiiu_ld32(mem, status + 4), 0);
    CHECK_EQ(rl_wiiu_ld32(mem, status + 8), 0x8000);
    CHECK_EQ(read_vpad(c, mem, 0, 1, status, error), 0);
    CHECK_EQ(rl_wiiu_ld32(mem, error), UINT32_MAX - 1);
}

static uint64_t gamepad_keyboard_fixture(rl_ctx *c, uint8_t *mem)
{
    test_gamepad_keyboard(c, mem);
    return c->lr;
}

static unsigned ax_callbacks;
static bool stop_in_ax_callback;
static bool post_ax_message;
enum { AX_QUEUE = 0x20700000, AX_QUEUE_SLOTS = AX_QUEUE + 0x40, AX_MESSAGE = AX_QUEUE + 0x60,
       AX_RECEIVED = AX_QUEUE + 0x70 };
static uint64_t guest_ax_callback(rl_ctx *c, uint8_t *mem)
{
    if (post_ax_message) {
        post_ax_message = false;
        c->r[3] = AX_QUEUE;
        c->r[4] = AX_MESSAGE;
        c->r[5] = 0;
        return rl_wiiu_coreinit_find("OSSendMessage")(c, mem);
    }
    rl_fn is_init = rl_wiiu_coreinit_find("AXIsInit");
    if (is_init && is_init(c, mem) == c->lr && c->r[3] == 1)
        ++ax_callbacks;
    c->r[11] = 0;
    c->ca = 0;
    return stop_in_ax_callback ? (uint64_t)rl_pend_exit_thread(c) : c->lr;
}

static int run_fixture_stack_args(rl_fn fn, uint32_t stack, int argc, char *const *argv)
{
    uint8_t image[] = {
        'R','L','W','U', 0,0,0,1, 2,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,1,
        2,0,0,0, 0,0,0,8, 0,0,0,1, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
    };
    rl_wiiu_st32(image, 20, stack);
    const rl_fn_entry fns[] = {{0x02000000u, 4, 0, fn}, {0x02000004u, 4, 0, guest_ax_callback}};
    const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 2,
                                 .fns = fns, .name = "wiiu player fixture"};
    tv.b = drc.b = &video;
    rl_window_set_backend(&video);
    unsetenv(RL_WINDOW_ENV);
    return argc ? rl_wiiu_main_with_args(&unit, image, sizeof image, argc, argv) : rl_wiiu_main(&unit, image, sizeof image);
}

static int run_fixture_stack(rl_fn fn, uint32_t stack) { return run_fixture_stack_args(fn, stack, 0, NULL); }

static int run_fixture(rl_fn fn) { return run_fixture_stack(fn, 0); }

static bool entered;
static uint64_t stack_fixture(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    entered = true;
    return c->lr;
}

TEST(wiiu_rejects_stack_outside_its_guest_region)
{
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video", "headless"), RL_SETTING_OK);
    CHECK_EQ(run_fixture_stack(stack_fixture, UINT32_MAX), 4);
    CHECK(!entered);
}

TEST(wiiu_maps_a_stack_with_a_non_page_sized_request)
{
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video", "headless"), RL_SETTING_OK);
    CHECK_EQ(run_fixture_stack(stack_fixture, 0x100001), 0);
    CHECK(entered);
    CHECK(rl_wiiu_span(0x30000000u - 0x101000u, 0x101000, RL_VM_RW));
}

static uint32_t launch_aa;

static uint64_t read_launch_aa(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    launch_aa = rl_setting_enum("picture.aa");
    return c->lr;
}

TEST(wiiu_default_launcher_selects_cmaa2)
{
    CHECK_EQ(run_fixture(read_launch_aa), 0);
    CHECK_EQ(launch_aa, RL_POST_AA_CMAA2);
}

TEST(wiiu_player_presents_both_scan_buffers)
{
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    CHECK_EQ(run_fixture(flip_fixture), 0);
    CHECK_EQ(rl_wiiu_gx2_flips(), 1);
    CHECK_EQ(seen[0], 1);
    CHECK_EQ(seen[1], 1);
}

TEST(wiiu_gamepad_reports_host_buttons_sticks_and_touch)
{
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    CHECK_EQ(run_fixture(gamepad_fixture), 0);
}

TEST(wiiu_gamepad_reports_keyboard_release_without_a_pad)
{
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video", "headless"), RL_SETTING_OK);
    CHECK_EQ(run_fixture(gamepad_keyboard_fixture), 0);
}

static uint32_t fsa(rl_ctx *c, uint8_t *mem, const char *name, uint32_t a, uint32_t b, uint32_t d, uint32_t e,
                    uint32_t f, uint32_t g)
{
    c->r[3] = 0;
    c->r[4] = a;
    c->r[5] = b;
    c->r[6] = d;
    c->r[7] = e;
    c->r[8] = f;
    c->r[9] = g;
    rl_fn fn = rl_wiiu_coreinit_find(name);
    if (!fn || fn(c, mem) != c->lr) {
        t_fail(__FILE__, __LINE__, name, 0, 0, 0);
        return UINT32_MAX;
    }
    return (uint32_t)c->r[3];
}

#define FSA_FIXTURE_BASE 0x20500000u

static void exercise_save(rl_ctx *c, uint8_t *mem, bool reopen)
{
    const uint32_t path = FSA_FIXTURE_BASE, mode = path + 128, output = mode + 16, data = output + 0x100;
    char *guest_path = (char *)mem + path, *guest_mode = (char *)mem + mode;
    const char *dirs[] = {"/vol/save/80000001", "/vol/save/common"};
    const char *values[] = {"profile", "shared!"};
    for (unsigned i = 0; i < 2; ++i) {
        strcpy(guest_mode, reopen ? "r" : "w+");
        if (i == 0 && !reopen) {
            strcpy(guest_path, "state");
            CHECK_EQ(fsa(c, mem, "SAVEInit", 0, 0, 0, 0, 0, 0), 0);
            CHECK_EQ(fsa(c, mem, "SAVEInitSaveDir", 0, 0, 0, 0, 0, 0), (uint32_t)-6);
            CHECK_EQ(fsa(c, mem, "SAVEOpenFile", 0, 1, path, mode, output, 0), 0);
        } else {
            sprintf(guest_path, "%s/state", dirs[i]);
            CHECK_EQ(fsa(c, mem, "FSAOpenFileEx", path, mode, 0, 0, 0, output), 0);
        }
        uint32_t handle = rl_wiiu_ld32(mem, output);
        if (reopen) {
            memset(mem + data, 0, 8);
            CHECK_EQ(fsa(c, mem, "FSAReadFile", data, 1, 7, handle, 0, 0), 7);
            CHECK(!memcmp(mem + data, values[i], 7));
        } else {
            memcpy(mem + data, values[i], 7);
            if (i == 0) {
                CHECK_EQ(fsa(c, mem, "FSWriteFile", 0, data, 1, 7, handle, 0), 7);
                CHECK_EQ(fsa(c, mem, "SAVEFlushQuota", 0, 1, 0, 0, 0, 0), 0);
            } else {
                CHECK_EQ(fsa(c, mem, "FSAWriteFile", data, 1, 7, handle, 0, 0), 7);
                strcpy(guest_path, dirs[i]);
                CHECK_EQ(fsa(c, mem, "FSAFlushQuota", path, 0, 0, 0, 0, 0), 0);
            }
            CHECK_EQ(fsa(c, mem, "FSASetPosFile", handle, 0, 0, 0, 0, 0), 0);
            memcpy(mem + data, "discard", 7);
            CHECK_EQ(fsa(c, mem, "FSAWriteFile", data, 1, 7, handle, 0, 0), 7);
        }
        CHECK_EQ(fsa(c, mem, "FSACloseFile", handle, 0, 0, 0, 0, 0), 0);
    }
    strcpy(guest_path, "/vol/content/file");
    strcpy(guest_mode, "w");
    CHECK_EQ(fsa(c, mem, "FSAOpenFileEx", path, mode, 0, 0, 0, output), (uint32_t)-0x3001a);
}

static uint64_t save_fixture(rl_ctx *c, uint8_t *mem)
{
    exercise_save(c, mem, false);
    return c->lr;
}

static uint64_t load_fixture(rl_ctx *c, uint8_t *mem)
{
    exercise_save(c, mem, true);
    return c->lr;
}

TEST(wiiu_fsa_commits_account_and_common_saves_separately)
{
    char root[4096];
    CHECK(t_mkdtemp(root, sizeof root, "wiiu-save-XXXXXX"));
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", root), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("video", "headless"), RL_SETTING_OK);
    CHECK_EQ(setenv("RELIFT_WIIU_CONTENT", root, 1), 0);
    CHECK_EQ(run_fixture(save_fixture), 0);
    CHECK_EQ(run_fixture(load_fixture), 0);
}

TEST(wiiu_launch_title_keeps_saves_across_distinct_images)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "wiiu-title-XXXXXX"));
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir.path), RL_SETTING_OK);
    char *argv[] = {"title.rlwu", "--relift-set=video=headless", "--relift-set=wiiu.title_id=0x0005000012345678", NULL};
    CHECK_EQ(run_fixture_stack_args(save_fixture, 0, 3, argv), 0);

    CHECK_EQ(run_fixture_stack_args(load_fixture, 0x100000, 3, argv), 0);
}

static void check_configured_content(rl_ctx *c, uint8_t *mem)
{
    const uint32_t path = FSA_FIXTURE_BASE, mode = path + 128, output = mode + 16, data = output + 0x100;
    strcpy((char *)mem + path, "/vol/content/probe");
    strcpy((char *)mem + mode, "r");
    CHECK_EQ(fsa(c, mem, "FSAOpenFileEx", path, mode, 0, 0, 0, output), 0);
    uint32_t handle = rl_wiiu_ld32(mem, output);
    CHECK_EQ(fsa(c, mem, "FSAReadFile", data, 1, 1, handle, 0, 0), 1);
    CHECK_EQ(mem[data], 'A');
    CHECK_EQ(fsa(c, mem, "FSACloseFile", handle, 0, 0, 0, 0, 0), 0);
}

static uint64_t configured_content_fixture(rl_ctx *c, uint8_t *mem)
{
    check_configured_content(c, mem);
    return c->lr;
}

TEST(wiiu_launch_content_setting_overrides_legacy_environment)
{
    T_SCOPED_DIR(dir);
    char path[4096], legacy[4096], option[4096];
    CHECK(t_scoped_dir_make(&dir, "wiiu-content-XXXXXX"));
    int n = snprintf(path, sizeof path, "%s/probe", dir.path);
    CHECK(n > 0 && (size_t)n < sizeof path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fputc('A', f), 'A');
    CHECK_EQ(fclose(f), 0);
    n = snprintf(legacy, sizeof legacy, "%s/missing", dir.path);
    CHECK(n > 0 && (size_t)n < sizeof legacy);
    CHECK_EQ(setenv("RELIFT_WIIU_CONTENT", legacy, 1), 0);
    n = snprintf(option, sizeof option, "--relift-set=wiiu.content_dir=%s", dir.path);
    CHECK(n > 0 && (size_t)n < sizeof option);
    char *argv[] = {"title.rlwu", "--relift-set=video=headless", option, NULL};
    CHECK_EQ(run_fixture_stack_args(configured_content_fixture, 0, 3, argv), 0);
}

static uint64_t ax_time;
static unsigned audio_frames, audio_opened, audio_closed;
static int16_t first_pcm[10], last_pcm[2];
static rl_audio_out output;
static uint64_t audio_clock(void) { return ax_time; }

static rl_audio_out *audio_open(uint32_t rate, uint32_t channels)
{
    if (rate != 48000 || channels != 2) {
        t_fail(__FILE__, __LINE__, "AX opens 48 kHz stereo", 0, 0, 0);
        return NULL;
    }
    ++audio_opened;
    return &output;
}

static rl_ctx *audio_reentry_ctx;
static uint8_t *audio_reentry_mem;
static unsigned audio_reentries;

static void audio_write(rl_audio_out *o, const int16_t *pcm, uint32_t frames)
{
    CHECK(o == &output);
    if (!audio_frames) {
        CHECK(frames >= sizeof first_pcm / sizeof *first_pcm / 2);
        memcpy(first_pcm, pcm, sizeof first_pcm);
    }
    CHECK(frames != 0);
    memcpy(last_pcm, pcm + (frames - 1) * 2, sizeof last_pcm);
    audio_frames += frames;
    if (audio_reentry_ctx) {
        ++audio_reentries;
        CHECK_EQ(rl_wiiu_ax_pump(audio_reentry_ctx, audio_reentry_mem), RL_OK);
        rl_wiiu_ax_shutdown();

        CHECK_EQ(audio_closed, 0);
    }
}
static void audio_close(rl_audio_out *o) { CHECK(o == &output); ++audio_closed; }
static uint32_t audio_queued(rl_audio_out *o) { (void)o; return 0; }
static void audio_pause(rl_audio_out *o, bool paused) { (void)o; (void)paused; }
static const rl_audio_backend audio = {.name = "AX fixture", .open = audio_open, .write = audio_write, .close = audio_close,
                                       .queued = audio_queued, .pause = audio_pause};

static uint32_t ax_call(rl_ctx *c, uint8_t *mem, const char *name, uint32_t a, uint32_t b, uint32_t d, uint32_t e)
{
    c->r[3] = a;
    c->r[4] = b;
    c->r[5] = d;
    c->r[6] = e;
    rl_fn fn = rl_wiiu_coreinit_find(name);
    if (!fn || fn(c, mem) != c->lr) {
        t_fail(__FILE__, __LINE__, name, 0, 0, 0);
        return UINT32_MAX;
    }
    return (uint32_t)c->r[3];
}

static void exercise_audio(rl_ctx *c, uint8_t *mem)
{
    const uint32_t params = 0x20600000, offsets = params + 0x100, data = params + 0x200, mix = params + 0x300;
    rl_wiiu_st32(mem, params, 1);
    ax_call(c, mem, "AXInitWithParams", params, 0, 0, 0);
    CHECK_EQ(ax_call(c, mem, "AXIsInit", 0, 0, 0, 0), 1);
    CHECK_EQ(ax_call(c, mem, "AXGetInputSamplesPerFrame", 0, 0, 0, 0), 144);
    uint32_t voice = ax_call(c, mem, "AXAcquireVoice", 16, 0, 0, 0);
    CHECK(voice && voice != UINT32_MAX);
    rl_wiiu_st32(mem, offsets, 10u << 16 | 1);
    rl_wiiu_st32(mem, offsets + 4, 1);
    rl_wiiu_st32(mem, offsets + 8, 3);
    rl_wiiu_st32(mem, offsets + 0x10, data);
    rl_wiiu_st32(mem, data, 1000u << 16 | (uint16_t)-2000);
    rl_wiiu_st32(mem, data + 4, 3000u << 16 | (uint16_t)-4000);
    ax_call(c, mem, "AXSetVoiceOffsets", voice, offsets, 0, 0);
    rl_wiiu_st32(mem, mix, 0x80000000);
    rl_wiiu_st32(mem, mix + 0x10, 0x40000000);
    CHECK_EQ(ax_call(c, mem, "AXSetVoiceDeviceMix", voice, 0, 0, mix), 0);
    ax_call(c, mem, "AXSetVoiceState", voice, 1, 0, 0);
    CHECK_EQ(ax_call(c, mem, "AXRegisterFrameCallback", 0x02000004, 0, 0, 0), 0);
    gx(c, mem, "GX2Init", 0, 0, 0, 0, 0);
    gx(c, mem, "GX2SetSwapInterval", 0, 0, 0, 0, 0);
    ax_time += 3000000;
    c->r[11] = 17;
    c->ca = 1;
    gx(c, mem, "GX2SwapScanBuffers", 0, 0, 0, 0, 0);
    CHECK_EQ(audio_frames, 144);
    CHECK_EQ(ax_call(c, mem, "AXIsVoiceRunning", voice, 0, 0, 0), 1);
    CHECK_EQ(ax_callbacks, 1);
    CHECK_EQ(c->r[11], 17);
    CHECK_EQ(c->ca, 1);
    CHECK_EQ(audio_frames, 144);
    const int16_t want[] = {1000, 500, -2000, -1000, 3000, 1500, -4000, -2000, -2000, -1000};
    CHECK(!memcmp(first_pcm, want, sizeof want));
    ax_call(c, mem, "AXFreeVoice", voice, 0, 0, 0);
}

static uint64_t ax_fixture(rl_ctx *c, uint8_t *mem)
{
    exercise_audio(c, mem);
    return c->lr;
}

static void check_audio(rl_fn fixture)
{
    output.b = &audio;
    unsetenv("RELIFT_AUDIO");
    rl_audio_set_backend(&audio);
    rl_set_guest_clock(audio_clock);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video", "headless"), RL_SETTING_OK);
    CHECK_EQ(run_fixture(fixture), 0);
    CHECK_EQ(audio_opened, 1);
    CHECK_EQ(audio_closed, 1);
}

TEST(wiiu_ax_mixes_looping_guest_pcm_to_host_stereo) { check_audio(ax_fixture); }

static uint64_t ax_reentry_fixture(rl_ctx *c, uint8_t *mem)
{
    const uint32_t params = 0x20600000;
    rl_wiiu_st32(mem, params, 1);
    ax_call(c, mem, "AXInitWithParams", params, 0, 0, 0);
    audio_reentry_ctx = c;
    audio_reentry_mem = mem;
    ax_time += 3000000;
    int rc = rl_wiiu_ax_pump(c, mem);
    audio_reentry_ctx = NULL;
    if (rc != RL_OK)
        t_fail(__FILE__, __LINE__, "AX pump completed", rc, RL_OK, 1);
    return c->lr;
}

TEST(wiiu_ax_host_write_can_reenter_and_stop_the_mixer)
{
    check_audio(ax_reentry_fixture);
    CHECK_EQ(audio_reentries, 1);
    CHECK_EQ(audio_frames, 144);
}

static void exercise_adpcm(rl_ctx *c, uint8_t *mem)
{
    const uint32_t base = 0x20600000, off = base + 0x100, data = base + 0x200, mix = base + 0x300, adpcm = base + 0x400;
    rl_wiiu_st32(mem, base, 1);
    ax_call(c, mem, "AXInitWithParams", base, 0, 0, 0);
    uint32_t voice = ax_call(c, mem, "AXAcquireVoiceEx", 16, 0, 0, 0);
    CHECK(voice && voice != UINT32_MAX);
    rl_wiiu_st32(mem, off + 8, 15);
    rl_wiiu_st32(mem, off + 0xc, 2);
    rl_wiiu_st32(mem, off + 0x10, data);
    rl_wiiu_st32(mem, data, 0x021e3c50u);
    ax_call(c, mem, "AXSetVoiceOffsets", voice, off, 0, 0);
    ax_call(c, mem, "AXSetVoiceAdpcm", voice, adpcm, 0, 0);
    rl_wiiu_st32(mem, mix, 0x80000000);
    CHECK_EQ(ax_call(c, mem, "AXSetVoiceDeviceMix", voice, 0, 0, mix), 0);
    ax_call(c, mem, "AXSetVoiceState", voice, 1, 0, 0);
    ax_time += 3000000;
    CHECK_EQ(ax_call(c, mem, "AXIsVoiceRunning", voice, 0, 0, 0), 0);
    const int16_t want[] = {4, 0, -8, 0, 12, 0, -16, 0, 20, 0};
    CHECK(!memcmp(first_pcm, want, sizeof want));
    CHECK_EQ(last_pcm[0], 0);
    CHECK_EQ(last_pcm[1], 0);
}

static uint64_t adpcm_fixture(rl_ctx *c, uint8_t *mem)
{
    exercise_adpcm(c, mem);
    return c->lr;
}

TEST(wiiu_ax_decodes_adpcm_and_stops_at_the_inclusive_end) { check_audio(adpcm_fixture); }

static unsigned sleep_clock_reads;
static bool measure_sleep;
static uint64_t sleep_clock(void)
{
    return measure_sleep && ++sleep_clock_reads > 2 ? 3000000 : 0;
}

static uint64_t sleep_fixture(rl_ctx *c, uint8_t *mem)
{
    ax_call(c, mem, "AXInit", 0, 0, 0, 0);
    ax_call(c, mem, "AXRegisterFrameCallback", 0x02000004, 0, 0, 0);
    uint64_t caller = c->lr;
    rl_fn sleep_ticks = rl_wiiu_coreinit_find("OSSleepTicks");
    stop_in_ax_callback = true;
    measure_sleep = true;
    c->r[3] = 1u << 23;
    c->r[4] = 0;
    uint64_t got = sleep_ticks(c, mem);
    if (got != RL_PENDING || c->pend.kind != RL_PEND_EXIT_THREAD)
        t_fail(__FILE__, __LINE__, "long sleep lasts until the next AX callback", got, RL_PENDING, 1);
    c->pend.kind = RL_PEND_NONE;
    c->lr = caller;
    return caller;
}

TEST(wiiu_long_sleep_does_not_wrap_to_zero)
{
    rl_audio_set_backend(rl_audio_null_backend());
    rl_set_guest_clock(sleep_clock);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video", "headless"), RL_SETTING_OK);
    CHECK_EQ(run_fixture(sleep_fixture), 0);
    CHECK_EQ(ax_callbacks, 1);
}

static void check_launch_options(rl_ctx *c, uint8_t *mem)
{
    CHECK_EQ(rl_wiiu_title_id(), UINT64_C(0x0005000012345678));
    rl_fn title = rl_wiiu_coreinit_find("OSGetTitleID");
    CHECK(title != NULL);
    CHECK_EQ(title(c, mem), c->lr);
    CHECK_EQ((uint64_t)(uint32_t)c->r[3] << 32 | (uint32_t)c->r[4], UINT64_C(0x0005000012345678));
    ax_call(c, mem, "AXInit", 0, 0, 0, 0);
    CHECK_EQ(ax_call(c, mem, "AXIsInit", 0, 0, 0, 0), 1);
}

static uint64_t launch_options_fixture(rl_ctx *c, uint8_t *mem)
{
    check_launch_options(c, mem);
    return c->lr;
}

TEST(wiiu_default_launcher_applies_title_and_audio_settings)
{
    rl_audio_set_backend(&audio);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video", "headless"), RL_SETTING_OK);
    CHECK_EQ(setenv("RELIFT_WIIU_TITLE_ID", "1407375188973176", 1), 0);
    CHECK_EQ(setenv("RELIFT_WIIU_NO_AUDIO", "1", 1), 0);
    CHECK_EQ(run_fixture(launch_options_fixture), 0);
    CHECK_EQ(audio_opened, 0);
}

static uint64_t title_settings_fixture(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint64_t title = rl_wiiu_title_id();
    if (title != UINT64_C(0x0005000012345678))
        t_fail(__FILE__, __LINE__, "launch runs the selected title", title, UINT64_C(0x0005000012345678), 1);
    int64_t volume = rl_setting_int("audio.volume");
    if (volume != 37)
        t_fail(__FILE__, __LINE__, "CLI title loads its own game settings", volume, 37, 1);
    return c->lr;
}

TEST(wiiu_cli_title_loads_its_game_settings)
{
    CHECK_EQ(unsetenv("RELIFT_WIIU_TITLE_ID"), 0);
    CHECK_EQ(unsetenv("RELIFT_VOLUME"), 0);
    rl_settings_declare_runtime();
    rl_settings_set_app("relift");
    rl_settings_set_game("wiiu-0005000012345678");
    CHECK(rl_settings_save("audio.volume", "37"));
    rl_settings_reset();
    char *argv[] = {"not-the-title.rlwu", "--relift-set=wiiu.title_id=0x0005000000000001", "--relift-set",
                    "wiiu.title_id=0x0005000012345678", "--relift-set=video=headless", NULL};
    CHECK_EQ(run_fixture_stack_args(title_settings_fixture, 0, 5, argv), 0);
}

static void check_ax_message(rl_ctx *c, uint8_t *mem)
{
    ax_call(c, mem, "OSInitMessageQueue", AX_QUEUE, AX_QUEUE_SLOTS, 1, 0);
    rl_wiiu_st32(mem, AX_MESSAGE, 0xaabbccddu);
    ax_call(c, mem, "AXInit", 0, 0, 0, 0);
    CHECK_EQ(ax_call(c, mem, "AXRegisterFrameCallback", 0x02000004, 0, 0, 0), 0);
    post_ax_message = true;

    CHECK_EQ(ax_call(c, mem, "OSReceiveMessage", AX_QUEUE, AX_RECEIVED, 1, 0), 1);
    CHECK_EQ(rl_wiiu_ld32(mem, AX_RECEIVED), 0xaabbccddu);
    CHECK(!post_ax_message);
}

static uint64_t ax_message_fixture(rl_ctx *c, uint8_t *mem)
{
    check_ax_message(c, mem);
    return c->lr;
}

TEST(wiiu_ax_wakes_a_guest_waiting_for_its_frame_message)
{
    rl_audio_set_backend(rl_audio_null_backend());
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video", "headless"), RL_SETTING_OK);
    CHECK_EQ(run_fixture(ax_message_fixture), 0);
}

static uint64_t negative_sleep_fixture(rl_ctx *c, uint8_t *mem)
{
    ax_call(c, mem, "AXInit", 0, 0, 0, 0);
    ax_call(c, mem, "AXRegisterFrameCallback", 0x02000004, 0, 0, 0);
    uint64_t caller = c->lr;
    stop_in_ax_callback = true;
    measure_sleep = true;
    c->r[3] = c->r[4] = UINT32_MAX;
    uint64_t got = rl_wiiu_coreinit_find("OSSleepTicks")(c, mem);
    if (got != caller || ax_callbacks)
        t_fail(__FILE__, __LINE__, "negative sleep does not wait for the next AX frame", got, caller, 1);
    c->pend.kind = RL_PEND_NONE;
    c->lr = caller;
    return caller;
}

TEST(wiiu_negative_sleep_is_already_due)
{
    rl_audio_set_backend(rl_audio_null_backend());
    rl_set_guest_clock(sleep_clock);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video", "headless"), RL_SETTING_OK);
    CHECK_EQ(run_fixture(negative_sleep_fixture), 0);
}
