/**
 * @file pcemain.c
 * @brief The program of a lifted PC Engine or SuperGrafx HuCard: the
 * machine (machine.h) bound to the device scheduler and the HuC6280 layer by
 * cpu.h on master-clock time, with its TIMER, IRQ1 and IRQ2 inputs and the
 * bank-aware dispatch over the banked units; one event every
 * POLL_CLOCKS master clocks presents each completed video frame, feeds the
 * PSG to the audio output and polls the joypad. Boots through the RESET
 * entry block. A transfer to an address with no lifted code in the source
 * the page shows stops with the core's missed-code report and ends the run;
 * nothing is interpreted.
 */
#include "pcemain.h"

#include <relift/audio.h>
#include <relift/finish.h>
#include <relift/ports.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"

#define AUDIO_RATE 48000u
#define AUDIO_CHUNK 1024u
#define SCALE 2u
#define POLL_CLOCKS (PCE_LINE_CLOCKS * 16u)
#define VIEW_W 256u
#define VIEW_H 240u

static const rl_control_decl g_pad[] = {
    {"i", RL_CONTROL_BUTTON, "gamepad:east,key:x", "I"},
    {"ii", RL_CONTROL_BUTTON, "gamepad:south,key:z", "II"},
    {"select", RL_CONTROL_BUTTON, "gamepad:back,key:right_shift", "Select"},
    {"run", RL_CONTROL_BUTTON, "gamepad:start,key:enter", "Run"},
    {"up", RL_CONTROL_BUTTON, "gamepad:dpad_up,gamepad:left_y+,key:up", "D-pad up"},
    {"right", RL_CONTROL_BUTTON, "gamepad:dpad_right,gamepad:left_x+,key:right", "D-pad right"},
    {"down", RL_CONTROL_BUTTON, "gamepad:dpad_down,gamepad:left_y-,key:down", "D-pad down"},
    {"left", RL_CONTROL_BUTTON, "gamepad:dpad_left,gamepad:left_x-,key:left", "D-pad left"},
};

static const rl_port_decl g_ports[] = {
    {"pad", "PC Engine joypad", 8, g_pad},
};

typedef struct host {
    const rl_pce_program *p;
    pce_machine m;
    pce_cpu cpu;
    uint8_t *mem;
    pce_code *code;
    size_t code_count;
    rl_device dev;
    rl_event ev;
    rl_audio_out *audio;
    rl_window *win;
    uint64_t frames, seen, stop_frames, hash;
    bool headless, want_audio, stop, quit;
    uint32_t width, height;
    uint8_t rgb[PCE_FB_WIDTH * PCE_FB_LINES * 3];
} host;

static host H;

static uint64_t picture_hash(const host *h)
{
    const pce_video *v = &h->m.video;
    uint64_t hash = 1469598103934665603ull;
    hash ^= (uint64_t)h->width << 32 | h->height;
    hash *= 1099511628211ull;
    for (uint32_t y = 0; y < h->height; y++)
        for (uint32_t x = 0; x < h->width; x++) {
            hash ^= v->fb[y][x] & 0xFFFFFFu;
            hash *= 1099511628211ull;
        }
    return hash;
}

static void drain_audio(host *h, uint64_t now)
{
    int16_t pcm[2 * AUDIO_CHUNK];
    size_t n;
    while ((n = pce_psg_take(&h->m.psg, now, pcm, AUDIO_CHUNK)) > 0) {
        if (h->audio)
            rl_audio_write(h->audio, pcm, (uint32_t)n);
        if (n < AUDIO_CHUNK)
            break;
    }
}

static void poll_pad(host *h)
{
    uint8_t held = 0;
    for (uint32_t i = 0; i < 8; i++)
        if (rl_ports_read(rl_ports_find("pad", g_pad[i].id)) >= 0.5f)
            held = (uint8_t)(held | 1u << i);
    h->m.pad.buttons[0] = held;
}

static void frame(host *h, uint64_t now)
{
    const pce_video *v = &h->m.video;
    h->width = v->width < PCE_FB_WIDTH ? v->width : PCE_FB_WIDTH;
    h->height = v->height < PCE_FB_LINES ? v->height : PCE_FB_LINES;
    drain_audio(h, now);
    poll_pad(h);
    pce_cpu_changed(&h->cpu);
    rl_ports_script_frame(h->frames + 1u);
    h->frames++;
    if (h->win && h->width && h->height) {
        size_t i = 0;
        for (uint32_t y = 0; y < h->height; y++)
            for (uint32_t x = 0; x < h->width; x++, i++) {
                uint32_t c = v->fb[y][x];
                h->rgb[3 * i] = (uint8_t)(c >> 16);
                h->rgb[3 * i + 1] = (uint8_t)(c >> 8);
                h->rgb[3 * i + 2] = (uint8_t)c;
            }
        rl_window_present_rgb(h->win, h->rgb, h->width, h->height);
    }
    if (h->stop_frames && h->frames >= h->stop_frames) {
        h->hash = picture_hash(h);
        h->stop = true;
    }
    if (__atomic_load_n(&h->quit, __ATOMIC_ACQUIRE))
        h->stop = true;
}

