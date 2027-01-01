/** @file test_main.c
 * @brief The lifted runner through shared window, audio, input and SIO APIs.
 */
#include "runner.h"
#include "cards.h"
#include "pacing_test.h"
#include "ps1_int.h"
#include "ps1main.h"
#include "ps1run.h"

#include <pthread.h>
#include <stdlib.h>
#ifdef RL_PS1_TEST_WRAP_SAVE
#include "quit.h"
#include <stdio.h>
#include <unistd.h>
#endif
#include <relift/audio.h>
#include <relift/input.h>
#include <relift/menu.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/window.h>

static struct fixture {
    rl_window win;
    rl_audio_out out;
    uint32_t presents, closes, audio_frames, audio_rate, audio_channels, queued;
    uint64_t time[3], elapsed_ns, hold_ns;
    uint32_t simulated_frames, dropped, resume_fill;
    uint16_t pad[2][2];
    uint8_t analog_poll[4][9];
    bool analog, audio_saw_pad;
    uint16_t button_samples[16];
    bool noisy_tail;
    int16_t first[4];
    bool red, pause_on_close, bios, bios_zeroed, saving, pal;
} f;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static const rl_window_backend window;
static const rl_audio_backend audio;

/* Only the lifted guest thread gets the artificial playback clock. */
static _Thread_local uint64_t simulated_ns;
#ifdef RL_PS1_TEST_WRAP_CLOCK
uint64_t __real_rl_clock_ns(void);
uint64_t __wrap_rl_clock_ns(void);
void __real_rl_sleep_ns(uint64_t ns);
void __wrap_rl_sleep_ns(uint64_t ns);
void __real_rl_audio_count_drop(rl_audio_out *out, uint32_t frames);
void __wrap_rl_audio_count_drop(rl_audio_out *out, uint32_t frames);
uint64_t __wrap_rl_clock_ns(void)
{
    return simulated_ns ? simulated_ns : __real_rl_clock_ns();
}
void __wrap_rl_sleep_ns(uint64_t ns)
{
    if (simulated_ns)
        simulated_ns += ns;
    else
        __real_rl_sleep_ns(ns);
}
void __wrap_rl_audio_count_drop(rl_audio_out *out, uint32_t frames)
{
    if (simulated_ns)
        f.dropped += frames;
    __real_rl_audio_count_drop(out, frames);
}
#endif

