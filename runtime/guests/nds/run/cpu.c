/**
 * @file cpu.c
 * @brief The ARM9 and the ARM7 on the Nintendo DS machine.
 *
 * Each CPU is a lifted-code thread with a scheduler CPU of its own (the ARM9
 * one tick per cycle, the ARM7 two) on a fiber of the ordered scheduler, and
 * a dispatch table over the functions of its own units: the CPUs see
 * different code at the same addresses. Lifted code makes every data access
 * through the machine's bus (rl_nds_load, rl_nds_store), which waits for the
 * other CPU before a shared access and charges the cost to the CPU's clock;
 * code fetches cost what the machine's table says for the region, read once
 * into the context's fetch table (rl_ctx.waits) and again when the TCMs
 * move.
 *
 * The first instruction of every lifted function checks that memory holds
 * the bytes it was lifted from. A check is a compare only after a write to
 * code memory (the machine's code epoch moves) or a change of the memory
 * map; otherwise it is two loads. A failed check goes on in the function of
 * another unit lifted from the bytes there, or stops the program with a
 * report: lifted code never falls back to an interpreter.
 *
 * Interrupts are taken at sync points: the budget ends at the tick the IRQ
 * input rises (whenever an access, an event or a write of the I bit could
 * have moved it), the scheduler hook polls the machine, enters IRQ mode and
 * runs the high-level BIOS handler: it stacks r0 to r3, r12 and LR, calls
 * the handler whose address the game stored in its slot (DTCM + 0x3FFC on
 * the ARM9, 0x0380FFFC on the ARM7) and, when the handler returns to the
 * BIOS, unstacks and returns from the exception. SWI runs the high-level
 * BIOS (guests/nds/bios.c); the cycles of both are not measured yet.
 */
#include "cpu.h"
#include "nds_int.h"

#include "gdbstub.h"

#include "bios.h"

#include <relift/settings.h>

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Where an IRQ handler returns into the high-level BIOS (a BIOS address of each CPU no code is lifted at). */
#define BIOS_IRQ_RETURN9 0xFFFF0290u
#define BIOS_IRQ_RETURN7 0x00000290u
/** @brief Cycles charged for an IRQ entry and return, and for a BIOS call, until measured. */
#define BIOS_CYCLES 16u

static rl_nds_arm *cpu_of(rl_ctx *c) { return c->machine; }

static const char *cpu_name(const rl_nds_arm *k) { return k->id == RL_NDS_ARM9 ? "ARM9" : "ARM7"; }

/** @brief Ends the budget by the tick the IRQ input rises at, while the I bit lets it in. */
static void clip(rl_nds_arm *k)
{
    if (k->i)
        return;
    uint64_t at = *k->irq_at;
    if (at == UINT64_MAX)
        return;
    rl_time *t = &k->c->time;
    int64_t left = (int64_t)rl_sched_cycles_to_inline(k->k, at);
    if (left < t->budget) {
        t->deadline -= (uint64_t)(t->budget - left);
        t->budget = left;
    }
}

/** @brief The CPU halted with nothing that can wake it: it leaves the run for good (does not return). */
static void stop_halted(rl_nds_arm *k)
{
    k->stopped = 1;
    rl_sched_leave(k->k);
}

/** @brief The memory map changed under the code without a write: every entry checks its bytes again. */
static void code_moved(rl_nds_run *r) { memset(r->seen, 0, (size_t)r->fn_total * sizeof r->seen[0]); }

/**
 * @brief Fetches from main RAM: the ARM9's through the instruction cache when the protection unit makes them
 * cacheable, the ARM7's in bursts (rl_nds_code_cost7).
 */
/** @brief Empties the context's hot code lines (rl_ctx.hot). */
static void forget_lines(rl_nds_arm *k)
{
    if (!k->hot_any)
        return;
    memset(k->c->hot, 0, sizeof k->c->hot);
    k->hot_any = 0;
}

static int64_t fetch9(rl_ctx *c, uint32_t addr, unsigned log2, unsigned seq)
{
    rl_nds_arm *k = cpu_of(c);
    c->poll = 0;
    if (k->id == RL_NDS_ARM7)
        return rl_nds_code_cost7(k->run->m, addr, 1u << log2, seq);
    unsigned n = rl_nds_code_cost(k->run->m, addr, 1u << log2, seq);
    if (n && k->fast)
        n = (unsigned)rl_sched_cycles_to_inline(k->k, rl_nds_now(k->run->m, RL_NDS_ARM9) + n);
    uint32_t add, drop;
    bool flush;
    rl_nds_code_lines(k->run->m, &add, &drop, &flush);
    if (flush)
        forget_lines(k);
    if (drop && c->hot[(drop >> 5) % RL_ARM32_HOT_LINES] == drop)
        c->hot[(drop >> 5) % RL_ARM32_HOT_LINES] = 0;
    if (add) {
        c->hot[(add >> 5) % RL_ARM32_HOT_LINES] = add;
        c->hot_cost = 1;
        k->hot_any = 1;
    }
    return n;
}

/**
 * @brief Fills the code fetch table of k from the machine's costs (main RAM goes to fetch9). An ARM9 fetch from the
 * bus takes its ticks, two cycles each at 134 MHz; one from the instruction TCM takes a cycle at either clock.
 *
 * coverage: nds/dsi scfg.clk.arm9
 */
static void build_waits(rl_nds_arm *k)
{
    const rl_nds_costs *t = rl_nds_cost_table(k->run->m);
    bool arm9 = k->id == RL_NDS_ARM9;
    unsigned per_tick = arm9 && k->run->m->dsi.fast9 ? 2u : 1u;
    k->fast = per_tick == 2u;
    rl_arm32_tcm tcm = {0};
    if (arm9)
        rl_arm32_cp15_tcm(rl_nds_cp15(k->run->m), &tcm);
    for (unsigned r = 0; r < 16; r++)
        for (unsigned l = 0; l < 3; l++)
            for (unsigned s = 0; s < 2; s++) {
                unsigned ticks = t->t[k->id][RL_NDS_CODE][r][l][arm9 ? 0 : s];
                unsigned cyc = arm9 ? ticks * per_tick : (ticks + 1u) / 2u;
                cyc = cyc > 255u ? 255u : cyc;
                if (arm9 && tcm.itcm_on && ((uint64_t)r << 24) < tcm.itcm_size)
                    cyc = 1;
                else if (r == 0x02)
                    cyc = 0;
                else if (!cyc)
                    cyc = 1;
                k->waits[r * 6u + l * 2u + s] = (uint8_t)cyc;
            }
    k->c->waits = k->waits;
    k->c->fast_fetch = 0;
}

/** @brief How the data access of size bytes at addr follows the instruction's others (RL_NDS_N and the rest). */
static unsigned how(rl_nds_arm *k, rl_ctx *c, uint32_t addr, uint32_t size)
{
    unsigned open = c->data_open;
    unsigned seq = rl_arm32_data_seq(c, addr, size);
    unsigned pair = k->pair;
    k->pair = 0;
    if (pair)
        return RL_NDS_PAIR;
    return seq ? RL_NDS_S : open ? RL_NDS_AFTER : RL_NDS_N;
}

