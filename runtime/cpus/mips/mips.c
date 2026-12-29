/**
 * @file mips.c
 * @brief The VR4300 CPU layer: the descriptor the core allocates contexts
 * from, CP0 exception entry and return, interrupts over the IP bits, Count
 * and Compare from the cycle clock, CACHE (whose cache tags are cache.c's),
 * the return address stack of lifted calls, the run loop, dispatch misses
 * and register summaries for crash reports.
 */
#include "mips.h"

#include "fpu.h"

#include <stdio.h>

/** @brief For opposite divisor signs, D is negative. Split its 67-bit adder into 3 high and 64 low bits. */
static uint32_t div_mismatched(uint32_t n, uint64_t d)
{
    uint64_t low = 0;
    unsigned high = 0, carry = 1;
    uint32_t q = 0;
    for (unsigned i = 32; i != 0; --i) {
        high = ((high << 1) | (unsigned)(low >> 63)) & 7u;
        uint64_t shifted = (low << 1) | ((n >> (i - 1)) & 1u);
        low = shifted + (carry ? -d : d);
        high += (carry ? 0u : 7u) + (low < shifted);
        carry = high >> 3;
        q = (q << 1) | carry;
    }
    return q;
}

uint32_t rl_mips_div_word(uint32_t x, uint64_t y)
{
    uint32_t n = x >> 31 ? -x : x;
    uint64_t d = (uint32_t)y >> 31 ? -y : y;
    uint32_t q;
    if (RL_UNLIKELY(d >> 63))
        q = div_mismatched(n, d);
    else
        q = d ? (uint32_t)(n / d) : UINT32_MAX;
    return (x ^ (uint32_t)y) >> 31 ? -q : q;
}

static rl_mips_stats g_stats;
static rl_mips_cache_hook *g_cache_hook;
static rl_mips_lookup_hook *g_lookup_hook;

#ifdef RL_N64_TRACE
void (*rl_mips_call_trace)(rl_ctx *c, uint64_t ret);
#endif

rl_mips_stats *rl_mips_get_stats(void) { return &g_stats; }

void rl_mips_set_cache_hook(rl_mips_cache_hook *hook) { g_cache_hook = hook; }

void rl_mips_set_lookup_hook(rl_mips_lookup_hook *hook) { g_lookup_hook = hook; }

/* coverage: n64/modes vr4300.timing */
static uint64_t cycle(const rl_ctx *c) { return c->time.deadline - (uint64_t)c->time.budget; }

const char *rl_mips_exc_name(uint32_t code)
{
    static const char *const names[32] = {
        [0] = "Int",   [1] = "Mod", [2] = "TLBL", [3] = "TLBS", [4] = "AdEL", [5] = "AdES",  [6] = "IBE",
        [7] = "DBE",   [8] = "Sys", [9] = "Bp",   [10] = "RI",  [11] = "CpU", [12] = "Ov",   [13] = "Tr",
        [15] = "FPE", [23] = "WATCH",
    };
    const char *n = code < 32 ? names[code] : NULL;
    return n ? n : "???";
}

uint64_t rl_mips_exception(rl_ctx *c, uint32_t code, uint64_t pc, bool in_delay, uint32_t ce)
{
    g_stats.exceptions++;
    uint32_t cause = c->cp0_cause & ~(uint32_t)(RL_MIPS_CAUSE_EXC | RL_MIPS_CAUSE_CE);
    cause |= (code & 31u) << 2 | (ce & 3u) << 28;
    if (!(c->cp0_status & RL_MIPS_SR_EXL)) {
        /* coverage: n64/modes vr4300.cp0.14 */
        c->cp0_epc = in_delay ? pc - 4u : pc;
        cause = in_delay ? cause | RL_MIPS_CAUSE_BD : cause & ~(uint32_t)RL_MIPS_CAUSE_BD;
        c->cp0_status |= RL_MIPS_SR_EXL;
    }
    c->cp0_cause = cause;
    /* coverage: n64/modes vr4300.vector.general */
    uint64_t base = (c->cp0_status & RL_MIPS_SR_BEV) ? UINT64_C(0xFFFFFFFFBFC00200) : UINT64_C(0xFFFFFFFF80000000);
    return base + 0x180u;
}

