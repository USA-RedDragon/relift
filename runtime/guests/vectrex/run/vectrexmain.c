/**
 * @file vectrexmain.c
 * @brief The program of a lifted Vectrex cartridge: the machine (vectrex.h)
 * bound to the device scheduler and the 6809 layer. One device serves the
 * guest's accesses to the bus the lifted code does not make as plain memory
 * (banked cartridge reads, the RAM mirrors, the VIA at 0xD000 and its mirror
 * at 0xD800, open bus); the RAM at 0xC800 is the lifted code's own memory and
 * the mirrors fold onto it. One event at the next change of the VIA, the next
 * frame edge or the audio deadline catches the machine up, keeps the VIA's
 * IRQ on the 6809's IRQ line and, at each frame edge, hands the beam's
 * segments to the renderer (draw.h) and presents the picture, polls the
 * input ports and feeds the AY to the audio output.
 *
 * Interrupts: the VIA's IRQ output is the 6809's IRQ line. A Vectrex wires
 * neither FIRQ nor NMI, so the machine never asserts them. IRQ,
 * FIRQ, SWI and NMI go through the vectors at 0xFFF2-0xFFFF: with the user's
 * system ROM the ROM's own table, without one a table that points into the
 * RAM slots the executive jumps through (0xCBF2, 0xCBF5, 0xCBF8, 0xCBFB), so
 * the handler the cartridge installed runs and an empty slot is a stop.
 *
 * Boot: with the user's ROM, RESET through its vector. Without one, at the
 * code_start of the cartridge's header (the bank PB6 selects) with the
 * registers the executive leaves: S 0xCBEA and DP 0xD0 (the values the
 * public Vectrex programming notes give for the stack and the direct page;
 * taken from the task brief, not checked against a ROM). The system ROM is
 * never emulated: a transfer into 0xE000-0xFFFF without it is a stop that
 * says the ROM is needed and names the target.
 *
 * Frames: 30000 clocks, 50 Hz at the 1.5 MHz clock, the period the
 * executive's frame timer is set for.
 */
#include "vectrexmain.h"

#include <relift/audio.h>
#include <relift/finish.h>
#include <relift/ports.h>
#include <relift/settings.h>
#if defined(__wasi__)
#include "channel.h"
#include "menu_host.h"
#else
#include <relift/window.h>
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "draw.h"
#include "m6809.h"

#define FRAME_CLOCKS 30000u
#define SEG_CAP (FRAME_CLOCKS * VECTREX_TICKS_PER_CLOCK)
#define PIC_W 450u
#define PIC_H 600u
#define AUDIO_DECIMATE 4u
#define AUDIO_RATE (VECTREX_CPU_HZ / VECTREX_AY_DIV / AUDIO_DECIMATE)
#define AUDIO_CHUNK 1024u
#define AUDIO_DEADLINE (VECTREX_AY_BUF / 2u * VECTREX_AY_DIV)
#define STACK_AT_BOOT 0xCBEAu
#define DP_AT_BOOT 0xD0u
#define NO_ADDR 0xFFFFFFFFu
#define BUS 0x10000u

typedef struct vx_code {
    uint32_t bank, off, rank;
    rl_fn fn;
} vx_code;

typedef struct host {
    const rl_vectrex_program *p;
    vectrex m;
    vectrex_segment *segs;
    vectrex_draw draw;
    uint8_t blank_sys[VECTREX_SYS_SIZE];
    uint8_t *mem;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    rl_device dev;
    rl_event ev;
    rl_m6809_ints ints;
#if defined(__wasi__)
    uint32_t pad;
#else
    rl_audio_out *audio;
    rl_window *win;
#endif
    vx_code *code;
    size_t code_count;
    uint64_t frames, stop_frames, next_frame, audio_at;
    uint64_t hash;
    uint32_t lit, bad_ram;
    const char *segments_path, *ppm_path;
    FILE *segments_file;
    bool headless, want_audio, stop, irq, ram_reported;
#if !defined(__wasi__)
    bool quit;
#endif
    int16_t pcm[2 * AUDIO_CHUNK];
    uint32_t pcm_n;
    uint32_t acc, acc_n;
    uint8_t rgb[PIC_W * PIC_H * 3];
} host;

static host H;