void rl_nds_cpu_pair(rl_ctx *c) { cpu_of(c)->pair = 1; }

enum { POLL_SAMPLE = 1, POLL_COMPARE, POLL_CLEAN, POLL_REPEAT };

static void poll_sync(rl_nds_arm *k, uint64_t next)
{
    rl_ctx *c = k->c;
    unsigned state = c->poll;
    c->poll = 0;
    if ((state != POLL_SAMPLE && state != POLL_COMPARE) || k->run->m->irq[RL_NDS_ARM7].ime)
        return;
    uint64_t now = rl_sched_now_inline(k->k);
    bool same = state == POLL_COMPARE && k->poll.next == next && k->poll.depth == c->depth &&
                !memcmp(k->poll.state, c, sizeof k->poll.state);
    k->poll.period = now - k->poll.tick;
    k->poll.tick = now;
    k->poll.next = next;
    k->poll.depth = c->depth;
    memcpy(k->poll.state, c, sizeof k->poll.state);
    c->poll = same ? POLL_REPEAT : POLL_CLEAN;
}

static bool passive_status(uint64_t addr)
{
    return addr == 0x04000184u || addr == 0x04000180u || addr == 0x04000006u || addr == 0x04000004u;
}

static uint32_t poll_read(rl_nds_arm *k, uint32_t addr)
{
    rl_ctx *c = k->c;
    rl_nds *m = k->run->m;
    unsigned state = c->poll;
    c->poll = 0;
    uint64_t now = rl_sched_now_inline(k->k);
    uint64_t cost = nds_cost(m, RL_NDS_ARM7, RL_NDS_DATA, addr, 2, false);
    if (state == POLL_REPEAT && k->poll.addr == addr && k->poll.period && now + cost + 2 == k->poll.tick + k->poll.period) {
        m->poll7.addr = addr;
        m->poll7.period = k->poll.period;
        m->poll7.value = k->poll.value;
        nds_order(m, RL_NDS_ARM7);
        m->poll7.period = 0;
    }
    uint32_t value = rl_nds_load(m, RL_NDS_ARM7, addr, 2, RL_NDS_N);
    if (c->time.budget > 1 && rl_sched_now_inline(k->k) == now + cost) {
        bool same = (state == POLL_CLEAN || state == POLL_REPEAT) && addr == k->poll.addr && value == k->poll.value;
        c->poll = same ? POLL_COMPARE : POLL_SAMPLE;
        k->poll.addr = addr;
        k->poll.value = value;
        rl_sched_break(k->k);
    }
    return value;
}

uint64_t rl_nds_cpu_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size)
{
    (void)mem;
    rl_nds_arm *k = cpu_of(c);
    unsigned h = how(k, c, (uint32_t)addr & ~(size - 1u), size);
    rl_nds *m = k->run->m;
    if (k->id == RL_NDS_ARM7 && size == 2 && h == RL_NDS_N && passive_status(addr) && !k->poll.debug &&
        !k->run->max_ticks && !m->irq[RL_NDS_ARM7].ime && !nds_dma_live(m, RL_NDS_ARM7))
        return poll_read(k, (uint32_t)addr);
    c->poll = 0;
    uint32_t v;
    if (k->id != RL_NDS_ARM9 || !rl_nds_load9_near(k->run->m, (uint32_t)addr, size, h, &v))
        v = rl_nds_load(k->run->m, k->id, (uint32_t)addr, size, h);
    clip(k);
    return v;
}

void rl_nds_cpu_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value)
{
    (void)mem;
    rl_nds_arm *k = cpu_of(c);
    uint32_t a = (uint32_t)addr & ~(size - 1u);
    c->poll = 0;
    unsigned h = how(k, c, a, size);
    rl_gdb_watch_write(a, size);
    if (k->id != RL_NDS_ARM9 || !rl_nds_store9_near(k->run->m, a, size, (uint32_t)value, h)) {
        rl_nds_store(k->run->m, k->id, a, size, (uint32_t)value, h);
        if (rl_nds_halt_lost(k->run->m, k->id))
            stop_halted(k);
    }
    if (k->id == RL_NDS_ARM9 && a <= 0x04000249u && a + size > 0x04000240u)
        code_moved(k->run);
    if (k->id == RL_NDS_ARM9 && k->fast != k->run->m->dsi.fast9)
        build_waits(k);
    clip(k);
}

uint32_t rl_arm32_mod_read(rl_ctx *c, uint32_t addr, unsigned size)
{
    rl_nds_arm *k = cpu_of(c);
    return rl_nds_read(k->run->m, k->id, addr & ~(size - 1u), size);
}

void rl_arm32_mod_write(rl_ctx *c, uint32_t addr, unsigned size, uint32_t value)
{
    rl_nds_arm *k = cpu_of(c);
    uint32_t a = addr & ~(size - 1u);
    rl_gdb_watch_write(a, size);
    rl_nds_write(k->run->m, k->id, a, size, value);
    if (k->id == RL_NDS_ARM9 && a <= 0x04000249u && a + size > 0x04000240u)
        code_moved(k->run);
}

/** @brief The bytes cpu fetches at pc, as hex for a report. */
static void bytes_at(rl_nds_arm *k, uint32_t pc, char *out, size_t n)
{
    uint8_t b[8];
    rl_nds_code_read(k->run->m, k->id, pc, b, sizeof b);
    size_t o = 0;
    for (unsigned i = 0; i < sizeof b && o + 4 < n; i++)
        o += (size_t)snprintf(out + o, n - o, i ? " %02x" : "%02x", b[i]);
}

/** @brief The cold range of unit u that holds pc, or NULL. */
static const rl_fn_entry *cold_range(const rl_nds_unit *u, uint32_t pc)
{
    const rl_unit *cu = u->cold;
    size_t lo = 0, hi = cu->fn_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cu->fns[mid].guest_addr <= pc)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!lo)
        return NULL;
    const rl_fn_entry *e = &cu->fns[lo - 1];
    uint64_t size = (e->flags & RL_FN_RANGE) && e->guest_size > 2 ? e->guest_size : 2;
    return pc - e->guest_addr < size ? e : NULL;
}

/**
 * @brief The cold copy's function at pc inside a lifted function of k's
 * units, in k's state, whose run of bytes that holds pc matches memory, or
 * NULL. Only that run is compared, as an entry check compares only the
 * entry's: a function can run on from code that was overwritten since,
 * such as a boot stub that jumped to code it copied elsewhere.
 */
static rl_fn cold_at(rl_nds_arm *k, uint32_t pc, unsigned thumb)
{
    const rl_nds_run *r = k->run;
    for (uint32_t n = 0; n < r->p->unit_count; n++) {
        const rl_nds_unit *u = &r->p->units[n];
        if (u->cpu != k->id || !u->cold)
            continue;
        const rl_fn_entry *e = cold_range(u, pc);
        if (!e)
            continue;
        for (uint32_t i = 0; i < u->run_count; i++) {
            const rl_nds_run_bytes *x = &u->runs[i];
            if (pc - x->at >= x->len || (u->fns[x->function].at & 1u) != thumb)
                continue;
            bool same = rl_nds_code_equal(r->m, k->id, x->at, u->blob + x->offset, x->len);
            if (same) {
                k->stats.colds++;
                return e->fn;
            }
        }
    }
    return NULL;
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected);

