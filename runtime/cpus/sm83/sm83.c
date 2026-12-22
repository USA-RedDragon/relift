/**
 * @file sm83.c
 * @brief The SM83 CPU layer: the descriptor the core allocates contexts
 * from, the dispatch miss entry, undefined instruction and trap reports,
 * interrupt master enable and HALT (docs/abi.md section 13), the interrupt
 * entry and return hooks, the thread entry and register summaries for crash
 * reports.
 */
#include "sm83.h"

#include <relift/sm83/hook.h>

#include <stdio.h>

static void apply_mask(rl_ctx *c) { rl_set_irq_mask(c, c->ime ? (uint64_t)c->irq_lines : 0u); }

void rl_sm83_ei(rl_ctx *c)
{
    c->ime = 1;
    c->ei_delay = 1;
    apply_mask(c);
}

void rl_sm83_di(rl_ctx *c)
{
    c->ime = 0;
    c->ei_delay = 0;
    apply_mask(c);
}

void rl_sm83_reti(rl_ctx *c)
{
    c->ime = 1;
    c->ei_delay = 0;
    apply_mask(c);
}

void rl_sm83_set_ie(rl_ctx *c, uint8_t lines)
{
    c->irq_lines = lines & RL_SM83_IRQ_MASK;
    apply_mask(c);
}

uint64_t rl_sm83_halt(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    struct rl_thread *t = rl_common(c)->thread;
    rl_sched_cpu *k = t ? t->clock : NULL;
    if (!k || !c->ints)
        return rl_guest_fatal(c, "sm83", "HALT on a thread without a scheduler clock and interrupt registers");
    if (c->ints->pending(c->ints->opaque) & RL_SM83_IRQ_MASK)
        return RL_OK;
    rl_sched_set_mask(k, c->irq_lines);
    c->halted = 1;
    int woke = rl_sched_halt(k);
    c->halted = 0;
    apply_mask(c);
    if (!woke)
        return rl_guest_fatal(c, "sm83", "HALT with no interrupt that can wake the CPU");
    return RL_OK;
}

uint64_t rl_sm83_stop(rl_ctx *c, uint8_t *mem)
{
    struct rl_thread *t = rl_common(c)->thread;
    rl_sched_cpu *k = t ? t->clock : NULL;
    const rl_sm83_ints *ints = c->ints;
    if (!k || !ints)
        return rl_guest_fatal(c, "sm83", "STOP on a thread without a scheduler clock and interrupt registers");
    int pending = (ints->pending(ints->opaque) & RL_SM83_IRQ_MASK) != 0;
    rl_sm83_stop_info r = {.kind = RL_SM83_STOP_MODE};
    if (ints->stop)
        ints->stop(ints->opaque, &r);
    switch (r.kind) {
    case RL_SM83_STOP_SWITCH:
        rl_sched_set_ratio(k, r.ratio);
        c->time.budget -= RL_SM83_STOP_STALL;
        return pending || r.run_operand ? 1 : 0;
    case RL_SM83_STOP_HALT:
        if (!pending)
            (void)rl_sm83_halt(c, mem);
        return pending;
    default:
        rl_sched_set_mask(k, RL_SM83_IRQ_JOYPAD_MASK);
        c->halted = 1;
        int woke = rl_sched_halt(k);
        c->halted = 0;
        apply_mask(c);
        if (!woke)
            return rl_guest_fatal(c, "sm83", "STOP with no joypad line that can wake the CPU");
        c->time.budget -= RL_SM83_STOP_WAKE_CYCLES;
        return pending;
    }
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    const rl_sm83_ints *ints = c->ints;
    if (!c->ime || !ints)
        return RL_NO_IRQ;
    uint8_t pend = ints->pending(ints->opaque) & RL_SM83_IRQ_MASK;
    if (!pend)
        return RL_NO_IRQ;
    if (c->ei_delay) {
        struct rl_thread *t = rl_common(c)->thread;
        c->ei_delay = 0;
        if (t && t->clock)
            rl_sched_break(t->clock);
        return RL_NO_IRQ;
    }
    uint32_t line = (uint32_t)__builtin_ctz(pend);
    ints->ack(ints->opaque, line);
    c->ime = 0;
    apply_mask(c);
    c->sp = (uint16_t)(c->sp - 2u);
    mem[c->sp] = (uint8_t)next;
    mem[(uint16_t)(c->sp + 1u)] = (uint8_t)(next >> 8);
    c->time.budget -= RL_SM83_IRQ_CYCLES;
    return RL_SM83_IRQ_VECTOR(line);
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)expected;
    uint16_t at = (uint16_t)(c->sp - 2u);
    return (uint64_t)mem[at] | ((uint64_t)mem[(uint16_t)(at + 1u)] << 8);
}

int rl_sm83_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_sm83_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    return 0;
}

int rl_sm83_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->pc = (uint16_t)pc;
    return rl_run_from(c, mem, pc);
}

const char *rl_sm83_flags_str(uint8_t f, char *buf)
{
    buf[0] = f & 0x80u ? 'Z' : '-';
    buf[1] = f & 0x40u ? 'N' : '-';
    buf[2] = f & 0x20u ? 'H' : '-';
    buf[3] = f & 0x10u ? 'C' : '-';
    buf[4] = 0;
    return buf;
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    char fl[5];
    snprintf(buf, n, "af %02x%02x %s, bc %02x%02x, de %02x%02x, hl %02x%02x, sp %04x, pc %04x, ime %u%s", c->a, c->f,
             rl_sm83_flags_str(c->f, fl), c->b, c->c, c->d, c->e, c->h, c->l, c->sp, c->pc, c->ime,
             c->halted ? ", halted" : "");
}