static const rl_guest_desc guest = {.name = "vectrex", .page_size = 0x1000, .address_bits = 19, .tick_hz = VECTREX_CPU_HZ};

static const rl_control_decl g_stick[] = {
    {"x", RL_CONTROL_AXIS, "gamepad:left_x,key:left-,key:right", "Stick horizontal"},
    {"y", RL_CONTROL_AXIS, "gamepad:left_y,key:down-,key:up", "Stick vertical"},
    {"button1", RL_CONTROL_BUTTON, "gamepad:west,key:z", "Button 1"},
    {"button2", RL_CONTROL_BUTTON, "gamepad:south,key:x", "Button 2"},
    {"button3", RL_CONTROL_BUTTON, "gamepad:east,key:c", "Button 3"},
    {"button4", RL_CONTROL_BUTTON, "gamepad:north,key:v", "Button 4"},
};

static const rl_control_decl g_stick2[] = {
    {"x", RL_CONTROL_AXIS, "gamepad2:left_x", "Stick horizontal"},
    {"y", RL_CONTROL_AXIS, "gamepad2:left_y", "Stick vertical"},
    {"button1", RL_CONTROL_BUTTON, "gamepad2:west", "Button 1"},
    {"button2", RL_CONTROL_BUTTON, "gamepad2:south", "Button 2"},
    {"button3", RL_CONTROL_BUTTON, "gamepad2:east", "Button 3"},
    {"button4", RL_CONTROL_BUTTON, "gamepad2:north", "Button 4"},
};

static const rl_port_decl vectrex_ports[] = {
    {"p1", "Vectrex controller", 6, g_stick},
    {"p2", "Vectrex controller", 6, g_stick2},
};

#if defined(__wasi__)
int relift_info_main(void) { return 2; }

__attribute__((export_name("relift_width"))) uint32_t relift_width(void) { return PIC_W; }
__attribute__((export_name("relift_height"))) uint32_t relift_height(void) { return PIC_H; }
__attribute__((export_name("relift_frame_ms"))) double relift_frame_ms(void)
{
    return 1000.0 * FRAME_CLOCKS / VECTREX_CPU_HZ;
}

static bool next_pad(host *h)
{
    do {
        if (!rl_channel_keys(&h->pad))
            return false;
    } while (rl_wasm_menu_frame());
    h->pad |= rl_wasm_touch_mask();
    return true;
}
#endif

static int8_t axis_of(const char *port, const char *control)
{
    float v = rl_ports_read(rl_ports_find(port, control));
    if (v > 1.0f)
        v = 1.0f;
    if (v < -1.0f)
        v = -1.0f;
    return (int8_t)(v * 127.0f);
}

static uint8_t buttons_of(const char *port)
{
    static const char *const names[4] = {"button1", "button2", "button3", "button4"};
    uint8_t bits = 0;
    for (unsigned i = 0; i < 4; i++)
        if (rl_ports_read(rl_ports_find(port, names[i])) >= 0.5f)
            bits = (uint8_t)(bits | 1u << i);
    return bits;
}

static void poll_ports(host *h, uint64_t now)
{
    vectrex_input in = {{buttons_of("p1"), buttons_of("p2")},
                        {axis_of("p1", "x"), axis_of("p2", "x")},
                        {axis_of("p1", "y"), axis_of("p2", "y")}};
#if defined(__wasi__)
    in.buttons[0] |= (uint8_t)(h->pad & 0x0Fu);
    int x = (int)((h->pad >> 4) & 1u) - (int)((h->pad >> 5) & 1u);
    int y = (int)((h->pad >> 6) & 1u) - (int)((h->pad >> 7) & 1u);
    if (x)
        in.x[0] = (int8_t)(x * 127);
    if (y)
        in.y[0] = (int8_t)(y * 127);
#endif
    vectrex_set_input(&h->m, now, &in);
}

static void flush_audio(host *h)
{
#if defined(__wasi__)
    if (!h->headless && h->want_audio && !h->stop && h->pcm_n) {
        rl_audio_scale(h->pcm, h->pcm, h->pcm_n * 2u, rl_audio_gain());
        if (!rl_channel_audio(AUDIO_RATE, 2, h->pcm, h->pcm_n))
            h->stop = true;
    }
#else
    if (h->audio && h->pcm_n)
        rl_audio_write(h->audio, h->pcm, h->pcm_n);
#endif
    h->pcm_n = 0;
}