/**
 * @brief A dispatch miss. The BIOS's IRQ return address, reached by a
 * handler whose host frame is gone, runs the BIOS's return. A jump inside a
 * lifted function, such as a thread's context loaded by the SDK, goes on in
 * the cold copy from the base of the CPU's run: the host frames of the code
 * that jumped are unwound first (a redirect), so switches between threads
 * do not pile up host frames. Code no unit was lifted from stops the
 * program with the CPU, the address and the bytes there.
 */
static uint64_t unfound(rl_ctx *c, uint8_t *mem)
{
    rl_nds_arm *k = cpu_of(c);
    uint32_t pc = c->pc & ~1u;
    if (pc == (k->id == RL_NDS_ARM9 ? BIOS_IRQ_RETURN9 : BIOS_IRQ_RETURN7) && c->m == 0x12) {
        uint32_t to = (uint32_t)irq_return(c, mem, 0);
        return rl_arm32_redirect(c, to);
    }
    rl_fn cold = cold_at(k, pc, c->t);
    if (cold) {
        if (c->depth)
            return rl_arm32_redirect(c, pc);
        c->pc = pc;
        return cold(c, mem);
    }
    char hex[32];
    bytes_at(k, pc, hex, sizeof hex);
    k->stats.unfound++;
    k->stopped = 2;
    return rl_guest_fatal(c, "nds", "unfound code: the %s at 0x%08x (%s state) fetches %s, which no lifted unit holds there", cpu_name(k),
                          pc, c->t ? "Thumb" : "ARM", hex);
}

int rl_nds_cpu_enter(rl_ctx *c, uint32_t unit, uint32_t fn)
{
    rl_nds_arm *k = cpu_of(c);
    rl_nds_run *r = k->run;
    const rl_nds_unit *u = &r->p->units[unit];
    const rl_nds_fn *f = &u->fns[fn];
    if (u->cpu != k->id || (f->at & 1u) != c->t)
        return 1;
    if (rl_nds_cpu_entered(c, unit, fn))
        return 0;
    uint64_t *seen = &r->seen[r->first[unit] + fn];
    uint32_t at = f->at & ~1u;
    k->stats.compares++;
    if (!rl_nds_code_equal(r->m, k->id, at, u->blob + f->offset, f->len))
        return 1;
    rl_nds_code_watch(r->m, k->id, at, f->len);
    *seen = rl_nds_entry_stamp(c);
    return 0;
}

rl_fn rl_nds_cpu_variant(rl_ctx *c, uint32_t pc, unsigned thumb)
{
    rl_nds_arm *k = cpu_of(c);
    rl_nds_run *r = k->run;
    uint32_t at = pc | (thumb & 1u);
    c->pc = pc;
    size_t lo = 0, hi = k->entry_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (k->entries[mid].at < at)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (; lo < k->entry_count && k->entries[lo].at == at; lo++) {
        const rl_nds_unit *u = &r->p->units[k->entries[lo].unit];
        const rl_nds_fn *f = &u->fns[k->entries[lo].fn];
        if (rl_nds_code_equal(r->m, k->id, pc, u->blob + f->offset, f->len)) {
            k->stats.variants++;
            return f->fn;
        }
    }
    return unfound;
}

/** @brief HALT: the CPU waits for IE & IF; when nothing can end the wait it leaves for good. */
static void halt(rl_nds_arm *k)
{
    if (!rl_nds_halt(k->run->m, k->id))
        stop_halted(k);
    clip(k);
}

void rl_nds_cpu_cp_write(rl_ctx *c, uint32_t key, uint32_t value, unsigned cond)
{
    rl_nds_arm *k = cpu_of(c);
    if (!cond || k->id != RL_NDS_ARM9)
        return;
    rl_nds *m = k->run->m;
    forget_lines(k);
    unsigned what = rl_nds_cp15_write(m, key, value);
    if (what & RL_CP15_CHANGED_TCM) {
        build_waits(k);
        code_moved(k->run);
    }
    if (what & RL_CP15_CHANGED_VECTORS)
        k->vectors = rl_arm32_cp15_vectors(rl_nds_cp15(m));
    if (what & (RL_CP15_UNSUPPORTED | RL_CP15_UNDEFINED))
        rl_report_unknown(0x4D435200000000ull | key, "nds", "MCR to coprocessor register key 0x%x (value 0x%08x) is not supported; kept", key,
                          value);
    if (what & RL_CP15_WAIT)
        halt(k);
}

uint32_t rl_nds_cpu_cp_read(rl_ctx *c, uint32_t key)
{
    c->poll = 0;
    rl_nds_arm *k = cpu_of(c);
    return rl_arm32_cp15_read(rl_nds_cp15(k->run->m), key);
}

void rl_nds_cpu_set_i(rl_ctx *c, uint32_t i)
{
    rl_nds_arm *k = cpu_of(c);
    k->i = (uint8_t)(i & 1u);
    clip(k);
}

int rl_nds_cpu_cond_fail(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    if (c->time.budget > 0)
        return RL_OK;
    return rl_sync(c, mem, next);
}

/** @brief A timed word access of the high-level BIOS. */
static uint32_t ld32(rl_nds_arm *k, uint32_t a) { return rl_nds_load(k->run->m, k->id, a, 4, false); }
static void st32(rl_nds_arm *k, uint32_t a, uint32_t v) { rl_nds_store(k->run->m, k->id, a, 4, v, false); }

/** @brief The IRQ handler slot the BIOS reads. */
static uint32_t irq_slot(rl_nds_arm *k)
{
    if (k->id == RL_NDS_ARM7)
        return 0x0380FFFCu;
    rl_arm32_tcm tcm;
    rl_arm32_cp15_tcm(rl_nds_cp15(k->run->m), &tcm);
    return tcm.dtcm_base + 0x3FFCu;
}

static void check_ticks(rl_nds_arm *k)
{
    uint64_t max = k->run->max_ticks;
    if (!max || rl_sched_now(k->k) <= max)
        return;
    rl_guest_fatal(k->c, "nds", "the %s passed tick %llu (--max-ticks)", cpu_name(k), (unsigned long long)max);
    rl_process_exit(rl_common(k->c)->pend.code);
}

/**
 * @brief Enters IRQ mode with LR = next + 4, stacks r0 to r3, r12 and LR,
 * loads the handler the game stored and makes r0 and LR what the BIOS's
 * handler leaves. Returns the handler's address (bit 0 set: Thumb).
 */
static uint32_t irq_frame(rl_nds_arm *k, uint32_t next)
{
    rl_ctx *c = k->c;
    k->stats.irqs++;
    rl_arm32_exception(c, RL_ARM32_IRQ, next + 4u);
    k->i = 1;
    uint32_t sp = c->r[13] - 24u;
    const uint32_t saved[6] = {c->r[0], c->r[1], c->r[2], c->r[3], c->r[12], c->r[14]};
    for (unsigned n = 0; n < 6; n++)
        st32(k, sp + 4u * n, saved[n]);
    c->r[13] = sp;
    uint32_t h = ld32(k, irq_slot(k));
    c->r[0] = 0x04000000u;
    c->r[14] = k->id == RL_NDS_ARM9 ? BIOS_IRQ_RETURN9 : BIOS_IRQ_RETURN7;
    rl_sched_stall(k->k, BIOS_CYCLES);
    return h;
}

