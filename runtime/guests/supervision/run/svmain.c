/**
 * @file svmain.c
 * @brief The program of a lifted Watara Supervision cartridge: the machine
 * (machine.h) bound to the device scheduler and the 6502 layer by cpu.h at
 * the 4 MHz CPU clock, with its frame NMI, timer and audio DMA IRQ and the
 * bank-aware dispatch over the banked units. Each pair of fields
 * presents one LCD frame, feeds the sound to the audio output and polls
 * the joypad. Boots through the RESET entry block. A transfer to an address
 * with no lifted code in the source the address shows stops with the core's
 * missed-code report and ends the run; nothing is interpreted.
 */
#include "svmain.h"

#include <relift/audio.h>
#include <relift/finish.h>
#include <relift/frame.h>
#include <relift/frame_stats.h>
#include <relift/pacing.h>
#include <relift/post.h>
#include <relift/touchpad.h>
#include <relift/settings.h>
#if defined(__wasi__)
#include "channel.h"
#include "menu_host.h"
#else
#include <relift/window.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "cpu.h"

#define AUDIO_RATE 44100u
/** @brief One 60 ms stall and a 1024-frame device request at 44.1 kHz. */
#define AUDIO_PRIME_CLOCKS (84u * (SV_CLOCK_HZ / 1000u))
#define AUDIO_CHUNK 1024u
#define SCALE 3u
#define PIXELS (SV_LCD_W * SV_LCD_H)
#define POLL_CLOCKS 4096u

typedef struct host {
    const rl_sv_program *p;
    sv_machine m;
    sv_panel panel;
    sv_cpu cpu;
    uint8_t *mem;
    sv_code *code;
    size_t code_count;
    rl_device dev;
    rl_event ev;
#if defined(__wasi__)
    uint64_t last_picture;
#else
    rl_audio_out *audio;
    rl_window *win;
    rl_frame_stats stats;
    rl_pacing_frame_clock clock;
    uint64_t paced_at, fields, last_present;
    bool playing;
#endif
    uint64_t frames, seen, stop_frames, hash;
    bool headless, want_audio, stop, quit;
    uint32_t picture[PIXELS];
    uint8_t rgb[PIXELS * 3];
} host;

static host H;

#if defined(__wasi__)
int relift_info_main(void) { return 2; }

__attribute__((export_name("relift_width"))) uint32_t relift_width(void) { return SV_LCD_W; }
__attribute__((export_name("relift_height"))) uint32_t relift_height(void) { return SV_LCD_H; }
__attribute__((export_name("relift_frame_ms"))) double relift_frame_ms(void)
{
    return 2000.0 * (SV_LCD_W / 4u + 1u) * SV_SLOT_CLOCKS * SV_LCD_H / SV_CLOCK_HZ;
}

static bool next_pad(host *h)
{
    uint32_t keys;
    do {
        if (!rl_channel_keys(&keys))
            return false;
    } while (rl_wasm_menu_frame());
    static const uint8_t buttons[] = {SV_PAD_A, SV_PAD_B, SV_PAD_SELECT, SV_PAD_START,
                                      SV_PAD_RIGHT, SV_PAD_LEFT, SV_PAD_UP, SV_PAD_DOWN};
    sv_poll_ports(&h->m);
    uint8_t held = (uint8_t)~h->m.pad;
    for (unsigned i = 0; i < sizeof buttons; i++)
        if (keys & (1u << i))
            held |= buttons[i];
    sv_set_pad(&h->m, held);
    return true;
}
#endif

static uint64_t picture_hash(const host *h)
{
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < PIXELS; i++) {
        hash ^= h->picture[i] & 0xFFFFFFu;
        hash *= 1099511628211ull;
    }
    return hash;
}

static void drain_audio(host *h, uint64_t now)
{
    int16_t pcm[2 * AUDIO_CHUNK];
    size_t n;
    while ((n = sv_audio_take(&h->m, now, pcm, AUDIO_CHUNK)) > 0) {
#if defined(__wasi__)
        if (!h->headless && h->want_audio && !h->stop) {
            rl_audio_scale(pcm, pcm, n * 2u, rl_audio_gain());
            if (!rl_channel_audio(AUDIO_RATE, 2, pcm, n))
                h->stop = true;
        }
#else
        if (h->audio)
            rl_audio_write(h->audio, pcm, (uint32_t)n);
#endif
        if (n < AUDIO_CHUNK)
            break;
    }
}

