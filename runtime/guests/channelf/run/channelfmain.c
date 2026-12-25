/**
 * @file channelfmain.c
 * @brief The program of a lifted Channel F console: the machine
 * (channelf.h) bound to the device scheduler and the F8 layer, with one
 * device for the guest's writes to the 64 KiB bus, the F8 bus device for
 * the ports and the vector, and one event at the machine's next change
 * that presents each frame, feeds the tone generator to the audio output,
 * polls the input ports and keeps INT REQ on the F8's line. Runs from the
 * reset vector 0x0000 in the lifted BIOS. A transfer to an address with no
 * lifted code writes the stop report and ends the run; nothing is
 * interpreted.
 */
#include "channelfmain.h"

#include <relift/audio.h>
#include <relift/finish.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "f8.h"

#define AUDIO_RATE 44100u
#define AUDIO_CHUNK 1024u
#define SCALE 4u

typedef struct host {
    const rl_channelf_program *p;
    channelf m;
    uint8_t *mem;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    rl_device dev;
    rl_f8_bus_device busdev;
    rl_event ev;
    rl_audio_out *audio;
    rl_window *win;
    uint64_t frames, stop_frames, hash;
    bool headless, want_audio, stop, quit, line;
    uint32_t picture[CHANNELF_SCREEN_W * CHANNELF_SCREEN_H];
    uint8_t rgb[CHANNELF_SCREEN_W * CHANNELF_SCREEN_H * 3];
} host;

static host H;

static const rl_guest_desc guest = {.name = "channelf", .page_size = 0x1000, .address_bits = 17, .tick_hz = 1789773};

static uint64_t picture_hash(const host *h)
{
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < CHANNELF_SCREEN_W * CHANNELF_SCREEN_H; i++) {
        hash ^= h->picture[i] & 0xFFFFFFu;
        hash *= 1099511628211ull;
    }
    return hash;
}

static void drain_audio(host *h, uint64_t now)
{
    int16_t pcm[2 * AUDIO_CHUNK];
    size_t n;
    while ((n = channelf_audio_take(&h->m, now, pcm, AUDIO_CHUNK)) > 0) {
        if (h->audio)
            rl_audio_write(h->audio, pcm, (uint32_t)n);
        if (n < AUDIO_CHUNK)
            break;
    }
}

static void frame(host *h, uint64_t now)
{
    channelf_render(&h->m, h->picture, CHANNELF_SCREEN_W);
    drain_audio(h, now);
    channelf_poll_ports(&h->m, now);
    rl_ports_script_frame(h->frames + 1u);
    h->frames++;
    if (h->win) {
        for (size_t i = 0; i < CHANNELF_SCREEN_W * CHANNELF_SCREEN_H; i++) {
            h->rgb[3 * i] = (uint8_t)(h->picture[i] >> 16);
            h->rgb[3 * i + 1] = (uint8_t)(h->picture[i] >> 8);
            h->rgb[3 * i + 2] = (uint8_t)h->picture[i];
        }
        rl_window_present_rgb(h->win, h->rgb, CHANNELF_SCREEN_W, CHANNELF_SCREEN_H);
    }
    if (h->stop_frames && h->frames >= h->stop_frames) {
        h->hash = picture_hash(h);
        h->stop = true;
    }
    if (__atomic_load_n(&h->quit, __ATOMIC_ACQUIRE))
        h->stop = true;
}

static void sync_line(host *h)
{
    bool req = channelf_int_req(&h->m);
    if (req == h->line)
        return;
    h->line = req;
    if (req)
        rl_sched_raise(h->sched, RL_F8_LINE_INT);
    else
        rl_sched_lower(h->sched, RL_F8_LINE_INT);
}

static void catch_up(host *h, uint64_t now)
{
    while (h->m.frames < UINT64_MAX) {
        uint64_t edge = channelf_frame_start(&h->m, h->m.frames + 1u);
        if (edge > now)
            break;
        channelf_catch_up(&h->m, edge);
        frame(h, edge);
    }
    channelf_catch_up(&h->m, now);
    sync_line(h);
    if (h->stop && h->cpu)
        rl_sched_break(h->cpu);
}

static void repost(host *h) { rl_sched_post(h->sched, &h->ev, channelf_next_event(&h->m)); }

static void dev_catch_up(rl_device *d, uint64_t from, uint64_t to)
{
    (void)from;
    catch_up(d->opaque, to);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    host *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint64_t)channelf_mem_read(&h->m, (uint16_t)(addr + i)) << (8 * i);
    return v;
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    host *h = d->opaque;
    for (uint32_t i = 0; i < size; i++)
        channelf_mem_write(&h->m, (uint16_t)(addr + i), (uint8_t)(value >> (8 * i)), now);
    repost(h);
}

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    host *h = e->opaque;
    catch_up(h, when);
    repost(h);
}

static uint64_t irq_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    if (H.stop) {
        (void)rl_pend_exit_process(c, 0);
        return RL_IRQ_REDIRECT;
    }
    return rl_f8_irq_hook()(c, mem, next);
}

