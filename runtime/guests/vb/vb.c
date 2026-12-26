/**
 * @file vb.c
 * @brief The Virtual Boy machine: the device of everything in the address
 * map that is not plain memory (VIP registers and the VIP memory above the
 * window's plain part, the VSU, the hardware control registers, the mirrors
 * of work RAM, cartridge RAM and ROM, and the addresses above 0x07FFFFFF the
 * CPU folds onto them), the timer, the stand-in frame schedule of the VIP and
 * the interrupt levels the V810 layer reads.
 *
 * The timer counts down from its reload value once per 100 us (20 us with
 * TCR bit 4) while TCR bit 0 is set; at zero it sets ZSTAT and starts again
 * from the reload value, and requests level 1 while TCR bit 3 and ZSTAT are
 * set, until ZCLR is written. The VIP requests level 4 while INTPND and
 * INTENB share a bit. Sources: Planet Virtual Boy's Sacred Tech Scroll, facts
 * only. All of it is relift's own code.
 */
#include "vb.h"

#include <stdlib.h>
#include <string.h>

static const rl_guest_desc g_vb = {
    .name = "vb",
    .page_size = 0x1000,
    .address_bits = 34,
    .tick_hz = VB_HZ,
};

const rl_guest_desc *rl_vb_guest(void) { return &g_vb; }

rl_vb *rl_vb_of(rl_ctx *c)
{
    struct rl_thread *t = rl_common(c)->thread;
    return t ? t->guest : NULL;
}

int rl_vb_level(const rl_vb *h)
{
    if (h->vip[VB_VIP_INTPND / 2] & h->vip[VB_VIP_INTENB / 2])
        return VB_LEVEL_VIP;
    if ((h->tcr & (VB_TCR_ZSTAT | VB_TCR_INT)) == (VB_TCR_ZSTAT | VB_TCR_INT))
        return VB_LEVEL_TIMER;
    return -1;
}

static void update(rl_vb *h)
{
    if (h->ctx)
        rl_v810_update(h->ctx);
}

static uint32_t timer_period(const rl_vb *h) { return h->tcr & VB_TCR_FAST ? VB_TIMER_FAST : VB_TIMER_SLOW; }

static uint16_t timer_now(const rl_vb *h, uint64_t now)
{
    if (!(h->tcr & VB_TCR_ENABLE))
        return h->timer_count;
    if (now >= h->timer_next)
        return 0;
    uint64_t left = (h->timer_next - now + timer_period(h) - 1u) / timer_period(h);
    return (uint16_t)(left > 0xFFFFu ? 0xFFFFu : left);
}

static void timer_arm(rl_vb *h, uint64_t now, uint16_t count)
{
    rl_sched_cancel(h->sched, &h->timer_ev);
    h->timer_count = count;
    if (!(h->tcr & VB_TCR_ENABLE))
        return;
    uint64_t steps = count ? count : 0x10000u;
    h->timer_next = now + steps * timer_period(h);
    rl_sched_post(h->sched, &h->timer_ev, h->timer_next);
}

static void timer_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_vb *h = e->opaque;
    h->timer_zeros++;
    h->tcr |= VB_TCR_ZSTAT;
    timer_arm(h, when, h->timer_reload);
    update(h);
}

static void vip_raise(rl_vb *h, uint16_t bits)
{
    h->vip[VB_VIP_INTPND / 2] |= bits;
    update(h);
}

static void vip_post(rl_vb *h)
{
    static const uint32_t at[4] = {0, VB_LFB_CYCLES, VB_XP_CYCLES, VB_RFB_CYCLES};
    unsigned next = (h->phase + 1u) & 3u;
    uint64_t when = h->frame_tick + (next ? at[next] : VB_FRAME_CYCLES);
    rl_sched_post(h->sched, &h->vip_ev, when);
}

void rl_vb_sound_sync(rl_vb *h, uint64_t now)
{
    if (now > h->vsu_tick) {
        vb_vsu_run(&h->vsu, now - h->vsu_tick);
        h->vsu_tick = now;
    }
}

