/* Build one production runner per process. Linker GC drops the entry point;
 * fake only the clock, sleep, and devices that its real frame callback touches.
 */
#include <assert.h>
#include <inttypes.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int fake_clock_gettime(clockid_t clock, struct timespec *ts);
int fake_nanosleep(const struct timespec *ts, struct timespec *remaining);

#define clock_gettime fake_clock_gettime
#define nanosleep fake_nanosleep
#include PACING_SOURCE
#undef nanosleep
#undef clock_gettime

static uint64_t fake_now;
#ifdef PROBE_WIIU
static bool measure_waits;
static unsigned sleep_calls;
static uint64_t slept_ns;
#endif

static void event(const char *tag, uint64_t value) { printf(" %s=%" PRIu64, tag, value); }

#if !defined(PROBE_NDS) && !defined(PROBE_SMS)
int fake_clock_gettime(clockid_t clock, struct timespec *ts);
int fake_clock_gettime(clockid_t clock, struct timespec *ts)
{
    assert(clock == CLOCK_MONOTONIC);
#ifdef PROBE_WIIU
    if (!measure_waits)
#endif
        event("clock", fake_now);
    ts->tv_sec = (time_t)(fake_now / 1000000000ull);
    ts->tv_nsec = (long)(fake_now % 1000000000ull);
    return 0;
}
#endif

#if defined(PROBE_GB) || defined(PROBE_WIIU)
int fake_nanosleep(const struct timespec *ts, struct timespec *remaining);
int fake_nanosleep(const struct timespec *ts, struct timespec *remaining)
{
    assert(!remaining);
    uint64_t ns = (uint64_t)ts->tv_sec * 1000000000ull + (uint64_t)ts->tv_nsec;
#ifdef PROBE_WIIU
    if (measure_waits) {
        sleep_calls++;
        slept_ns += ns;
        fake_now += ns;
        return 0;
    }
#endif
    event("nanosleep", ns);
    return 0;
}
#endif

#if !defined(PROBE_WIIU)
#if defined(PROBE_NDS) || defined(PROBE_SMS)
uint64_t rl_clock_ns(void)
{
    event("clock", fake_now);
    return fake_now;
}
#endif

#if !defined(PROBE_GB)
void rl_sleep_ns(uint64_t ns) { event("sleep", ns); }
#endif

#if defined(PROBE_NDS)
#define fixture H
#else
static host fixture;
#endif

static _Alignas(max_align_t) char fake_window;
static rl_audio_out fake_out;
static unsigned samples, queue_len, queue_pos, quit_on_read;
static const uint32_t *queue_values;

uint32_t rl_audio_queued(rl_audio_out *out)
{
    assert(out == &fake_out && queue_pos < queue_len);
    uint32_t n = queue_values[queue_pos++];
    event("queue", n);
    if (queue_pos == quit_on_read) {
        __atomic_store_n(&fixture.quit, true, __ATOMIC_RELEASE);
        /* A queued sample has already been taken; the next poll sees quit. */
        event("quit", 1);
    }
#ifdef PROBE_GB
    /* The native wait adapter must service saves even during a backlog. */
    if (queue_pos == 1)
        __atomic_store_n(&fixture.save_soon, true, __ATOMIC_RELEASE);
#endif
    return n;
}

void rl_audio_write(rl_audio_out *out, const int16_t *pcm, uint32_t frames)
{
    assert(out == &fake_out && frames == 1);
    event("pcm-left", (uint16_t)pcm[0]);
    event("pcm-right", (uint16_t)pcm[1]);
}

#if !defined(PROBE_GB)
static unsigned take_pcm(int16_t *pcm, size_t max)
{
    assert(max);
    if (!samples)
        return 0;
    samples--;
    pcm[0] = 123;
    pcm[1] = -456;
    return 1;
}
#endif

void rl_log(int level, const char *tag, const char *fmt, ...) {}
void rl_ports_script_frame(uint64_t frames) {}

#if defined(PROBE_GB) || defined(PROBE_SMS)
bool rl_window_present_rgb(rl_window *window, const uint8_t *rgb, uint32_t w, uint32_t h)
{
    event("show-w", w);
    event("show-h", h);
    return true;
}
#endif