static int window_init(void) { return 0; }
static void window_run(bool (*done)(void *), void *user)
{
    pthread_mutex_lock(&mu);
    while (!done(user))
        pthread_cond_wait(&cv, &mu);
    pthread_mutex_unlock(&mu);
}
static void window_wake(void)
{
    pthread_mutex_lock(&mu);
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mu);
}
static rl_window *window_open(const char *title, uint32_t w, uint32_t h)
{
    (void)title;
    (void)w;
    (void)h;
    f.win.b = &window;
    return &f.win;
}
static void window_close(rl_window *w) { if (w == &f.win) f.closes++; }
static void window_present(rl_window *w, const uint8_t *rgb, uint32_t width, uint32_t height, uint32_t sw, uint32_t sh)
{
    (void)sw;
    (void)sh;
    if (w != &f.win || !width || !height)
        return;
    f.red = rgb[0] == 255 && rgb[1] == 0 && rgb[2] == 0;
    if (f.presents < 3)
        f.time[f.presents] = rl_clock_ns();
    f.presents++;
    rl_input_snapshot in = {0};
    in.pads[0].connected = in.pads[1].connected = true;
    if (f.presents == 1) {
        in.pads[0].buttons = 1u << RL_BTN_SOUTH;
        in.pads[1].buttons = 1u << RL_BTN_EAST;
    }
    if (f.analog && f.presents != 3u) {
        in.pads[0].buttons |= (1u << RL_BTN_GUIDE) | (1u << RL_BTN_LEFT_STICK) | (1u << RL_BTN_RIGHT_STICK);
        in.pads[0].rx = -32767;
        in.pads[0].ry = 32767;
        in.pads[0].lx = 1000;
        in.pads[0].ly = -32767;
    }
    if (f.analog && f.simulated_frames && f.presents <= 16) {
        static const unsigned button[] = {
            RL_BTN_BACK, RL_BTN_LEFT_STICK, RL_BTN_RIGHT_STICK, RL_BTN_START,
            RL_BTN_DPAD_UP, RL_BTN_DPAD_RIGHT, RL_BTN_DPAD_DOWN, RL_BTN_DPAD_LEFT,
            RL_BTN_LEFT_TRIGGER, RL_BTN_RIGHT_TRIGGER, RL_BTN_LEFT_SHOULDER, RL_BTN_RIGHT_SHOULDER,
            RL_BTN_NORTH, RL_BTN_EAST, RL_BTN_SOUTH, RL_BTN_WEST
        };
        unsigned bit = f.presents - 1;
        in.pads[0].buttons = bit == 8 || bit == 9 ? 0 : 1u << button[bit];
        in.pads[0].lt = bit == 8 ? 128 : 127;
        in.pads[0].rt = bit == 9 ? 128 : 127;
    }
    rl_input_publish(&in);
    if (simulated_ns)
        f.elapsed_ns = simulated_ns - 1u;
    if (f.presents == (f.simulated_frames ? f.simulated_frames : f.analog ? 6u : 4u)) {
        if (f.pause_on_close)
            rl_menu_open(RL_MENU_PAUSE, false);
        rl_window_emit(w, RL_WINDOW_CLOSE);
    }
}
static const rl_window_backend window = {
    .name = "ps1-test", .init = window_init, .run = window_run, .wake = window_wake,
    .open = window_open, .close = window_close, .present_rgb = window_present
};
static rl_audio_out *audio_open(uint32_t rate, uint32_t channels)
{
    f.audio_rate = rate;
    f.audio_channels = channels;
    f.out.b = &audio;
    return &f.out;
}
static void audio_close(rl_audio_out *out) { (void)out; }
static uint32_t audio_queued(rl_audio_out *out)
{
    (void)out;
    if (!simulated_ns)
        return f.queued;
    return pacing_test_queued(f.queued + f.audio_frames,
                              pacing_test_played(simulated_ns - 1u, f.hold_ns, f.audio_rate));
}
static void audio_pause(rl_audio_out *out, bool pause)
{
    (void)out;
    if (!pause)
        f.resume_fill = f.audio_frames;
}
static void audio_write(rl_audio_out *out, const int16_t *pcm, uint32_t n)
{
    (void)out;
    if (!f.audio_frames && n >= 2)
        memcpy(f.first, pcm, sizeof f.first);
    if (f.analog && f.presents == 1) {
        rl_ps1_run *run = rl_ps1_run_current();
        f.audio_saw_pad = run && run->m->sio.pad[0].analog && run->m->sio.pad[0].sticks[3] == 255;
    }
    for (uint32_t i = 0; i < n; i++)
        if (f.audio_frames + i >= 2 && (pcm[2 * i] || pcm[2 * i + 1]))
            f.noisy_tail = true;
    f.audio_frames += n;
}
static const rl_audio_backend audio = {
    .name = "ps1-test", .open = audio_open, .close = audio_close, .queued = audio_queued,
    .pause = audio_pause, .write = audio_write
};

static void pad_poll(rl_ps1_run *run, unsigned pad, uint8_t *out, unsigned n)
{
    rl_ps1 *m = run->m;
    rl_ps1_write(m, 0x1F80104Au, 2, 0x0003u | (pad ? 0x2000u : 0u));
    static const uint8_t send[9] = {1, 0x42};
    for (unsigned i = 0; i < n; i++) {
        uint32_t v = 0;
        rl_ps1_write(m, 0x1F801040u, 1, send[i]);
        rl_sched_stall(run->k, 1400);
        rl_ps1_read(m, 0x1F801040u, 1, &v);
        out[i] = (uint8_t)v;
    }
    rl_ps1_write(m, 0x1F80104Au, 2, 0);
}

static uint16_t pad_read(rl_ps1_run *run, unsigned pad)
{
    uint8_t v[5];
    pad_poll(run, pad, v, sizeof v);
    return v[1] == 0x41 && v[2] == 0x5A ? (uint16_t)(v[3] | v[4] << 8) : 0;
}