static void frame_start(rl_vb *h, uint64_t when)
{
    rl_vb_sound_sync(h, when);
    h->frame_tick = when;
    h->frames++;
    uint16_t bits = VB_VIP_FRAMESTART;
    unsigned cyc = h->vip[VB_VIP_FRMCYC / 2] & 0xFu;
    if (h->game_frames++ >= cyc) {
        h->game_frames = 0;
        bits |= VB_VIP_GAMESTART;
        h->xp_busy = (h->vip[VB_VIP_XPCTRL / 2] & 0x0002u) != 0;
    }
    vip_raise(h, bits);
    if (h->on_frame)
        h->on_frame(h);
    if (h->stop_frames && h->frames >= h->stop_frames) {
        h->stop = true;
        if (h->ctx)
            rl_v810_wake(h->ctx);
        if (h->cpu)
            rl_sched_break(h->cpu);
    }
}

static void vip_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_vb *h = e->opaque;
    h->phase = (h->phase + 1u) & 3u;
    switch (h->phase) {
    case 0: frame_start(h, when); break;
    case 1: vip_raise(h, VB_VIP_LFBEND); break;
    case 2:
        if (h->xp_busy) {
            h->xp_busy = false;
            vip_raise(h, VB_VIP_XPEND);
        }
        break;
    default: vip_raise(h, VB_VIP_RFBEND); break;
    }
    vip_post(h);
}

static uint16_t vip_read(const rl_vb *h, uint32_t off)
{
    switch (off) {
    case VB_VIP_DPSTTS: return (uint16_t)((h->vip[VB_VIP_DPCTRL / 2] & 0x0302u) | 0x0040u);
    case VB_VIP_XPSTTS: {
        uint16_t v = (uint16_t)(h->vip[VB_VIP_XPCTRL / 2] & 0x0002u);
        if (h->xp_busy)
            v |= 0x0004u;
        return v;
    }
    case VB_VIP_VER: return 2;
    default: return h->vip[(off / 2) & 0x3Fu];
    }
}

static void vip_write(rl_vb *h, uint32_t off, uint16_t v)
{
    switch (off) {
    case VB_VIP_INTPND: break;
    case VB_VIP_INTCLR:
        h->vip[VB_VIP_INTPND / 2] &= (uint16_t)~v;
        update(h);
        break;
    case VB_VIP_INTENB:
        h->vip[VB_VIP_INTENB / 2] = (uint16_t)(v & 0xE01Fu);
        update(h);
        break;
    case VB_VIP_XPCTRL:
        h->vip[VB_VIP_XPCTRL / 2] = v;
        if (v & 0x0001u) {
            h->vip[VB_VIP_INTPND / 2] &= (uint16_t)~(VB_VIP_XPEND | 0x8000u);
            h->xp_busy = false;
            update(h);
        }
        break;
    case VB_VIP_DPCTRL:
        h->vip[VB_VIP_DPCTRL / 2] = v;
        if (v & 0x0001u) {
            h->vip[VB_VIP_INTPND / 2] &= (uint16_t)~(VB_VIP_LFBEND | VB_VIP_RFBEND | VB_VIP_GAMESTART |
                                                     VB_VIP_FRAMESTART | 0x0001u);
            update(h);
        }
        break;
    default: h->vip[(off / 2) & 0x3Fu] = v; break;
    }
}

static uint8_t hw_read(rl_vb *h, uint32_t off, uint64_t now)
{
    switch (off & 0x3Cu) {
    case VB_HW_CCR: return (uint8_t)(h->ccr | 0x69u);
    case VB_HW_CCSR: return (uint8_t)(h->ccsr | 0x60u);
    case VB_HW_CDTR: return h->cdtr;
    case VB_HW_CDRR: return h->cdrr;
    case VB_HW_SDLR: return (uint8_t)(h->pad | 0x0002u);
    case VB_HW_SDHR: return (uint8_t)(h->pad >> 8);
    case VB_HW_TLR: return (uint8_t)timer_now(h, now);
    case VB_HW_THR: return (uint8_t)(timer_now(h, now) >> 8);
    case VB_HW_TCR: return (uint8_t)((h->tcr & (VB_TCR_ENABLE | VB_TCR_ZSTAT | VB_TCR_INT | VB_TCR_FAST)) | 0xE4u);
    case VB_HW_WCR: return (uint8_t)(h->wcr | 0xFCu);
    case VB_HW_SCR: return (uint8_t)((h->scr & 0x84u) | 0x4Cu);
    default: return 0;
    }
}