static void drain_audio(host *h)
{
    vectrex_ay_sample s[256];
    size_t n;
    while ((n = vectrex_ay_drain(&h->m.ay, s, 256)) > 0) {
        for (size_t i = 0; i < n; i++) {
            h->acc += s[i].mix;
            if (++h->acc_n == AUDIO_DECIMATE) {
                int16_t v = (int16_t)(h->acc / AUDIO_DECIMATE * 2u);
                h->pcm[2 * h->pcm_n] = v;
                h->pcm[2 * h->pcm_n + 1] = v;
                h->acc = 0;
                h->acc_n = 0;
                if (++h->pcm_n == AUDIO_CHUNK)
                    flush_audio(h);
            }
        }
        if (n < 256)
            break;
    }
}

static int ram_check(const host *h)
{
    for (uint32_t i = 0; i < h->p->ram_code_count; i++) {
        const rl_vectrex_ram_code *r = &h->p->ram_code[i];
        if (memcmp(h->mem + r->addr, r->bytes, r->len) != 0)
            return (int)i;
    }
    return -1;
}

static void picture_stats(host *h)
{
    uint64_t hash = 1469598103934665603ull;
    uint32_t lit = 0;
    for (size_t i = 0; i < (size_t)PIC_W * PIC_H; i++) {
        uint32_t px = (uint32_t)h->rgb[3 * i] << 16 | (uint32_t)h->rgb[3 * i + 1] << 8 | h->rgb[3 * i + 2];
        hash ^= px;
        hash *= 1099511628211ull;
        lit += px != 0;
    }
    h->hash = hash;
    h->lit = lit;
}

static void dump_segments(host *h)
{
    if (!h->segments_file)
        return;
    fprintf(h->segments_file, "frame %llu %zu\n", (unsigned long long)(h->frames + 1u), h->m.beam.count);
    for (size_t i = 0; i < h->m.beam.count; i++) {
        const vectrex_segment *s = &h->segs[i];
        fprintf(h->segments_file, "%d %d %d %d %u %llu %llu\n", s->x0, s->y0, s->x1, s->y1, s->brightness,
                (unsigned long long)s->start, (unsigned long long)s->end);
    }
}

static void write_ppm(const host *h)
{
    if (!h->ppm_path)
        return;
    FILE *f = fopen(h->ppm_path, "wb");
    if (!f)
        return;
    fprintf(f, "P6\n%u %u\n255\n", PIC_W, PIC_H);
    fwrite(h->rgb, 1, sizeof h->rgb, f);
    fclose(f);
}

static void frame(host *h, uint64_t edge)
{
    vectrex_draw_frame(&h->draw, h->segs, h->m.beam.count, edge * VECTREX_TICKS_PER_CLOCK,
                       (uint64_t)FRAME_CLOCKS * VECTREX_TICKS_PER_CLOCK, h->rgb);
    dump_segments(h);
    vectrex_beam_clear(&h->m.beam);
    drain_audio(h);
#if defined(__wasi__)
    if (!h->headless && !h->stop && !rl_channel_video(PIC_W, PIC_H, h->rgb))
        h->stop = true;
#else
    if (h->win)
        rl_window_present_rgb(h->win, h->rgb, PIC_W, PIC_H);
#endif
    flush_audio(h);
    h->audio_at = edge + AUDIO_DEADLINE;
    h->frames++;
    rl_ports_script_frame(h->frames);

    int bad = ram_check(h);
    if (bad >= 0 && h->bad_ram == NO_ADDR) {
        h->bad_ram = h->p->ram_code[bad].addr;
        h->stop = true;
    }
    if (h->stop_frames && h->frames >= h->stop_frames) {
        picture_stats(h);
        write_ppm(h);
        h->stop = true;
    }
#if defined(__wasi__)
    if (!h->headless && !h->stop && !next_pad(h))
        h->stop = true;
#else
    if (__atomic_load_n(&h->quit, __ATOMIC_ACQUIRE))
        h->stop = true;
#endif
    if (!h->stop)
        poll_ports(h, edge);
}

static void sync_irq(host *h)
{
    bool irq = vectrex_irq(&h->m);
    if (irq == h->irq)
        return;
    h->irq = irq;
    if (irq)
        rl_sched_raise(h->sched, RL_M6809_LINE_IRQ);
    else
        rl_sched_lower(h->sched, RL_M6809_LINE_IRQ);
}