/**
 * @brief The return address a lifted CALL or RST pushed is on top of the
 * guest stack: the call is the 3-byte CALL before it, else the 1-byte RST.
 */
static uint64_t call_site(const rl_ctx *c)
{
    uint8_t b[2], op;
    if (!rl_report_peek(c->sp, b, 2))
        return RL_SITE_NONE;
    uint16_t ret = (uint16_t)(b[0] | b[1] << 8);
    if (rl_report_peek((uint16_t)(ret - 3u), &op, 1) && (op == 0xCD || (op & 0xE7) == 0xC4))
        return (uint16_t)(ret - 3u);
    if (rl_report_peek((uint16_t)(ret - 1u), &op, 1) && (op & 0xC7) == 0xC7)
        return (uint16_t)(ret - 1u);
    return RL_SITE_NONE;
}

static void ctx_init(rl_ctx *c)
{
    c->ime = 0;
    c->ei_delay = 0;
}

static const rl_cpu_desc g_sm83 = {
    .name = "sm83",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_SM83_COMMON_OFFSET,
    .code_shift = RL_SM83_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_SM83_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
    .call_site = call_site,
};

const rl_cpu_desc *rl_sm83_cpu(void) { return &g_sm83; }

static rl_fn g_miss;
static _Thread_local struct {
    uint16_t target;
    uint64_t site;
    uintptr_t host_ret;
    bool jump;
    bool set;
} t_last;

void rl_sm83_set_miss(rl_fn fn) { g_miss = fn; }

bool rl_sm83_last_miss(rl_ctx *c, rl_miss_info *m)
{
    if (!t_last.set || t_last.target != c->pc)
        return false;
    t_last.set = false;
    if (t_last.jump)
        *m = (rl_miss_info){ t_last.target, t_last.site, RL_MISS_JUMP, 0 };
    else
        *m = rl_core_miss_classify(c, t_last.target, t_last.host_ret);
    return true;
}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    uintptr_t ret = RL_HOST_RETURN_ADDRESS();
    if (g_miss) {
        t_last.target = c->pc;
        t_last.host_ret = ret;
        t_last.jump = false;
        t_last.set = true;
        RL_MUSTTAIL return g_miss(c, mem);
    }
    return rl_core_miss(c, mem, c->pc, ret);
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    rl_miss_info m = { c->pc, c->pend.pc, RL_MISS_JUMP, 0 };
    c->pend.pc = 0;
    if (g_miss) {
        t_last.target = c->pc;
        t_last.site = m.site;
        t_last.jump = true;
        t_last.set = true;
        RL_MUSTTAIL return g_miss(c, mem);
    }
    return rl_core_miss_at(c, mem, &m);
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    if (insn > 0xFFu)
        return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%04x at guest pc 0x%04llx", insn,
                                (unsigned long long)pc);
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%02x at guest pc 0x%04llx", insn,
                            (unsigned long long)pc);
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}


static const rl_sm83_hook_ops *g_hook_ops;

void rl_sm83_set_hook_ops(const rl_sm83_hook_ops *ops) { g_hook_ops = ops; }

uint8_t rl_sm83_hook_peek(rl_ctx *c, uint8_t *mem, uint16_t a)
{
    if (g_hook_ops && g_hook_ops->peek)
        return g_hook_ops->peek(c, a);
    return mem[a];
}

void rl_sm83_hook_poke(rl_ctx *c, uint8_t *mem, uint16_t a, uint8_t v)
{
    if (g_hook_ops && g_hook_ops->poke)
        g_hook_ops->poke(c, a, v);
    else
        mem[a] = v;
}

static int hook_call_plain(rl_ctx *c, uint8_t *mem, uint16_t fn)
{
    c->sp = (uint16_t)(c->sp - 2u);
    mem[c->sp] = 0xFE;
    mem[(uint16_t)(c->sp + 1u)] = 0xFF;
    rl_fn f = rl_find(c, fn);
    return f ? (int)f(c, mem) : (int)rl_core_miss(c, mem, fn, 0);
}

uint8_t rl_sm83_hook_call(rl_ctx *c, uint8_t *mem, uint64_t fn, uint64_t sp, const uint16_t *args, unsigned n,
                          uint16_t *hl)
{
    unsigned char saved[offsetof(rl_ctx, pend)];
    memcpy(saved, c, sizeof saved);
    if (n > 0)
        c->a = (uint8_t)args[0];
    if (n > 1) {
        c->h = (uint8_t)(args[1] >> 8);
        c->l = (uint8_t)args[1];
    }
    if (n > 2) {
        c->d = (uint8_t)(args[2] >> 8);
        c->e = (uint8_t)args[2];
    }
    c->sp = (uint16_t)sp;
    int r = g_hook_ops && g_hook_ops->call ? g_hook_ops->call(c, mem, (uint16_t)fn) : hook_call_plain(c, mem, (uint16_t)fn);
    if (r != RL_OK) {
        uint32_t kind = c->pend.kind, code = c->pend.code;
        c->pend.kind = RL_PEND_NONE;
        if (kind != RL_PEND_EXIT_PROCESS) {
            rl_guest_fatal(c, "mods", "the guest function 0x%llx that a hook called (rl_call) did not return; a call from a hook must return",
                           (unsigned long long)fn);
            code = c->pend.code;
            c->pend.kind = RL_PEND_NONE;
        }
        rl_process_exit(code);
    }
    uint8_t a = c->a;
    if (hl)
        *hl = (uint16_t)(c->h << 8 | c->l);
    memcpy(c, saved, sizeof saved);
    return a;
}