static void catch_up(host *h, uint64_t now)
{
    pce_machine_run(&h->m, now);
    while (!h->stop && h->seen < h->m.video.frames) {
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
    return pce_cpu_irq(c, mem, next);
}

static void on_window(void *user, rl_window *w, int event)
{
    (void)w;
    host *h = user;
    if (event == RL_WINDOW_CLOSE)
        __atomic_store_n(&h->quit, true, __ATOMIC_RELEASE);
}

static const rl_pce_run *run_of(const rl_pce_banked *b, uint64_t addr)
{
    for (uint32_t r = 0; r < b->run_count; r++)
        if (addr >= b->runs[r].at && addr < (uint64_t)b->runs[r].at + b->runs[r].len)
            return &b->runs[r];
    return NULL;
}

static int code_table(host *h)
{
    const rl_pce_program *p = h->p;
    size_t n = 0;
    for (uint32_t u = 0; u < p->banked_count; u++)
        if (p->banked[u].unit)
            n += p->banked[u].unit->fn_count;
    h->code = calloc(n ? n : 1, sizeof *h->code);
    if (!h->code)
        return -1;
    for (uint32_t u = 0; u < p->banked_count; u++) {
        const rl_pce_banked *b = &p->banked[u];
        if (!b->unit)
            continue;
        for (uint32_t i = 0; i < b->unit->fn_count; i++) {
            const rl_fn_entry *f = &b->unit->fns[i];
            if (f->guest_addr >= RL_MOS6502_ENTRY)
                continue;
            pce_code c = {b->src, (uint32_t)f->guest_addr, NULL, 0, 0, f->fn};
            if (b->src == PCE_SRC_RAM) {
                const rl_pce_run *r = run_of(b, f->guest_addr & 0xFFFFu);
                if (!r)
                    continue;
                c.bytes = r->bytes;
                c.at = r->at;
                c.len = r->len;
            }
            h->code[h->code_count++] = c;
        }
    }
    return 0;
}

static size_t rom_banks(const rl_pce_program *p) { return p->rom_len / 0x2000u; }

static int start(host *h)
{
    const rl_pce_program *p = h->p;
    h->mem = calloc(1, PCE_PHYS_SIZE);
    if (!h->mem)
        return -1;
    pce_machine_power(&h->m, p->rom, rom_banks(p), p->mapper, p->system, AUDIO_RATE);
    if (code_table(h) != 0)
        return -1;
    if (pce_cpu_init(&h->cpu, &h->m, h->mem, p->units, p->unit_count, h->code, h->code_count) != 0)
        return -1;
    rl_sched_set_irq(h->cpu.cpu, irq_hook);
    h->dev = (rl_device){.name = "pce-host", .opaque = h, .line = RL_LINE_NONE};
    if (rl_sched_add_device(h->cpu.sched, &h->dev) != 0)
        return -1;
    h->ev = (rl_event){.fire = fire, .dev = &h->dev, .opaque = h};
    if (h->want_audio && h->win)
        h->audio = rl_audio_open(AUDIO_RATE, 2);
    if (h->audio)
        rl_audio_pause(h->audio, false);
    rl_sched_post(h->cpu.sched, &h->ev, POLL_CLOCKS);
    return 0;
}

static int run_body(void *arg)
{
    host *h = arg;
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb && !h->headless)
        h->win = rl_window_open_rgb(b, h->p->title && *h->p->title ? h->p->title : "relift", VIEW_W * SCALE, VIEW_H * SCALE);
    int code = 1;
    if (start(h) != 0) {
        fprintf(stderr, "relift-pce: the machine did not start\n");
        goto cleanup;
    }
    (void)pce_cpu_run(&h->cpu, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET);
    rl_pending *pend = &rl_common(h->cpu.ctx)->pend;
    code = pend->kind == RL_PEND_EXIT_PROCESS ? (int)pend->code : 0;
    if (h->stop_frames && h->frames >= h->stop_frames) {
        printf("frames %llu size %ux%u hash %016llx\n", (unsigned long long)h->frames, h->width, h->height,
               (unsigned long long)h->hash);
        fflush(stdout);
    } else if (h->stop_frames && !code)
        code = 1;
cleanup:
    if (h->audio)
        rl_audio_close(h->audio);
    pce_cpu_free(&h->cpu);
    free(h->code);
    free(h->mem);
    if (h->win)
        b->close(h->win);
    return code;
}

int rl_pce_main(const rl_pce_program *p, int argc, char **argv)
{
    memset(&H, 0, sizeof H);
    H.p = p;
    H.want_audio = true;
    if (!rl_ports_declare(g_ports, 1))
        return 1;
    rl_settings_args(argc, argv);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless"))
            H.headless = true;
        else if (!strcmp(a, "--frames") && i + 1 < argc) {
            char *end = NULL;
            const char *value = argv[++i];
            errno = 0;
            unsigned long long frames = strtoull(value, &end, 10);
            if (*value < '0' || *value > '9' || *end || errno == ERANGE || !frames || frames > UINT64_MAX) {
                fprintf(stderr, "relift-pce: --frames needs a positive number\n");
                return 2;
            }
            H.stop_frames = (uint64_t)frames;
        } else if (!strcmp(a, "--no-audio"))
            H.want_audio = false;
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-pce: unknown option %s\n", a);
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