static uint32_t call_pad_bios(rl_ctx *c, uint8_t *mem, uint32_t fn)
{
    c->r[9] = fn;
    c->r[31] = c->pc;
    rl_dispatch_miss(c, mem);
    return c->r[2];
}

TEST(bu_init_sets_errno_to_badf)
{
    const rl_guest_desc guest = {.name = "ps1", .page_size = 0x1000, .address_bits = 32, .tick_hz = 33868800};
    CHECK_EQ(rl_core_init(&guest, rl_r3000a_cpu()), 0);
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_run run;
    const rl_ps1_exe exe = {0};
    CHECK_EQ(rl_ps1_run_init(&run, m, &exe), 0);
    uint8_t *mem = rl_ps1_ram(m);
    run.c->pc = 0xB0;
    CHECK_EQ(call_pad_bios(run.c, mem, 0x54), 0u);
    run.c->pc = 0xA0;
    CHECK_EQ(call_pad_bios(run.c, mem, 0x70), 0u);
    run.c->pc = 0xB0;
    CHECK_EQ(call_pad_bios(run.c, mem, 0x54), 9u);
    CHECK_EQ(call_pad_bios(run.c, mem, 0x54), 9u);
    rl_ps1_run_free(&run);
    rl_ps1_destroy(m);
}

TEST(card_bios_rejects_stale_backing_before_creating_a_file)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "ps1-bios-XXXXXX"));
    char path[4096];
    int n = snprintf(path, sizeof path, "%s/card.mcr", dir.path);
    CHECK(n > 0 && (size_t)n < sizeof path);
    const rl_guest_desc guest = {.name = "ps1", .page_size = 0x1000, .address_bits = 32, .tick_hz = 33868800};
    CHECK_EQ(rl_core_init(&guest, rl_r3000a_cpu()), 0);
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_cards *cards = rl_ps1_cards_open(m, path, NULL);
    CHECK(cards != NULL);
    FILE *fout = fopen(path, "wb");
    CHECK(fout != NULL);
    CHECK_EQ(fclose(fout), 0);
    rl_ps1_run run;
    const rl_ps1_exe exe = {0};
    CHECK_EQ(rl_ps1_run_init(&run, m, &exe), 0);
    uint8_t *mem = rl_ps1_ram(m);
    memcpy(mem + 0x3000, "bu00:test", sizeof "bu00:test");
    run.c->pc = 0xB0;
    run.c->r[4] = 0x80003000u;
    run.c->r[5] = 0x10200u;
    CHECK_EQ(call_pad_bios(run.c, mem, 0x32), UINT32_MAX);
    CHECK_EQ(call_pad_bios(run.c, mem, 0x54), 5u);
    CHECK_EQ(rl_ps1_card_writes(m, 0), 0u);
    rl_ps1_run_free(&run);
    rl_ps1_cards_close(cards);
    rl_ps1_destroy(m);
}

TEST(card_bios_get_error_checks_live_descriptors)
{
    const rl_guest_desc guest = {.name = "ps1", .page_size = 0x1000, .address_bits = 32, .tick_hz = 33868800};
    CHECK_EQ(rl_core_init(&guest, rl_r3000a_cpu()), 0);
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    uint8_t data[RL_PS1_CARD_SIZE];
    rl_ps1_card_format(data);
    rl_ps1_set_card(m, 0, data);
    rl_ps1_run run;
    const rl_ps1_exe exe = {0};
    CHECK_EQ(rl_ps1_run_init(&run, m, &exe), 0);
    uint8_t *mem = rl_ps1_ram(m);
    memcpy(mem + 0x3000, "bu00:test", sizeof "bu00:test");
    run.c->pc = 0xB0;
    run.c->r[4] = 0x80003000u;
    run.c->r[5] = 0x10200u;
    uint32_t fd = call_pad_bios(run.c, mem, 0x32);
    CHECK(fd >= 2u && fd < 16u);
    run.c->r[4] = fd;
    CHECK_EQ(call_pad_bios(run.c, mem, 0x55), 0u);
    CHECK_EQ(call_pad_bios(run.c, mem, 0x36), fd);
    CHECK_EQ(call_pad_bios(run.c, mem, 0x55), UINT32_MAX);
    run.c->r[4] = UINT32_MAX;
    CHECK_EQ(call_pad_bios(run.c, mem, 0x55), UINT32_MAX);
    rl_ps1_run_free(&run);
    rl_ps1_destroy(m);
}

