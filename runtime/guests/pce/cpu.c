/**
 * @file cpu.c
 * @brief The PC Engine machine on the device scheduler and the HuC6280
 * layer: the physical memory lifted code runs with, the device behind its
 * I/O accesses, the wake event, the interrupt lines, the CSL/CSH clock and
 * dispatch by the bank a page shows (cpu.h).
 */
#include "cpu.h"

#include <stdlib.h>
#include <string.h>

#define BANK_SIZE 0x2000u
#define ROM_BANKS 0x80u
#define BANK_IO 0xFFu
#define BANK_RAM 0xF8u
#define BANK_RAM_LAST 0xFBu

static const uint8_t g_pend_lines[3][2] = {{RL_MOS6502_PEND_TIMER, RL_MOS6502_LINE_TIMER},
                                           {RL_MOS6502_PEND_IRQ, RL_MOS6502_LINE_IRQ},
                                           {RL_MOS6502_PEND_IRQ2, RL_MOS6502_LINE_IRQ2}};

static uint64_t now_of(pce_cpu *h) { return rl_sched_now(h->cpu); }

static void speed(pce_cpu *h)
{
    uint8_t spd = h->ctx->spd ? 1u : 0u;
    if (spd == h->spd)
        return;
    h->spd = spd;
    h->speed_changes++;
    rl_sched_set_ratio(h->cpu, spd ? RL_HUC6280_CLOCKS_FAST : RL_HUC6280_CLOCKS_SLOW);
}

static void lines_at(pce_cpu *h, uint64_t now)
{
    uint8_t p = pce_pending(h->m, now);
    for (unsigned i = 0; i < 3; i++) {
        uint8_t bit = g_pend_lines[i][0];
        if ((p & bit) == (h->pend & bit))
            continue;
        if (p & bit)
            rl_sched_raise(h->sched, g_pend_lines[i][1]);
        else
            rl_sched_lower(h->sched, g_pend_lines[i][1]);
    }
    h->pend = p;
}

static void lines(pce_cpu *h) { lines_at(h, now_of(h)); }

static void repost(pce_cpu *h)
{
    uint64_t next = pce_next_event(h->m);
    if (next == UINT64_MAX) {
        rl_sched_cancel(h->sched, &h->wake);
        return;
    }
    uint64_t now = now_of(h);
    rl_sched_post(h->sched, &h->wake, next > now ? next : now + 1u);
}

static void wake(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    pce_cpu *h = e->opaque;
    h->wakes++;
    lines_at(h, when);
    uint64_t next = pce_next_event(h->m);
    if (next != UINT64_MAX)
        rl_sched_post(h->sched, &h->wake, next > when ? next : when + 1u);
}

void pce_cpu_map_rom(pce_cpu *h)
{
    pce_machine *m = h->m;
    for (unsigned b = 0; b < ROM_BANKS; b++) {
        size_t r = pce_rom_bank(m, (uint8_t)b);
        uint8_t *dst = h->mem + (size_t)b * BANK_SIZE;
        if (r < m->rom_banks)
            memcpy(dst, m->rom + r * BANK_SIZE, BANK_SIZE);
        else
            memset(dst, 0xFF, BANK_SIZE);
    }
    h->sf2_window = m->sf2_window;
}

static uint32_t ram_at(const pce_cpu *h, uint32_t addr)
{
    return PCE_RAM_BASE + ((addr - PCE_RAM_BASE) & (h->m->ram_size - 1u));
}

static void stall(pce_cpu *h)
{
    uint32_t w = h->m->stall;
    if (!w)
        return;
    h->stalls += w;
    rl_sched_stall(h->cpu, w);
}

static uint8_t read_byte(pce_cpu *h, uint32_t addr)
{
    uint32_t bank = addr >> 13;
    if (bank < ROM_BANKS)
        return h->mem[addr];
    if (bank >= BANK_RAM && bank <= BANK_RAM_LAST)
        return h->mem[ram_at(h, addr)];
    if (bank != BANK_IO)
        return 0xFF;
    uint8_t v = pce_read(h->m, now_of(h), addr);
    stall(h);
    return v;
}

static void write_byte(pce_cpu *h, uint32_t addr, uint8_t v)
{
    uint32_t bank = addr >> 13;
    if (bank < ROM_BANKS) {
        pce_write(h->m, now_of(h), addr, v);
        if (h->m->sf2_window != h->sf2_window)
            pce_cpu_map_rom(h);
        return;
    }
    if (bank >= BANK_RAM && bank <= BANK_RAM_LAST) {
        h->mem[ram_at(h, addr)] = v;
        return;
    }
    if (bank != BANK_IO)
        return;
    pce_write(h->m, now_of(h), addr, v);
    stall(h);
}

