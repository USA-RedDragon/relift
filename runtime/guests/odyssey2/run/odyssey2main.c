/**
 * @file odyssey2main.c
 * @brief The program of a lifted Odyssey 2 / Videopac console: the machine
 * (odyssey2.h) bound to the device scheduler and the MCS-48 layer, with the
 * MCS-48 bus device for external data memory, the ports and the pins, and
 * one event at the machine's next change that presents each frame of the
 * video chip, feeds its sound to the audio output, polls the input ports
 * and keeps the chip's interrupt on the 8048's INT line. Runs at the 8048's
 * machine cycle (the NTSC console's 5.3693175 MHz or the PAL one's
 * 5.911492 MHz over 15) from the reset vector 0x000 in the lifted BIOS.
 * The code units are dispatched by source: the BIOS below 0x400, and above
 * it the cartridge page the board maps at run time (o2_cart_page), so the
 * same address in two pages runs the code of the page shown. A transfer to
 * an address with no lifted code in that source writes the stop report and
 * ends the run; nothing is interpreted.
 */
#include "odyssey2main.h"

#include <relift/audio.h>
#include <relift/finish.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "mcs48.h"

#define AUDIO_RATE 44100u
#define AUDIO_CHUNK 1024u
#define SCALE 3u
#define PIXELS (O2_VDC_WIDTH * O2_VDC_HEIGHT)

typedef struct o2_code {
    uint32_t src, off, rank;
    rl_fn fn;
} o2_code;

typedef struct host {
    const rl_odyssey2_program *p;
    odyssey2 m;
    uint8_t *mem;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    rl_device dev;
    rl_mcs48_bus_device busdev;
    rl_event ev;
    rl_audio_out *audio;
    rl_window *win;
    o2_code *code;
    size_t code_count;
    uint64_t frames, seen, stop_frames, hash;
    bool headless, want_audio, stop, quit, line;
    uint32_t picture[PIXELS];
    uint8_t rgb[PIXELS * 3];
} host;

static host H;

static const rl_guest_desc guest = {.name = "odyssey2", .page_size = 0x1000, .address_bits = 17, .tick_hz = 357955};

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
    while ((n = odyssey2_audio_take(&h->m, now, pcm, AUDIO_CHUNK)) > 0) {
        if (h->audio)
            rl_audio_write(h->audio, pcm, (uint32_t)n);
        if (n < AUDIO_CHUNK)
            break;
    }
}

