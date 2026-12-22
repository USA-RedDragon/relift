/**
 * @file run.c
 * @brief The run layer's half that lifted code reaches: the CPU's accesses
 * outside MEM1's cached window (rl_gc_cpu_read, rl_gc_cpu_write), the halt
 * of a branch to itself, and the PowerPC layer's hooks for the GameCube:
 * the time base, the supervisor operations (decrementer, locked-cache DMA,
 * instruction cache invalidation) and the binding of lifted code.
 */
#include <stdio.h>
#include <relift/finish.h>
#include <stdlib.h>
#include "gcmain.h"
#include "gc_int.h"
#include "ppc.h"

#include <stdlib.h>
#include <string.h>

static rl_gc *g_m;
static rl_gc *registered_machine;
static rl_gc_run_stats g_stats;
/* The scheduler's CPU, when the program runs on one (rl_gc_main); tests
 * without one count the time base by the guest clock. */
static rl_sched_cpu *g_k;

/* MSR[EE]: external interrupts enabled. */
#define MSR_EE 0x8000u

/* CPU cycles per time base tick: 486 MHz over the bus clock / 4. */
#define TB_CYCLES (RL_GC_CPU_HZ / (RL_GC_BUS_HZ / 4u))

/* The time base: the CPU clock over TB_CYCLES (one cycle per instruction,
 * inferred) plus the offset the guest's last write set; the decrementer
 * counts down at the same rate from the value written, at the raw time base
 * it was written at, whatever the guest writes to the time base after. */
static int64_t g_tb_offset;
static uint32_t g_dec;
static uint64_t g_dec_at;
static bool g_dec_pending;
static rl_event g_dec_event;

/* Without a scheduler the devices still start at boot, not host uptime. */
static uint64_t g_boot_ns;

static uint64_t tb_raw(void)
{
    if (g_k)
        return rl_sched_cycles(g_k) / TB_CYCLES;
    uint64_t elapsed = rl_guest_clock_ns() - g_boot_ns;
    return (uint64_t)((unsigned __int128)elapsed * (g_m && g_m->model == RL_GC_WII ? RL_WII_BUS_HZ / 4u : RL_GC_TB_HZ) / 1000000000u);
}

static uint64_t timebase(rl_ctx *c)
{
    (void)c;
    return tb_raw() + (uint64_t)g_tb_offset;
}

/* The decrementer's interrupt: requested when DEC passes from 0 to -1, that
 * is g_dec + 1 ticks after the write when bit 31 was clear (750CL manual,
 * section 2.1.2.5); the request stays until taken. */
static void dec_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)e;
    (void)when;
    g_dec_pending = true;
    rl_sched_break(g_k);
}

static void dec_post(void)
{
    if (!g_k)
        return;
    rl_sched_cancel(rl_sched_of(g_k), &g_dec_event);
    if (g_dec & 0x80000000u)
        return;
    uint64_t at = (g_dec_at + g_dec + 1u) * TB_CYCLES;
    rl_sched_post(rl_sched_of(g_k), &g_dec_event, at);
}

/* Lifted code bound at run time (docs/abi.md section 6.1). Every lifted
 * function has the FNV-1a hash of the bytes it was lifted from (MEM1 at
 * boot). icbi of a line, or HID0[ICFI], empties the dispatch slots of the
 * functions whose extent it touches; the next entry misses, and the miss
 * hook binds the function again only when its bytes still hash the same.
 * Code that changed is never interpreted: the miss goes on to the core's
 * missed-code path. */
typedef struct code_fn {
    const rl_fn_entry *e;
    uint64_t hash;
    /* Lifted from a traced region's bytes: checked at every entry. */
    bool traced;
    uint32_t next;
} code_fn;

typedef struct {
    uint32_t count;
    uint32_t bucket[4096];
    code_fn fns[];
} code_index;

static code_index *committed_code;
static _Thread_local code_index *loading_code;

static code_index *current_code(void) { return loading_code ? loading_code : committed_code; }

static void publish_code(void *data)
{
    free(committed_code);
    committed_code = data;
    __atomic_store_n(&registered_machine, g_m, __ATOMIC_RELEASE);
    loading_code = NULL;
}

static void discard_code(void *data)
{
    loading_code = NULL;
    free(data);
}

static void code_slot(uint64_t addr, rl_fn fn)
{
    rl_startup *tx = rl_startup_current();
    if (tx)
        rl_startup_set(tx, addr, fn);
    else
        rl_dispatch_set(addr, fn);
}