static void after_access(pce_cpu *h)
{
    uint8_t before = h->pend;
    lines(h);
    if (before != h->pend)
        rl_sched_break(h->cpu);
    repost(h);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    pce_cpu *h = d->opaque;
    speed(h);
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint64_t)read_byte(h, (uint32_t)(addr + i) & (PCE_PHYS_SIZE - 1u)) << (8 * i);
    after_access(h);
    return v;
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    (void)now;
    pce_cpu *h = d->opaque;
    speed(h);
    for (uint32_t i = 0; i < size; i++)
        write_byte(h, (uint32_t)(addr + i) & (PCE_PHYS_SIZE - 1u), (uint8_t)(value >> (8 * i)));
    after_access(h);
}

static uint64_t dev_peek(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    pce_cpu *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++) {
        uint32_t a = (uint32_t)(addr + i) & (PCE_PHYS_SIZE - 1u);
        uint32_t bank = a >> 13;
        uint8_t b = 0xFF;
        if (bank < ROM_BANKS)
            b = h->mem[a];
        else if (bank >= BANK_RAM && bank <= BANK_RAM_LAST)
            b = h->mem[ram_at(h, a)];
        v |= (uint64_t)b << (8 * i);
    }
    return v;
}

static uint8_t pending(void *opaque)
{
    pce_cpu *h = opaque;
    return (uint8_t)(h->pend | (h->reset ? RL_MOS6502_PEND_RESET : 0u));
}

static void ack(void *opaque, uint32_t bit)
{
    pce_cpu *h = opaque;
    if (bit == RL_MOS6502_PEND_RESET) {
        h->reset = false;
        rl_sched_lower(h->sched, RL_MOS6502_LINE_RESET);
    }
}

pce_cpu *pce_cpu_of(rl_ctx *c)
{
    struct rl_thread *t = rl_common(c)->thread;
    return t ? t->guest : NULL;
}

uint64_t pce_cpu_irq(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    pce_cpu *h = pce_cpu_of(c);
    speed(h);
    rl_sched_run(h->cpu);
    lines(h);
    repost(h);
    return rl_huc6280_irq_enter(c, mem, next);
}

static int code_cmp(const void *a, const void *b)
{
    const pce_code *x = a, *y = b;
    if (x->src != y->src)
        return x->src < y->src ? -1 : 1;
    return x->off < y->off ? -1 : x->off > y->off;
}

uint32_t pce_cpu_source(const pce_cpu *h, uint16_t pc)
{
    uint8_t mpr = (&h->ctx->mpr0)[pc >> 13];
    if (mpr < ROM_BANKS) {
        size_t r = pce_rom_bank(h->m, mpr);
        return r < h->m->rom_banks ? (uint32_t)r : PCE_SRC_NONE;
    }
    if (mpr >= BANK_RAM && mpr <= BANK_RAM_LAST)
        return PCE_SRC_RAM;
    return PCE_SRC_NONE;
}

static bool ram_matches(const pce_cpu *h, const pce_code *f)
{
    for (uint32_t i = 0; i < f->len; i++) {
        uint16_t a = (uint16_t)(f->at + i);
        uint8_t mpr = (&h->ctx->mpr0)[a >> 13];
        if (mpr < BANK_RAM || mpr > BANK_RAM_LAST)
            return false;
        if (h->mem[ram_at(h, rl_huc6280_phys(h->ctx, a))] != f->bytes[i])
            return false;
    }
    return true;
}

