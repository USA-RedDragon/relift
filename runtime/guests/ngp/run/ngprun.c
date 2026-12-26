/**
 * @file ngprun.c
 * @brief The Neo Geo Pocket machine bound to the device scheduler and the
 * TLCS-900/H layer: one device for the I/O page, the video chip and the
 * writes to the flash and the BIOS area; one event at the machine's next
 * change; the machine's sources as the CPU layer's pending list; the clock
 * gear as the CPU's ratio; the frame loop with the picture, audio and input.
 */
#include "ngprun.h"

#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "tlcs900h.h"

#define SOURCES 32u
#define AUDIO_CHUNK 512u

static const rl_guest_desc guest = {
    .name = "ngp", .page_size = 0x1000, .address_bits = 26, .tick_hz = NGP_HZ};

const rl_guest_desc *rl_ngp_guest(void) { return &guest; }

rl_ngp *rl_ngp_of(rl_ctx *c)
{
    struct rl_thread *t = rl_common(c)->thread;
    return t ? t->guest : NULL;
}

static void repost(rl_ngp *h)
{
    rl_sched_post(h->sched, &h->ev, ngp_next_event(&h->m));
}

static uint32_t gear_ratio(unsigned gear) { return 1u << (gear > 4 ? 4 : gear); }

uint64_t rl_ngp_byte_time(const rl_ngp *h, uint32_t addr, uint32_t i, uint64_t now)
{
    unsigned e = h->m.speed[(addr & 0xFFFFFFu) >> 8];
    uint32_t cycle = !(e & NGP_BUS_WORD) ? i : (addr & 1u) ? (i + 1u) / 2u : i / 2u;
    return now + (uint64_t)cycle * (e & 0x7Fu) * gear_ratio(h->m.gear);
}

static void dev_catch_up(rl_device *d, uint64_t from, uint64_t to)
{
    (void)from;
    rl_ngp *h = d->opaque;
    ngp_catch_up(&h->m, to);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    rl_ngp *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint64_t)ngp_bus_read(&h->m, (uint32_t)(addr + i), rl_ngp_byte_time(h, (uint32_t)addr, i, now)) << (8 * i);
    repost(h);
    return v;
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    rl_ngp *h = d->opaque;
    for (uint32_t i = 0; i < size; i++)
        ngp_bus_write(&h->m, (uint32_t)(addr + i), (uint8_t)(value >> (8 * i)), rl_ngp_byte_time(h, (uint32_t)addr, i, now),
                      false);
    repost(h);
}

static uint64_t dev_peek(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    rl_ngp *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++) {
        uint32_t a = (uint32_t)(addr + i) & 0xFFFFFFu;
        v |= (uint64_t)(a <= 0xFFu ? h->m.io[a] : h->mem[a]) << (8 * i);
    }
    return v;
}

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_ngp *h = e->opaque;
    ngp_catch_up(&h->m, when);
    repost(h);
}

/**
 * @brief A frame-limit stop must wake even a masked HALT. The wake source exists only while halted;
 * irq_hook exits before interrupt acceptance, so it never enters a guest vector or starts DMA.
 */
static unsigned pending(void *opaque, rl_tlcs900h_source *out, unsigned max)
{
    rl_ngp *h = opaque;
    if (h->stop && h->ctx && h->ctx->halted && max) {
        out[0] = (rl_tlcs900h_source){0, 0, RL_TLCS900H_SRC_NMI};
        return 1;
    }
    ngp_request req[SOURCES];
    unsigned n = ngp_pending(&h->m, req, max < SOURCES ? max : SOURCES);
    for (unsigned i = 0; i < n; i++)
        out[i] = (rl_tlcs900h_source){req[i].vector, req[i].level,
                                      (uint8_t)((req[i].nmi ? RL_TLCS900H_SRC_NMI : 0) | (req[i].no_dma ? RL_TLCS900H_SRC_NO_DMA : 0))};
    return n;
}

static void ack(void *opaque, uint8_t vector) { ngp_ack(&((rl_ngp *)opaque)->m, vector); }

static void dma_end(void *opaque, unsigned ch) { ngp_dma_end(&((rl_ngp *)opaque)->m, ch); }

static uint32_t bus_read(void *opaque, uint32_t addr, unsigned size)
{
    rl_ngp *h = opaque;
    uint32_t v = 0;
    uint64_t now = rl_sched_now(h->cpu);
    for (unsigned i = 0; i < size; i++) {
        uint32_t a = (addr + i) & 0xFFFFFFu;
        v |= (uint32_t)(ngp_is_device(a, false) ? ngp_bus_read(&h->m, a, rl_ngp_byte_time(h, addr, i, now)) : h->mem[a])
             << (8 * i);
    }
    return v;
}