#if defined(PROBE_GB)
static const uint64_t frame_ns = 16742706;
static const uint32_t queue_limit = 2205;
static void frame(void) { on_frame(&fixture); }
size_t rlgbd_save_size(rlgbd *gb)
{
    event("save", 1);
    return 0;
}
size_t rlgbd_save_bytes(rlgbd *gb, uint8_t *out, size_t cap) { abort(); }
const uint8_t *rlgbd_frame_rgb(rlgbd *gb) { return NULL; }
void rlgbd_set_buttons(rlgbd *gb, uint8_t mask) {}
int rlgbd_write_png(rlgbd *gb, const char *path) { abort(); }
float rl_ports_read(rl_control_ref ref) { return 0; }
size_t rlgbd_audio_take(rlgbd *gb, float *pcm, size_t max)
{
    assert(max);
    if (!samples)
        return 0;
    samples--;
    pcm[0] = 0.5f;
    pcm[1] = -0.25f;
    return 1;
}
#elif defined(PROBE_GBA)
static const uint64_t frame_ns = 16742706;
static const uint32_t queue_limit = 1638;
static void frame(void) { on_frame(&fixture, NULL, 0); }
void rl_gba_audio_sync(rl_gba *g, uint64_t until) {}
uint32_t rl_gba_audio_take(rl_gba *g, int16_t *pcm, uint32_t max) { return take_pcm(pcm, max); }
int rl_gba_save_poll(rl_gba *g, const char *path, uint64_t quiet) { abort(); }
void rl_gba_frame_rgb(const uint16_t *pixels, uint8_t *rgb) { abort(); }
bool rl_gba_present(rl_window *window, const uint16_t *pixels)
{
    event("show", 1);
    return true;
}
#elif defined(PROBE_N64)
static const uint64_t frame_ns = 16000000;
static uint64_t cycles;
static void frame(void) { on_frame(&fixture, NULL); }
uint64_t rl_sched_cycles(const rl_sched_cpu *cpu)
{
    event("cycles", cycles);
    return cycles;
}
size_t rl_n64_audio_take(rl_n64 *m, int16_t *pcm, size_t max) { return take_pcm(pcm, max); }
int rl_n64_save_poll(rl_n64 *m, const char *path, uint64_t quiet) { abort(); }
bool rl_n64_scanout(rl_n64 *m, uint8_t *rgb, size_t cap, uint32_t *w, uint32_t *h)
{
    *w = 320;
    *h = 240;
    return true;
}
void rl_n64_scanout_shown(const rl_n64 *m, uint32_t w, uint32_t h, uint32_t *sw, uint32_t *sh)
{
    *sw = w * 2;
    *sh = h * 2;
}
bool rl_window_present_rgb_shown(rl_window *window, const uint8_t *rgb, uint32_t w, uint32_t h, uint32_t sw,
                                 uint32_t sh)
{
    event("show-w", w);
    event("show-h", h);
    event("view-w", sw);
    event("view-h", sh);
    return true;
}
#elif defined(PROBE_NDS)
/* DS LCD: 355 dots per line, 263 lines, six ARM7 cycles per dot. */
static const uint64_t frame_ns = 355ull * 263 * 6 * 1000000000 / 33513982;
static const uint32_t queue_limit = 1636;
static const uint32_t pixels[256 * 384];
static jmp_buf stopped;
static uint64_t presented;
void rl_frame_presented(void) { presented++; }
uint64_t rl_frame_count(void) { return presented; }
static void frame(void)
{
    if (!setjmp(stopped))
        on_frame(NULL, pixels, 0);
}
void rl_process_exit(uint32_t code)
{
    event("exit", code);
    longjmp(stopped, 1);
}
uint32_t rl_nds_audio_take(rl_nds *m, int16_t *pcm, uint32_t max) { return take_pcm(pcm, max); }
rl_screens_config rl_nds_screens_config(bool swap) { return (rl_screens_config){0}; }
void rl_nds_screens_frames(const uint32_t *px, uint8_t *rgb, rl_screens_frame f[RL_SCREENS]) {}
void rl_nds_lcd_response(rl_nds_lcd *lcd, uint8_t *rgb) { abort(); }
bool rl_setting_bool(const char *key) { return false; }
void rl_input_sample(rl_input_snapshot *snapshot) { *snapshot = (rl_input_snapshot){0}; }
rl_screens_pen rl_screens_touch(rl_window *window, const rl_input_snapshot *snapshot)
{
    return (rl_screens_pen){.down = true, .x = 12, .y = 34};
}
void rl_nds_arrange(const rl_nds_controls *controls, const rl_input_snapshot *snapshot, rl_nds_arrangement *arrange) {}
void rl_nds_input_from(const rl_nds_controls *controls, const rl_input_snapshot *snapshot, rl_nds_point point,
                       uint8_t x, uint8_t y, rl_nds_input *out)
{
    if (point == RL_NDS_POINT_BOTTOM) {
        event("pen-x", x);
        event("pen-y", y);
    }
    *out = (rl_nds_input){0};
}
void rl_nds_set_input(rl_nds *m, const rl_nds_input *input) {}
void rl_nds_frame_rgb(const uint32_t *px, uint8_t *rgb) { abort(); }
uint64_t rl_nds_frame_hash(const uint32_t *px) { abort(); }
uint32_t rl_nds_read(rl_nds *m, unsigned cpu, uint32_t addr, unsigned size) { abort(); }
void rl_screens_present(rl_window *window, const rl_screens_config *cfg, const rl_screens_frame f[RL_SCREENS])
{
    event("show", 1);
}
#elif defined(PROBE_SMS)
static const uint64_t frame_ns = 16688154;
static const uint32_t queue_limit = 2205;
static sms machine;
static void frame(void) { on_frame(&fixture, &machine, 0); }
void sms_screen(const sms *m, uint32_t *w, uint32_t *h)
{
    *w = 1;
    *h = 1;
}
void sms_picture(const sms *m, uint16_t *pixels) { pixels[0] = 0; }
void sms_rgb(const sms *m, uint16_t c, uint8_t rgb[3]) { rgb[0] = rgb[1] = rgb[2] = 0; }
void sms_audio_init(sms_audio *a, const sms *m, uint32_t rate) {}
size_t sms_audio_take(sms_audio *a, sms *m, uint64_t now, int16_t *out, size_t max) { return take_pcm(out, max); }
#endif