static uint32_t bucket(uint64_t target)
{
    return ((uint32_t)target * UINT32_C(0x9e3779b9)) >> 20;
}

static uint64_t fnv(const uint8_t *p, uint32_t n)
{
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (uint32_t i = 0; i < n; i++)
        h = (h ^ p[i]) * UINT64_C(0x100000001b3);
    return h;
}

static uint32_t extent(const rl_fn_entry *e) { return e->guest_size ? e->guest_size : 4u; }

static bool hash_of(const rl_fn_entry *e, uint64_t *h)
{
    uint32_t n = extent(e);
    int64_t off = rl_gc_mem1_offset((uint32_t)e->guest_addr, n);
    if (off < 0)
        return false;
    *h = fnv(rl_gc_mem1(g_m) + off, n);
    return true;
}

/* The region that holds all of e's extent, if any. */
static const rl_gc_code_region *region_of(const rl_fn_entry *e, const rl_gc_code_region *r, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (e->guest_addr >= r[i].addr && e->guest_addr + extent(e) <= (uint64_t)r[i].addr + r[i].len)
            return &r[i];
    return NULL;
}

int rl_gc_code_init(const rl_unit *const *units, uint32_t count, const rl_gc_code_region *traced, uint32_t traced_count)
{
    uint64_t n = 0;
    for (uint32_t u = 0; u < count; u++)
        n += units[u]->fn_count;
    if (n > UINT32_MAX || n > (SIZE_MAX - sizeof(code_index)) / sizeof(code_fn))
        return -1;
    code_index *index = calloc(1, sizeof *index + n * sizeof(code_fn));
    if (!index)
        return -1;
    rl_startup *tx = rl_startup_current();
    if (tx) {
        if (rl_startup_defer(tx, publish_code, discard_code, index) != 0) {
            free(index);
            return -1;
        }
        loading_code = index;
    } else {
        publish_code(index);
    }
    for (uint32_t u = 0; u < count; u++)
        for (uint32_t i = 0; i < units[u]->fn_count; i++) {
            code_fn *f = &index->fns[index->count];
            f->e = &units[u]->fns[i];
            const rl_gc_code_region *r = region_of(f->e, traced, traced_count);
            f->traced = r != NULL;
            if (r) {
                f->hash = fnv(r->bytes + (f->e->guest_addr - r->addr), extent(f->e));
                code_slot(f->e->guest_addr, NULL);
                index->count++;
            } else if (hash_of(f->e, &f->hash))
                index->count++;
        }
    /* Prepend in reverse so duplicate targets keep registration order. */
    for (uint32_t i = index->count; i > 0; i--) {
        code_fn *f = &index->fns[i - 1];
        uint32_t slot = bucket(f->e->guest_addr);
        f->next = index->bucket[slot];
        index->bucket[slot] = i;
    }
    return 0;
}

void rl_gc_code_invalidate(uint32_t lo, uint32_t n)
{
    code_index *index = current_code();
    for (uint32_t i = 0; index && i < index->count; i++) {
        const rl_fn_entry *e = index->fns[i].e;
        uint64_t end = e->guest_addr + (e->guest_size ? e->guest_size : 4u);
        if (e->guest_addr < (uint64_t)lo + n && end > lo)
            code_slot(e->guest_addr, NULL);
    }
}

static uint64_t report_return(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return c->lr;
}