static void bus_write(void *opaque, uint32_t addr, unsigned size, uint32_t value)
{
    rl_ngp *h = opaque;
    uint64_t now = rl_sched_now(h->cpu);
    for (unsigned i = 0; i < size; i++) {
        uint32_t a = (addr + i) & 0xFFFFFFu;
        if (ngp_is_device(a, true))
            ngp_bus_write(&h->m, a, (uint8_t)(value >> (8 * i)), rl_ngp_byte_time(h, addr, i, now), false);
        else
            h->mem[a] = (uint8_t)(value >> (8 * i));
    }
}

static void on_irq(void *user)
{
    rl_ngp *h = user;
    if (h->ctx)
        rl_tlcs900h_update(h->ctx);
}

static void on_dmav(void *user, unsigned ch, uint8_t vector)
{
    rl_ngp *h = user;
    if (h->ctx)
        rl_tlcs900h_set_dmav(h->ctx, ch, vector);
}

static void on_gear(void *user, unsigned gear)
{
    rl_ngp *h = user;
    if (h->cpu)
        rl_sched_set_ratio(h->cpu, gear_ratio(gear));
}

static void drain_audio(rl_ngp *h)
{
    ngp_t6w28_sample s[AUDIO_CHUNK];
    int16_t pcm[2 * AUDIO_CHUNK];
    size_t n;
    while ((n = ngp_t6w28_drain(&h->m.psg, s, AUDIO_CHUNK)) > 0) {
        h->audio_frames += n;
        if (h->on_audio)
            h->on_audio(h, s, n);
        if (!h->audio)
            continue;
        for (size_t i = 0; i < n; i++) {
            pcm[2 * i] = (int16_t)(s[i].left * 32767.0);
            pcm[2 * i + 1] = (int16_t)(s[i].right * 32767.0);
        }
        rl_audio_write(h->audio, pcm, (uint32_t)n);
    }
}

static void frame_flush(rl_ngp *h)
{
    if (!h->frame_due)
        return;
    uint64_t frame = h->frame_due - 1u;
    h->frame_due = 0;
    if (h->on_frame && h->on_frame(h, frame))
        h->stop = true;
    if (h->stop && h->cpu)
        rl_sched_break(h->cpu);
}

static void on_frame(void *user, uint64_t frame)
{
    rl_ngp *h = user;
    if (h->frame_due) {
        h->frame_overlap = true;
        h->stop = true;
        if (h->ctx && h->ctx->halted)
            rl_tlcs900h_update(h->ctx);
        return;
    }
    ngp_picture(&h->m, h->picture);
    drain_audio(h);
    if (h->ports)
        rl_ports_script_frame(frame + 1u);
    if (!h->on_frame)
        return;
    h->frame_due = frame + 1u;
    if (h->ctx && h->ctx->halted) {
        frame_flush(h);
        if (h->stop)
            rl_tlcs900h_update(h->ctx);
    }
}

extern const rl_port_decl rl_ngp_ports[];
extern const uint32_t rl_ngp_ports_count;

static const char *const pad_ids[8] = {"up", "down", "left", "right", "a", "b", "option", "power"};

static uint32_t read_ports(void *user)
{
    rl_ngp *h = user;
    static const uint32_t bits[8] = {NGP_BUTTON_UP, NGP_BUTTON_DOWN, NGP_BUTTON_LEFT, NGP_BUTTON_RIGHT,
                                     NGP_BUTTON_A,  NGP_BUTTON_B,    NGP_BUTTON_OPTION, NGP_BUTTON_POWER};
    uint32_t b = 0;
    for (unsigned i = 0; i < 8; i++)
        if (rl_ports_read(h->controls[i]) >= 0.5f)
            b |= bits[i];
    return b;
}

static uint64_t irq_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    rl_ngp *h = rl_ngp_of(c);
    if (h && h->frame_overlap) {
        h->frame_due = 0;
        (void)rl_guest_fatal(c, "ngp", "two frame edges without a CPU boundary");
        return RL_IRQ_REDIRECT;
    }
    if (h)
        frame_flush(h);
    if (h && h->stop) {
        (void)rl_pend_exit_process(c, 0);
        return RL_IRQ_REDIRECT;
    }
    bool rep = c->rep != 0;
    uint64_t pc = rl_tlcs900h_irq_hook()(c, mem, next);
    if (h && rep && pc >= RL_TLCS900H_ENTRY && pc < RL_TLCS900H_ENTRY + RL_TLCS900H_ENTRIES)
        h->repeat_irqs++;
    return pc;
}