#if defined(PROBE_GBA) || defined(PROBE_N64)
void rl_sched_break(rl_sched_cpu *cpu) { event("break", 1); }
#endif

static void run_frame(const char *name, uint64_t now, uint64_t span)
{
    printf("%s:", name);
    fake_now = now;
#ifdef PROBE_N64
    assert(span % 16 == 0);
    cycles += span / 16 * 3 / 2; /* 93.75 MHz; spans in this probe are multiples of 32 ns. */
#else
    (void)span;
#endif
    frame();
    event("deadline", fixture.frame_clock.deadline_ns);
    putchar('\n');
}

static void deadlines(void)
{
    uint64_t t = 1000000000, s = frame_ns;
    run_frame("first", t, s);
    run_frame("right-on-deadline", t + 2 * s, s);
    run_frame("at-reset-boundary", t + 6 * s, s);
    run_frame("past-reset-boundary-by-one", t + 7 * s + 1, s);
    run_frame("clock-jumps-back", t, s);
    run_frame("clock-jumps-forward", t + 100 * s, s);
#ifdef PROBE_NDS
    /* The first fractional nanosecond carries on frame nine, even after re-anchoring. */
    run_frame("frame-7", t + 101 * s, s);
    run_frame("frame-8", t + 102 * s, s);
    run_frame("frame-9", t + 103 * s, s);
#endif
#ifdef PROBE_N64
    t += 100 * s;
    run_frame("short-vi", t + s, s / 2);
    run_frame("long-vi", t + s + s / 2, s * 2);
    run_frame("late-with-short-vi", t + 6 * s, s / 4);
    run_frame("zero-vi", t + 6 * s, 0);
#endif
#ifdef PROBE_SMS
    machine.region = SMS_REGION_PAL;
    fixture.next_ns = 0;
    run_frame("pal-first", t, s);
    run_frame("pal-next", t + s, s);
#endif
}

#if !defined(PROBE_N64)
static void queue_case(const char *name, const uint32_t *values, unsigned len, unsigned quit_after)
{
    queue_values = values;
    queue_len = len;
    queue_pos = 0;
    quit_on_read = quit_after;
    fixture.quit = !len;
    samples = 1;
    run_frame(name, fake_now, frame_ns);
}

static void backlog(void)
{
    fixture.out = &fake_out;
    const uint32_t equal[] = {queue_limit, queue_limit - 1};
    const uint32_t falling[] = {queue_limit + 1, queue_limit + 2, queue_limit - 1};
    const uint32_t stopped[] = {queue_limit + 1};
#ifdef PROBE_GB
    fixture.save = "not-created";
    fixture.frames = 1; /* Not the periodic-save frame. */
    fixture.audio = true;
#elif defined(PROBE_SMS)
    fixture.audio = true;
#endif
    queue_case("equal-limit", equal, 2, 0);
    queue_case("above-then-below", falling, 3, 0);
    queue_case("quit-during-backlog", stopped, 1, 1);
    queue_case("quit-before-queue-read", NULL, 0, 0);
}
#endif