static void hw_write(rl_vb *h, uint32_t off, uint8_t v, uint64_t now)
{
    switch (off & 0x3Cu) {
    case VB_HW_CCR: h->ccr = (uint8_t)(v & 0x94u); break;
    case VB_HW_CCSR: h->ccsr = (uint8_t)(v & 0x9Fu); break;
    case VB_HW_CDTR: h->cdtr = v; break;
    case VB_HW_TLR:
    case VB_HW_THR:
        if ((off & 0x3Cu) == VB_HW_TLR)
            h->timer_reload = (uint16_t)((h->timer_reload & 0xFF00u) | v);
        else
            h->timer_reload = (uint16_t)((h->timer_reload & 0x00FFu) | (uint16_t)((unsigned)v << 8));
        timer_arm(h, now, h->timer_reload);
        break;
    case VB_HW_TCR: {
        uint16_t count = timer_now(h, now);
        uint8_t old = h->tcr;
        uint8_t keep = (uint8_t)(h->tcr & VB_TCR_ZSTAT);
        if (v & VB_TCR_ZCLR || !(v & VB_TCR_INT))
            keep = 0;
        h->tcr = (uint8_t)((v & (VB_TCR_ENABLE | VB_TCR_INT | VB_TCR_FAST)) | keep);
        bool on = (h->tcr & VB_TCR_ENABLE) != 0;
        if (on && !(old & VB_TCR_ENABLE))
            timer_arm(h, now, h->timer_count ? h->timer_count : h->timer_reload);
        else if (on && ((old ^ h->tcr) & VB_TCR_FAST))
            timer_arm(h, now, count);
        else if (!on) {
            rl_sched_cancel(h->sched, &h->timer_ev);
            h->timer_count = count;
        }
        update(h);
        break;
    }
    case VB_HW_WCR: h->wcr = (uint8_t)(v & 0x03u); break;
    case VB_HW_SCR: h->scr = (uint8_t)(v & 0x85u); break;
    default: break;
    }
}

static uint8_t *plain(rl_vb *h, uint32_t a)
{
    if (a < VB_VRAM_SIZE || (a >= VB_WRAM && a < VB_WRAM + VB_ROM_WINDOW))
        return h->mem + (a < VB_VRAM_SIZE ? a : VB_WRAM + (a & (VB_WRAM_SIZE - 1u)));
    if (a >= VB_SRAM && a < VB_SRAM + VB_ROM_WINDOW)
        return h->mem + VB_SRAM + (a & (VB_SRAM_SIZE - 1u));
    if (a >= VB_ROM)
        return h->mem + a;
    uint32_t v = a & 0x7FFFFu;
    if (a < 0x01000000u && v < VB_VIP_REGS)
        return h->mem + v;
    if (a < 0x01000000u && v >= 0x78000u)
        return h->mem + 0x6000u + ((v - 0x78000u) >> 13) * 0x8000u + (v & 0x1FFFu);
    return NULL;
}

static uint8_t read8(rl_vb *h, uint32_t a, uint64_t now)
{
    a &= VB_ADDR_MASK;
    if (a < 0x01000000u && (a & 0x7FFFFu) >= VB_VIP_REGS && (a & 0x7FFFFu) < VB_VIP_REGS + 0x80u) {
        uint16_t v = vip_read(h, (a & 0x7Eu));
        return (uint8_t)(a & 1u ? v >> 8 : v);
    }
    if (a >= 0x01000000u && a < VB_HW)
        return vb_vsu_read(&h->vsu, a);
    if (a >= VB_HW && a < 0x03000000u)
        return hw_read(h, a & 0xFFu, now);
    uint8_t *p = plain(h, a);
    return p ? *p : 0;
}