static rl_fn miss(rl_ctx *c, uint64_t target)
{
    /* Do not put a REL in the static dispatch table: every indirect entry
     * (including an rfi) must observe OSUnlink and address reuse. */
    rl_fn rel = target <= UINT32_MAX ? rl_gc_rel_on(g_m, (uint32_t)target) : NULL;
    if (rel) {
        c->pc = target;
        return rel;
    }
    /* BS2 supplies the optional report callback outside lifted code. */
    if (target == 0x81300000 && !memcmp(rl_gc_mem1(g_m) + 0x1300000, "\x4e\x80\x00\x20", 4))
        return report_return;
    code_index *index = current_code();
    for (uint32_t link = index ? index->bucket[bucket(target)] : 0; link; link = index->fns[link - 1].next) {
        uint32_t i = link - 1;
        const code_fn *f = &index->fns[i];
        uint64_t h;
        if (f->e->guest_addr == target && hash_of(f->e, &h) && h == f->hash) {
            if (!f->traced)
                code_slot(target, f->e->fn);
            return f->e->fn;
        }
    }
    /* Code run with translation off (MSR[IR] clear: libogc's PPCEarlyInit
     * rfi's to PPCEarlyInitImpl at its physical address) is the same MEM1
     * bytes as the cached window's: the lifted code at 0x80000000 | target
     * runs it, unbound each time (the alias is not cached, so icbi and the
     * hash checks of the cached address keep covering it). Inferred: the
     * lifted code computes link addresses in the cached window, which
     * aliases the same memory; a program that compares a link register with
     * a physical address would see the difference. */
    if (target < RL_GC_MEM1_SIZE) {
        uint64_t alias = RL_GC_MEM1_CACHED | target;
        rl_startup *tx = rl_startup_current();
        rl_fn fn = tx ? rl_startup_find(tx, alias) : rl_dispatch_find(alias);
        if (!fn)
            fn = miss(c, alias);
        if (fn) {
            g_stats.physical++;
            c->pc = alias;
            return fn;
        }
    }
    return NULL;
}

static uint64_t sup(rl_ctx *c, uint8_t *mem, unsigned op, uint64_t a)
{
    (void)mem;
    switch (op) {
    case RL_PPC_SUP_DEC_READ:
        (void)c;
        return (uint32_t)(g_dec - (uint32_t)(tb_raw() - g_dec_at));
    case RL_PPC_SUP_DEC_WRITE:
        g_dec = (uint32_t)a;
        g_dec_at = tb_raw();
        g_dec_pending = false;
        dec_post();
        return 0;
    case RL_PPC_SUP_TBL_WRITE:
    case RL_PPC_SUP_TBU_WRITE: {
        uint64_t tb = timebase(c);
        uint64_t want = op == RL_PPC_SUP_TBL_WRITE ? (tb & ~UINT64_C(0xFFFFFFFF)) | (uint32_t)a
                                                   : (tb & UINT64_C(0xFFFFFFFF)) | a << 32;
        g_tb_offset += (int64_t)(want - tb);
        return 0;
    }
    case RL_PPC_SUP_WPAR_READ:
        /* No gather pipe yet: its buffer is always empty. */
        return a & ~UINT64_C(1);
    case RL_PPC_SUP_WPAR_WRITE:
        return 0;
    case RL_PPC_SUP_DMA:
        if (rl_gc_lc_dma(g_m, (uint32_t)(a >> 32), (uint32_t)a) != 0)
            rl_log(RL_LOG_ERROR, "gc", "locked-cache DMA with memory address %#x outside MEM1", (uint32_t)(a >> 32) & ~31u);
        return 0;
    case RL_PPC_SUP_ICBI:
        rl_gc_code_invalidate((uint32_t)a & ~31u, 32u);
        return 0;
    case RL_PPC_SUP_ICFI:
        rl_gc_code_invalidate(RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE);
        return 0;
    default:
        rl_stop("gc", "unknown supervisor operation %u", op);
    }
}

rl_gc *rl_gc_run_machine(void)
{
    rl_gc *binding = __atomic_load_n(&registered_machine, __ATOMIC_ACQUIRE);
    rl_startup_read_barrier();
    return binding;
}

const rl_gc_run_stats *rl_gc_run_get_stats(void) { return &g_stats; }

void rl_gc_run_clock(rl_sched_cpu *k)
{
    g_k = k;
    g_dec_event.fire = dec_fire;
    g_dec_event.opaque = NULL;
    if (k)
        rl_sched_set_irq(k, rl_gc_irq);
}

/* The n low bytes of v reversed: a register value (host order) to memory
 * order with the first byte low, and back. */
static uint64_t swap(uint64_t v, uint32_t n)
{
    uint64_t r = 0;
    for (uint32_t i = 0; i < n; i++)
        r |= (v >> (8 * i) & 0xFFu) << (8 * (n - 1 - i));
    return r;
}

/** @brief Whether RELIFT_GC_IO_TRACE is set; read once (the accessors run for every device access). */
static bool io_trace(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("RELIFT_GC_IO_TRACE") != NULL;
    return on;
}

/** @brief Whether RELIFT_GC_IDLE_TRACE is set; read once. */
static bool idle_trace(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("RELIFT_GC_IDLE_TRACE") != NULL;
    return on;
}

void rl_gc_psq_clock(void)
{
    rl_gc_advance(g_m, tb_raw());
}