TEST(ps1_run_free_detaches_devices_at_the_last_guest_cycle)
{
    const rl_guest_desc guest = {.name = "ps1", .page_size = 0x1000, .address_bits = 32, .tick_hz = 33868800};
    CHECK_EQ(rl_core_init(&guest, rl_r3000a_cpu()), 0);
    rl_ps1 *m = rl_ps1_create();
    CHECK(m != NULL);
    rl_ps1_run run;
    const rl_ps1_exe exe = {.pc = 0x80010000u};
    CHECK_EQ(rl_ps1_run_init(&run, m, &exe), 0);
    rl_sched_stall(run.k, 1234);
    uint64_t final_cycle = ps1_now(m);
    CHECK_EQ(final_cycle, 1234u);
    rl_ps1_run_free(&run);
    bool detached = !m->s && !m->k;
    uint64_t last = m->now;
    rl_ps1_run_free(&run);
    rl_ps1_destroy(m);
    CHECK(detached);
    CHECK_EQ(last, final_cycle);
    CHECK(rl_thread_current() == NULL);
}

static uint16_t bios_pad(const uint8_t *buf)
{
    return buf[0] == 0 && buf[1] == 0x41 ? (uint16_t)(buf[2] | buf[3] << 8) : 0;
}

/* Write sector 0x41 on both cards through SIO. This is before the test
 * window emits its normal close on the fourth present. */
static bool write_cards(rl_ps1_run *run)
{
    for (unsigned slot = 0; slot < 2; slot++) {
        uint8_t bytes[138] = {0x81, 'W', 0, 0, 0, 0x41};
        memset(bytes + 6, 0x55 + slot, 128);
        bytes[134] = 0x41; /* XOR of address and the 128 equal payload bytes */
        rl_ps1_write(run->m, 0x1F80104Au, 2, 3 | (slot << 13));
        uint32_t reply = 0;
        for (unsigned j = 0; j < sizeof bytes; j++) {
            rl_ps1_write(run->m, 0x1F801040u, 1, bytes[j]);
            rl_sched_stall(run->k, 1600);
            rl_ps1_read(run->m, 0x1F801040u, 1, &reply);
        }
        rl_ps1_write(run->m, 0x1F80104Au, 2, 0);
        if (reply != 0x47)
            return false;
    }
    return true;
}