/** @brief Gives the scheduler the interrupt lines Status lets in; a line already up ends the budget. */
/* coverage: n64/modes vr4300.cp0.12 */
static void irq_mask(rl_ctx *c)
{
    uint32_t st = c->cp0_status;
    /* coverage: n64/modes vr4300.mode.erl-exl */
    bool on = (st & (RL_MIPS_SR_IE | RL_MIPS_SR_EXL | RL_MIPS_SR_ERL)) == RL_MIPS_SR_IE;
    rl_set_irq_mask(c, on ? (st >> 8) & 0x7Cu : 0u);
}

/* coverage: n64/modes vr4300.tlb.eret */
uint64_t rl_mips_eret(rl_ctx *c)
{
    uint64_t to;
    if (c->cp0_status & RL_MIPS_SR_ERL) {
        to = c->cp0_error_epc;
        c->cp0_status &= ~(uint32_t)RL_MIPS_SR_ERL;
    } else {
        to = c->cp0_epc;
        c->cp0_status &= ~(uint32_t)RL_MIPS_SR_EXL;
    }
    c->cp0_ll_bit = 0;
    c->time.budget -= 1;
    irq_mask(c);
    return to;
}

/* coverage: n64/modes vr4300.reset.cold */
uint64_t rl_mips_reset(rl_ctx *c)
{
    memset(c->tlb, 0, sizeof c->tlb);
    c->cp0_status = RL_MIPS_SR_BEV | RL_MIPS_SR_ERL;
    c->cp0_wired = 0;
    /* coverage: n64/modes vr4300.cp0.16 */
    c->cp0_config = UINT64_C(0x7006E463);
    c->wired_state = 0;
    c->wired_cycle = cycle(c);
    rl_mips_set_count(c, 0);
    return RL_MIPS_RESET_VECTOR;
}

/* coverage: n64/modes vr4300.reset.soft */
uint64_t rl_mips_nmi(rl_ctx *c, uint64_t pc)
{
    c->cp0_error_epc = pc;
    c->cp0_status = (c->cp0_status & ~(uint32_t)RL_MIPS_SR_TS) | RL_MIPS_SR_BEV | RL_MIPS_SR_SR | RL_MIPS_SR_ERL;
    return RL_MIPS_RESET_VECTOR;
}

/** @brief Reads a guest write of Count into the clock's base, then gives Count now, not wrapped. */
static uint64_t count_now(rl_ctx *c)
{
    uint64_t now = cycle(c);
    if (c->cp0_count != c->count_seen) {
        c->count_base = c->cp0_count;
        c->count_cycle = now;
        c->count_last = c->count_base;
        c->count_seen = c->cp0_count;
    }
    return c->count_base + (now < c->count_cycle ? 0 : (now - c->count_cycle) / 2u);
}

static void store_count(rl_ctx *c, uint64_t now)
{
    c->cp0_count = (uint32_t)now;
    c->count_seen = c->cp0_count;
}

void rl_mips_set_count(rl_ctx *c, uint32_t value)
{
    c->count_base = value;
    c->count_cycle = cycle(c);
    c->count_last = value;
    store_count(c, value);
}

void rl_mips_write_count(rl_ctx *c, uint32_t value)
{
    rl_mips_set_count(c, value);
    c->count_cycle++;
}

/* coverage: n64/modes vr4300.cp0.9 */
uint32_t rl_mips_count(rl_ctx *c)
{
    uint64_t now = count_now(c);
    store_count(c, now);
    return (uint32_t)now;
}

/** @brief Sets Cause.IP7 when Count reached Compare since the last check. */
/* coverage: n64/modes vr4300.cp0.11 vr4300.irq.timer */
static void timer_check(rl_ctx *c)
{
    uint64_t now = count_now(c);
    uint64_t remaining = (uint32_t)(c->cp0_compare - (uint32_t)c->count_last);
    if (!remaining)
        remaining = UINT64_C(1) << 32;
    if (now - c->count_last >= remaining)
        c->cp0_cause |= RL_MIPS_CAUSE_IP7;
    c->count_last = now;
    store_count(c, now);
}

uint64_t rl_mips_timer_cycles(rl_ctx *c)
{
    uint64_t now = count_now(c);
    uint64_t remaining = (uint32_t)(c->cp0_compare - (uint32_t)now);
    if (!remaining)
        remaining = UINT64_C(1) << 32;
    const uint64_t clock = cycle(c);
    if (clock < c->count_cycle)
        return remaining * 2u + (c->count_cycle - clock);
    return remaining * 2u - ((clock - c->count_cycle) & 1u);
}