static void frame(host *h, uint64_t now)
{
    sv_render(&h->m, h->picture, SV_LCD_W);
    drain_audio(h, now);
    rl_ports_script_frame(h->frames + 1u);
#if defined(__wasi__)
    if (h->headless)
#endif
        sv_poll_ports(&h->m);
    sv_cpu_changed(&h->cpu);
    h->frames++;
#if defined(__wasi__)
    if (!h->headless && !h->stop) {
#else
    rl_frame_stats_tick(&h->stats, h->frames);
    rl_frame_presented();
    if (h->win) {
#endif
        sv_present_rgb(&h->m, h->rgb);
#ifndef __wasi__
        uint64_t picture_ns = 2 * sv_field_clocks(&h->m) * 1000000000ull / SV_CLOCK_HZ;
        uint64_t delay = rl_pacing_recovery_wait_ns(&h->clock, rl_clock_ns(), h->last_present, picture_ns);
        if (delay)
            rl_sleep_ns(delay);
        h->last_present = rl_clock_ns();
#endif
#if defined(__wasi__)
        uint32_t elapsed = (uint32_t)(now - h->last_picture);
        h->last_picture = now;
        if (!rl_channel_timing_ratio(SV_CLOCK_HZ, elapsed) || !rl_channel_video(SV_LCD_W, SV_LCD_H, h->rgb))
            h->stop = true;
#else
        rl_window_present_rgb(h->win, h->rgb, SV_LCD_W, SV_LCD_H);
#endif
    }
    if (h->stop_frames && h->frames >= h->stop_frames) {
        h->hash = picture_hash(h);
        h->stop = true;
    }
#if defined(__wasi__)
    if (!h->headless && !h->stop && !next_pad(h))
        h->stop = true;
#else
    if (__atomic_load_n(&h->quit, __ATOMIC_ACQUIRE))
        h->stop = true;
#endif
}

static void catch_up(host *h, uint64_t now)
{
    sv_catch_up(&h->m, now);
#ifndef __wasi__
    uint64_t fields = 2 * h->m.lcd.frames + h->m.lcd.field;
    bool prime = h->audio && !h->playing && now >= AUDIO_PRIME_CLOCKS;
    if (h->win && (h->fields != fields || prime)) {
        uint64_t elapsed = now - h->paced_at;
        h->paced_at = now;
        h->fields = fields;
        uint64_t wait = rl_pacing_frame_wait_bounded_ns(&h->clock, rl_clock_ns(), elapsed * 1000000000ull,
                                                       SV_CLOCK_HZ, 100000000ull);
        if (wait)
            rl_sleep_ns(wait);
        if (prime) {
            drain_audio(h, now);
            rl_audio_pause(h->audio, false);
            h->playing = true;
        }
    }
#endif
    while (!h->stop && h->seen < h->m.lcd.frames) {
        h->seen++;
        frame(h, now);
    }
    if (h->stop)
        rl_sched_break(h->cpu.cpu);
}

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    host *h = e->opaque;
    catch_up(h, when);
    rl_sched_post(h->cpu.sched, &h->ev, when + POLL_CLOCKS);
}

static uint64_t irq_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    if (H.stop) {
        (void)rl_pend_exit_process(c, 0);
        return RL_IRQ_REDIRECT;
    }
    rl_sched_run(H.cpu.cpu);
    sv_cpu_changed(&H.cpu);
    return rl_mos6502_irq_hook()(c, mem, next);
}

#if !defined(__wasi__)
static void on_window(void *user, rl_window *w, int event)
{
    (void)w;
    host *h = user;
    if (event == RL_WINDOW_CLOSE)
        __atomic_store_n(&h->quit, true, __ATOMIC_RELEASE);
}
#endif

static int code_table(host *h)
{
    const rl_sv_program *p = h->p;
    size_t n = 0;
    for (uint32_t u = 0; u < p->banked_count; u++)
        if (p->banked[u].unit)
            n += p->banked[u].unit->fn_count;
    h->code = calloc(n ? n : 1, sizeof *h->code);
    if (!h->code)
        return -1;
    for (uint32_t u = 0; u < p->banked_count; u++) {
        const rl_sv_banked *b = &p->banked[u];
        if (!b->unit)
            continue;
        uint32_t base = b->src == SV_SRC_FIXED ? 0xC000u : b->src == SV_SRC_RAM ? 0u : 0x8000u;
        for (uint32_t i = 0; i < b->unit->fn_count; i++) {
            const rl_fn_entry *f = &b->unit->fns[i];
            uint64_t low = f->guest_addr & 0xFFFFu, path = f->guest_addr & ~(uint64_t)0xFFFFu;
            if (low < base || f->guest_addr >= RL_MOS6502_ENTRY)
                continue;
            h->code[h->code_count++] = (sv_code){b->src, (uint32_t)(path | (low - base)), f->fn};
        }
    }
    return 0;
}