static int missed(rl_ctx *c, uint8_t *mem, uint32_t pc)
{
    rl_miss_info mi = {pc, c->pend.pc ? c->pend.pc : RL_SITE_NONE, RL_MISS_JUMP, 0};
    char what[192];
    const char *at = pc < CHANNELF_BIOS_SIZE ? "the BIOS" : pc < 0x2800u ? "the cartridge ROM" : "RAM or open bus";
    snprintf(what, sizeof what, "no lifted code at guest 0x%04x (%s), bytes %02x %02x %02x", pc, at, mem[pc],
             mem[(pc + 1u) & 0xFFFFu], mem[(pc + 2u) & 0xFFFFu]);
    rl_report_stop(c, "missed code", what, &mi, NULL, 0);
    return rl_pend_exit_process(c, RL_EXIT_SOFTWARE);
}

static uint64_t miss_fn(rl_ctx *c, uint8_t *mem) { return (uint64_t)missed(c, mem, (uint32_t)c->target & 0xFFFFu); }

static void on_window(void *user, rl_window *w, int event)
{
    (void)w;
    host *h = user;
    if (event == RL_WINDOW_CLOSE)
        __atomic_store_n(&h->quit, true, __ATOMIC_RELEASE);
}

static int start(host *h)
{
    const rl_channelf_program *p = h->p;
    if (rl_core_init(&guest, rl_f8_cpu()) != 0)
        return -1;
    rl_units_reset();
    if (rl_units_register(p->units, p->unit_count) != 0)
        return -1;
    rl_f8_set_miss(miss_fn);
    h->mem = calloc(1, RL_F8_WINDOW);
    if (!h->mem || channelf_init(&h->m, h->mem, p->bios, p->bios_len, p->rom, p->rom_len, p->board, p->region,
                                 AUDIO_RATE) != 0)
        return -1;
    h->sched = rl_sched_create(NULL);
    h->thread = rl_thread_alloc();
    if (!h->sched || !h->thread)
        return -1;
    h->thread->guest = h;
    h->cpu = rl_sched_add_cpu(h->sched, 1);
    if (!h->cpu || rl_f8_attach(h->cpu, h->thread, channelf_ints(&h->m)) != 0)
        return -1;
    rl_sched_set_irq(h->cpu, irq_hook);
    rl_sched_route(h->sched, RL_F8_LINE_INT, 0);
    h->ctx = h->thread->ctx;
    h->dev = (rl_device){.name = "channelf", .catch_up = dev_catch_up, .read = dev_read, .write = dev_write,
                         .opaque = h, .line = RL_LINE_NONE};
    if (rl_sched_add_device(h->sched, &h->dev) != 0 || rl_sched_map(h->sched, 0, CHANNELF_MEM_SIZE, &h->dev, 0) != 0)
        return -1;
    if (rl_f8_bus_map(h->sched, &h->busdev, channelf_bus(&h->m)) != 0)
        return -1;
    h->ev = (rl_event){.fire = fire, .dev = &h->dev, .opaque = h};
    if (!rl_ports_declare(channelf_ports, channelf_ports_count))
        return -1;
    if (h->want_audio && h->win)
        h->audio = rl_audio_open(AUDIO_RATE, 2);
    if (h->audio)
        rl_audio_pause(h->audio, false);
    rl_dispatch_view(h->ctx);
    repost(h);
    return 0;
}

static int run_body(void *arg)
{
    host *h = arg;
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb && !h->headless)
        h->win = b->open(h->p->title && *h->p->title ? h->p->title : "relift", CHANNELF_SCREEN_W * SCALE,
                         CHANNELF_SCREEN_H * SCALE);
    if (start(h) != 0) {
        fprintf(stderr, "relift-channelf: the machine did not start\n");
        return 1;
    }
    rl_thread_bind(h->thread);
    rl_dispatch_view(h->ctx);
    rl_sched_run(h->cpu);
    (void)rl_f8_run(h->ctx, h->mem, 0x0000u);
    rl_pending *pend = &rl_common(h->ctx)->pend;
    int code = pend->kind == RL_PEND_EXIT_PROCESS ? (int)pend->code : 0;
    if (h->stop_frames && h->frames >= h->stop_frames) {
        printf("frames %llu hash %016llx\n", (unsigned long long)h->frames, (unsigned long long)h->hash);
        fflush(stdout);
    }
    if (h->audio)
        rl_audio_close(h->audio);
    rl_sched_destroy(h->sched);
    rl_thread_free(h->thread);
    free(h->mem);
    if (h->win)
        b->close(h->win);
    return code;
}

int rl_channelf_main(const rl_channelf_program *p, int argc, char **argv)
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
                fprintf(stderr, "relift-channelf: --frames needs a positive number\n");
                return 2;
            }
        } else if (!strcmp(a, "--no-audio"))
            H.want_audio = false;
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-channelf: unknown option %s\n", a);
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