static void write8(rl_vb *h, uint32_t a, uint8_t v, uint64_t now)
{
    a &= VB_ADDR_MASK;
    if (a >= 0x01000000u && a < VB_HW) {
        rl_vb_sound_sync(h, now);
        if (h->on_vsu_write && !(a & 3u))
            h->on_vsu_write(h, h->vsu.tick, a & 0x7FFu, v);
        vb_vsu_write(&h->vsu, a, v);
        return;
    }
    if (a >= VB_HW && a < 0x03000000u) {
        hw_write(h, a & 0xFFu, v, now);
        return;
    }
    if (a >= VB_ROM)
        return;
    uint8_t *p = plain(h, a);
    if (!p || *p == v)
        return;
    if (a >= VB_SRAM)
        h->sram_writes++;
    *p = v;
}

static bool vip_reg(uint32_t a)
{
    a &= VB_ADDR_MASK;
    return a < 0x01000000u && (a & 0x7FFFFu) >= VB_VIP_REGS && (a & 0x7FFFFu) < VB_VIP_REGS + 0x80u;
}

uint32_t rl_vb_read(rl_vb *h, uint32_t addr, unsigned size, uint64_t now)
{
    if (vip_reg(addr) && size >= 2) {
        uint32_t v = vip_read(h, addr & 0x7Eu);
        if (size == 4)
            v |= (uint32_t)vip_read(h, (addr + 2u) & 0x7Eu) << 16;
        return v;
    }
    uint32_t v = 0;
    for (unsigned i = 0; i < size; i++)
        v |= (uint32_t)read8(h, addr + i, now) << (8u * i);
    return v;
}

void rl_vb_write(rl_vb *h, uint32_t addr, unsigned size, uint32_t value, uint64_t now)
{
    if (vip_reg(addr)) {
        if (size == 1) {
            uint32_t off = addr & 0x7Eu;
            uint16_t old = vip_read(h, off);
            value = addr & 1u ? (old & 0x00FFu) | (value & 0xFFu) << 8 : (old & 0xFF00u) | (value & 0xFFu);
        }
        vip_write(h, addr & 0x7Eu, (uint16_t)value);
        if (size == 4)
            vip_write(h, (addr + 2u) & 0x7Eu, (uint16_t)(value >> 16));
        return;
    }
    for (unsigned i = 0; i < size; i++)
        write8(h, addr + i, (uint8_t)(value >> (8u * i)), now);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    return rl_vb_read(d->opaque, (uint32_t)addr, size > 4 ? 4 : size, now);
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    rl_vb_write(d->opaque, (uint32_t)addr, size > 4 ? 4 : size, (uint32_t)value, now);
}

static int ints_level(void *o) { return rl_vb_level(o); }

static uint32_t ints_mem_read(void *o, uint32_t addr)
{
    rl_vb *h = o;
    return rl_vb_read(h, addr, 4, rl_sched_now(h->cpu));
}

static void ints_mem_write(void *o, uint32_t addr, uint32_t value)
{
    rl_vb *h = o;
    rl_vb_write(h, addr, 4, value, rl_sched_now(h->cpu));
}

static void ints_ack(void *o, unsigned kind, unsigned level)
{
    rl_vb *h = o;
    if (kind == RL_V810_ENTRY_INTERRUPT) {
        h->irqs[level & 15u]++;
        if (h->on_irq)
            h->on_irq(h, level & 15u, rl_sched_now(h->cpu));
    }
}

static uint64_t irq_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    rl_vb *h = rl_vb_of(c);
    if (h && h->stop) {
        (void)rl_pend_exit_process(c, 0);
        return RL_IRQ_REDIRECT;
    }
    return rl_v810_irq_hook()(c, mem, next);
}