/**
 * @brief Takes an interrupt at the sync point before next: through the BIOS's handler with the high vectors, or at the
 * program's own IRQ vector in the instruction TCM with the ARM9's low vectors. The program's handler returns with its
 * own exception return, often to another thread, so it runs as a redirect: the host frames unwind and the run goes on
 * at the vector.
 */
static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    rl_nds_arm *k = cpu_of(c);
    check_ticks(k);
    if (c->poll)
        poll_sync(k, next);
    k->i = c->i;
    if (c->i || !rl_nds_irq_poll(k->run->m, k->id)) {
        clip(k);
        return RL_NO_IRQ;
    }
    if (k->id == RL_NDS_ARM9 && k->vectors != 0xFFFF0000u) {
        k->stats.irqs++;
        rl_arm32_exception(c, RL_ARM32_IRQ, (uint32_t)next + 4u);
        k->i = 1;
        c->t = 0;
        rl_arm32_redirect(c, k->vectors + 0x18u);
        return RL_IRQ_REDIRECT;
    }
    uint32_t h = irq_frame(k, (uint32_t)next);
    rl_arm32_call(c, c->r[14]);
    c->t = (uint8_t)(h & 1u);
    return h & (c->t ? ~1u : ~3u);
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)mem;
    (void)expected;
    rl_nds_arm *k = cpu_of(c);
    uint32_t sp = c->r[13], v[6];
    for (unsigned n = 0; n < 6; n++)
        v[n] = ld32(k, sp + 4u * n);
    c->r[0] = v[0];
    c->r[1] = v[1];
    c->r[2] = v[2];
    c->r[3] = v[3];
    c->r[12] = v[4];
    c->r[13] = sp + 24u;
    uint32_t to = v[5] - 4u;
    rl_arm32_restore(c);
    k->i = c->i;
    rl_sched_stall(k->k, BIOS_CYCLES);
    clip(k);
    return to;
}

/** @brief Where a callback of a BIOS call returns to (a BIOS address of each CPU no code is lifted at). */
#define BIOS_CALL_RETURN9 0xFFFF0298u
#define BIOS_CALL_RETURN7 0x00000298u

/** @brief Runs the guest function at fn for a BIOS call and returns its r0; the caller's registers and mode are kept. */
static uint32_t bios_call(void *user, uint32_t fn, const uint32_t args[4])
{
    rl_nds_arm *k = user;
    rl_ctx *c = k->c;
    uint32_t regs[15], cpsr = rl_arm32_cpsr(c), ret = k->id == RL_NDS_ARM9 ? BIOS_CALL_RETURN9 : BIOS_CALL_RETURN7;
    memcpy(regs, c->r, sizeof regs);
    memcpy(c->r, args, 4 * sizeof args[0]);
    c->r[14] = ret;
    c->t = (uint8_t)(fn & 1u);
    rl_sched_stall(k->k, BIOS_CYCLES);
    int rc = rl_arm32_call_guest(c, NULL, fn & (c->t ? ~1u : ~3u), ret);
    uint32_t r0 = c->r[0];
    if (rc != RL_OK) {
        rl_guest_fatal(c, "nds", "a callback of a BIOS call at 0x%08x did not return", fn);
        rl_process_exit(rl_common(k->c)->pend.code);
    }
    rl_arm32_set_cpsr(c, cpsr);
    memcpy(c->r, regs, sizeof regs);
    return r0;
}

/**
 * @brief The interrupt window of IntrWait: the caller's I bit (its SPSR in the
 * SWI's exception) decides; an interrupt taken runs the game's handler to its
 * return inside the call, then the SWI's registers and mode are back.
 */
static bool bios_irq(void *user)
{
    rl_nds_arm *k = user;
    rl_ctx *c = k->c;
    check_ticks(k);
    uint32_t spsr = c->spsr[2];
    if ((spsr & 0x80u) || !rl_nds_irq_poll(k->run->m, k->id))
        return false;
    if (k->id == RL_NDS_ARM9 && k->vectors != 0xFFFF0000u) {
        rl_guest_fatal(c, "nds", "an IRQ with the ARM9's vectors at 0x%08x: only the BIOS's high vectors are implemented", k->vectors);
        rl_process_exit(rl_common(k->c)->pend.code);
        return false;
    }
    uint32_t regs[15], cpsr = rl_arm32_cpsr(c), lr = c->r[14];
    uint8_t thumb = c->t;
    memcpy(regs, c->r, sizeof regs);
    rl_arm32_set_cpsr(c, spsr);
    uint32_t h = irq_frame(k, lr);
    uint32_t ret = c->r[14], sp = c->r[13];
    c->t = (uint8_t)(h & 1u);
    int rc = rl_arm32_call_guest(c, NULL, h & (c->t ? ~1u : ~3u), ret);
    if (rc != RL_OK) {
        rl_guest_fatal(c, "nds", "an interrupt handler inside a BIOS call did not return");
        rl_process_exit(rl_common(k->c)->pend.code);
        return false;
    }
    for (unsigned n = 0; n < 6; n++)
        (void)ld32(k, sp + 4u * n);
    c->r[13] = sp + 24u;
    rl_arm32_set_cpsr(c, cpsr);
    memcpy(c->r, regs, sizeof regs);
    c->t = thumb;
    k->i = c->i;
    rl_sched_stall(k->k, k->id == RL_NDS_ARM9 ? BIOS_CYCLES + RL_NDS_BIOS_WAKE_IRQ9 : BIOS_CYCLES);
    return true;
}

/** @brief SoftReset's CPU state: the three stacks, system mode, r0 to r12 zero, LR the return address; the code restarts there. */
static int soft_reset(rl_nds_arm *k, const rl_nds_bios_reset *rs)
{
    rl_ctx *c = k->c;
    rl_arm32_set_cpsr(c, RL_ARM32_IRQ | 0xC0u);
    c->r[13] = rs->sp_irq;
    c->r[14] = 0;
    c->spsr[1] = 0;
    rl_arm32_set_mode(c, RL_ARM32_SVC);
    c->r[13] = rs->sp_svc;
    c->r[14] = 0;
    c->spsr[2] = 0;
    rl_arm32_set_cpsr(c, RL_ARM32_SYS);
    for (unsigned n = 0; n < 13; n++)
        c->r[n] = 0;
    c->r[13] = rs->sp_sys;
    c->r[14] = rs->pc;
    c->t = (uint8_t)(rs->pc & 1u);
    k->i = c->i;
    if (rs->cp15)
        rl_nds_cpu_cp_write(c, RL_CP15_KEY(0, 1, 0, 0), RL_NDS_BIOS_RESET_CONTROL, 1);
    clip(k);
    return rl_arm32_redirect(c, rs->pc & (c->t ? ~1u : ~3u));
}