static uint64_t program(rl_ctx *c, uint8_t *mem)
{
    rl_ps1_run *run = rl_ps1_run_current();
    rl_ps1 *m = run->m;
    if (f.bios) {
        memset(mem + 0x3000, 0xA5, 0x80);
        c->r[4] = 0x80003000u;
        c->r[5] = 0x22;
        c->r[6] = 0x80003040u;
        c->r[7] = 0x22;
        /* The BIOS vectors are reached at B0h, regardless of which game calls. */
        uint64_t pc = c->pc;
        c->pc = 0xB0;
        call_pad_bios(c, mem, 0x12);
        f.bios_zeroed = mem[0x3000] == 0 && mem[0x3021] == 0 && mem[0x3022] == 0xA5 &&
                       mem[0x3040] == 0 && mem[0x3061] == 0 && mem[0x3062] == 0xA5;
        if (call_pad_bios(c, mem, 0x13) == 0)
            return rl_pend_exit_process(c, 83);
        c->pc = pc;
        c->cp0_status |= RL_R3000A_SR_IEC | (1u << 10);
        rl_r3000a_cp0_sync(c);
    }
    if (f.pal)
        rl_ps1_gp1(m, 0x08000008u); /* GP1(08h): PAL */
    rl_ps1_gp1(m, 0x03000000u);
    rl_ps1_gp0(m, 0x020000FFu);
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, 0x01E00280u);
    ps1_spu_output(&m->spu, 1200, -2400);
    ps1_spu_output(&m->spu, -3600, 4800);
    rl_ps1_write(m, 0x1F801048u, 2, 0x000Du);
    rl_ps1_write(m, 0x1F80104Eu, 2, 0x0088u);
    if (f.simulated_frames)
        simulated_ns = 1;
    uint32_t limit = f.simulated_frames ? f.simulated_frames + 1u : f.analog ? 7u : 5u;
    for (unsigned i = 0; i < limit; i++) {
        // Do not overshoot the event by a whole frame, or skip device events.
        for (unsigned step = 0; step < 100000 && rl_ps1_vblanks(m) <= i; step++) {
            if (rl_sync(c, mem, c->pc) != RL_OK)
                return RL_PENDING;
            rl_sched_stall(run->k, c->time.budget > 0 ? (uint64_t)c->time.budget : 1);
        }
        if (i == 0 && f.saving && !write_cards(run))
            return rl_pend_exit_process(c, 98);
        if (f.analog && f.simulated_frames && i >= 1 && i <= 16)
            f.button_samples[i - 1] = m->sio.pad[0].buttons;
        if (f.analog && i >= 1 && i <= 4)
            pad_poll(run, 0, f.analog_poll[i - 1], sizeof f.analog_poll[0]);
        if (i == 1 || i == 2) {
            f.pad[i - 1][0] = f.bios ? bios_pad(mem + 0x3000) : pad_read(run, 0);
            f.pad[i - 1][1] = f.bios ? bios_pad(mem + 0x3040) : pad_read(run, 1);
        }
    }
    return rl_pend_exit_process(c, 82);
}

static int run_fixture_config(bool pause, bool bios, const char *save_dir, bool pal, uint32_t queued,
                              uint32_t simulated_frames, uint64_t hold_ns, bool analog)
{
    memset(&f, 0, sizeof f);
    f.pause_on_close = pause;
    f.analog = analog;
    f.bios = bios;
    f.saving = save_dir != NULL;
    f.pal = pal;
    f.queued = queued;
    f.simulated_frames = simulated_frames;
    f.hold_ns = hold_ns;
    static const rl_fn_entry fn = {0x80010000u, 4, 0, program};
    static const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = &fn, .name = "ps1-test"};
    const rl_unit *units[] = {&unit};
    uint8_t exe[0x804] = "PS-X EXE";
    exe[0x12] = exe[0x1A] = 1;
    exe[0x13] = exe[0x1B] = 0x80;
    exe[0x1C] = 4;
    const rl_ps1_program p = {.exe = exe, .exe_len = sizeof exe, .units = units, .unit_count = 1,
                              .title = "PS1 test", .id = save_dir ? "ps1-test" : NULL};
    char *argv[] = {"ps1-test", "--no-save", NULL};
    /* make test selects headless by default, but these cases exercise the
     * explicitly installed test window, including its close callback. */
    const char *video = getenv(RL_WINDOW_ENV);
    char *saved_video = video ? strdup(video) : NULL;
    if ((video && !saved_video) || setenv(RL_WINDOW_ENV, "sdl3", 1) != 0) {
        free(saved_video);
        return 1;
    }
    rl_settings_reset();
    rl_ports_reset();
    rl_window_set_backend(&window);
    rl_audio_set_backend(&audio);
    if (save_dir) {
        rl_settings_declare_runtime();
        rl_settings_set("save.dir", save_dir);
    }
    int status = rl_ps1_main(&p, save_dir ? 1 : 2, argv);
    if ((saved_video ? setenv(RL_WINDOW_ENV, saved_video, 1) : unsetenv(RL_WINDOW_ENV)) != 0)
        status = 1;
    free(saved_video);
    rl_window_set_backend(NULL);
    rl_audio_set_backend(NULL);
    rl_input_publish(&(rl_input_snapshot){0});
    rl_ports_reset();
    rl_settings_reset();
    return status;
}