static void catch_up(host *h, uint64_t now)
{
    while (!h->stop && h->next_frame <= now) {
        uint64_t edge = h->next_frame;
        vectrex_catch_up(&h->m, edge);
        frame(h, edge);
        h->next_frame += FRAME_CLOCKS;
    }
    if (h->stop) {
        rl_sched_break(h->cpu);
        return;
    }
    vectrex_catch_up(&h->m, now);
    if (now >= h->audio_at) {
        drain_audio(h);
        h->audio_at = now + AUDIO_DEADLINE;
    }
    sync_irq(h);
}

static void repost(host *h, uint64_t now)
{
    if (h->stop)
        return;
    uint64_t at = rl_via6522_next_event(&h->m.via);
    if (at <= now)
        at = now + 1u;
    if (h->next_frame < at)
        at = h->next_frame;
    if (h->audio_at < at)
        at = h->audio_at > now ? h->audio_at : now + 1u;
    rl_sched_post(h->sched, &h->ev, at);
}

static void dev_catch_up(rl_device *d, uint64_t from, uint64_t to)
{
    (void)from;
    catch_up(d->opaque, to);
}

static uint8_t bus_read(host *h, uint16_t addr, uint64_t now)
{
    if (addr >= 0xE000u)
        return h->mem[addr];
    if (addr >= 0xC800u && addr < 0xD000u)
        return h->mem[0xC800u + (addr & (VECTREX_RAM_SIZE - 1u))];
    return vectrex_read(&h->m, addr, now);
}

static void bus_write(host *h, uint16_t addr, uint8_t value, uint64_t now)
{
    if (addr >= 0xC800u && addr < 0xD000u) {
        h->mem[0xC800u + (addr & (VECTREX_RAM_SIZE - 1u))] = value;
        return;
    }
    if (addr >= 0xD000u && addr < 0xE000u) {
        vectrex_write(&h->m, addr, value, now);
        if (addr >= 0xD800u)
            h->mem[0xC800u + (addr & (VECTREX_RAM_SIZE - 1u))] = value;
    }
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    host *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint64_t)bus_read(h, (uint16_t)(addr + i), now) << (8 * i);
    sync_irq(h);
    if (addr < 0xE000u && addr + size > 0xD000u)
        repost(h, now);
    return v;
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    host *h = d->opaque;
    for (uint32_t i = 0; i < size; i++)
        bus_write(h, (uint16_t)(addr + i), (uint8_t)(value >> (8 * i)), now);
    sync_irq(h);
    repost(h, now);
}

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    host *h = e->opaque;
    catch_up(h, when);
    repost(h, when);
}

static uint8_t ints_pending(void *opaque)
{
    host *h = opaque;
    return h->irq ? RL_M6809_PEND_IRQ : 0u;
}

static int stop_at(rl_ctx *c, const char *kind, uint32_t pc, const char *what)
{
    rl_miss_info mi = {pc, c->pend.pc ? c->pend.pc : RL_SITE_NONE, RL_MISS_JUMP, 0};
    return rl_pend_exit_process(c, rl_stop_code_miss(c, kind, &mi, "%s", what));
}

static bool listed(const host *h, uint32_t pc)
{
    for (uint32_t i = 0; i < h->p->external_count; i++)
        if (h->p->external[i] == pc)
            return true;
    return false;
}

static int missed(rl_ctx *c, uint8_t *mem, uint32_t pc)
{
    char what[256];
    if (pc >= 0xE000u && pc < BUS && !H.p->sys) {
        snprintf(what, sizeof what,
                 "a transfer to 0x%04x needs the Vectrex system ROM, which relift never ships or emulates%s; set bios = \"FILE\" "
                 "in relift.toml to your own ROM",
                 pc, listed(&H, pc) ? " (the build found this call)" : "");
        return stop_at(c, "system ROM needed", pc, what);
    }
    const char *at = pc < 0x8000u    ? "the cartridge"
                     : pc < 0xC800u  ? "open bus"
                     : pc < 0xD000u  ? "RAM"
                     : pc < 0xE000u  ? "the VIA"
                                     : "the system ROM";
    if (pc >= 0xCBF2u && pc < 0xCBFEu && (pc - 0xCBF2u) % 3u == 0u)
        snprintf(what, sizeof what,
                 "an interrupt went through the RAM vector slot 0x%04x, which the cartridge never filled in; without the system ROM "
                 "the executive's own handler is not available",
                 pc);
    else
        snprintf(what, sizeof what, "no lifted code at guest 0x%04x (%s), bytes %02x %02x %02x", pc, at, mem[pc & 0xFFFFu],
                 mem[(pc + 1u) & 0xFFFFu], mem[(pc + 2u) & 0xFFFFu]);
    return stop_at(c, "missed code", pc, what);
}