uint64_t rl_gc_cpu_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size)
{
    (void)c;
    rl_gc_set_now(g_m, tb_raw());
    (void)mem;
    uint32_t a = (uint32_t)addr;
    const uint8_t *p = rl_gc_ram(g_m, a, size);
    if (p) {
        uint64_t v = 0;
        for (uint32_t i = 0; i < size; i++)
            v |= (uint64_t)p[i] << (8 * i);
        return v;
    }
    uint64_t v = swap(rl_gc_read(g_m, a, size), size);
    if (io_trace()) {
        static unsigned n;
        if (n++ < 3000)
            fprintf(stderr, "io r%u %08x => %llx\n", size, a, (unsigned long long)v);
    }
    return v;
}

void rl_gc_cpu_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value)
{
    rl_gc_set_now(g_m, tb_raw());
    (void)mem;
    uint32_t a = (uint32_t)addr;
    /* FIFO stores already arrive in memory order. Preserve the clock update
     * above and use normal device routing whenever tracing is requested. */
    if (a - RL_GC_GATHER_PIPE <= 28u && (size == 4 || size == 2 || size == 1) && !io_trace()) {
        rl_gc_gather(g_m, size, (uint32_t)value);
        return;
    }
    uint8_t *p = rl_gc_ram(g_m, a, size);
    if (p) {
        for (uint32_t i = 0; i < size; i++)
            p[i] = (uint8_t)(value >> (8 * i));
        return;
    }
    if (io_trace()) {
        static unsigned n;
        if (n++ < 3000 || (a >= 0xCC001000u && a < 0xCC001010u && n < 200000))
            fprintf(stderr, "io w%u %08x <= %llx pc %llx\n", size, a, (unsigned long long)swap(value, size), (unsigned long long)c->pc);
    }
    rl_gc_write(g_m, a, size, (uint32_t)swap(value, size));
}

rl_u128 rl_gc_load_if(rl_ctx *c, uint8_t *mem, unsigned cond, uint64_t addr, unsigned bytes)
{
    if (!cond)
        return 0;
    if (bytes > 8)
        return rl_ppc_load_if(mem, cond, addr, bytes);
    return swap(rl_gc_cpu_read(c, mem, addr, bytes), bytes);
}

void rl_gc_store_if(rl_ctx *c, uint8_t *mem, unsigned cond, uint64_t addr, rl_u128 v, unsigned bytes)
{
    if (!cond)
        return;
    if (bytes > 8) {
        rl_ppc_store_if(mem, cond, addr, v, bytes);
        return;
    }
    rl_gc_cpu_write(c, mem, addr, bytes, swap((uint64_t)v, bytes));
}

int rl_gc_halt(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    /* A branch to itself with interrupts enabled is an idle loop (libogc's
     * idle thread), not the end of the program: the clock runs on by one
     * field and the loop is entered again, where the budget check takes
     * the interrupt that is due. With them masked nothing can end it. */
    if ((c->msr & MSR_EE) && g_k) {
        static unsigned n;
        if (idle_trace() && ++n % 200 == 1)
            fprintf(stderr, "gc idle %u: irqs %llu switches %llu intsr %#x intmr %#x pc %#llx\n", n, (unsigned long long)g_stats.irqs,
                    (unsigned long long)g_stats.switches, rl_gc_read(g_m, RL_GC_PI_INTSR, 4), rl_gc_read(g_m, RL_GC_PI_INTMR, 4),
                    (unsigned long long)c->pc);
        /* An interrupt already asserted is taken first, without the field's wait: the dispatcher serves one
         * source per exception, in priority order, so burning a field between exceptions would assert the
         * next field's retrace before the lower priority sources (the pixel engine's finish) were served. */
        rl_gc_set_now(g_m, tb_raw());
        if (!rl_gc_external(g_m) && !g_dec_pending) {
            /* Idle until the next interrupt: a display line, an audio transfer or the decrementer's pass through 0,
             * whichever is first (a whole field from now overshot the line, so a program waiting a field per
             * frame ran 1.02 fields a frame). Nothing enabled: a field, and the loop comes back. */
            uint64_t now = tb_raw(), wake = rl_gc_vi_next(g_m);
            uint64_t disc = rl_gc_di_next(g_m);
            if (disc < wake && disc > now)
                wake = disc;
            uint64_t audio = rl_gc_audio_next(g_m);
            if (audio < wake && audio > now)
                wake = audio;
            uint64_t ios = rl_gc_hw_next(g_m);
            if (ios < wake && ios > now)
                wake = ios;
            if (!(g_dec & 0x80000000u)) {
                uint64_t d = g_dec_at + g_dec + 1u;
                if (d > now && d < wake)
                    wake = d;
            }
            if (wake == UINT64_MAX)
                wake = now + rl_gc_ticks(g_m, RL_GC_VI_FIELD);
            rl_sched_stall(g_k, (wake - now) * TB_CYCLES);
            rl_gc_set_now(g_m, tb_raw());
        }
        /* The loop's own budget must not run on past a raised interrupt: the next sync point takes it. A
         * Hollywood IPC reply raised by the guest's own register write is otherwise served only when the
         * slice ends, about a second of guest time per libbte HCI command. */
        if (rl_gc_external(g_m) || g_dec_pending)
            rl_sched_break(g_k);
        c->pend.kind = RL_PEND_REDIRECT;
        c->pend.pc = c->pc;
        c->pend.sp = RL_SP_NONE;
        c->pend.code = 0;
        return RL_PENDING;
    }
    c->pend.kind = RL_PEND_EXIT_PROCESS;
    c->pend.code = 0;
    return RL_PENDING;
}

