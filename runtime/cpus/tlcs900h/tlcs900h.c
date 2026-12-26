/**
 * @file tlcs900h.c
 * @brief The TLCS-900/H CPU layer: the descriptor the core allocates contexts
 * from, the dispatch miss entry, undefined instruction and trap reports, the
 * interrupt controller's acceptance with the IFF mask, micro-DMA, HALT, the
 * bus, the register banks and register summaries for crash reports.
 *
 * The request resolution, the acceptance and the micro-DMA transfer are
 * ported from ares (ngp/cpu/interrupts.cpp, component/processor/tlcs900h/dma.cpp
 * and tlcs900h.cpp), and so is the prefetch queue and bus wait model of
 * relift/tlcs900h/abi.h (prefetch.cpp, ngp/cpu/memory.cpp). It carries this
 * notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "tlcs900h.h"

#include <stdio.h>

#define MAX_SOURCES 64u
#define LINE_BIT (1ull << RL_TLCS900H_LINE)

static rl_sched_cpu *clock_of(const rl_ctx *c)
{
    struct rl_thread *t = rl_common((rl_ctx *)c)->thread;
    return t ? t->clock : NULL;
}

static uint32_t *dmas(rl_ctx *c, unsigned ch)
{
    switch (ch & 3u) {
    case 0: return &c->dmas0;
    case 1: return &c->dmas1;
    case 2: return &c->dmas2;
    default: return &c->dmas3;
    }
}

static uint32_t *dmad(rl_ctx *c, unsigned ch)
{
    switch (ch & 3u) {
    case 0: return &c->dmad0;
    case 1: return &c->dmad1;
    case 2: return &c->dmad2;
    default: return &c->dmad3;
    }
}

static uint32_t *dmam(rl_ctx *c, unsigned ch)
{
    switch (ch & 3u) {
    case 0: return &c->dmam0;
    case 1: return &c->dmam1;
    case 2: return &c->dmam2;
    default: return &c->dmam3;
    }
}

static int dma_channel(const rl_ctx *c, uint8_t vector)
{
    if (!vector)
        return -1;
    for (unsigned ch = 0; ch < 4; ch++)
        if (c->dmav[ch] == vector)
            return (int)ch;
    return -1;
}

static unsigned resolve(const rl_ctx *c, uint8_t *vector)
{
    const rl_tlcs900h_ints *m = c->ints;
    unsigned priority = 0;
    uint8_t vec = 0;
    if (m && m->pending) {
        rl_tlcs900h_source src[MAX_SOURCES];
        unsigned n = m->pending(m->opaque, src, MAX_SOURCES);
        if (n > MAX_SOURCES)
            n = MAX_SOURCES;
        for (unsigned i = 0; i < n; i++) {
            const rl_tlcs900h_source *s = &src[i];
            if (s->flags & RL_TLCS900H_SRC_NMI) {
                priority = 7;
                vec = s->vector;
                continue;
            }
            if (!(s->flags & RL_TLCS900H_SRC_NO_DMA) && c->iff <= 6 && dma_channel(c, s->vector) >= 0) {
                priority = 6;
                vec = s->vector;
                continue;
            }
            if (s->level == 0 || s->level >= 7)
                continue;
            if (s->level >= priority) {
                priority = s->level;
                vec = s->vector;
            }
        }
    }
    if (vector)
        *vector = vec;
    return priority;
}

unsigned rl_tlcs900h_request(const rl_ctx *c, uint8_t *vector)
{
    uint8_t vec;
    unsigned p = resolve(c, &vec);
    if (!p || p < c->iff)
        p = 0;
    if (vector)
        *vector = p ? vec : 0;
    return p;
}

static void refresh(rl_ctx *c)
{
    rl_sched_cpu *k = clock_of(c);
    if (!k)
        return;
    rl_sched *s = rl_sched_of(k);
    if (rl_tlcs900h_request(c, NULL))
        rl_sched_raise(s, RL_TLCS900H_LINE);
    else
        rl_sched_lower(s, RL_TLCS900H_LINE);
}

static void apply_due(rl_ctx *c)
{
    if (c->iff_due) {
        c->iff_due = 0;
        c->iff = c->iff_next & 7u;
    }
}

void rl_tlcs900h_update(rl_ctx *c)
{
    apply_due(c);
    refresh(c);
}

void rl_tlcs900h_set_dmav(rl_ctx *c, unsigned ch, uint8_t vector)
{
    c->dmav[ch & 3u] = vector;
    refresh(c);
}

void rl_tlcs900h_iff(rl_ctx *c, uint8_t iff)
{
    apply_due(c);
    c->iff = iff & 7u;
    refresh(c);
}

uint32_t rl_tlcs900h_read(rl_ctx *c, uint8_t *mem, uint32_t addr, unsigned size)
{
    const rl_tlcs900h_ints *m = c->ints;
    addr &= RL_TLCS900H_ADDR_MASK;
    if (m && m->read)
        return m->read(m->opaque, addr, size);
    uint32_t v = 0;
    for (unsigned i = 0; i < size; i++)
        v |= (uint32_t)mem[(addr + i) & RL_TLCS900H_ADDR_MASK] << (8 * i);
    return v;
}

void rl_tlcs900h_write(rl_ctx *c, uint8_t *mem, uint32_t addr, unsigned size, uint32_t value)
{
    const rl_tlcs900h_ints *m = c->ints;
    addr &= RL_TLCS900H_ADDR_MASK;
    if (m && m->write) {
        m->write(m->opaque, addr, size, value);
        return;
    }
    for (unsigned i = 0; i < size; i++)
        mem[(addr + i) & RL_TLCS900H_ADDR_MASK] = (uint8_t)(value >> (8 * i));
}

static void charge(rl_ctx *c, unsigned clocks) { c->time.budget -= (int64_t)clocks; }

int rl_tlcs900h_dma(rl_ctx *c, uint8_t *mem, unsigned ch, uint32_t at)
{
    uint32_t *source = dmas(c, ch);
    uint32_t *target = dmad(c, ch);
    uint32_t *control = dmam(c, ch);
    uint32_t length = *control & 0xFFFFu;
    uint32_t config = *control >> 16;
    unsigned mode = (config >> 2) & 7u;
    static const unsigned sizes[4] = {1, 2, 4, 4};
    unsigned size = sizes[config & 3u];
    rl_tlcs900h_spend(c, &c->time.budget, 1u, RL_TLCS900H_DMA_PREFETCH, at);
    if (mode <= 4) {
        charge(c, RL_TLCS900H_DMA_CLOCKS - 4u - RL_TLCS900H_DMA_PREFETCH);
        rl_tlcs900h_access(c, &c->time.budget, *source, size, 0);
        uint32_t data = rl_tlcs900h_read(c, mem, *source, size);
        rl_tlcs900h_access(c, &c->time.budget, *source, size, 1);
        charge(c, 4u);
        rl_tlcs900h_access(c, &c->time.budget, *target, size, 0);
        rl_tlcs900h_write(c, mem, *target, size, data);
        rl_tlcs900h_access(c, &c->time.budget, *target, size, 1);
    } else {
        charge(c, RL_TLCS900H_DMA_COUNT_CLOCKS - RL_TLCS900H_DMA_PREFETCH);
    }
    switch (mode) {
    case 0: *target += size; break;
    case 1: *target -= size; break;
    case 2: *source += size; break;
    case 3: *source -= size; break;
    case 5: *source += size; break;
    default: break;
    }
    length = (length - 1u) & 0xFFFFu;
    *control = (*control & 0xFFFF0000u) | length;
    return length == 0;
}

static void run_dma(rl_ctx *c, uint8_t *mem, unsigned ch, uint32_t at)
{
    if (rl_tlcs900h_dma(c, mem, ch, at)) {
        c->dmav[ch] = 0;
        const rl_tlcs900h_ints *m = c->ints;
        if (m && m->dma_end)
            m->dma_end(m->opaque, ch);
    }
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    const rl_tlcs900h_ints *m = c->ints;
    rl_sched_cpu *k = clock_of(c);
    apply_due(c);
    if (!m || !k)
        return RL_NO_IRQ;
    for (;;) {
        uint8_t vector;
        unsigned priority = rl_tlcs900h_request(c, &vector);
        if (!priority) {
            refresh(c);
            return RL_NO_IRQ;
        }
        if (m->ack)
            m->ack(m->opaque, vector);
        int ch = dma_channel(c, vector);
        if (ch >= 0) {
            run_dma(c, mem, (unsigned)ch, (uint32_t)(next & RL_TLCS900H_ADDR_MASK));
            if (c->time.budget <= 0)
                rl_sched_run(k);
            continue;
        }
        c->ret = (uint32_t)(next & RL_TLCS900H_ADDR_MASK);
        c->rep = 0;
        c->iff_next = (uint8_t)(priority == 7 ? 7 : priority + 1);
        c->iff_due = 1;
        rl_sched_break(k);
        refresh(c);
        return RL_TLCS900H_ENTRY + (vector >> 2);
    }
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)expected;
    return rl_tlcs900h_read(c, mem, c->xsp - 4u, 4) & RL_TLCS900H_ADDR_MASK;
}

void rl_tlcs900h_wait(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    apply_due(c);
    rl_sched_cpu *k = clock_of(c);
    if (!k || !c->ints) {
        (void)rl_guest_fatal(c, "tlcs900h", "HALT on a thread without a scheduler clock and interrupt sources");
        return;
    }
    if (rl_tlcs900h_request(c, NULL)) {
        rl_sched_break(k);
        return;
    }
    uint64_t start = rl_sched_cycles(k);
    c->halted = 1;
    for (;;) {
        refresh(c);
        if (!rl_sched_halt(k)) {
            c->halted = 0;
            (void)rl_guest_fatal(c, "tlcs900h", "HALT with no interrupt or micro-DMA request that can end it");
            return;
        }
        if (rl_tlcs900h_request(c, NULL))
            break;
    }
    c->halted = 0;
    uint64_t spent = rl_sched_cycles(k) - start;
    uint64_t steps = (spent + RL_TLCS900H_HALT_STEP - 1u) / RL_TLCS900H_HALT_STEP;
    c->time.budget -= (int64_t)(steps * RL_TLCS900H_HALT_STEP - spent);
    rl_sched_break(k);
}

rl_irq_hook *rl_tlcs900h_irq_hook(void) { return irq_enter; }

int rl_tlcs900h_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_tlcs900h_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    rl_sched_set_mask(k, LINE_BIT);
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    refresh(t->ctx);
    return 0;
}

static uint32_t *live(rl_ctx *c, unsigned i)
{
    switch (i & 3u) {
    case 0: return &c->xwa;
    case 1: return &c->xbc;
    case 2: return &c->xde;
    default: return &c->xhl;
    }
}

static uint32_t *stored(rl_ctx *c, unsigned b, unsigned i)
{
    uint32_t *banks[4] = {&c->b0xwa, &c->b1xwa, &c->b2xwa, &c->b3xwa};
    uint32_t *base = banks[b & 3u];
    switch (i & 3u) {
    case 0: return base;
    case 1: return b == 0 ? &c->b0xbc : b == 1 ? &c->b1xbc : b == 2 ? &c->b2xbc : &c->b3xbc;
    case 2: return b == 0 ? &c->b0xde : b == 1 ? &c->b1xde : b == 2 ? &c->b2xde : &c->b3xde;
    default: return b == 0 ? &c->b0xhl : b == 1 ? &c->b1xhl : b == 2 ? &c->b2xhl : &c->b3xhl;
    }
}

uint32_t rl_tlcs900h_bank(const rl_ctx *c, unsigned b, unsigned i)
{
    rl_ctx *w = (rl_ctx *)c;
    b &= 3u;
    return b == (c->rfp & 3u) ? *live(w, i) : *stored(w, b, i);
}

void rl_tlcs900h_set_bank(rl_ctx *c, unsigned b, unsigned i, uint32_t v)
{
    b &= 3u;
    if (b == (c->rfp & 3u))
        *live(c, i) = v;
    else
        *stored(c, b, i) = v;
}

void rl_tlcs900h_set_rfp(rl_ctx *c, unsigned n)
{
    unsigned old = c->rfp & 3u;
    for (unsigned i = 0; i < 4; i++)
        *stored(c, old, i) = *live(c, i);
    c->rfp = (uint8_t)(n & 3u);
    for (unsigned i = 0; i < 4; i++)
        *live(c, i) = *stored(c, n & 3u, i);
}

uint16_t rl_tlcs900h_sr(const rl_ctx *c)
{
    return (uint16_t)(0x8800u | (unsigned)(c->iff & 7u) << 12 | (unsigned)(c->rfp & 3u) << 8 | (c->f & 0xD7u));
}

int rl_tlcs900h_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->pc = (uint32_t)pc;
    return rl_run_from(c, mem, pc);
}

static void flags_str(uint8_t f, char *buf)
{
    static const char names[8] = {'S', 'Z', '-', 'H', '-', 'V', 'N', 'C'};
    for (unsigned i = 0; i < 8; i++)
        buf[i] = f & (0x80u >> i) ? names[i] : '-';
    buf[8] = 0;
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    char fl[9];
    flags_str(c->f, fl);
    snprintf(buf, n,
             "xwa %08x xbc %08x xde %08x xhl %08x, xix %08x xiy %08x xiz %08x xsp %08x, pc %06x, sr %04x f %s, rfp %u "
             "iff %u intnest %u%s",
             c->xwa, c->xbc, c->xde, c->xhl, c->xix, c->xiy, c->xiz, c->xsp, c->pc, rl_tlcs900h_sr(c), fl, c->rfp,
             c->iff, c->intnest, c->halted ? ", halted" : "");
}

static void ctx_init(rl_ctx *c)
{
    c->xsp = 0x100u;
    c->iff = 7u;
}

static const rl_cpu_desc g_tlcs900h = {
    .name = "tlcs900h",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_TLCS900H_COMMON_OFFSET,
    .code_shift = RL_TLCS900H_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_TLCS900H_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
};

const rl_cpu_desc *rl_tlcs900h_cpu(void) { return &g_tlcs900h; }

static rl_fn g_miss;

void rl_tlcs900h_set_miss(rl_fn fn) { g_miss = fn; }

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    if (g_miss)
        RL_MUSTTAIL return g_miss(c, mem);
    return rl_core_miss(c, mem, c->pc, RL_HOST_RETURN_ADDRESS());
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    rl_miss_info m = {c->pc, c->pend.pc, RL_MISS_JUMP, 0};
    c->pend.pc = 0;
    if (g_miss)
        RL_MUSTTAIL return g_miss(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%08x at guest pc 0x%06llx", insn,
                            (unsigned long long)pc);
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}