bool rl_mips_irq_pending(const rl_ctx *c)
{
    uint32_t st = c->cp0_status;
    if ((st & (RL_MIPS_SR_IE | RL_MIPS_SR_EXL | RL_MIPS_SR_ERL)) != RL_MIPS_SR_IE)
        return false;
    return (c->cp0_cause & st & RL_MIPS_CAUSE_IP) != 0;
}

/** @brief Ends the budget at the current cycle so the next sync point runs. */
static void end_budget(rl_ctx *c)
{
    c->time.deadline = cycle(c);
    c->time.budget = 0;
}

void rl_mips_cp0_sync(rl_ctx *c)
{
    timer_check(c);
    rl_mips_random(c);
    irq_mask(c);
    if (rl_mips_irq_pending(c))
        end_budget(c);
}

/* coverage: n64/modes vr4300.cp0.13 */
void rl_mips_set_ip(rl_ctx *c, uint32_t ip)
{
    c->cp0_cause = (c->cp0_cause & ~(uint32_t)0x7C00u) | (ip & 0x7Cu) << 8;
    rl_mips_cp0_sync(c);
}

/** @brief The frame stack entry of an interrupt entry: its return address with bit 0 set, which no JR matches. */
static uint64_t irq_frame(uint64_t next) { return next | 1u; }

/* coverage: n64/modes vr4300.exc.0 */
uint64_t rl_mips_irq_enter(rl_ctx *c, uint64_t next, uint32_t ip)
{
    c->cp0_cause = (c->cp0_cause & ~(uint32_t)0x7C00u) | (ip & 0x7Cu) << 8;
    timer_check(c);
    if (!rl_mips_irq_pending(c))
        return RL_NO_IRQ;
    c->time.budget -= 1;
    uint64_t v = rl_mips_exception(c, RL_MIPS_EXC_INT, next, false, 0);
    rl_mips_call(c, irq_frame(next));
    c->irq_open++;
    return v;
}

uint64_t rl_mips_irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)mem;
    (void)expected;
    return c->pc;
}

uint64_t rl_mips_return(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->depth--;
    g_stats.returns++;
    return RL_OK;
}

uint64_t rl_mips_pending(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_PENDING;
}

int rl_mips_redirect(rl_ctx *c, uint64_t pc)
{
    rl_pending *p = &rl_common(c)->pend;
    p->kind = RL_PEND_REDIRECT;
    p->pc = pc;
    p->sp = RL_SP_NONE;
    p->code = 0;
    return RL_PENDING;
}

/** @brief Where ERET to target goes on, with target's fetch done. */
static rl_fn eret_next(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    rl_mips_icache(c, target);
    if (c->depth - 1u < RL_MIPS_SHADOW && c->shadow[c->depth - 1u] == irq_frame(target)) {
        c->irq_open--;
        return rl_mips_return;
    }
    if (c->irq_open) {
        rl_mips_redirect(c, target);
        return rl_mips_pending;
    }
    return rl_lookup(c, target);
}

/**
 * @brief ERET to c->pc with the budget ended: a sync point before the
 * target's first instruction, so an interrupt that ERET let in is taken
 * there (EPC := target).
 */
static uint64_t eret_sync(rl_ctx *c, uint8_t *mem)
{
    uint64_t target = c->pc;
    int rc = rl_sync(c, mem, target);
    if (rc != RL_OK)
        return rc;
    RL_MUSTTAIL return eret_next(c, target)(c, mem);
}

rl_fn rl_mips_eret_to(rl_ctx *c, uint64_t target)
{
    if (c->time.budget <= 0) {
        c->pc = target;
        return eret_sync;
    }
    return eret_next(c, target);
}

void rl_mips_cache(rl_ctx *c, uint32_t op, uint64_t vaddr, uint32_t run)
{
    if (!(run & 1u))
        return;
    rl_mips_cache_op(c, op & 31u, vaddr);
    if (g_cache_hook)
        g_cache_hook(c, op & 31u, vaddr);
}

bool rl_mips_fpu(rl_ctx *c, uint32_t insn) { return rl_mips_fpu_eval(insn, c->cp0_status, &c->fcr31, c->f); }

static int enter(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->pc = pc;
    rl_fn fn = rl_dispatch_find(pc);
    return fn ? fn(c, mem) : rl_dispatch_miss(c, mem);
}