int main(void)
{
    run_frame("headless", 900000000, frame_ns);
    fixture.win = (rl_window *)&fake_window;
    deadlines();
#ifdef PROBE_N64
    fixture.out = &fake_out;
    samples = 1;
    run_frame("sound-does-not-gate-vi", fake_now, frame_ns);
#else
    backlog();
#endif
    return 0;
}
#else
static uint8_t memory[64];
static const uint64_t epoch_ns = 1000000000, tick_ns = 16666666;

/* A scan-buffer swap with no draw or dump must not in fact call these. */
_Noreturn void rl_finish_exit(uint32_t code) { abort(); }
int rl_guest_fatal(rl_ctx *c, const char *tag, const char *fmt, ...) { abort(); }
int rl_wiiu_gpu_draw(const rl_wiiu_draw *d, uint8_t *mem, char *why, size_t n) { abort(); }
bool rl_png_write_rgb(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride, bool alpha)
{
    abort();
}

static void interval(rl_ctx *ctx, unsigned n)
{
    ctx->r[3] = n;
    assert(gx2_set_swap_interval(ctx, memory) == ctx->lr);
}

void rl_wiiu_gpu_require(void) {}

static void reset_swaps(rl_ctx *ctx)
{
    g_last_flip_ns = 0;
    g_swaps = g_flips = 0;
    fake_now = epoch_ns;
    ctx->r[3] = 0; /* GX2Init attributes. */
    assert(gx2_init(ctx, memory) == ctx->lr);
}

static bool check_wait(rl_ctx *ctx, bool swap, uint64_t expected_ns)
{
    sleep_calls = 0;
    slept_ns = 0;
    unsigned flips = g_flips;
    uint64_t start = fake_now;
    assert((swap ? gx2_swap(ctx, memory) : gx2_wait_vsync(ctx, memory)) == ctx->lr);
    return sleep_calls == (expected_ns != 0) && slept_ns == expected_ns &&
           g_flips == flips + swap && (!swap || g_last_flip_ns == start + expected_ns);
}

static uint64_t status_time(unsigned addr)
{
    return (uint64_t)rl_wiiu_ld32(memory, addr) << 32 | rl_wiiu_ld32(memory, addr + 4);
}

static bool check_status(rl_ctx *ctx, unsigned frames, uint64_t flip_tick, uint64_t vsync_tick)
{
    /* Non-null output addresses and absolute guest timebase ticks. */
    ctx->r[3] = 4;
    ctx->r[4] = 8;
    ctx->r[5] = 16;
    ctx->r[6] = 24;
    memset(memory, 0xff, sizeof memory);
    assert(gx2_swap_status(ctx, memory) == ctx->lr);
    const uint64_t timebase_hz = 62156250;
    uint64_t flip = (epoch_ns + flip_tick * tick_ns) * timebase_hz / 1000000000;
    uint64_t vsync = (epoch_ns + vsync_tick * tick_ns) * timebase_hz / 1000000000;
    return rl_wiiu_ld32(memory, 4) == frames && rl_wiiu_ld32(memory, 8) == frames &&
           status_time(16) == flip && status_time(24) == vsync;
}

static void swap_then_wait(rl_ctx *ctx, const unsigned *intervals, unsigned count)
{
    reset_swaps(ctx);
    unsigned sleeps_ok = 0, ticks_ok = 0, status_ok = 0;
    uint64_t ticks = 0;
    interval(ctx, intervals[0]);
    for (unsigned i = 0; i < count; i++) {
        unsigned n = intervals[i];
        if (i && n != intervals[i - 1])
            interval(ctx, n);
        uint64_t start = fake_now;
        sleep_calls = 0;
        slept_ns = 0;
        assert(gx2_swap(ctx, memory) == ctx->lr);
        assert(gx2_wait_vsync(ctx, memory) == ctx->lr);
        ticks += n;
        sleeps_ok += sleep_calls == (n != 0);
        ticks_ok += fake_now - start == n * tick_ns && slept_ns == n * tick_ns;
        status_ok += check_status(ctx, i + 1, ticks, ticks);
    }
    printf("swap then wait %u->%u: sleeps %u/%u, ticks %u/%u, status %u/%u\n", intervals[0], intervals[count - 1],
           sleeps_ok, count, ticks_ok, count, status_ok, count);
}