int rl_nds_swi_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    rl_nds_arm *k = cpu_of(c);
    c->poll = 0;
    unsigned number = code & 0xFFu;
    k->stats.swis++;
    uint32_t r[4] = {c->r[0], c->r[1], c->r[2], c->r[3]};
    rl_nds_bios_hooks hooks = {.user = k, .call = bios_call, .irq = bios_irq};
    rl_nds_bios_reset reset = {0};
    switch (rl_nds_bios_swi(k->run->m, k->id, number, r, &hooks, &reset)) {
    case RL_NDS_SWI_STOP:
        stop_halted(k);
        break;
    case RL_NDS_SWI_HANG:
        return rl_guest_fatal(c, "nds", "%s SWI 0x%02x never returns on the console", cpu_name(k), number);
    case RL_NDS_SWI_RESET:
        return soft_reset(k, &reset);
    case RL_NDS_SWI_INVALID:
        k->stats.unknown_swis++;
        return rl_guest_fatal(c, "nds", "%s SWI 0x%02x is no BIOS function: the console jumps to address 0", cpu_name(k), number);
    case RL_NDS_SWI_BIOS_DATA:
        return rl_guest_fatal(c, "nds",
                              "%s SWI 0x%02x reads the BIOS ROM at 0x%08x, which relift does not have (a DSi BIOS RSA key or hash input there); no data is made up",
                              cpu_name(k), number, reset.bios_addr);
    case RL_NDS_SWI_UNKNOWN_RESULT:
        rl_report_unknown(0x5357490000ull | (uint64_t)k->id << 8 | number, "nds",
                          "%s SWI 0x%02x returns data of the BIOS ROM that relift does not have; it returns 0", cpu_name(k), number);
        k->stats.unknown_swis++;
        break;
    case RL_NDS_SWI_OK:
        break;
    }
    memcpy(c->r, r, sizeof r);
    rl_arm32_restore(c);
    k->i = c->i;
    clip(k);
    return RL_OK;
}