static int code_cmp(const void *a, const void *b)
{
    const vx_code *x = a, *y = b;
    if (x->bank != y->bank)
        return x->bank < y->bank ? -1 : 1;
    if (x->off != y->off)
        return x->off < y->off ? -1 : 1;
    return 0;
}

static int code_rank_cmp(const void *a, const void *b)
{
    int r = code_cmp(a, b);
    if (r)
        return r;
    const vx_code *x = a, *y = b;
    return x->rank < y->rank ? -1 : x->rank > y->rank;
}

static rl_fn find(const host *h, uint64_t pc)
{
    if (!h->code_count || pc >= 0x8000u)
        return NULL;
    vx_code key = {h->m.bank, (uint32_t)pc, 0u, NULL};
    const vx_code *f = bsearch(&key, h->code, h->code_count, sizeof *h->code, code_cmp);
    return f ? f->fn : NULL;
}

static uint64_t miss_fn(rl_ctx *c, uint8_t *mem)
{
    rl_fn f = find(&H, c->target);
    if (f) {
        RL_MUSTTAIL return f(c, mem);
    }
    return (uint64_t)missed(c, mem, (uint32_t)(c->target & 0xFFFFFFu));
}

static int code_table(host *h)
{
    const rl_vectrex_program *p = h->p;
    size_t n = 0;
    for (uint32_t u = 0; u < p->banked_count; u++)
        if (p->banked[u].unit)
            for (uint32_t i = 0; i < p->banked[u].unit->fn_count; i++) {
                const rl_fn_entry *f = &p->banked[u].unit->fns[i];
                n += (f->flags & RL_FN_RANGE) ? f->guest_size : 1u;
            }
    h->code = calloc(n ? n : 1, sizeof *h->code);
    if (!h->code)
        return -1;
    size_t k = 0;
    for (uint32_t u = 0; u < p->banked_count; u++) {
        const rl_vectrex_banked *b = &p->banked[u];
        if (!b->unit)
            continue;
        for (uint32_t i = 0; i < b->unit->fn_count; i++) {
            const rl_fn_entry *f = &b->unit->fns[i];
            bool range = (f->flags & RL_FN_RANGE) != 0;
            uint32_t len = range ? (uint32_t)f->guest_size : 1u;
            for (uint32_t a = 0; a < len && f->guest_addr + a < 0x8000u; a++)
                h->code[k++] = (vx_code){b->bank, (uint32_t)f->guest_addr + a, range ? 1u : 0u, f->fn};
        }
    }
    qsort(h->code, k, sizeof *h->code, code_rank_cmp);
    for (size_t i = 0; i < k; i++)
        if (!h->code_count || code_cmp(&h->code[h->code_count - 1u], &h->code[i]) != 0)
            h->code[h->code_count++] = h->code[i];
    return 0;
}

static uint64_t irq_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    uint64_t taken = RL_NO_IRQ;
    if (!H.stop) {
        taken = rl_m6809_irq_hook()(c, mem, next);
        if (taken != RL_NO_IRQ && taken != RL_IRQ_REDIRECT && H.bad_ram == NO_ADDR) {
            int bad = ram_check(&H);
            if (bad >= 0) {
                H.bad_ram = H.p->ram_code[bad].addr;
                H.stop = true;
            }
        }
    }
    if (H.stop) {
        if (H.bad_ram != NO_ADDR && !H.ram_reported) {
            char what[160];
            H.ram_reported = true;
            snprintf(what, sizeof what,
                     "the RAM at 0x%04x no longer holds the code discovery lifted there; the program changed code the build did "
                     "not see",
                     H.bad_ram);
            (void)stop_at(c, "RAM code changed", H.bad_ram, what);
        } else if (H.bad_ram == NO_ADDR)
            (void)rl_pend_exit_process(c, 0);
        return RL_IRQ_REDIRECT;
    }
    return taken;
}