rl_fn pce_cpu_find(pce_cpu *h, uint64_t pc)
{
    if (pc >= RL_MOS6502_ENTRY || !h->code_count)
        return NULL;
    uint16_t at = (uint16_t)pc;
    pce_code key = {pce_cpu_source(h, at), (uint32_t)pc, NULL, 0, 0, NULL};
    if (key.src == PCE_SRC_NONE)
        return NULL;
    size_t lo = 0, hi = h->code_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (code_cmp(&h->code[mid], &key) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (size_t i = lo; i < h->code_count && !code_cmp(&h->code[i], &key); i++) {
        const pce_code *f = &h->code[i];
        if (key.src != PCE_SRC_RAM || ram_matches(h, f))
            return f->fn;
    }
    return NULL;
}

static rl_fn lookup(pce_cpu *h, rl_ctx *c, uint64_t pc)
{
    h->dispatches++;
    rl_fn f = pce_cpu_find(h, pc);
    return f ? f : rl_dispatch_find_ctx(c, pc);
}

static uint64_t miss(rl_ctx *c, uint8_t *mem)
{
    pce_cpu *h = pce_cpu_of(c);
    rl_fn f = h ? lookup(h, c, c->pc) : NULL;
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return (uint64_t)rl_core_miss(c, mem, c->pc, 0);
}

int pce_cpu_init(pce_cpu *h, pce_machine *m, uint8_t *mem, const rl_unit *const *units, uint32_t unit_count,
                 const pce_code *code, size_t code_count)
{
    memset(h, 0, sizeof *h);
    h->m = m;
    h->mem = mem;
    h->guest = (rl_guest_desc){.name = "pce", .page_size = BANK_SIZE, .address_bits = 21,
                               .tick_hz = PCE_MASTER_HZ_NUM, .tick_hz_denominator = PCE_MASTER_HZ_DEN};
    if (rl_core_init(&h->guest, rl_mos6502_cpu()) != 0)
        return -1;
    rl_units_reset();
    if (unit_count && rl_units_register(units, unit_count) != 0)
        return -1;
    h->code = malloc((code_count ? code_count : 1) * sizeof *h->code);
    h->sched = rl_sched_create(NULL);
    h->thread = rl_thread_alloc();
    if (!h->code || !h->sched || !h->thread)
        goto fail;
    if (code_count)
        memcpy(h->code, code, code_count * sizeof *code);
    h->code_count = code_count;
    qsort(h->code, code_count, sizeof *h->code, code_cmp);
    memset(mem, 0xFF, PCE_PHYS_SIZE);
    memset(mem + PCE_RAM_BASE, 0, 0x8000u);
    pce_cpu_map_rom(h);
    h->thread->guest = h;
    h->ctx = h->thread->ctx;
    h->cpu = rl_sched_add_cpu(h->sched, RL_HUC6280_CLOCKS_SLOW);
    h->ints = (rl_mos6502_ints){.opaque = h, .pending = pending, .ack = ack};
    if (!h->cpu || rl_huc6280_attach(h->cpu, h->thread, &h->ints) != 0)
        goto fail;
    rl_sched_set_irq(h->cpu, pce_cpu_irq);
    h->dev = (rl_device){.name = "pce", .read = dev_read, .write = dev_write, .opaque = h,
                         .line = RL_LINE_NONE, .peek = dev_peek};
    if (rl_sched_add_device(h->sched, &h->dev) != 0 || rl_sched_map(h->sched, 0, PCE_PHYS_SIZE, &h->dev, 0) != 0)
        goto fail;
    h->wake = (rl_event){.fire = wake, .opaque = h};
    rl_mos6502_set_miss(miss);
    rl_dispatch_view(h->ctx);
    return 0;
fail:
    pce_cpu_free(h);
    return -1;
}

int pce_cpu_run(pce_cpu *h, uint64_t pc)
{
    rl_ctx *c = h->ctx;
    rl_thread_bind(h->thread);
    rl_mos6502_set_miss(miss);
    rl_sched_run(h->cpu);
    speed(h);
    lines(h);
    repost(h);
    for (;;) {
        c->pc = pc;
        rl_fn fn = lookup(h, c, pc);
        int r = fn ? (int)fn(c, h->mem) : rl_core_miss(c, h->mem, pc, 0);
        rl_pending *p = &rl_common(c)->pend;
        if (r == RL_OK || p->kind != RL_PEND_REDIRECT)
            return r;
        pc = p->pc;
        p->kind = RL_PEND_NONE;
        p->sp = RL_SP_NONE;
    }
}

uint64_t pce_cpu_now(pce_cpu *h)
{
    uint64_t now = now_of(h);
    pce_machine_run(h->m, now);
    return now;
}

void pce_cpu_changed(pce_cpu *h)
{
    lines(h);
    repost(h);
}

void pce_cpu_free(pce_cpu *h)
{
    rl_mos6502_set_miss(NULL);
    if (h->sched)
        rl_sched_destroy(h->sched);
    if (h->thread)
        rl_thread_free(h->thread);
    free(h->code);
    memset(h, 0, sizeof *h);
}