/** @brief A word of the cartridge header. */
static uint32_t hdr32(const rl_nds_program *p, size_t at)
{
    const uint8_t *b = p->rom + at;
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

/** @brief Copies len bytes of the cartridge from off to addr as cpu sees it. */
static void load(rl_nds *m, unsigned cpu, uint32_t addr, const uint8_t *src, size_t len)
{
    for (size_t i = 0; i < len; i++)
        rl_nds_write(m, cpu, addr + (uint32_t)i, 1, src[i]);
}

/** @brief The registers GBATEK gives for cartridge boot: system mode, r12 and LR at the entry, the three stacks. */
static void boot_regs(rl_nds_arm *k, uint32_t sp, uint32_t sp_irq, uint32_t sp_svc)
{
    rl_ctx *c = k->c;
    rl_arm32_set_cpsr(c, RL_ARM32_IRQ | 0xC0u);
    c->r[13] = sp_irq;
    c->r[14] = 0;
    rl_arm32_set_mode(c, RL_ARM32_SVC);
    c->r[13] = sp_svc;
    c->r[14] = 0;
    rl_arm32_set_cpsr(c, RL_ARM32_SYS);
    for (unsigned n = 0; n < 12; n++)
        c->r[n] = 0;
    c->r[12] = k->entry;
    c->r[13] = sp;
    c->r[14] = k->entry;
    c->t = (uint8_t)(k->entry & 1u);
    k->entry &= ~1u;
    k->i = c->i;
}

/**
 * @brief The console the cartridge starts as: 0 for DS mode, 1 for DSi mode, -1 for a combination that does not run
 * (logged). A DS cartridge (unit code bit 1 clear) is a DS; a DSi-exclusive one (unit code 3) is a DSi; a DSi-enhanced
 * one (unit code 2) is a DSi unless the console.mode setting says ds.
 *
 * coverage: nds/dsi modes.ds modes.dsi modes.enhanced modes.exclusive modes.select
 */
static int console_mode(const rl_nds_program *p)
{
    uint8_t unit = p->rom_len > 0x12 ? p->rom[0x12] : 0;
    uint32_t want = rl_setting_enum("console.mode");
    bool ds = want == 1, dsi = want == 2;
    if (!(unit & 2)) {
        if (dsi) {
            rl_log(RL_LOG_ERROR, "nds", "console.mode is dsi, but the cartridge is a DS one (unit code %u) and runs in DS mode only", unit);
            return -1;
        }
        return 0;
    }
    if (unit & 1 && ds) {
        rl_log(RL_LOG_ERROR, "nds", "console.mode is ds, but the cartridge is DSi-exclusive (unit code %u) and does not run in DS mode", unit);
        return -1;
    }
    if (p->rom_len < 0x1000) {
        rl_log(RL_LOG_ERROR, "nds", "the DSi cartridge is shorter than its 0x1000-byte header");
        return -1;
    }
    return ds ? 0 : 1;
}

/**
 * @brief GBATEK, Changed ARM9/ARM7 areas: check the four staging capacities and final destinations before loading.
 * The runner starts at handover, so it copies directly from the image to the post-relocation addresses. An empty
 * optional image needs no copy; homebrew may omit its descriptor entirely.
 * coverage: nds/dsi memory.area.dedicated memory.area.general cartridge.twl.relocate
 */
static bool dsi_load_areas(const rl_nds_program *p)
{
    static const struct {
        uint32_t header, start, end;
    } area[] = {
        {0x20, 0x02004000, 0x02280000},
        {0x30, 0x02380000, 0x023C0000},
        {0x1C0, 0x02400000, 0x02680000},
        {0x1D0, 0x02E80000, 0x02F88000},
    };
    for (unsigned i = 0; i < 4; i++) {
        uint32_t h = area[i].header, addr = hdr32(p, h + 8), size = hdr32(p, h + 12);
        if (i >= 2 && !size && !addr && !hdr32(p, h))
            continue;
        if (size > area[i].end - area[i].start || (uint64_t)hdr32(p, h) + size > p->rom_len)
            return false;
        uint64_t end = (uint64_t)addr + size;
        bool main = addr >= (i ? 0x02004000u : 0x02000000u) && addr < 0x02FFC000u && end <= 0x02FFC000u;
        bool wram = addr >= 0x03000000u && addr < 0x0380F000u && end <= 0x0380F000u;
        if ((!main && !wram) || (addr < 0x023FF000u && end > 0x023FEE00u))
            return false;
        for (unsigned j = 0; j < 4; j++)
            if (i != j && addr < area[j].end && end > area[j].start)
                return false;
        if (i < 2) {
            uint32_t entry = hdr32(p, h + 4) & ~1u;
            if (entry < addr || entry >= end)
                return false;
        }
    }
    return true;
}

/** @brief SCFG_EXT7 of a DSi cartridge as the launcher leaves it (GBATEK 13FBFB06h) with bits 0, 1, 2, 10, 18 and 31 from header word 0x1B8. */
static uint32_t dsi_ext7(const rl_nds_program *p)
{
    enum { FROM_HEADER = 0x80040407u, CARTRIDGE = 0x13FBFB06u };
    return (CARTRIDGE & ~FROM_HEADER) | (hdr32(p, 0x1B8) & FROM_HEADER);
}

/**
 * @brief The cartridge's DSi settings: SCFG_EXT9 for a DSi title (GBATEK 8307F100h), SCFG_EXT7 from dsi_ext7, MBK1 to
 * MBK5 from header 0x180, MBK6 to MBK8 of the ARM9 from 0x194 and of the ARM7 from 0x1A0, MBK9 from the three bytes at
 * 0x1AC and the old shared WRAM control from 0x1AF.
 *
 * coverage: nds/dsi cartridge.mbk.apply scfg.ext7.header nwram.header nwram.wramcnt
 */
static void dsi_settings(rl_nds *m, const rl_nds_program *p)
{
    uint32_t title_type = hdr32(p, 0x234);
    if (title_type != 0x00030015u && title_type != 0x00030017u)
        rl_nds_write(m, RL_NDS_ARM7, 0x04004000u, 4, NDS_ROM_NOID);
    rl_nds_dsi_set_ext(m, 0x8307F100u, dsi_ext7(p));
    for (unsigned n = 1; n <= 5; n++)
        rl_nds_dsi_set_mbk(m, n, RL_NDS_ARM9, hdr32(p, 0x180 + 4 * (n - 1)));
    for (unsigned n = 6; n <= 8; n++) {
        rl_nds_dsi_set_mbk(m, n, RL_NDS_ARM9, hdr32(p, 0x194 + 4 * (n - 6)));
        rl_nds_dsi_set_mbk(m, n, RL_NDS_ARM7, hdr32(p, 0x1A0 + 4 * (n - 6)));
    }
    rl_nds_dsi_set_mbk(m, 9, RL_NDS_ARM7, hdr32(p, 0x1AC) & 0x00FFFFFFu);
    rl_nds_write(m, RL_NDS_ARM9, 0x04000247u, 1, p->rom[0x1AF]);
    rl_nds_dsi_set_tsc_mode(m, p->rom_len > 0x1BF && (p->rom[0x1BF] & 1));
}

enum { DSI_CART_DEVICE_LIST_SIZE = 0x400, DSI_DEVICE_ENTRY_SIZE = 0x54, DSI_DEVICE_FOOTER = 0x3C0 };

/** @brief Validates and normalizes the ARM7 destination of a device list. */
static bool dsi_cart_device_list_addr(const rl_nds_program *p, uint32_t *out)
{
    uint32_t addr = hdr32(p, 0x1D4);
    if ((addr >> 24) == 0x0C || (addr >> 24) == 0x0D)
        addr = (addr & 0x00FFFFFFu) | 0x02000000u;
    const uint64_t end = (uint64_t)addr + DSI_CART_DEVICE_LIST_SIZE;
    bool main = addr >= 0x02004000u && end <= 0x02FFC000u && !(addr < 0x023FF000u && end > 0x023FEE00u);
    bool private_wram = addr >= 0x03800000u && end <= 0x0380F000u;
    if (!main && !private_wram)
        return false;
    *out = addr;
    return true;
}

static uint8_t *device_entry(uint8_t *out, uint8_t letter, uint8_t flags, uint8_t access, const char *name, const char *path)
{
    out[0] = letter;
    out[1] = flags;
    out[2] = access;
    memcpy(out + 4, name, strlen(name));
    memcpy(out + 0x14, path, strlen(path));
    return out + DSI_DEVICE_ENTRY_SIZE;
}

/** @brief Builds only the profiles defined in GBATEK's DSi SD/MMC Device List, before any guest memory is written. */
static bool dsi_device_list(const rl_nds_program *p, uint32_t *addr, uint8_t out[DSI_CART_DEVICE_LIST_SIZE])
{
    uint32_t rights = hdr32(p, 0x1B4) & 0x18u;
    uint32_t type = hdr32(p, 0x234), title = hdr32(p, 0x230);
    bool cart = (type & 0xFFu) == 0;
    const char *why = NULL;
    *addr = 0;
    if (!hdr32(p, 0x1D4) || (cart ? rights != 0 : rights == 0))
        return true;
    if (!dsi_cart_device_list_addr(p, addr)) {
        rl_log(RL_LOG_ERROR, "nds", "unsupported DSi cartridge device list destination 0x%08x", hdr32(p, 0x1D4));
        return false;
    }
    if (!rights)
        return true;
    if (type == 0x00030017u)
        why = "unsupported TWL launcher device list profile";
    else if (type != 0x00030004u)
        why = "unsupported TWL system or unknown title device list profile";
    else if (!p->dsi_content_id)
        why = "TWL installed title device list requires a TMD boot content ID";
    if (why) {
        rl_log(RL_LOG_ERROR, "nds", "%s", why);
        return false;
    }
    uint8_t *next = out;
    if (rights & 0x10u) {
        next = device_entry(next, 'A', 0x81, 0, "nand", "/");
        next = device_entry(next, 'B', 0xA1, 0, "nand2", "/");
        next = device_entry(next, 'D', 0x11, 4, "shared1", "nand:/shared1");
        next = device_entry(next, 'F', 0x31, 6, "photo", "nand2:/photo");
        if (hdr32(p, 0x23C)) {
            char path[0x40];
            snprintf(path, sizeof path, "nand:/title/00030004/%08" PRIx32 "/data/private.sav", title);
            next = device_entry(next, 'G', 0x09, 6, "dataPrv", path);
        }
        if (hdr32(p, 0x238)) {
            char path[0x40];
            snprintf(path, sizeof path, "nand:/title/00030004/%08" PRIx32 "/data/public.sav", title);
            next = device_entry(next, 'H', 0x09, 6, "dataPub", path);
        }
    }
    if (rights & 8u)
        device_entry(next, 'I', 0, 6, "sdmc", "/");
    snprintf((char *)out + DSI_DEVICE_FOOTER, DSI_CART_DEVICE_LIST_SIZE - DSI_DEVICE_FOOTER,
             "nand:/title/00030004/%08" PRIx32 "/content/%08" PRIx32 ".app", title, *p->dsi_content_id);
    return true;
}

/**
 * @brief The cartridge's ARM9i and ARM7i binaries at their RAM addresses (header 0x1C0 and 0x1D0), and the header
 * copies of the DSi boot RAM (GBATEK "BIOS RAM Usage", DSi): the full header at 0x02FFC000 as for a cartridge and at
 * 0x02FFE000, the short headers (0x160 bytes) at 0x02FFFA80 and 0x02FFFE00. Returns -1 for a binary outside the image.
 *
 * coverage: nds/dsi cartridge.twl.areas memory.boot.ram memory.boot.header bios.ram
 */
static int dsi_load(rl_nds *m, const rl_nds_program *p, uint32_t list_addr, const uint8_t *device_list)
{
    static const size_t at[2] = {0x1C0, 0x1D0};
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        uint32_t off = hdr32(p, at[cpu]), ram = hdr32(p, at[cpu] + 8), size = hdr32(p, at[cpu] + 12);
        if (!off || !size)
            continue;
        if ((uint64_t)off + size > p->rom_len)
            return -1;
        load(m, cpu, ram, p->rom + off, size);
    }
    if (list_addr)
        load(m, RL_NDS_ARM7, list_addr, device_list, DSI_CART_DEVICE_LIST_SIZE);
    load(m, RL_NDS_ARM9, 0x02FFC000u, p->rom, 0x1000);
    load(m, RL_NDS_ARM9, 0x02FFE000u, p->rom, 0x1000);
    load(m, RL_NDS_ARM9, 0x02FFFA80u, p->rom, 0x160);
    load(m, RL_NDS_ARM9, 0x02FFFE00u, p->rom, 0x160);
    return 0;
}

