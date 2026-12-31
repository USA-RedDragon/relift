/**
 * @file cpu.c
 * @brief The Supervision machine on the device scheduler and the 6502
 * layer: the device, the wake event, the interrupt lines and bank-aware
 * dispatch (cpu.h).
 */
#include "cpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t now_of(sv_cpu *h) { return rl_sched_cycles(h->cpu); }

static void lines_at(sv_cpu *h, uint64_t now)
{
    sv_machine *m = h->m;
    sv_catch_up(m, now);
    if (m->nmi && !h->nmi_line) {
        h->nmi_line = true;
        rl_sched_raise(h->sched, RL_MOS6502_LINE_NMI);
    }
    bool irq = sv_irq(m);
    if (irq != h->irq_line) {
        h->irq_line = irq;
        if (irq)
            rl_sched_raise(h->sched, RL_MOS6502_LINE_IRQ);
        else
            rl_sched_lower(h->sched, RL_MOS6502_LINE_IRQ);
    }
}

static void lines(sv_cpu *h) { lines_at(h, now_of(h)); }

static void repost(sv_cpu *h)
{
    uint64_t now = now_of(h);
    uint64_t next = sv_next_event(h->m, now);
    if (next == UINT64_MAX) {
        rl_sched_cancel(h->sched, &h->wake);
        return;
    }
    rl_sched_post(h->sched, &h->wake, next);
}

static void wake(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    sv_cpu *h = e->opaque;
    h->wakes++;
    lines_at(h, when);
    uint64_t next = sv_next_event(h->m, when);
    if (next != UINT64_MAX)
        rl_sched_post(h->sched, &h->wake, next);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    sv_cpu *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint64_t)sv_read(h->m, (uint16_t)(addr + i), now_of(h)) << (8 * i);
    lines(h);
    if (h->irq_line != sv_irq(h->m) || h->m->nmi != h->nmi_line)
        rl_sched_break(h->cpu);
    repost(h);
    return v;
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    (void)now;
    sv_cpu *h = d->opaque;
    for (uint32_t i = 0; i < size; i++) {
        uint32_t w = sv_write(h->m, (uint16_t)(addr + i), (uint8_t)(value >> (8 * i)), now_of(h));
        if (w) {
            h->stalls += w;
            rl_sched_stall(h->cpu, w);
        }
    }
    bool before = h->irq_line, nmi = h->nmi_line;
    lines(h);
    if (before != h->irq_line || nmi != h->nmi_line)
        rl_sched_break(h->cpu);
    repost(h);
}

static uint64_t dev_peek(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    sv_cpu *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint64_t)sv_peek(h->m, (uint16_t)(addr + i)) << (8 * i);
    return v;
}

static uint8_t pending(void *opaque)
{
    sv_cpu *h = opaque;
    return (uint8_t)((h->irq_line ? RL_MOS6502_PEND_IRQ : 0u) | (h->nmi_line ? RL_MOS6502_PEND_NMI : 0u) |
                     (h->reset ? RL_MOS6502_PEND_RESET : 0u));
}

static void ack(void *opaque, uint32_t bit)
{
    sv_cpu *h = opaque;
    if (bit == RL_MOS6502_PEND_NMI) {
        h->m->nmi = false;
        h->nmi_line = false;
        rl_sched_lower(h->sched, RL_MOS6502_LINE_NMI);
    } else if (bit == RL_MOS6502_PEND_RESET) {
        h->reset = false;
        rl_sched_lower(h->sched, RL_MOS6502_LINE_RESET);
    }
}

sv_cpu *sv_cpu_of(rl_ctx *c)
{
    struct rl_thread *t = rl_common(c)->thread;
    return t ? t->guest : NULL;
}

static uint64_t irq_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    sv_cpu *h = sv_cpu_of(c);
    rl_sched_run(h->cpu);
    lines(h);
    repost(h);
    return rl_mos6502_irq_hook()(c, mem, next);
}

static int code_cmp(const void *a, const void *b)
{
    const sv_code *x = a, *y = b;
    if (x->src != y->src)
        return x->src < y->src ? -1 : 1;
    return x->off < y->off ? -1 : x->off > y->off;
}

static int ram_place(void *opaque, uint64_t addr, uint16_t *src, uint64_t *off)
{
    (void)opaque;
    *src = 0;
    *off = addr;
    return addr < SV_RAM_SIZE;
}

static int ram_byte(void *opaque, uint16_t src, uint64_t off)
{
    const sv_machine *m = opaque;
    return src == 0 && off < SV_RAM_SIZE ? m->mem[off] : -1;
}

/** @brief Direct CPU stores and LCD DMA can both bypass device hooks. Invalidate
 * the opcode page on entry; the two operand bytes are always fetched live. */
static rl_fn ram_find(sv_cpu *h, uint64_t pc)
{
    rl_rc_store(h->ram_mem, 0, pc);
    return rl_rc_find_exact(h->ram_cpu, pc, 0);
}

rl_fn sv_cpu_find(sv_cpu *h, uint64_t pc)
{
    if (pc >= RL_MOS6502_ENTRY)
        return NULL;
    if (pc < SV_RAM_SIZE && h->ram_cpu)
        return ram_find(h, pc);
    sv_code key = {0, 0, NULL};
    key.src = sv_code_source(h->m, (uint16_t)pc, &key.off);
    key.off |= (uint32_t)(pc & ~(uint64_t)0xFFFFu);
    const sv_code *f = bsearch(&key, h->code, h->code_count, sizeof *h->code, code_cmp);
    return f ? f->fn : NULL;
}