static int run_fixture_with_options(bool pause, bool bios, const char *save_dir, bool pal, uint32_t queued,
                                    uint32_t simulated_frames, uint64_t hold_ns)
{
    return run_fixture_config(pause, bios, save_dir, pal, queued, simulated_frames, hold_ns, false);
}

static int run_fixture(bool pause, bool bios)
{
    return run_fixture_with_options(pause, bios, NULL, false, 0, 0, 0);
}

#ifdef RL_PS1_TEST_WRAP_SAVE
static unsigned interrupted_saves;
static bool swap_stage;
static char swapped_path[4096];
rl_file_save_result __real_rl_file_save_end_checked(rl_file_save *save, bool ok, const rl_file_save_guard *guard);
rl_file_save_result __wrap_rl_file_save_end_checked(rl_file_save *save, bool ok, const rl_file_save_guard *guard);
rl_file_save_result __wrap_rl_file_save_end_checked(rl_file_save *save, bool ok, const rl_file_save_guard *guard)
{
    if (swap_stage) {
        swap_stage = false;
        if (strlen(save->tmp) >= sizeof swapped_path || unlink(save->tmp))
            abort();
        strcpy(swapped_path, save->tmp);
        FILE *other = fopen(swapped_path, "wbx");
        if (!other || fputc(0x55, other) == EOF || fclose(other))
            abort();
    }
    if (f.saving && interrupted_saves++ == 0) {
        fprintf(stderr, "quit request before atomic replace: %s\n", save->path);
        rl_quit_request(143);
    }
    return __real_rl_file_save_end_checked(save, ok, guard);
}

TEST(ps1_card_save_leaves_another_writers_stage_alone)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "ps1-stage-XXXXXX"));
    char path[4096];
    int n = snprintf(path, sizeof path, "%s/card.mcr", dir.path);
    CHECK(n > 0 && (size_t)n < sizeof path);
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_cards *cards = rl_ps1_cards_open(m, path, NULL);
    CHECK(cards);
    uint8_t sector[128] = {0xAA};
    CHECK(rl_ps1_card_write_sector(m, 0, 60, sector));
    swap_stage = true;
    CHECK(!rl_ps1_cards_flush(cards));
    CHECK(!swap_stage);
    CHECK(access(path, F_OK) != 0);
    FILE *other = fopen(swapped_path, "rb");
    CHECK(other);
    CHECK_EQ(fgetc(other), 0x55);
    CHECK_EQ(fclose(other), 0);
    CHECK(rl_ps1_cards_flush(cards));
    rl_ps1_cards_close(cards);
    rl_ps1_destroy(m);
}

TEST(ps1_main_quit_during_close_commits_both_cards)
{
    T_SCOPED_DIR(dir);
    char game[4096], path[4096];
    CHECK(t_scoped_dir_make(&dir, "ps1-close-XXXXXX"));
    interrupted_saves = 0;
    CHECK_EQ(run_fixture_with_options(false, false, dir.path, false, 0, 0, 0), 0);
    CHECK_EQ(f.closes, 1u);
    CHECK_EQ(interrupted_saves, 2u);
    int len = snprintf(game, sizeof game, "%s/ps1-test", dir.path);
    CHECK(len > 0 && (size_t)len < sizeof game);
    for (unsigned slot = 0; slot < 2; slot++) {
        len = snprintf(path, sizeof path, "%s/card%u.mcr", game, slot + 1);
        CHECK(len > 0 && (size_t)len < sizeof path);
        FILE *file = fopen(path, "rb");
        CHECK(file != NULL);
        CHECK_EQ(fseek(file, 0, SEEK_END), 0);
        CHECK_EQ(ftell(file), 128 * 1024);
        CHECK_EQ(fseek(file, 0x41 * 128, SEEK_SET), 0);
        for (unsigned i = 0; i < 128; i++)
            CHECK_EQ(fgetc(file), 0x55 + slot);
        CHECK_EQ(fclose(file), 0);
        CHECK_EQ(unlink(path), 0);
    }
    /* Removing the directory proves that no abandoned atomic-save temp remains. */
    CHECK_EQ(rmdir(game), 0);

}
#endif