/**
 * @brief The memory the BIOS and firmware leave at cartridge boot (GBATEK
 * "BIOS RAM Usage"): the header at 0x027FFE00, the boot indicator, both
 * binaries at their RAM addresses as stored, the shared work RAM given to
 * the ARM7, POWCNT1 at 0x820F (the oracle's boot) and the ARM9's vectors
 * high. A cartridge that starts as a DSi (console_mode) gets the DSi's: 16 MiB
 * RAM, SCFG and MBK from the header, the ARM9i and ARM7i binaries after the
 * two main ones, and the boot RAM at 0x02FFxxxx instead. Runs before the
 * machine is attached to the scheduler, whose clocks have not started.
 *
 * coverage: nds/dsi cartridge.hdr.ntrarea modes.ram.restrict
 */
static int boot_memory(rl_nds_run *r)
{
    const rl_nds_program *p = r->p;
    rl_nds *m = r->m;
    if (p->rom_len < 0x170) {
        rl_log(RL_LOG_ERROR, "nds", "the cartridge image is shorter than its header");
        return -1;
    }
    int dsi = console_mode(p);
    if (dsi < 0)
        return -1;
    uint32_t list_addr = 0;
    uint8_t device_list[DSI_CART_DEVICE_LIST_SIZE] = {0};
    if ((dsi && !dsi_load_areas(p)) ||
        (!dsi && (p->rom[0x12] & 2u) && (hdr32(p, 0x2C) > 0x280000u || hdr32(p, 0x3C) > 0x40000u))) {
        rl_log(RL_LOG_ERROR, "nds", "invalid DSi cartridge load area or entry point");
        return -1;
    }
    if (dsi) {
        if (!dsi_device_list(p, &list_addr, device_list))
            return -1;
        rl_nds_set_dsi(m, true);
        dsi_settings(m, p);
    } else if (p->rom[0x12] & 2u) {
        m->dsi.ntr = true;
        nds_scfg_reset(m);
    }
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        size_t h = cpu == RL_NDS_ARM9 ? 0x20 : 0x30;
        uint32_t off = hdr32(p, h), entry = hdr32(p, h + 4), ram = hdr32(p, h + 8), size = hdr32(p, h + 12);
        if ((uint64_t)off + size > p->rom_len) {
            rl_log(RL_LOG_ERROR, "nds", "the cartridge's binaries lie outside the image");
            return -1;
        }
        load(m, cpu, ram, p->rom + off, size);
        r->cpu[cpu].entry = entry;
    }
    if (dsi && dsi_load(m, p, list_addr, device_list) != 0) {
        rl_log(RL_LOG_ERROR, "nds", "the cartridge's ARM9i or ARM7i binary lies outside the image");
        return -1;
    }
    if (!dsi)
        load(m, RL_NDS_ARM9, 0x027FFE00u, p->rom, 0x170);
    if (rl_nds_set_cartridge(m, p->rom, p->rom_len) != 0)
        return -1;
    if (dsi) {
        rl_nds_boot_state_dsi(m, dsi_ext7(p));
    } else {
        rl_nds_boot_state(m);
        rl_nds_write(m, RL_NDS_ARM9, 0x027FFC40u, 2, 1);
        rl_nds_write(m, RL_NDS_ARM9, 0x04000247u, 1, 3);
    }
    rl_nds_write(m, RL_NDS_ARM9, 0x04000304u, 2, 0x820F);
    rl_nds_cp15_write(m, RL_CP15_KEY(0, 1, 0, 0), rl_nds_cp15(m)->control | RL_CP15_HIGH_VECTORS);
    r->cpu[RL_NDS_ARM9].vectors = rl_arm32_cp15_vectors(rl_nds_cp15(m));
    return 0;
}

static int by_entry(const void *a, const void *b)
{
    const nds_entry *x = a, *y = b;
    if (x->at != y->at)
        return x->at < y->at ? -1 : 1;
    if (x->unit != y->unit)
        return x->unit < y->unit ? -1 : 1;
    return x->fn < y->fn ? -1 : x->fn > y->fn;
}

/** @brief The dispatch table and the entry list of k's units; the first unit to name an address holds its slot. */
static int build_dispatch(rl_nds_run *r, rl_nds_arm *k)
{
    const rl_nds_program *p = r->p;
    uint64_t lo = UINT64_MAX, hi = 0;
    uint32_t n = 0;
    for (uint32_t u = 0; u < p->unit_count; u++) {
        const rl_nds_unit *x = &p->units[u];
        if (x->cpu != k->id)
            continue;
        if (x->unit->abi_version != RL_ABI_VERSION || x->unit->ctx_size != sizeof(rl_ctx)) {
            rl_log(RL_LOG_ERROR, "nds", "unit %s was built for ABI %u and a %u-byte context, the runtime has %u and %u", x->name,
                   x->unit->abi_version, x->unit->ctx_size, RL_ABI_VERSION, (unsigned)sizeof(rl_ctx));
            return -1;
        }
        for (uint32_t f = 0; f < x->fn_count; f++) {
            uint64_t a = x->fns[f].at & ~1u;
            lo = a < lo ? a : lo;
            hi = a + 2 > hi ? a + 2 : hi;
            n++;
        }
    }
    if (!n)
        return 0;
    k->lo = lo;
    k->count = (hi - lo) >> RL_ARM32_CODE_SHIFT;
    k->table = calloc(k->count, sizeof *k->table);
    k->entries = calloc(n, sizeof *k->entries);
    if (!k->table || !k->entries)
        return -1;
    for (uint32_t u = 0; u < p->unit_count; u++) {
        const rl_nds_unit *x = &p->units[u];
        if (x->cpu != k->id)
            continue;
        for (uint32_t f = 0; f < x->fn_count; f++) {
            uint64_t i = ((x->fns[f].at & ~1u) - lo) >> RL_ARM32_CODE_SHIFT;
            if (!k->table[i])
                k->table[i] = x->fns[f].fn;
            k->entries[k->entry_count++] = (nds_entry){x->fns[f].at, u, f};
        }
    }
    qsort(k->entries, k->entry_count, sizeof *k->entries, by_entry);
    rl_dispatch_own(k->c, k->table, k->lo, k->count);
    return 0;
}