static int start(host *h)
{
    const rl_sv_program *p = h->p;
    h->mem = calloc(1, 0x10000);
    if (!h->mem || sv_init(&h->m, h->mem, p->rom, p->rom_len, AUDIO_RATE) != 0)
        return -1;
    if (!h->headless)
        sv_attach_panel(&h->m, &h->panel);
    if (code_table(h) != 0)
        return -1;
    if (sv_cpu_init(&h->cpu, &h->m, p->units, p->unit_count, h->code, h->code_count, p->ram) != 0)
        return -1;
    rl_sched_set_irq(h->cpu.cpu, irq_hook);
    h->dev = (rl_device){.name = "supervision-host", .opaque = h, .line = RL_LINE_NONE};
    if (rl_sched_add_device(h->cpu.sched, &h->dev) != 0)
        return -1;
    h->ev = (rl_event){.fire = fire, .dev = &h->dev, .opaque = h};
#if !defined(__wasi__)
    if (h->want_audio && h->win)
        h->audio = rl_audio_open(AUDIO_RATE, 2);
#endif
    rl_sched_post(h->cpu.sched, &h->ev, POLL_CLOCKS);
    return 0;
}

static int run_body(void *arg)
{
    host *h = arg;
#if !defined(__wasi__)
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb && !h->headless)
        h->win = rl_window_open_rgb(b, h->p->title && *h->p->title ? h->p->title : "relift", SV_LCD_W * SCALE, SV_LCD_H * SCALE);
#endif
    if (start(h) != 0) {
        fprintf(stderr, "relift-supervision: the machine did not start\n");
        return 1;
    }
#if defined(__wasi__)
    if (!h->headless && !next_pad(h))
        h->stop = true;
#endif
    if (!h->stop)
        (void)sv_cpu_run(&h->cpu, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET);
    rl_pending *pend = &rl_common(h->cpu.ctx)->pend;
    int code = pend->kind == RL_PEND_EXIT_PROCESS ? (int)pend->code : 0;
    if (h->stop_frames && h->frames >= h->stop_frames) {
        printf("frames %llu hash %016llx\n", (unsigned long long)h->frames, (unsigned long long)h->hash);
        fflush(stdout);
    }
#if !defined(__wasi__)
    if (h->audio)
        rl_audio_close(h->audio);
#endif
    sv_cpu_free(&h->cpu);
    free(h->code);
    free(h->mem);
#if !defined(__wasi__)
    if (h->win)
        b->close(h->win);
#endif
    return code;
}

int rl_sv_main(const rl_sv_program *p, int argc, char **argv)
{
    memset(&H, 0, sizeof H);
    H.p = p;
    rl_settings_declare_monochrome();
    H.want_audio = true;
    if (!rl_ports_declare(sv_ports, sv_ports_count) ||
        !rl_touchpad_attach(sv_ports, "supervision", SV_LCD_W, SV_LCD_H, NULL))
        return 1;
#if !defined(__wasi__)
    rl_settings_args(argc, argv);
#endif
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless"))
            H.headless = true;
        else if (!strcmp(a, "--frames") && i + 1 < argc) {
            char *end = NULL;
            H.stop_frames = strtoull(argv[++i], &end, 10);
            if (!end || *end || !H.stop_frames) {
                fprintf(stderr, "relift-supervision: --frames needs a positive number\n");
                return 2;
            }
        } else if (!strcmp(a, "--no-audio"))
            H.want_audio = false;
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-supervision: unknown option %s\n", a);
            return 2;
        }
    }
    if (H.headless) {
#if defined(__wasi__)
        rl_settings_set_game("supervision");
        rl_settings_args(argc, argv);
#endif
        rl_settings_set("video", "headless");
    }
#if defined(__wasi__)
    if (!H.headless) {
        if (!rl_channel_open())
            return 1;
        rl_ports_bind_defaults();
        rl_wasm_menu_start("supervision", p->title && *p->title ? p->title : "Supervision", argc, argv);
    }
    return run_body(&H);
#else
    rl_window_set_events(on_window, &H);
    rl_post_set_pixel_art(true);
    int r = rl_window_main(run_body, &H);
    rl_post_set_pixel_art(false);
    rl_window_set_events(NULL, NULL);
    return r;
#endif
}
