/**
 * @file run.c
 * @brief The run layer's half that lifted code reaches: the CPU's accesses
 * outside MEM1's cached window (rl_gc_cpu_read, rl_gc_cpu_write), the halt
 * of a branch to itself, and the PowerPC layer's hooks for the GameCube:
 * the time base, the supervisor operations (decrementer, locked-cache DMA,
 * instruction cache invalidation) and the binding of lifted code.
 */
#include "gcmain.h"
#include "ppc.h"

#include <stdlib.h>

static rl_gc *g_m;

/* The time base: the guest clock at the bus clock / 4 plus the offset the
 * guest's last write set; the decrementer counts down at the same rate from
 * the value written, at the time base it was written at. */
static int64_t g_tb_offset;
static uint32_t g_dec;
static uint64_t g_dec_at;

static uint64_t tb_raw(void) { return (uint64_t)((unsigned __int128)rl_guest_clock_ns() * (RL_GC_BUS_HZ / 4u) / 1000000000u); }

static uint64_t timebase(rl_ctx *c)
{
    (void)c;
    return tb_raw() + (uint64_t)g_tb_offset;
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
} code_fn;

static code_fn *g_fns;
static uint32_t g_fn_count;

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
    uint32_t n = 0;
    for (uint32_t u = 0; u < count; u++)
        n += units[u]->fn_count;
    free(g_fns);
    g_fns = calloc(n ? n : 1, sizeof *g_fns);
    if (!g_fns)
        return -1;
    g_fn_count = 0;
    for (uint32_t u = 0; u < count; u++)
        for (uint32_t i = 0; i < units[u]->fn_count; i++) {
            code_fn *f = &g_fns[g_fn_count];
            f->e = &units[u]->fns[i];
            const rl_gc_code_region *r = region_of(f->e, traced, traced_count);
            f->traced = r != NULL;
            if (r) {
                f->hash = fnv(r->bytes + (f->e->guest_addr - r->addr), extent(f->e));
                rl_dispatch_set(f->e->guest_addr, NULL);
                g_fn_count++;
            } else if (hash_of(f->e, &f->hash))
                g_fn_count++;
        }
    return 0;
}

void rl_gc_code_invalidate(uint32_t lo, uint32_t n)
{
    for (uint32_t i = 0; i < g_fn_count; i++) {
        const rl_fn_entry *e = g_fns[i].e;
        uint64_t end = e->guest_addr + (e->guest_size ? e->guest_size : 4u);
        if (e->guest_addr < (uint64_t)lo + n && end > lo)
            rl_dispatch_set(e->guest_addr, NULL);
    }
}

static rl_fn miss(rl_ctx *c, uint64_t target)
{
    (void)c;
    for (uint32_t i = 0; i < g_fn_count; i++) {
        const code_fn *f = &g_fns[i];
        uint64_t h;
        if (f->e->guest_addr == target && hash_of(f->e, &h) && h == f->hash) {
            if (!f->traced)
                rl_dispatch_set(target, f->e->fn);
            return f->e->fn;
        }
    }
    return NULL;
}

static uint64_t sup(rl_ctx *c, uint8_t *mem, unsigned op, uint64_t a)
{
    (void)mem;
    switch (op) {
    case RL_PPC_SUP_DEC_READ:
        return (uint32_t)(g_dec - (uint32_t)(timebase(c) - g_dec_at));
    case RL_PPC_SUP_DEC_WRITE:
        g_dec = (uint32_t)a;
        g_dec_at = timebase(c);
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
        rl_log(RL_LOG_ERROR, "gc", "unknown supervisor operation %u", op);
        abort();
    }
}

rl_gc *rl_gc_run_machine(void) { return g_m; }

/* The n low bytes of v reversed: a register value (host order) to memory
 * order with the first byte low, and back. */
static uint64_t swap(uint64_t v, uint32_t n)
{
    uint64_t r = 0;
    for (uint32_t i = 0; i < n; i++)
        r |= (v >> (8 * i) & 0xFFu) << (8 * (n - 1 - i));
    return r;
}

uint64_t rl_gc_cpu_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size)
{
    (void)c;
    (void)mem;
    uint32_t a = (uint32_t)addr;
    int64_t off = rl_gc_mem1_offset(a, size);
    if (off >= 0) {
        const uint8_t *p = rl_gc_mem1(g_m) + off;
        uint64_t v = 0;
        for (uint32_t i = 0; i < size; i++)
            v |= (uint64_t)p[i] << (8 * i);
        return v;
    }
    return swap(rl_gc_read(g_m, a, size), size);
}

void rl_gc_cpu_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value)
{
    (void)c;
    (void)mem;
    uint32_t a = (uint32_t)addr;
    int64_t off = rl_gc_mem1_offset(a, size);
    if (off >= 0) {
        uint8_t *p = rl_gc_mem1(g_m) + off;
        for (uint32_t i = 0; i < size; i++)
            p[i] = (uint8_t)(value >> (8 * i));
        return;
    }
    rl_gc_write(g_m, a, size, (uint32_t)swap(value, size));
}

int rl_gc_halt(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->pend.kind = RL_PEND_EXIT_PROCESS;
    c->pend.code = 0;
    return RL_PENDING;
}

static int trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint32_t insn)
{
    (void)mem;
    rl_log(RL_LOG_ERROR, "gc", "the guest stopped: trap %#x at %#llx (instruction %#010x); system calls and program exceptions are not delivered yet",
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
    c->msr = 0x2032u;
    c->hid2 = 0xE0000000u;
    for (size_t i = 0; i < sizeof boot / sizeof boot[0]; i++)
        c->spr[spr_slot(boot[i].spr)] = boot[i].v;
}

void rl_gc_run_attach(rl_gc *m)
{
    g_m = m;
    g_tb_offset = 0;
    g_dec = 0;
    g_dec_at = 0;
    rl_ppc_set_trap_hook(trap);
    rl_ppc_set_timebase_hook(timebase);
    rl_ppc_set_sup_hook(sup);
    rl_ppc_set_miss_hook(miss);
}