int rl_nds_run_init(rl_nds_run *r, const rl_nds_program *p)
{
    memset(r, 0, sizeof *r);
    r->p = p;
    rl_sched_config cfg = {.ordered = true};
    r->s = rl_sched_create(&cfg);
    r->m = rl_nds_create();
    if (!r->s || !r->m)
        goto fail;
    for (unsigned i = 0; i < 2; i++) {
        rl_nds_arm *k = &r->cpu[i];
        k->run = r;
        k->id = i;
        k->k = rl_sched_add_cpu(r->s, i == RL_NDS_ARM9 ? 1u : 2u);
        k->irq_at = rl_nds_irq_at_ref(r->m, i);
        k->t = rl_thread_alloc();
        if (!k->k || !k->t)
            goto fail;
    }
    if (boot_memory(r) != 0)
        goto fail;
    r->m->teak_images = p->teak_images;
    if (rl_nds_attach(r->m, r->s, r->cpu[0].k, r->cpu[1].k) != 0)
        goto fail;
    r->first = calloc(p->unit_count + 1u, sizeof *r->first);
    if (!r->first)
        goto fail;
    for (uint32_t u = 0; u < p->unit_count; u++) {
        r->first[u] = r->fn_total;
        r->fn_total += p->units[u].fn_count;
    }
    r->seen = calloc(r->fn_total + 1u, sizeof *r->seen);
    if (!r->seen)
        goto fail;
    for (unsigned i = 0; i < 2; i++) {
        rl_nds_arm *k = &r->cpu[i];
        if (rl_sched_attach(k->k, k->t) != 0)
            goto fail;
        k->c = k->t->ctx;
        k->c->machine = k;
        k->view = (rl_nds_enter_view){.first = r->first, .seen = r->seen, .epoch = rl_nds_code_epoch_ref(r->m)};
        if (build_dispatch(r, k) != 0)
            goto fail;
        build_waits(k);
        rl_sched_set_irq(k->k, irq_enter);
        rl_sched_set_irq_return(k->k, irq_return);
    }
    boot_regs(&r->cpu[RL_NDS_ARM9], 0x03002F7Cu, 0x03003F80u, 0x03003FC0u);
    boot_regs(&r->cpu[RL_NDS_ARM7], 0x0380FD80u, 0x0380FF80u, 0x0380FFC0u);
    return 0;
fail:
    rl_nds_run_free(r);
    return -1;
}

static void body(rl_sched_cpu *s, void *arg)
{
    rl_nds_arm *k = arg;
    rl_thread_bind(k->t);
    rl_sched_run(s);
    int rc = rl_arm32_run(k->c, NULL, k->entry);
    const rl_pending *pd = &rl_common(k->c)->pend;
    if (rc != RL_OK && pd->kind == RL_PEND_EXIT_PROCESS)
        rl_process_exit(pd->code);
    if (!k->stopped)
        k->stopped = 2;
}

#if defined(RL_DEBUG_STUB)
/** @brief The run the GDB server serves. */
static rl_nds_run *g_gdb_run;

/**
 * docgen:region gdb
 * @brief The GDB server's threads: 1 the ARM9, 2 the ARM7. Both CPUs are fibers of one host thread, so a stop ends
 * when the first of them parks at a sync point (one_runs); the other is then suspended inside the scheduler with its
 * registers stored, at its last sync point (pc exact) or at a memory access it made since (pc of that sync point,
 * marked so in the thread list).
 * docgen:end
 */
static uint32_t gdb_threads(rl_gdb_thread *out, uint32_t max)
{
    rl_nds_run *r = g_gdb_run;
    if (!r)
        return 0;
    for (uint32_t i = 0; i < 2 && i < max; i++) {
        rl_nds_arm *k = &r->cpu[i];
        uint64_t pc = 0;
        bool exact = rl_sched_sync_pc(k->k, &pc);
        if (!pc) {
            /* No sync point yet: the CPU has not run, or waits at an access of its first block. */
            pc = k->entry;
            exact = false;
        }
        bool running = !k->stopped;
        out[i] = (rl_gdb_thread){ .id = i + 1u, .ctx = k->c, .core = (int32_t)i, .running = running,
                                  .has_pc = pc != 0, .pc_exact = exact, .pc = pc };
    }
    return 2;
}

/**
 * docgen:region gdb-memory
 * @brief Memory of the selected CPU's map (thread 1 the ARM9's, 2 the ARM7's) without timing or side effects
 * (rl_nds_peek: the I/O registers through their devices' peeks); writes as the CPU's untimed stores (rl_nds_write).
 * docgen:end
 */
static size_t gdb_read(uint64_t tid, uint64_t a, uint8_t *dst, size_t n)
{
    rl_nds_run *r = g_gdb_run;
    unsigned cpu = tid == 2 ? RL_NDS_ARM7 : RL_NDS_ARM9;
    size_t i = 0;
    uint32_t v;
    for (; r && i < n && a + i <= UINT32_MAX && rl_nds_peek(r->m, cpu, (uint32_t)(a + i), 1, &v); i++)
        dst[i] = (uint8_t)v;
    return i;
}

static bool gdb_write(uint64_t tid, uint64_t a, const uint8_t *src, size_t n)
{
    rl_nds_run *r = g_gdb_run;
    unsigned cpu = tid == 2 ? RL_NDS_ARM7 : RL_NDS_ARM9;
    if (!r || a + n > (uint64_t)UINT32_MAX + 1)
        return false;
    for (size_t i = 0; i < n; i++)
        rl_nds_write(r->m, cpu, (uint32_t)(a + i), 1, src[i]);
    return true;
}

static const rl_gdb_guest g_gdb_guest = {
    .threads = gdb_threads, .mem_read = gdb_read, .mem_write = gdb_write, .clocked = true, .one_runs = true,
    .pc_breaks = true, .bus_watch = true
};
#endif

static void publish_hooks(void *data)
{
    rl_nds_run *r = data;
    for (unsigned i = 0; i < 2; i++)
        rl_arm32_set_lines(r->cpu[i].c, 0, 1ull << RL_NDS_LINE_WAKE9 | 1ull << RL_NDS_LINE_WAKE7);
    rl_arm32_set_miss(unfound);
    rl_arm32_set_fetch_hook(fetch9);
    r->hooks = true;
}

int rl_nds_run_start(rl_nds_run *r)
{
    rl_startup *tx = rl_startup_begin();
    if (rl_startup_defer(tx, publish_hooks, NULL, r) != 0) {
        rl_startup_abort(tx);
        return -1;
    }
    for (unsigned i = 0; i < 2; i++)
        if (rl_sched_spawn(r->cpu[i].k, body, &r->cpu[i]) != 0) {
            rl_startup_abort(tx);
            return -1;
        }
    if (rl_startup_commit(tx) != 0)
        return -1;
#if defined(RL_DEBUG_STUB)
    g_gdb_run = r;
    r->cpu[RL_NDS_ARM7].poll.debug = rl_gdb_start(rl_arm32_gdb(), &g_gdb_guest);
#endif
    if (rl_sched_main(r->s) != 0)
        return -1;
    return r->cpu[0].stopped == 1 && r->cpu[1].stopped == 1 ? 0 : 1;
}

void rl_nds_run_free(rl_nds_run *r)
{
#if defined(RL_DEBUG_STUB)
    if (g_gdb_run == r)
        g_gdb_run = NULL;
#endif
    if (r->hooks) {
        rl_arm32_set_miss(NULL);
        rl_arm32_set_fetch_hook(NULL);
    }
    if (r->s)
        rl_sched_destroy(r->s);
    if (r->m)
        rl_nds_destroy(r->m);
    for (unsigned i = 0; i < 2; i++) {
        free(r->cpu[i].table);
        free(r->cpu[i].entries);
        if (r->cpu[i].t)
            rl_thread_free(r->cpu[i].t);
    }
    free(r->first);
    free(r->seen);
    memset(r, 0, sizeof *r);
}