static uint64_t exception(rl_ctx *c, uint8_t *mem, uint64_t next, uint32_t vector, uint32_t cause);

static int trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint32_t insn)
{
    if (code == RL_PPC_TRAP_SC)
        return exception(c, mem, c->pc, 0xc00u, 0) == RL_NO_IRQ ? RL_OK : RL_PENDING;
    if (code == RL_PPC_TRAP_PROGRAM || code == RL_PPC_TRAP_ILLEGAL || code == RL_PPC_TRAP_ALIGNMENT || code == RL_PPC_TRAP_FP_UNAVAILABLE) {
        const uint32_t vector = code == RL_PPC_TRAP_ALIGNMENT ? 0x600 : code == RL_PPC_TRAP_FP_UNAVAILABLE ? 0x800 : 0x700;
        const uint32_t cause = code == RL_PPC_TRAP_PROGRAM ? 0x20000 : code == RL_PPC_TRAP_ILLEGAL ? 0x80000 : 0;
        uint64_t pc = c->pc;
        if (exception(c, mem, pc, vector, cause) == RL_NO_IRQ) {
            /* A guard cannot fall through after rfi to the faulting PC. */
            c->pend.kind = RL_PEND_REDIRECT;
            c->pend.pc = pc;
            c->pend.sp = RL_SP_NONE;
            c->pend.code = 0;
        }
        return RL_PENDING;
    }
    rl_log(RL_LOG_ERROR, "gc", "the guest stopped: trap %#x at %#llx (instruction %#010x)",
           code, (unsigned long long)c->pc, insn);
    c->pend.kind = RL_PEND_EXIT_PROCESS;
    c->pend.code = 1;
    return RL_PENDING;
}

/* The slot of SPR number n in rl_ctx.spr. */
static int spr_slot(unsigned n)
{
#define X(k, name, num) if (n == (num)) return (k);
    RL_PPC_SPR_SLOTS(X)
#undef X
    return -1;
}

void rl_gc_boot_cpu(rl_ctx *c)
{
    static const struct {
        unsigned spr;
        uint32_t v;
    } boot[] = {
        {1008, 0x0011C464u}, /* HID0 */
        {528, 0x80001FFFu},  /* IBAT0U */
        {529, 0x00000002u},  /* IBAT0L */
        {536, 0x80001FFFu},  /* DBAT0U */
        {537, 0x00000002u},  /* DBAT0L */
        {538, 0xC0001FFFu},  /* DBAT1U */
        {539, 0x0000002Au},  /* DBAT1L */
    };
    if (g_m && g_m->model == RL_GC_WII) {
        c->spr[spr_slot(1011)] = 0x83900000u; /* HID4: extended BATs */
        c->spr[spr_slot(560)] = c->spr[spr_slot(568)] = 0x90001fffu;
        c->spr[spr_slot(561)] = c->spr[spr_slot(569)] = 0x10000002u;
        c->spr[spr_slot(570)] = 0xd0001fffu;
        c->spr[spr_slot(571)] = 0x1000002au;
    }
    c->msr = 0x2032u;
    c->hid2 = 0xE0000000u;
    for (size_t i = 0; i < sizeof boot / sizeof boot[0]; i++)
        c->spr[spr_slot(boot[i].spr)] = boot[i].v;
    if (g_m && g_m->model == RL_GC_WII)
        c->spr[spr_slot(1008)] |= 0x200;
}

