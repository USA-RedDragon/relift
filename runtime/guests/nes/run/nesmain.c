/**
 * @file nesmain.c
 * @brief The program of a lifted NES or Famicom cartridge: the machine
 * (machine.h) bound to the device scheduler and the 6502 layer by cpu.h at
 * the region's CPU clock; the picture unit's frames go through the palette
 * to the window, the sound unit's samples are averaged down to the audio
 * output, and one event a few thousand cycles apart polls the controllers.
 * Boots through the RESET entry block. A transfer to an address with no
 * lifted code stops with the core's missed-code report and ends the run;
 * nothing is interpreted.
 */
#include "nesmain.h"

#include <relift/audio.h>
#include <relift/finish.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "cpu.h"
#include "palette.h"
#include "ports.h"

#define AUDIO_RATE 44100u
#define AUDIO_CHUNK 512u
#define SCALE 3u
#define WIDTH 256u
#define HEIGHT 240u
#define POLL_CYCLES 4096u

typedef struct host {
    const rl_nes_program *p;
    rl_nes_machine m;
    rl_nes_cpu cpu;
    rl_nes_cart *cart;
    uint8_t *mem;
    rl_device dev;
    rl_event ev;
    rl_audio_out *audio;
    rl_window *win;
    uint64_t frames, stop_frames, hash;
    bool headless, want_audio, stop, quit;
    double acc_sum, acc_phase, step;
    unsigned acc_n;
    int16_t pcm[2 * AUDIO_CHUNK];
    unsigned pcm_n;
    uint32_t picture[WIDTH * HEIGHT];
    uint8_t rgb[WIDTH * HEIGHT * 3];
} host;

static host H;

static uint64_t picture_hash(const host *h)
{
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < WIDTH * HEIGHT; i++) {
        hash ^= h->picture[i] & 0xFFFFFFu;
        hash *= 1099511628211ull;
    }
    return hash;
}

static void flush_audio(host *h)
{
    if (h->audio && h->pcm_n)
        rl_audio_write(h->audio, h->pcm, h->pcm_n);
    h->pcm_n = 0;
}

static void on_sample(void *ctx, const rl_nes_apu_sample *s)
{
    host *h = ctx;
    h->acc_sum += s->mix;
    h->acc_n++;
    h->acc_phase += 1.0;
    if (h->acc_phase < h->step)
        return;
    h->acc_phase -= h->step;
    int16_t v = (int16_t)(h->acc_sum / h->acc_n - 16384.0);
    h->acc_sum = 0;
    h->acc_n = 0;
    h->pcm[2 * h->pcm_n] = v;
    h->pcm[2 * h->pcm_n + 1] = v;
    if (++h->pcm_n == AUDIO_CHUNK)
        flush_audio(h);
}

static void on_frame(void *ctx, const uint16_t *pixels)
{
    host *h = ctx;
    rl_nes_palette_fill(h->picture, pixels, WIDTH * HEIGHT);
    rl_nes_poll_ports(&h->m);
    rl_ports_script_frame(h->frames + 1u);
    h->frames++;
    if (h->win) {
        for (size_t i = 0; i < WIDTH * HEIGHT; i++) {
            h->rgb[3 * i] = (uint8_t)(h->picture[i] >> 16);
            h->rgb[3 * i + 1] = (uint8_t)(h->picture[i] >> 8);
            h->rgb[3 * i + 2] = (uint8_t)h->picture[i];
        }
        rl_window_present_rgb(h->win, h->rgb, WIDTH, HEIGHT);
    }
    if (h->stop_frames && h->frames >= h->stop_frames) {
        h->hash = picture_hash(h);
        h->stop = true;
    }
    if (__atomic_load_n(&h->quit, __ATOMIC_ACQUIRE))
        h->stop = true;
    if (h->stop)
        rl_sched_break(h->cpu.cpu);
}

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    host *h = e->opaque;
    rl_nes_ppu_run_to(&h->m.ppu, when);
    rl_nes_apu_run_to(&h->m.apu, when);
    rl_nes_cpu_changed(&h->cpu);
    rl_sched_post(h->cpu.sched, &h->ev, when + POLL_CYCLES);
}