TEST(ps1_main_closes_while_the_pause_menu_is_up)
{
    int status = run_fixture(true, false);
    rl_menu_dismiss();
    CHECK_EQ(status, 0);
    CHECK_EQ(f.closes, 1u);
}

TEST(ps1_main_presents_on_vblank_feeds_audio_maps_both_pads_and_closes)
{
    CHECK_EQ(run_fixture(false, false), 0);
    CHECK_EQ(f.presents, 4u);
    CHECK_EQ(f.closes, 1u);
    CHECK(f.red);
    CHECK(f.time[2] - f.time[0] >= 28000000u);
    CHECK_EQ(f.audio_rate, 44100u);
    CHECK_EQ(f.audio_channels, 2u);
    CHECK(f.audio_frames > 2000u);
    CHECK_EQ(f.first[0], 1200);
    CHECK_EQ(f.first[1], -2400);
    CHECK_EQ(f.first[2], -3600);
    CHECK_EQ(f.first[3], 4800);
    CHECK_EQ(f.pad[0][0], 0xBFFFu);
    CHECK_EQ(f.pad[0][1], 0xDFFFu);
    CHECK_EQ(f.pad[1][0], 0xFFFFu);
    CHECK_EQ(f.pad[1][1], 0xFFFFu);
}

/**
 * coverage: ps1/modes sio.pad.host
 */
TEST(ps1_main_samples_dualshock_before_audio_and_toggles_only_on_press)
{
    CHECK_EQ(run_fixture_config(false, false, NULL, false, 0, 0, 0, true), 0);
    CHECK_EQ(f.analog_poll[0][1], 0x73u);
    CHECK_EQ(f.analog_poll[0][3], 0xf9u);
    CHECK_EQ(f.analog_poll[0][5], 0x00u);
    CHECK_EQ(f.analog_poll[0][6], 0x00u);
    CHECK_EQ(f.analog_poll[0][7], 0x80u);
    CHECK_EQ(f.analog_poll[0][8], 0xffu);
    CHECK_EQ(f.analog_poll[1][1], 0x73u);
    CHECK_EQ(f.analog_poll[2][1], 0x73u);
    CHECK_EQ(f.analog_poll[2][3], 0xffu);
    CHECK_EQ(f.analog_poll[2][5], 0x80u);
    CHECK_EQ(f.analog_poll[3][1], 0x41u);
    CHECK(f.audio_saw_pad);
}

TEST(ps1_main_paces_pal_at_50_hz)
{
#ifdef RL_PS1_TEST_WRAP_CLOCK
    CHECK_EQ(run_fixture_with_options(false, false, NULL, true, 0, 4, 0), 0);
    const uint64_t period = 6810ull * 314u * PACING_TEST_SECOND;
    for (unsigned i = 0; i < 3; i++)
        CHECK_EQ(f.time[i] - 1, (i + 1) * period / (2u * 53203425u));
    CHECK_EQ(f.elapsed_ns, 4 * period / (2u * 53203425u));
#else
    CHECK_EQ(run_fixture_with_options(false, false, NULL, true, 0, 0, 0), 0);
    CHECK(f.time[2] - f.time[0] >= 36000000u);
#endif
    CHECK_EQ(f.presents, 4u);
}

TEST(ps1_progressive_ntsc_pal_switches_preserve_fractional_phase)
{
    /* Two NTSC frames then one PAL; compute the phase on the product grid
     * without sharing the pacing clock's denominator or accumulation logic. */
    const uint64_t ntsc_ns = 6825ull * 263u * PACING_TEST_SECOND;
    const uint64_t pal_ns = 6810ull * 314u * PACING_TEST_SECOND;
    const uint32_t ntsc_hz = 2u * 53693175u, pal_hz = 2u * 53203425u;
    const uint64_t common = (uint64_t)ntsc_hz * pal_hz;
    static rl_ps1 m;
    rl_pacing_frame_clock clock = {0};
    uint64_t now = 1;
    uint32_t ntsc = 0, pal = 0;
    for (unsigned i = 0; i < PACING_TEST_FRAMES; i++) {
        bool use_pal = i % 3 == 2;
        rl_ps1_gp1(&m, use_pal ? 0x08000008u : 0x08000000u);
        if (use_pal)
            pal++;
        else
            ntsc++;
        uint64_t numerator;
        uint32_t denominator;
        rl_ps1_video_frame_period_ns(&m, &numerator, &denominator);
        now += rl_pacing_frame_wait_ratio_ns(&clock, now, numerator, denominator);
        rl_u128 sum = (rl_u128)ntsc * ntsc_ns * pal_hz + (rl_u128)pal * pal_ns * ntsc_hz;
        CHECK_EQ(now - 1, sum / common);
        /* The device returns an unreduced ratio with twice the Hz above. */
        CHECK((rl_u128)clock.remainder * (2u * common / clock.denominator) == 2u * (sum % common));
    }
}