static void vsync_sequences(rl_ctx *ctx)
{
    measure_waits = true;
    for (unsigned swap = 0; swap <= 1; swap++) {
        for (unsigned n = 0; n <= 2; n++) {
            reset_swaps(ctx);
            interval(ctx, n);
            unsigned correct = 0, attempts = 0;
            for (unsigned tick = 0; tick < 120; tick += n ? n : 1) {
                correct += check_wait(ctx, swap, n * tick_ns);
                attempts++;
            }
            printf("%s interval %u: %u/%u waits match\n", swap ? "swap" : "vsync", n, correct, attempts);
        }
    }
    reset_swaps(ctx);
    const unsigned intervals[] = {1, 2, 0, 1};
    unsigned correct = 0;
    for (unsigned i = 0; i < sizeof intervals / sizeof intervals[0]; i++) {
        interval(ctx, intervals[i]);
        correct += check_wait(ctx, true, intervals[i] * tick_ns);
    }
    printf("switch interval on next swap: %u/4 waits match\n", correct);

    reset_swaps(ctx);
    interval(ctx, 2);
    correct = check_wait(ctx, true, 2 * tick_ns);
    correct += check_wait(ctx, false, 0); /* The swap already waited for this pair. */
    correct += check_wait(ctx, false, 2 * tick_ns); /* The credit is spent. */
    correct += check_wait(ctx, true, 0); /* Explicit wait already reached the swap deadline. */
    printf("swap with explicit vsync: %u/4 waits match\n", correct);

    swap_then_wait(ctx, (const unsigned[]){0, 0, 0}, 3);
    swap_then_wait(ctx, (const unsigned[]){1, 1, 1}, 3);
    swap_then_wait(ctx, (const unsigned[]){2, 2, 2}, 3);
    swap_then_wait(ctx, (const unsigned[]){1, 2, 2, 0, 1}, 5);

    reset_swaps(ctx);
    interval(ctx, 2);
    correct = check_wait(ctx, true, 2 * tick_ns);
    const uint64_t stalled_tick = 10001; /* Odd 60 Hz tick; the status time uses both guest words. */
    fake_now = epoch_ns + stalled_tick * tick_ns + 7;
    unsigned status_ok = check_status(ctx, 1, 2, stalled_tick);
    correct += check_wait(ctx, false, tick_ns - 7); /* A long stall cannot carry wait credit forward. */
    status_ok += check_status(ctx, 1, 2, stalled_tick + 1);
    printf("long stall: waits %u/2, status %u/2\n", correct, status_ok);
}

static void vsync_case(const char *name, uint64_t now)
{
    printf("%s:", name);
    fake_now = now;
    rl_ctx ctx = {.lr = 9};
    assert(gx2_wait_vsync(&ctx, memory) == 9);
    ctx.r[6] = 8; /* status's fourth output: last vsync as big-endian guest ticks. */
    assert(gx2_swap_status(&ctx, memory) == 9);
    event("last-vsync-ticks", (uint64_t)rl_wiiu_ld32(memory, 8) << 32 | rl_wiiu_ld32(memory, 12));
    putchar('\n');
}

int main(void)
{
    const uint64_t period = 16666666;
    rl_ctx ctx = {.lr = 9};
    g_t0 = 1000000000;
    g_mem = memory;
    assert(unsetenv("RELIFT_WIIU_VSYNC") == 0);
    vsync_case("epoch", g_t0);
    vsync_case("just-before", g_t0 + period - 1);
    vsync_case("exact-boundary", g_t0 + period);
    vsync_case("clock-jumps-forward", g_t0 + 1000 * period + 1);
    vsync_case("clock-jumps-before-epoch", g_t0 - 1);
    ctx.r[3] = 2;
    assert(gx2_set_swap_interval(&ctx, memory) == 9);
    vsync_case("interval-two", g_t0 + period);
    ctx.r[3] = 0;
    assert(gx2_set_swap_interval(&ctx, memory) == 9);
    vsync_case("interval-zero", g_t0 + period);
    assert(setenv("RELIFT_WIIU_VSYNC", "free", 1) == 0);
    vsync_case("free", g_t0 + period);
    assert(unsetenv("RELIFT_WIIU_VSYNC") == 0);
    assert(unsetenv("RELIFT_WIIU_DUMP") == 0);
    assert(unsetenv("RELIFT_WIIU_GX2_LOG") == 0);
    assert(unsetenv("RELIFT_WIIU_GX2_REGS") == 0);
    vsync_sequences(&ctx);
    return 0;
}
#endif