int rl_mips_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    for (;;) {
        c->depth = 0;
        c->irq_open = 0;
        int r = enter(c, mem, pc);
        rl_pending *p = &rl_common(c)->pend;
        if (r == RL_OK || p->kind != RL_PEND_REDIRECT)
            return r;
        g_stats.redirects++;
        pc = p->pc;
        p->kind = RL_PEND_NONE;
        p->sp = RL_SP_NONE;
    }
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    int k = snprintf(buf, n, "status %08x cause %08x (%s) epc %016llx badvaddr %016llx", c->cp0_status,
                     c->cp0_cause, rl_mips_exc_name(c->cp0_cause >> 2 & 31u), (unsigned long long)c->cp0_epc,
                     (unsigned long long)c->cp0_bad_vaddr);
    for (unsigned i = 1; i < 32 && k > 0 && (size_t)k < n; i++)
        k += snprintf(buf + k, n - (size_t)k, ", r%u %016llx", i, (unsigned long long)c->r[i]);
    if (k > 0 && (size_t)k < n)
        snprintf(buf + k, n - (size_t)k, ", hi %016llx, lo %016llx, fcr31 %08x, pc %016llx, frames %u",
                 (unsigned long long)c->hi, (unsigned long long)c->lo, c->fcr31, (unsigned long long)c->pc,
                 c->depth);
}

static void ctx_init(rl_ctx *c) { rl_mips_reset(c); }

static const rl_cpu_desc g_mips = {
    .name = "mips",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_MIPS_COMMON_OFFSET,
    .code_shift = RL_MIPS_CODE_SHIFT,
    .big_endian = true,
    .time_offset = RL_MIPS_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
};

const rl_cpu_desc *rl_mips_cpu(void) { return &g_mips; }

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    rl_fn f = g_lookup_hook ? g_lookup_hook(c, c->pc) : NULL;
    if (f)
        RL_MUSTTAIL return f(c, mem);
    g_stats.misses++;
    return rl_core_miss(c, mem, c->pc, RL_HOST_RETURN_ADDRESS());
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    rl_fn f = g_lookup_hook && c->pc < 0x80000000u ? g_lookup_hook(c, c->pc) : NULL;
    if (f) {
        c->pend.pc = 0;
        RL_MUSTTAIL return f(c, mem);
    }
    g_stats.misses++;
    rl_miss_info m = { c->pc, c->pend.pc, RL_MISS_JUMP, 0 };
    c->pend.pc = 0;
    return rl_core_miss_at(c, mem, &m);
}

/* coverage: n64/modes vr4300.exc.10 */
int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%08x at guest pc 0x%016llx", insn,
                            (unsigned long long)pc);
}

/** @brief The return address a hook's call runs its callee with: no guest code is there. */
#define HOOK_RETURN UINT64_C(0xFFFFFFFFFFFFFFF0)

uint64_t rl_mips_hook_call(rl_ctx *c, uint8_t *mem, uint64_t fn, uint64_t sp, const uint64_t *args, unsigned n,
                           uint64_t *f0)
{
    unsigned char saved[offsetof(rl_ctx, pend)];
    memcpy(saved, c, sizeof saved);
    const uint32_t depth = c->depth, irq = c->irq_open;
    for (unsigned i = 0; i < 4; i++)
        c->r[4 + i] = i < n ? (uint64_t)(int64_t)(int32_t)args[i] : 0;
    c->r[29] = (sp - 16) & ~(uint64_t)7;
    c->r[31] = HOOK_RETURN;
    rl_mips_call(c, HOOK_RETURN);
    int r = (int)rl_indirect(c, fn)(c, mem);
    if (r != RL_OK) {
        uint32_t kind = c->pend.kind, code = c->pend.code;
        c->pend.kind = RL_PEND_NONE;
        if (kind != RL_PEND_EXIT_PROCESS) {
            rl_guest_fatal(c, "mods",
                           "the guest function 0x%llx that a hook called (rl_call) did not return to it (an exception, a thread switch or a stop); a call from a hook must return",
                           (unsigned long long)fn);
            code = c->pend.code;
            c->pend.kind = RL_PEND_NONE;
        }
        rl_process_exit(code);
    }
    uint64_t v0 = c->r[2];
    if (f0)
        *f0 = c->f[0];
    memcpy(c, saved, sizeof saved);
    c->depth = depth;
    c->irq_open = irq;
    return v0;
}