/* MSR[EE]. */

/* An interrupt's entry as the 750 makes it (750CL manual, section 4.4):
 * SRR0 the next instruction, SRR1 the MSR's bits 0x87C0FFFF (no cause bits
 * for these two), and MSR with POW, EE, PR, FP, ME is kept, FE0, SE, BE,
 * FE1, IR, DR and RI clear, LE from ILE. */
static void enter(rl_ctx *c, uint64_t next)
{
    uint32_t msr = c->msr;
    c->spr[spr_slot(26)] = (uint32_t)next;
    c->spr[spr_slot(27)] = msr & 0x87C0FFFFu;
    const uint32_t cleared = 0x00040000u | 0x8000u | 0x4000u | 0x2000u | 0x800u | 0x400u | 0x200u | 0x100u | 0x30u | 0x2u | 0x1u;
    c->msr = (msr & ~cleared) | (msr >> 16 & 1u);
}

/* Most interrupt entries open at once (a handler that never returns to the
 * code it interrupted and never switches threads). */
#define IRQ_DEPTH 32u
#define GC_RFI_CLOSE UINT32_C(0x4743434c)
#define GC_IRQ_SWITCH UINT32_C(0x47435357)
static uint32_t g_irq_depth;
/* The RFI exit Sync must account time, but its IRQ is taken by the entry
 * close after the handler has returned, not recursively inside that Sync. */
static uint32_t g_rfi_close_depth;

static uint32_t interrupt_vector(void)
{
    rl_gc_set_now(g_m, tb_raw());
    uint32_t vector;
    if (rl_gc_external(g_m))
        vector = 0x500u;
    else if (g_dec_pending) {
        g_dec_pending = false;
        vector = 0x900u;
    } else
        return 0;
    g_stats.irqs++;
    return vector;
}

static uint64_t irq_redirect(rl_ctx *c, uint64_t target, uint32_t kind)
{
    c->pend.kind = RL_PEND_REDIRECT;
    c->pend.pc = target;
    c->pend.sp = RL_SP_NONE;
    c->pend.code = kind;
    return RL_IRQ_REDIRECT;
}

uint64_t rl_gc_irq(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    /* A marked RFI exit Sync has already advanced devices. Unwind its
     * lifted callers before sampling another IRQ, including with EE clear. */
    if (g_rfi_close_depth && g_rfi_close_depth == g_irq_depth) {
        g_rfi_close_depth = 0;
        return irq_redirect(c, next, GC_RFI_CLOSE);
    }
    if (!(c->msr & MSR_EE))
        return RL_NO_IRQ;
    uint32_t vector = interrupt_vector();
    return vector ? exception(c, mem, next, vector, 0) : RL_NO_IRQ;
}