static void set_vector(uint8_t *mem, uint16_t at, uint16_t to)
{
    mem[at] = (uint8_t)(to >> 8);
    mem[at + 1u] = (uint8_t)to;
}

static void load_bus(host *h)
{
    const rl_vectrex_program *p = h->p;
    memset(h->mem + 0xE000u, 0xFF, VECTREX_SYS_SIZE);
    if (p->sys)
        memcpy(h->mem + 0xE000u, p->sys, VECTREX_SYS_SIZE);
    else {
        set_vector(h->mem, 0xFFF2u, 0xCBF2u);
        set_vector(h->mem, 0xFFF4u, 0xCBF2u);
        set_vector(h->mem, 0xFFF6u, 0xCBF5u);
        set_vector(h->mem, 0xFFF8u, 0xCBF8u);
        set_vector(h->mem, 0xFFFAu, 0xCBFBu);
        set_vector(h->mem, 0xFFFCu, 0xCBFBu);
    }
    if (p->banked_count == 0)
        for (uint32_t a = 0; a < 0x8000u; a++)
            h->mem[a] = vectrex_read(&h->m, (uint16_t)a, 0);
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

static int start(host *h)
{
    const rl_vectrex_program *p = h->p;
    if (rl_core_init(&guest, rl_m6809_cpu()) != 0)
        return -1;
    rl_units_reset();
    if (rl_units_register(p->units, p->unit_count) != 0)
        return -1;
    rl_m6809_set_miss(miss_fn);
    memset(h->blank_sys, 0xFF, sizeof h->blank_sys);
    h->mem = calloc(1, BUS);
    h->segs = malloc(SEG_CAP * sizeof *h->segs);
    if (!h->mem || !h->segs ||
        vectrex_init(&h->m, p->sys ? p->sys : h->blank_sys, VECTREX_SYS_SIZE, p->cart, p->cart_len, h->segs, SEG_CAP) != 0)
        return -1;
    load_bus(h);
    if (code_table(h) != 0 || vectrex_draw_init(&h->draw, PIC_W, PIC_H) != 0)
        return -1;
    h->sched = rl_sched_create(NULL);
    h->thread = rl_thread_alloc();
    if (!h->sched || !h->thread)
        return -1;
    h->thread->guest = h;
    h->ints = (rl_m6809_ints){.opaque = h, .pending = ints_pending};
    h->cpu = rl_sched_add_cpu(h->sched, 1);
    if (!h->cpu || rl_m6809_attach(h->cpu, h->thread, &h->ints) != 0)
        return -1;
    rl_sched_set_irq(h->cpu, irq_hook);
    rl_sched_route(h->sched, RL_M6809_LINE_IRQ, 0);
    h->ctx = h->thread->ctx;
    h->dev = (rl_device){.name = "vectrex", .catch_up = dev_catch_up, .read = dev_read, .write = dev_write,
                         .opaque = h, .line = RL_LINE_NONE};
    if (rl_sched_add_device(h->sched, &h->dev) != 0 || rl_sched_map(h->sched, 0, BUS, &h->dev, 0) != 0)
        return -1;
    h->ev = (rl_event){.fire = fire, .dev = &h->dev, .opaque = h};
#if !defined(__wasi__)
    if (h->want_audio)
        h->audio = rl_audio_open(AUDIO_RATE, 2);
    if (h->audio)
        rl_audio_pause(h->audio, false);
#endif
    h->next_frame = FRAME_CLOCKS;
    h->audio_at = AUDIO_DEADLINE;
    h->bad_ram = NO_ADDR;
    repost(h, 0);
    return 0;
}

static uint64_t boot_pc(host *h)
{
    const rl_vectrex_program *p = h->p;
    if (p->sys)
        return RL_M6809_ENTRY + RL_M6809_ENTRY_RESET;
    for (uint32_t i = 0; i < p->entry_count; i++)
        if (p->entries[i].bank == h->m.bank)
            return p->entries[i].addr;
    return p->entry_count ? p->entries[0].addr : 0u;
}

static int run_cpu(host *h, uint64_t pc)
{
    rl_ctx *c = h->ctx;
    rl_pending *pend = &rl_common(c)->pend;
    for (;;) {
        c->target = pc;
        rl_fn fn = find(h, pc);
        if (!fn)
            fn = rl_dispatch_find_ctx(c, pc);
        int result = fn ? (int)fn(c, h->mem) : missed(c, h->mem, (uint32_t)pc);
        if (pend->kind == RL_PEND_EXIT_PROCESS)
            return (int)pend->code;
        if (result == RL_OK)
            return 0;
        if (pend->kind != RL_PEND_REDIRECT)
            return (int)rl_stop_code(c, "Vectrex runner", "unexpected guest exit at 0x%05llx", (unsigned long long)pc);
        pc = pend->pc;
        pend->kind = RL_PEND_NONE;
        pend->sp = RL_SP_NONE;
    }
}

static int run_body(void *arg)
{
    host *h = arg;
#if !defined(__wasi__)
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb && !h->headless)
        h->win = rl_window_open_rgb(b, h->p->title && *h->p->title ? h->p->title : "relift", PIC_W, PIC_H);
#endif
    if (h->segments_path)
        h->segments_file = fopen(h->segments_path, "w");
    int code = 1;
    if ((h->segments_path && !h->segments_file) || start(h) != 0) {
        fprintf(stderr, "relift-vectrex: the machine did not start\n");
    } else {
#if defined(__wasi__)
        if (!h->headless && !next_pad(h))
            h->stop = true;
#endif
        rl_ports_script_frame(0);
        poll_ports(h, 0);
        sync_irq(h);
        rl_thread_bind(h->thread);
        rl_dispatch_view(h->ctx);
        if (!h->p->sys) {
            h->ctx->s = STACK_AT_BOOT;
            h->ctx->dp = DP_AT_BOOT;
        }
        rl_sched_run(h->cpu);
        code = h->stop ? 0 : run_cpu(h, boot_pc(h));
        rl_thread_bind(NULL);
    }
    if (h->stop_frames && h->frames >= h->stop_frames) {
        printf("frames %llu hash %016llx lit %u\n", (unsigned long long)h->frames, (unsigned long long)h->hash, h->lit);
        fflush(stdout);
    }
    if (h->segments_file)
        fclose(h->segments_file);
#if !defined(__wasi__)
    if (h->audio)
        rl_audio_close(h->audio);
#endif
    vectrex_draw_free(&h->draw);
    rl_sched_destroy(h->sched);
    rl_thread_free(h->thread);
    free(h->segs);
    free(h->mem);
    free(h->code);
#if !defined(__wasi__)
    if (h->win)
        b->close(h->win);
#endif
    return code;
}