#define WIN (UINT64_C(1) << RL_CODE_WIN_SHIFT)
#define WINDOWS_MAX 64u

int rl_vb_register(const rl_unit *const *units, uint32_t count)
{
    uint64_t wins[WINDOWS_MAX];
    uint32_t n = 0;
    for (uint32_t k = 0; k < count; k++)
        for (uint32_t i = 0; units[k] && i < units[k]->fn_count; i++) {
            uint64_t w = units[k]->fns[i].guest_addr / WIN;
            uint32_t j = 0;
            while (j < n && wins[j] != w)
                j++;
            if (j == n) {
                if (n == WINDOWS_MAX)
                    return -1;
                wins[n++] = w;
            }
        }
    uint64_t ranges[2 * WINDOWS_MAX];
    for (uint32_t j = 0; j < n; j++) {
        ranges[2 * j] = wins[j] * WIN;
        ranges[2 * j + 1] = (wins[j] + 1u) * WIN;
    }
    return rl_units_register_windows(ranges, n, units, count, NULL);
}

static int map_ranges(rl_vb *h)
{
    static const uint64_t ranges[][2] = {
        {VB_VRAM_SIZE, VB_WRAM},
        {VB_WRAM + VB_WRAM_SIZE, VB_ROM},
        {VB_ROM, UINT64_C(0x100000000)},
    };
    for (size_t i = 0; i < sizeof ranges / sizeof ranges[0]; i++)
        if (rl_sched_map(h->sched, ranges[i][0], ranges[i][1] - ranges[i][0], &h->dev, 0) != 0)
            return -1;
    return 0;
}

int rl_vb_init(rl_vb *h, const uint8_t *rom, size_t len)
{
    memset(h, 0, sizeof *h);
    if (len < 0x400u || len > VB_ROM_WINDOW || (len & (len - 1u)))
        return -1;
    vb_vsu_reset(&h->vsu);
    h->mem = calloc(1, VB_WINDOW);
    if (!h->mem)
        goto fail;
    for (size_t at = 0; at < VB_ROM_WINDOW; at += len)
        memcpy(h->mem + VB_ROM + at, rom, len);
    h->sched = rl_sched_create(NULL);
    h->thread = rl_thread_alloc();
    if (!h->sched || !h->thread)
        goto fail;
    h->thread->guest = h;
    h->cpu = rl_sched_add_cpu(h->sched, 1);
    h->ints = (rl_v810_ints){
        .opaque = h, .level = ints_level, .ack = ints_ack, .mem_read = ints_mem_read, .mem_write = ints_mem_write};
    if (!h->cpu || rl_v810_attach(h->cpu, h->thread, &h->ints) != 0)
        goto fail;
    rl_sched_set_irq(h->cpu, irq_hook);
    h->ctx = h->thread->ctx;
    rl_v810_reset(h->ctx, VB_PIR);
    h->ctx->icache = &h->icache;
    h->dev = (rl_device){.name = "vb", .read = dev_read, .write = dev_write, .opaque = h, .line = RL_LINE_NONE};
    if (rl_sched_add_device(h->sched, &h->dev) != 0 || map_ranges(h) != 0)
        goto fail;
    h->vip_ev = (rl_event){.fire = vip_fire, .opaque = h};
    h->timer_ev = (rl_event){.fire = timer_fire, .opaque = h};
    h->phase = 3;
    rl_sched_post(h->sched, &h->vip_ev, 0);
    rl_dispatch_view(h->ctx);
    return 0;
fail:
    rl_vb_free(h);
    return -1;
}

int rl_vb_run(rl_vb *h)
{
    rl_thread_bind(h->thread);
    rl_dispatch_view(h->ctx);
    rl_sched_run(h->cpu);
    return rl_v810_run(h->ctx, h->mem, VB_RESET);
}

void rl_vb_free(rl_vb *h)
{
    if (h->sched)
        rl_sched_destroy(h->sched);
    if (h->thread)
        rl_thread_free(h->thread);
    free(h->mem);
    memset(h, 0, sizeof *h);
}