static void frame(host *h, uint64_t now)
{
    odyssey2_render(&h->m, h->picture, O2_VDC_WIDTH);
    drain_audio(h, now);
    odyssey2_poll_ports(&h->m, now);
    rl_ports_script_frame(h->frames + 1u);
    h->frames++;
    if (h->win) {
        for (size_t i = 0; i < PIXELS; i++) {
            h->rgb[3 * i] = (uint8_t)(h->picture[i] >> 16);
            h->rgb[3 * i + 1] = (uint8_t)(h->picture[i] >> 8);
            h->rgb[3 * i + 2] = (uint8_t)h->picture[i];
        }
        rl_window_present_rgb(h->win, h->rgb, O2_VDC_WIDTH, O2_VDC_HEIGHT);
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
    bool req = odyssey2_int_pin(&h->m);
    if (req == h->line)
        return;
    h->line = req;
    if (req)
        rl_sched_raise(h->sched, RL_MCS48_LINE_INT);
    else
        rl_sched_lower(h->sched, RL_MCS48_LINE_INT);
}

static void catch_up(host *h, uint64_t now)
{
    while (!h->stop) {
        uint64_t edge = odyssey2_frame_start(&h->m, h->seen + 1u);
        if (edge > now)
            break;
        odyssey2_catch_up(&h->m, edge);
        h->seen++;
        frame(h, edge);
    }
    odyssey2_catch_up(&h->m, now);
    sync_line(h);
    if (h->stop && h->cpu)
        rl_sched_break(h->cpu);
}

static void repost(host *h)
{
    uint64_t next = odyssey2_next_event(&h->m);
    uint64_t edge = odyssey2_frame_start(&h->m, h->seen + 1u);
    rl_sched_post(h->sched, &h->ev, edge < next ? edge : next);
}

static void dev_catch_up(rl_device *d, uint64_t from, uint64_t to)
{
    (void)from;
    catch_up(d->opaque, to);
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
    return rl_mcs48_irq_hook()(c, mem, next);
}

static int missed(rl_ctx *c, uint8_t *mem, uint32_t pc)
{
    rl_miss_info mi = {pc, c->pend.pc ? c->pend.pc : RL_SITE_NONE, RL_MISS_JUMP, 0};
    char what[192];
    const char *at = pc < O2_BIOS_SIZE ? "the BIOS" : pc < 0x1000u ? "the cartridge" : "outside program memory";
    uint32_t p = pc & 0xFFFu;
    snprintf(what, sizeof what, "no lifted code at guest 0x%03x (%s, cartridge page P1=%02x), bytes %02x %02x", pc, at,
             H.m.p1, mem[p], mem[(p & 0x800u) | ((p + 1u) & 0x7FFu)]);
    rl_report_stop(c, "missed code", what, &mi, NULL, 0);
    return rl_pend_exit_process(c, RL_EXIT_SOFTWARE);
}

static int code_cmp(const void *a, const void *b)
{
    const o2_code *x = a, *y = b;
    if (x->src != y->src)
        return x->src < y->src ? -1 : 1;
    return x->off < y->off ? -1 : x->off > y->off;
}

static rl_fn find(const host *h, uint64_t pc)
{
    if (pc >= 0x1000u || !h->code_count)
        return NULL;
    o2_code key = {pc < O2_BIOS_SIZE ? O2_SRC_BIOS : o2_cart_page(&h->m.cart), (uint32_t)pc, 0u, NULL};
    const o2_code *f = bsearch(&key, h->code, h->code_count, sizeof *h->code, code_cmp);
    return f ? f->fn : NULL;
}

static rl_fn lookup(rl_ctx *c, uint64_t pc)
{
    rl_fn f = find(&H, pc);
    return f ? f : rl_dispatch_find_ctx(c, pc);
}

static uint64_t miss_fn(rl_ctx *c, uint8_t *mem)
{
    uint32_t pc = (uint32_t)c->target & 0x1FFFFu;
    rl_fn f = find(&H, pc);
    if (f) {
        c->pc = (uint16_t)pc;
        RL_MUSTTAIL return f(c, mem);
    }
    return (uint64_t)missed(c, mem, pc);
}

static int code_rank_cmp(const void *a, const void *b)
{
    int r = code_cmp(a, b);
    if (r)
        return r;
    const o2_code *x = a, *y = b;
    return x->rank < y->rank ? -1 : x->rank > y->rank;
}

static int code_table(host *h)
{
    const rl_odyssey2_program *p = h->p;
    size_t n = 0;
    for (uint32_t u = 0; u < p->paged_count; u++)
        if (p->paged[u].unit)
            for (uint32_t i = 0; i < p->paged[u].unit->fn_count; i++) {
                const rl_fn_entry *f = &p->paged[u].unit->fns[i];
                n += (f->flags & RL_FN_RANGE) ? f->guest_size : 1u;
            }
    h->code = calloc(n ? n : 1, sizeof *h->code);
    if (!h->code)
        return -1;
    size_t k = 0;
    for (uint32_t u = 0; u < p->paged_count; u++) {
        const rl_odyssey2_paged *b = &p->paged[u];
        if (!b->unit)
            continue;
        for (uint32_t i = 0; i < b->unit->fn_count; i++) {
            const rl_fn_entry *f = &b->unit->fns[i];
            bool range = (f->flags & RL_FN_RANGE) != 0;
            uint32_t len = range ? f->guest_size : 1u;
            for (uint32_t a = 0; a < len && f->guest_addr + a < 0x1000u; a++)
                h->code[k++] = (o2_code){b->src, (uint32_t)f->guest_addr + a, range ? 1u : 0u, f->fn};
        }
    }
    qsort(h->code, k, sizeof *h->code, code_rank_cmp);
    for (size_t i = 0; i < k; i++)
        if (!h->code_count || code_cmp(&h->code[h->code_count - 1u], &h->code[i]) != 0)
            h->code[h->code_count++] = h->code[i];
    return 0;
}

static int run_from(host *h, uint64_t pc)
{
    rl_ctx *c = h->ctx;
    for (;;) {
        c->target = (uint16_t)pc;
        c->pc = (uint16_t)pc;
        rl_fn fn = lookup(c, pc);
        int r = fn ? (int)fn(c, h->mem) : missed(c, h->mem, (uint32_t)pc);
        rl_pending *pend = &rl_common(c)->pend;
        if (r == RL_OK || pend->kind != RL_PEND_REDIRECT)
            return r;
        pc = pend->pc;
        pend->kind = RL_PEND_NONE;
        pend->sp = RL_SP_NONE;
    }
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
    const rl_odyssey2_program *p = h->p;
    if (rl_core_init(&guest, rl_mcs48_cpu()) != 0)
        return -1;
    rl_units_reset();
    if (rl_units_register(p->units, p->unit_count) != 0)
        return -1;
    rl_mcs48_set_miss(miss_fn);
    h->mem = calloc(1, RL_MCS48_WINDOW);
    if (!h->mem || odyssey2_init(&h->m, h->mem, p->bios, p->bios_len, p->charset, p->rom, p->rom_len, p->board,
                                 p->region, AUDIO_RATE) != 0)
        return -1;
    if (code_table(h) != 0)
        return -1;
    h->sched = rl_sched_create(NULL);
    h->thread = rl_thread_alloc();
    if (!h->sched || !h->thread)
        return -1;
    h->thread->guest = h;
    h->cpu = rl_sched_add_cpu(h->sched, 1);
    if (!h->cpu || rl_mcs48_attach(h->cpu, h->thread, odyssey2_ints(&h->m)) != 0)
        return -1;
    rl_sched_set_irq(h->cpu, irq_hook);
    rl_sched_route(h->sched, RL_MCS48_LINE_INT, 0);
    h->ctx = h->thread->ctx;
    h->dev = (rl_device){.name = "odyssey2", .catch_up = dev_catch_up, .opaque = h, .line = RL_LINE_NONE};
    if (rl_sched_add_device(h->sched, &h->dev) != 0)
        return -1;
    if (rl_mcs48_bus_map(h->sched, &h->busdev, odyssey2_bus(&h->m)) != 0)
        return -1;
    h->ev = (rl_event){.fire = fire, .dev = &h->dev, .opaque = h};
    if (!rl_ports_declare(odyssey2_ports, odyssey2_ports_count))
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
        h->win = rl_window_open_rgb(b, h->p->title && *h->p->title ? h->p->title : "relift", O2_VDC_WIDTH * SCALE,
                         O2_VDC_HEIGHT * SCALE);
    if (start(h) != 0) {
        fprintf(stderr, "relift-odyssey2: the machine did not start\n");
        return 1;
    }
    rl_thread_bind(h->thread);
    rl_dispatch_view(h->ctx);
    rl_sched_run(h->cpu);
    (void)run_from(h, 0x000u);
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
    free(h->code);
    if (h->win)
        b->close(h->win);
    return code;
}

int rl_odyssey2_main(const rl_odyssey2_program *p, int argc, char **argv)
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
                fprintf(stderr, "relift-odyssey2: --frames needs a positive number\n");
                return 2;
            }
        } else if (!strcmp(a, "--no-audio"))
            H.want_audio = false;
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-odyssey2: unknown option %s\n", a);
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