int rl_vectrex_main(const rl_vectrex_program *p, int argc, char **argv)
{
    memset(&H, 0, sizeof H);
    H.p = p;
    H.want_audio = true;
    if (!rl_ports_declare(vectrex_ports, 2))
        return 1;
    rl_ports_bind_defaults();
    vectrex_draw_declare_settings();
    rl_settings_args(argc, argv);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless"))
            H.headless = true;
        else if (!strcmp(a, "--frames") && i + 1 < argc) {
            char *end = NULL;
            errno = 0;
            H.stop_frames = strtoull(argv[++i], &end, 10);
            if (argv[i][0] < '0' || argv[i][0] > '9' || *end || errno == ERANGE || !H.stop_frames) {
                fprintf(stderr, "relift-vectrex: --frames needs a positive number\n");
                return 2;
            }
        } else if (!strcmp(a, "--segments") && i + 1 < argc)
            H.segments_path = argv[++i];
        else if (!strcmp(a, "--ppm") && i + 1 < argc)
            H.ppm_path = argv[++i];
        else if (!strcmp(a, "--no-audio"))
            H.want_audio = false;
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-vectrex: unknown option %s\n", a);
            return 2;
        }
    }
    if (H.headless)
        rl_settings_set("video", "headless");
#if defined(__wasi__)
    if (!H.headless) {
        if (!rl_channel_open())
            return 1;
        rl_wasm_menu_start("vectrex", p->title && *p->title ? p->title : "Vectrex", argc, argv);
    }
    return run_body(&H);
#else
    rl_window_set_events(on_window, &H);
    int r = rl_window_main(run_body, &H);
    rl_window_set_events(NULL, NULL);
    return r;
#endif
}