#ifdef RL_PS1_TEST_WRAP_CLOCK
TEST(ps1_main_maps_each_pad_button_and_separates_trigger_depths)
{
    CHECK_EQ(run_fixture_config(false, false, NULL, false, 0, 18, 0, true), 0);
    for (unsigned i = 0; i < 16; i++)
        CHECK_EQ(f.button_samples[i], 1u << i);
}

TEST(ps1_main_streams_silence_after_the_two_seed_frames_at_the_guest_rate)
{
    CHECK_EQ(run_fixture_with_options(false, false, NULL, false, 0, 60, 0), 0);
    CHECK(!f.noisy_tail);
    uint64_t frames = 60ull * 6825 * 263 * 44100 / (2u * 53693175u);
    CHECK(f.audio_frames >= frames - 1 && f.audio_frames <= frames + 3);
}

TEST(ps1_main_progressive_ntsc_does_not_outpace_the_audio_device)
{
    enum { frames = PACING_TEST_FRAMES };
    /* Prime the test sink with two frames of output. It never blocks; it only
     * consumes at 44.1 kHz against elapsed host time. */
    CHECK_EQ(run_fixture_with_options(false, false, NULL, false, 1474, frames, 0), 0);
    CHECK_EQ(f.presents, frames);
    CHECK_EQ(f.dropped, 0u);
    uint64_t expected_ns = frames * 6825ull * 263u * 1000000000u / (2u * 53693175u);
    CHECK_EQ(f.elapsed_ns, expected_ns);
}

TEST(ps1_main_primes_a_slow_starting_audio_device_without_drops)
{
    /* A clocked device may defer taking the first samples while it wakes. */
    CHECK_EQ(run_fixture_with_options(false, false, NULL, false, 0, 120, 300000000u), 0);
    CHECK_EQ(f.presents, 120u);
    CHECK_EQ(f.dropped, 0u);
    CHECK(f.resume_fill >= 737u);
}
#endif

TEST(ps1_main_bounds_audio_at_the_shared_backlog_threshold)
{
    CHECK_EQ(run_fixture_with_options(false, false, NULL, false, 2205, 0, 0), 0);
    CHECK(f.audio_frames > 2000u);
    CHECK_EQ(run_fixture_with_options(false, false, NULL, false, 2206, 0, 0), 0);
    CHECK_EQ(f.audio_frames, 0u);
    CHECK_EQ(f.presents, 4u);
}

TEST(ps1_main_five_runs_release_their_guest_threads)
{
    bool all_unbound = true;
    for (unsigned i = 0; i < 5; i++) {
        CHECK_EQ(run_fixture(i == 1, i == 2), 0);
        CHECK_EQ(f.closes, 1u);
        all_unbound &= rl_thread_current() == NULL;
    }
    CHECK(all_unbound);
}

TEST(ps1_main_delivers_bios_digital_pad_buffers_on_vblank)
{
    CHECK_EQ(run_fixture(false, true), 0);
    CHECK_EQ(f.pad[0][0], 0xBFFFu);
    CHECK_EQ(f.pad[0][1], 0xDFFFu);
    CHECK_EQ(f.pad[1][0], 0xFFFFu);
    CHECK_EQ(f.pad[1][1], 0xFFFFu);
    CHECK(f.bios_zeroed);
}
