/**
 * @file v30mz.c
 * @brief The V30MZ CPU layer: the descriptor the core allocates contexts
 * from, the dispatch miss entries, undefined instruction and trap reports,
 * interrupt acceptance through the machine's controller, HLT, and register
 * summaries for crash reports.
 *
 * The bus clock rule of relift/v30mz/abi.h (a word's second byte costs a bus
 * cycle only on an 8-bit bus or at an even address, component/processor/
 * v30mz/memory.cpp) and the HLT and interrupt acceptance rules (a request
 * ends HLT whatever IE is, instruction.cpp) are ported from ares. It
 * carries this notice:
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
#include "v30mz.h"

#include <stdio.h>

#define LINE_BIT (1ull << RL_V30MZ_LINE)

static rl_fn g_miss;
static rl_fn (*g_lookup)(rl_ctx *c, uint64_t target);

static rl_sched_cpu *clock_of(const rl_ctx *c)
{
    struct rl_thread *t = rl_common((rl_ctx *)c)->thread;
    return t ? t->clock : NULL;
}

static int request(const rl_ctx *c)
{
    const rl_v30mz_ints *m = c->ints;
    return m && m->request ? m->request(m->opaque) : -1;
}

static bool stopping(const rl_ctx *c)
{
    const rl_v30mz_ints *m = c->ints;
    return m && m->stopping && m->stopping(m->opaque);
}

void rl_v30mz_update(rl_ctx *c)
{
    rl_sched_cpu *k = clock_of(c);
    if (!k)
        return;
    rl_sched *s = rl_sched_of(k);
    if (request(c) >= 0 || stopping(c))
        rl_sched_raise(s, RL_V30MZ_LINE);
    else
        rl_sched_lower(s, RL_V30MZ_LINE);
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!c->ints || !k)
        return RL_NO_IRQ;
    int v = request(c);
    if (v < 0)
        return RL_NO_IRQ;
    if (!(c->psw & RL_V30MZ_PSW_IE)) {
        rl_sched_break(k);
        return RL_NO_IRQ;
    }
    c->ret = (uint16_t)next;
    c->cs = (uint16_t)(next >> 16);
    return RL_V30MZ_ENTRY + (uint64_t)(v & 0xFF);
}

static uint16_t read16(const uint8_t *mem, uint16_t seg, uint16_t off)
{
    return (uint16_t)(mem[rl_v30mz_linear(seg, off)] | mem[rl_v30mz_linear(seg, (uint16_t)(off + 1u))] << 8);
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)expected;
    uint16_t ip = read16(mem, c->ss, (uint16_t)(c->sp - 6u));
    uint16_t cs = read16(mem, c->ss, (uint16_t)(c->sp - 4u));
    return (uint64_t)cs << 16 | ip;
}

void rl_v30mz_wait(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k || !c->ints) {
        (void)rl_guest_fatal(c, "v30mz", "HLT on a thread without a scheduler clock and interrupt controller");
        return;
    }
    c->halted = 1;
    for (;;) {
        rl_v30mz_update(c);
        if (request(c) >= 0 || stopping(c))
            break;
        if (!rl_sched_halt(k)) {
            c->halted = 0;
            (void)rl_guest_fatal(c, "v30mz", "HLT with no interrupt request that can end it");
            return;
        }
    }
    c->halted = 0;
    rl_sched_break(k);
}

rl_irq_hook *rl_v30mz_irq_hook(void) { return irq_enter; }

int rl_v30mz_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_v30mz_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    rl_sched_set_mask(k, LINE_BIT);
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    rl_v30mz_update(t->ctx);
    return 0;
}

uint16_t rl_v30mz_psw(const rl_ctx *c) { return (uint16_t)(c->psw | 0x7002u); }

int rl_v30mz_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->pc = (uint32_t)pc;
    return rl_run_from(c, mem, pc);
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    snprintf(buf, n,
             "ax %04x cx %04x dx %04x bx %04x sp %04x bp %04x si %04x di %04x, es %04x cs %04x ss %04x ds %04x, "
             "pc %08x, psw %04x%s",
             c->ax, c->cx, c->dx, c->bx, c->sp, c->bp, c->si, c->di, c->es, c->cs, c->ss, c->ds, c->pc,
             rl_v30mz_psw(c), c->halted ? ", halted" : "");
}

static void ctx_init(rl_ctx *c)
{
    c->cs = 0xFFFFu;
    c->psw = RL_V30MZ_PSW_MD;
    for (unsigned i = 0; i < 16u; i++)
        c->mem_speed[i] = 1u;
    c->io_speed[0] = 1u;
    c->io_speed[1] = 1u;
}

static rl_fn miss_lookup(rl_ctx *c, uint64_t target) { return g_lookup ? g_lookup(c, target) : NULL; }

static const rl_cpu_desc g_v30mz = {
    .name = "v30mz",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_V30MZ_COMMON_OFFSET,
    .code_shift = RL_V30MZ_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_V30MZ_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
    .miss_lookup = miss_lookup,
};

const rl_cpu_desc *rl_v30mz_cpu(void) { return &g_v30mz; }

void rl_v30mz_set_miss(rl_fn fn) { g_miss = fn; }

void rl_v30mz_set_lookup(rl_fn (*lookup)(rl_ctx *c, uint64_t target)) { g_lookup = lookup; }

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
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%08x at guest pc %04x:%04x", insn,
                            (unsigned)(pc >> 16) & 0xFFFFu, (unsigned)pc & 0xFFFFu);
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}