static int map_ranges(rl_ngp *h)
{
    static const struct {
        uint32_t at, size;
    } ranges[] = {
        {0x000000, 0x100},           {NGP_KGE_BASE, NGP_KGE_SIZE},   {NGP_CART0_BASE, 0x200000},
        {NGP_CART1_BASE, 0x200000},  {NGP_BIOS_BASE, NGP_BIOS_SIZE},
    };
    for (size_t i = 0; i < sizeof ranges / sizeof ranges[0]; i++)
        if (rl_sched_map(h->sched, ranges[i].at, ranges[i].size, &h->dev, 0) != 0)
            return -1;
    return 0;
}

int rl_ngp_init(rl_ngp *h, const ngp_config *cfg, const rl_ngp_options *opt)
{
    rl_ngp_options none = {0};
    if (!opt)
        opt = &none;
    memset(h, 0, sizeof *h);
    h->mem = calloc(1, NGP_MEM_SIZE);
    if (!h->mem || ngp_init(&h->m, h->mem, cfg) != 0)
        goto fail;
    h->m.user = h;
    h->m.on_irq = on_irq;
    h->m.on_dmav = on_dmav;
    h->m.on_gear = on_gear;
    h->m.on_frame = on_frame;
    h->sched = rl_sched_create(NULL);
    h->thread = rl_thread_alloc();
    if (!h->sched || !h->thread)
        goto fail;
    h->thread->guest = h;
    h->cpu = rl_sched_add_cpu(h->sched, gear_ratio(h->m.gear));
    h->ints = (rl_tlcs900h_ints){
        .opaque = h,
        .pending = pending,
        .ack = ack,
        .dma_end = dma_end,
        .read = bus_read,
        .write = bus_write,
        .speed = h->m.speed};
    if (!h->cpu || rl_tlcs900h_attach(h->cpu, h->thread, &h->ints) != 0)
        goto fail;
    rl_sched_set_irq(h->cpu, irq_hook);
    h->ctx = h->thread->ctx;
    h->dev = (rl_device){.name = "ngp", .catch_up = dev_catch_up, .read = dev_read, .write = dev_write,
                         .opaque = h, .line = RL_LINE_NONE, .peek = dev_peek};
    if (rl_sched_add_device(h->sched, &h->dev) != 0 || map_ranges(h) != 0)
        goto fail;
    h->ev = (rl_event){.fire = fire, .dev = &h->dev, .opaque = h};
    if (rl_dispatch_reserve(NGP_RAM_BASE, RL_TLCS900H_ENTRY + RL_TLCS900H_ENTRIES) != 0 || rl_ngp_bios_install(h) != 0)
        goto fail;
    if (opt->ports) {
        if (!rl_ports_declare(rl_ngp_ports, rl_ngp_ports_count))
            goto fail;
        for (unsigned i = 0; i < 8; i++)
            h->controls[i] = rl_ports_find("p1", pad_ids[i]);
        h->ports = true;
        h->m.input = read_ports;
        h->m.input_user = h;
    }
    if (opt->audio)
        h->audio = rl_audio_open(NGP_HZ / NGP_T6W28_DIV, 2);
    rl_dispatch_view(h->ctx);
    rl_ngp_bios_boot(h, opt->language);
    repost(h);
    return 0;
fail:
    rl_ngp_free(h);
    return -1;
}

int rl_ngp_run(rl_ngp *h)
{
    uint32_t entry = (uint32_t)h->mem[NGP_CART0_BASE + 0x1C] | (uint32_t)h->mem[NGP_CART0_BASE + 0x1D] << 8 |
                     (uint32_t)h->mem[NGP_CART0_BASE + 0x1E] << 16;
    rl_thread_bind(h->thread);
    rl_dispatch_view(h->ctx);
    rl_sched_run(h->cpu);
    int r = rl_tlcs900h_run(h->ctx, h->mem, entry);
    if (h->frame_due)
        return rl_guest_fatal(h->ctx, "ngp", "run ended before the frame's CPU boundary");
    drain_audio(h);
    return r;
}

void rl_ngp_free(rl_ngp *h)
{
    if (h->audio)
        rl_audio_close(h->audio);
    if (h->sched)
        rl_sched_destroy(h->sched);
    if (h->thread)
        rl_thread_free(h->thread);
    free(h->mem);
    memset(h, 0, sizeof *h);
}