static uint64_t exception(rl_ctx *c, uint8_t *mem, uint64_t next, uint32_t vector, uint32_t cause)
{
    const uint64_t host_resume = next;
    uint64_t resume = next;
    bool leave_host = false;
    for (;;) {
        if (g_irq_depth >= IRQ_DEPTH) {
            rl_guest_fatal(c, "gc", "%u interrupt entries are open at once; a handler neither returns nor switches threads", g_irq_depth);
            return RL_IRQ_REDIRECT;
        }
        enter(c, resume);
        c->spr[spr_slot(27)] |= cause;
        /* BS2's literal RFI cannot acknowledge a level source. Retire it once,
         * preserving an already-required host unwind rather than spinning. */
        const uint8_t *p = rl_gc_mem1(g_m) + vector;
        if (p[0] == 0x4c && !p[1] && !p[2] && p[3] == 0x64) {
            c->msr = (c->msr & 0x783f0000u) | (c->spr[spr_slot(27)] & 0x87c0ffffu);
            c->msr &= ~0x40000u;
            c->pc = resume;
            break;
        }
        g_irq_depth++;
        uint64_t pc = vector, to;
        bool inherited_switch = false;
        for (;;) {
            c->pc = pc;
            to = rl_lookup(c, pc)(c, mem);
            if (to == RL_PENDING && c->pend.kind == RL_PEND_REDIRECT) {
                if (c->pend.code == GC_RFI_CLOSE || c->pend.code == GC_IRQ_SWITCH) {
                    inherited_switch = c->pend.code == GC_IRQ_SWITCH;
                    to = c->pend.pc;
                    c->pend.kind = RL_PEND_NONE;
                    c->pend.code = 0;
                    break;
                }
                /* An ordinary local branch is not an architectural RFI. */
                pc = c->pend.pc;
                c->pend.kind = RL_PEND_NONE;
                continue;
            }
            break;
        }
        if (g_rfi_close_depth == g_irq_depth)
            g_rfi_close_depth = 0;
        g_irq_depth--;
        if (to == RL_PENDING)
            return RL_IRQ_REDIRECT;
        leave_host |= inherited_switch || to != resume;
        resume = to;
        c->pc = resume;
        /* A nested switch first unwinds every older interrupt entry. Each
         * frame pops once; the outermost closed entry owns the next pump. */
        if (leave_host && g_irq_depth)
            return irq_redirect(c, resume, GC_IRQ_SWITCH);
        if ((c->msr & MSR_EE) && (vector = interrupt_vector()) != 0) {
            cause = 0;
            continue;
        }
        if (rl_gc_external(g_m) || g_dec_pending)
            rl_sched_break(g_k);
        break;
    }
    if (!leave_host) {
        c->pc = host_resume;
        return RL_NO_IRQ;
    }
    g_stats.switches++;
    return irq_redirect(c, resume, g_irq_depth ? GC_IRQ_SWITCH : 0);
}

int64_t rl_gc_rfi_written(rl_ctx *c, int64_t budget, uint64_t msr)
{
    /* Inside an interrupt entry the entry's close takes what the return lets in (exception, below). */
    if (g_irq_depth && g_k) {
        g_rfi_close_depth = g_irq_depth;
        c->time.deadline -= (uint64_t)budget;
        return 0;
    }
    return rl_gc_msr_written_v2(c, budget, msr);
}

int64_t rl_gc_msr_written_v2(rl_ctx *c, int64_t budget, uint64_t msr)
{
    if (g_m->hw.trace) {
        /* debug.ios_trace: where MSR[EE] last changed, and an interrupt that waits while the guest keeps writing MSR
         * with EE clear (then the last 8 changes are logged). */
        typedef struct { uint64_t pc, lr; bool ee; } change;
        static change changes[8];
        static unsigned next;
        static bool was = true;
        static uint64_t masked;
        bool ee = (msr & MSR_EE) != 0;
        if (ee != was) {
            changes[next++ % 8] = (change){c->pc, c->lr, ee};
            was = ee;
        }
        if (!ee && rl_gc_external(g_m) && ++masked == 1000000) {
            rl_log(RL_LOG_INFO, "wii-ios", "external interrupt pending with MSR[EE] clear (%llu MSR writes), pc %#llx, lr %#llx",
                   (unsigned long long)masked, (unsigned long long)c->pc, (unsigned long long)c->lr);
            for (unsigned i = 0; i < 8; i++) {
                unsigned k = (next + i) % 8;
                if (changes[k].pc)
                    rl_log(RL_LOG_INFO, "wii-ios", "  MSR[EE] -> %d at pc %#llx, lr %#llx", changes[k].ee,
                           (unsigned long long)changes[k].pc, (unsigned long long)changes[k].lr);
            }
        }
    }
    if ((msr & MSR_EE) && (rl_gc_external(g_m) || g_dec_pending)) {
        /* deadline - budget is the current cycle, even when the local budget
         * has not yet been written back to c->time. */
        c->time.deadline -= (uint64_t)budget;
        return 0;
    }
    return budget;
}

void rl_gc_run_attach(rl_gc *m)
{
    g_m = m;
    if (!rl_startup_current())
        __atomic_store_n(&registered_machine, m, __ATOMIC_RELEASE);
    g_k = NULL;
    g_boot_ns = rl_guest_clock_ns();
    g_tb_offset = 0;
    g_dec = 0;
    g_dec_at = 0;
    g_dec_pending = false;
    g_irq_depth = g_rfi_close_depth = 0;
    memset(&g_stats, 0, sizeof g_stats);
    rl_ppc_set_trap_hook(trap);
    rl_ppc_set_timebase_hook(timebase);
    rl_ppc_set_sup_hook(sup);
    rl_ppc_set_miss_hook(miss);
}