static rl_fn lookup(sv_cpu *h, rl_ctx *c, uint64_t pc)
{
    h->dispatches++;
    rl_fn f = sv_cpu_find(h, pc);
    return f ? f : rl_dispatch_find_ctx(c, pc);
}

static int missed(sv_cpu *h, rl_ctx *c, uint8_t *mem)
{
    if (h && h->ram_cpu && c->pc < SV_RAM_SIZE) {
        static const char *const names[] = {"work RAM"};
        return rl_rc_missed(h->ram_cpu, c, c->pc, 0, names, 1);
    }
    return rl_core_miss(c, mem, c->pc, 0);
}

static uint64_t miss(rl_ctx *c, uint8_t *mem)
{
    sv_cpu *h = sv_cpu_of(c);
    rl_fn f = h ? lookup(h, c, c->pc) : NULL;
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return (uint64_t)missed(h, c, mem);
}

static void report_location(uint64_t addr, char *buf, size_t n)
{
    struct rl_thread *thread = rl_thread_current();
    const sv_cpu *h = thread ? thread->guest : NULL;
    if (!h || addr < 0x8000u || addr > 0xFFFFu)
        return;
    const sv_machine *m = h->m;
    uint32_t off;
    uint32_t src = sv_code_source(m, (uint16_t)addr, &off);
    uint32_t bank = src == SV_SRC_FIXED ? m->banks - 1u : src;
    size_t pos = ((size_t)bank * SV_BANK_SIZE + off) % m->rom_len;
    if (src == SV_SRC_FIXED)
        snprintf(buf, n, "ROM bank fixed offset 0x%zx", pos);
    else
        snprintf(buf, n, "ROM bank %u offset 0x%zx", src, pos);
}

static bool no_report_bytes(uint64_t addr, void *out, size_t n)
{
    (void)addr;
    (void)out;
    (void)n;
    return false;
}

int sv_cpu_init(sv_cpu *h, sv_machine *m, const rl_unit *const *units, uint32_t unit_count, const sv_code *code,
                size_t code_count, const rl_rc_table *ram)
{
    memset(h, 0, sizeof *h);
    h->m = m;
    h->guest = (rl_guest_desc){.name = "supervision", .page_size = 0x1000, .address_bits = 26,
                               .tick_hz = SV_CLOCK_HZ, .tick_hz_denominator = 1};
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
    if (ram) {
        const uint64_t size = SV_RAM_SIZE;
        h->ram_view = (rl_rc_view){.opaque = m, .place = ram_place, .byte = ram_byte};
        h->ram_mem = rl_rc_mem_new(&size, 1);
        if (!h->ram_mem)
            goto fail;
        h->ram_cpu = rl_rc_cpu_new(h->ram_mem, ram, &h->ram_view);
        if (!h->ram_cpu)
            goto fail;
    }
    if (code_count)
        memcpy(h->code, code, code_count * sizeof *code);
    h->code_count = code_count;
    qsort(h->code, code_count, sizeof *h->code, code_cmp);
    h->thread->guest = h;
    h->ctx = h->thread->ctx;
    h->cpu = rl_sched_add_cpu(h->sched, 1);
    h->ints = (rl_mos6502_ints){.opaque = h, .pending = pending, .ack = ack};
    if (!h->cpu || rl_mos6502_attach(h->cpu, h->thread, &h->ints) != 0)
        goto fail;
    rl_sched_set_irq(h->cpu, irq_hook);
    h->dev = (rl_device){.name = "supervision", .read = dev_read, .write = dev_write, .opaque = h,
                         .line = RL_LINE_NONE, .peek = dev_peek};
    if (rl_sched_add_device(h->sched, &h->dev) != 0 || rl_sched_map(h->sched, 0, 0x10000, &h->dev, 0) != 0)
        goto fail;
    h->wake = (rl_event){.fire = wake, .opaque = h};
    rl_mos6502_set_miss(miss);
    static const rl_report_guest report = {.peek = no_report_bytes, .where = report_location};
    rl_report_set_guest(&report);
    rl_dispatch_view(h->ctx);
    return 0;
fail:
    sv_cpu_free(h);
    return -1;
}

int sv_cpu_run(sv_cpu *h, uint64_t pc)
{
    rl_ctx *c = h->ctx;
    rl_thread_bind(h->thread);
    rl_mos6502_set_miss(miss);
    rl_sched_run(h->cpu);
    lines(h);
    repost(h);
    for (;;) {
        c->pc = pc;
        rl_fn fn = lookup(h, c, pc);
        int r = fn ? (int)fn(c, h->m->mem) : missed(h, c, h->m->mem);
        rl_pending *p = &rl_common(c)->pend;
        if (r == RL_OK || p->kind != RL_PEND_REDIRECT)
            return r;
        pc = p->pc;
        p->kind = RL_PEND_NONE;
        p->sp = RL_SP_NONE;
    }
}

uint64_t sv_cpu_now(sv_cpu *h)
{
    uint64_t now = now_of(h);
    sv_catch_up(h->m, now);
    return now;
}

void sv_cpu_changed(sv_cpu *h)
{
    lines(h);
    repost(h);
}

void sv_cpu_free(sv_cpu *h)
{
    rl_report_set_guest(NULL);
    rl_mos6502_set_miss(NULL);
    if (h->sched)
        rl_sched_destroy(h->sched);
    if (h->thread)
        rl_thread_free(h->thread);
    rl_rc_cpu_free(h->ram_cpu);
    rl_rc_mem_free(h->ram_mem);
    free(h->code);
    memset(h, 0, sizeof *h);
}