static uint64_t irq_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    if (H.stop) {
        flush_audio(&H);
        (void)rl_pend_exit_process(c, 0);
        return RL_IRQ_REDIRECT;
    }
    rl_sched_run(H.cpu.cpu);
    rl_nes_cpu_changed(&H.cpu);
    return rl_mos6502_irq_hook()(c, mem, next);
}

static void on_window(void *user, rl_window *w, int event)
{
    (void)w;
    host *h = user;
    if (event == RL_WINDOW_CLOSE)
        __atomic_store_n(&h->quit, true, __ATOMIC_RELEASE);
}

static int start(host *h)
{
    const rl_nes_program *p = h->p;
    h->mem = calloc(1, 0x10000);
    h->cart = rl_nes_cart_create(&p->cart);
    if (!h->mem || !h->cart)
        return -1;
    rl_nes_machine_init(&h->m, p->region);
    rl_nes_machine_set_cart(&h->m, h->cart);
    rl_nes_ppu_set_frame_sink(&h->m.ppu, on_frame, h);
    rl_nes_apu_set_sink(&h->m.apu, on_sample, h);
    h->step = (double)rl_nes_clock_hz(p->region) / AUDIO_RATE;
    if (rl_nes_cpu_init(&h->cpu, &h->m, h->mem, p->units, p->unit_count) != 0)
        return -1;
    rl_nes_cpu_load_window(&h->cpu);
    rl_sched_set_irq(h->cpu.cpu, irq_hook);
    h->dev = (rl_device){.name = "nes-host", .opaque = h, .line = RL_LINE_NONE};
    if (rl_sched_add_device(h->cpu.sched, &h->dev) != 0)
        return -1;
    h->ev = (rl_event){.fire = fire, .dev = &h->dev, .opaque = h};
    if (!rl_ports_declare(rl_nes_ports, rl_nes_ports_count))
        return -1;
    rl_nes_poll_ports(&h->m);
    if (h->want_audio && h->win)
        h->audio = rl_audio_open(AUDIO_RATE, 2);
    if (h->audio)
        rl_audio_pause(h->audio, false);
    rl_sched_post(h->cpu.sched, &h->ev, POLL_CYCLES);
    return 0;
}

static int run_body(void *arg)
{
    host *h = arg;
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb && !h->headless)
        h->win = rl_window_open_rgb(b, h->p->title && *h->p->title ? h->p->title : "relift", WIDTH * SCALE, HEIGHT * SCALE);
    if (start(h) != 0) {
        fprintf(stderr, "relift-nes: the machine did not start\n");
        return 1;
    }
    (void)rl_nes_cpu_run(&h->cpu, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET);
    rl_pending *pend = &rl_common(h->cpu.ctx)->pend;
    int code = pend->kind == RL_PEND_EXIT_PROCESS ? (int)pend->code : 0;
    if (h->stop_frames && h->frames >= h->stop_frames) {
        printf("frames %llu hash %016llx\n", (unsigned long long)h->frames, (unsigned long long)h->hash);
        fflush(stdout);
    }
    if (h->audio)
        rl_audio_close(h->audio);
    rl_nes_cpu_free(&h->cpu);
    rl_nes_cart_free(h->cart);
    free(h->mem);
    if (h->win)
        b->close(h->win);
    return code;
}

int rl_nes_main(const rl_nes_program *p, int argc, char **argv)
{
    memset(&H, 0, sizeof H);
    H.p = p;
    H.want_audio = true;
    rl_settings_args(argc, argv);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless"))
            H.headless = true;
        else if (!strcmp(a, "--frames") && i + 1 < argc) {
            char *end = NULL;
            H.stop_frames = strtoull(argv[++i], &end, 10);
            if (!end || *end || !H.stop_frames) {
                fprintf(stderr, "relift-nes: --frames needs a positive number\n");
                return 2;
            }
        } else if (!strcmp(a, "--no-audio"))
            H.want_audio = false;
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-nes: unknown option %s\n", a);
            return 2;
        }
    }
    if (H.headless)
        rl_settings_set("video", "headless");
    rl_window_set_events(on_window, &H);
    rl_post_set_pixel_art(true);
    int r = rl_window_main(run_body, &H);
    rl_post_set_pixel_art(false);
    rl_window_set_events(NULL, NULL);
    return r;
}
