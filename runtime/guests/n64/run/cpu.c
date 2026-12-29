/**
 * @file cpu.c
 * @brief The VR4300 CPU on the Nintendo 64 machine.
 *
 * Lifted code reads and writes RDRAM directly and passes every other
 * physical address to the machine (rl_n64_cpu_read, rl_n64_cpu_write); the
 * guard slow paths use the same bus for TLB-mapped accesses. The device
 * answers a read at the cycle it starts; then the cycles the machine's
 * bus keeps the CPU waiting (rl_n64_read_stall) come off the budget. MI's interrupt
 * output is IP2; the timer (Count reaching Compare) is a scheduler event at
 * the cycle the CPU layer computes, so the sync point after it takes IP7.
 *
 * Code is entered through the binding of the machine (code.c): the dispatch
 * slot of a run that was not checked since its bytes last changed holds the
 * entry check, which binds the run whose hash matches RDRAM. Missed code,
 * an entry that no lifted run matches, stops the guest with a report (and
 * an RDRAM dump with --dump); nothing is interpreted.
 *
 * The RSP is the layer of cpus/rsp over the machine's DMEM and IMEM: the
 * machine runs it in slices through rl_n64_rsp_ops, and its COP0 accesses
 * and BREAK go to the machine's SP and DP registers.
 *
 * The boot runs the cartridge's boot code: the CPU starts at 0xA4000040 in
 * DMEM with the registers and CP0 state the PIF's boot leaves there (only
 * that part, in the PIF ROM, is high level, and it takes no time), and the
 * lifted boot code loads and starts the game. A program without lifted boot
 * code (a boot variant not known by its hash) boots at a high level: the
 * registers and CP0 are what the boot code leaves when it jumps to the game.
 */
#include "cpu.h"

#include "gdbstub.h"

#include <relift/input.h>
#include <relift/ports.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rl_n64_run *g_run;

rl_n64_run *rl_n64_run_current(void)
{
    rl_n64_run *binding = __atomic_load_n(&g_run, __ATOMIC_ACQUIRE);
    rl_startup_read_barrier();
    return binding;
}

int rl_dd_insert(uint32_t disk)
{
    rl_n64_run *r = rl_n64_run_current();
    if (!r || !disk || disk > r->disk_count)
        return -1;
    if (r->disk_request)
        return disk == r->disk_request ? 0 : -2;
    if (disk == r->disk_selected)
        return 0;
    if (rl_n64_dd_swapping(r->m))
        return -2;
    r->disk_request = disk;
    return 1;
}

static rl_n64 *machine(rl_ctx *c) { return c->machine; }

void rl_n64_dynamic_load(rl_ctx *c, uint64_t pc, uint32_t reg)
{
    if (c->depth - 1u < RL_MIPS_SHADOW && c->shadow[c->depth - 1u] == pc)
        return;
    if (rl_n64_code_depends(machine(c), pc, reg))
        c->time.budget--;
}

uint64_t rl_n64_cpu_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size)
{
    (void)mem;
    uint32_t stall = rl_n64_read_stall(machine(c), (uint32_t)addr);
    uint64_t v = rl_n64_read(machine(c), (uint32_t)addr, size);
    c->time.budget -= stall;
    return rl_mips_swap(v, size);
}

RL_COLD_CALL void rl_n64_cpu_store_bus(rl_ctx *c, uint8_t *mem, uint32_t pa, uint32_t size, uint64_t source)
{
    if (pa < 0x00800000u && rl_n64_repeat_write(machine(c), pa, size, source)) {
        c->n64_repeat = false;
        return;
    }
    if (pa < 0x00800000u) {
        switch (size) {
        case 1: rl_st8(mem, pa ^ 3u, (uint8_t)source); return;
        case 2: rl_st16(mem, pa ^ 2u, (uint16_t)source); return;
        case 4: rl_st32(mem, pa, (uint32_t)source); return;
        case 8: rl_st64(mem, pa, (source >> 32) | (source << 32)); return;
        }
    }
    rl_n64_cpu_write(c, mem, pa, size, rl_mips_swap(source, size));
}

void rl_n64_cpu_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value)
{
    (void)mem;
    rl_gdb_watch_write(addr, size);
    rl_n64_write(machine(c), (uint32_t)addr, size, rl_mips_swap(value, size));
    c->n64_repeat = rl_n64_repeat_armed(machine(c));
}

static uint64_t bus_read(rl_ctx *c, uint8_t *mem, uint64_t paddr, uint32_t size)
{
    (void)mem;
    uint32_t stall = rl_n64_read_stall(machine(c), (uint32_t)paddr);
    uint64_t v = rl_n64_read(machine(c), (uint32_t)paddr, size);
    c->time.budget -= stall;
    return v;
}

static void bus_write(rl_ctx *c, uint8_t *mem, uint64_t paddr, uint32_t size, uint64_t value)
{
    (void)mem;
    rl_gdb_watch_write(paddr, size);
    rl_n64_write(machine(c), (uint32_t)paddr, size, value);
    c->n64_repeat = rl_n64_repeat_armed(machine(c));
}

static bool bus_write_scalar(rl_ctx *c, uint64_t va, uint64_t pa, uint32_t size, uint64_t source)
{
    if (!c->n64_repeat || (va & UINT64_C(0xFFFFFFFFE0000000)) != UINT64_C(0xFFFFFFFFA0000000) ||
        pa >= 0x00800000u || !rl_n64_repeat_write(machine(c), (uint32_t)pa, size, source))
        return false;
    rl_gdb_watch_write(pa, size);
    c->n64_repeat = false;
    return true;
}

static const rl_mips_bus g_bus = {.read = bus_read, .write = bus_write, .write_scalar = bus_write_scalar};

/** @brief Posts the timer event at the cycle Count next equals Compare. */
static void post_timer(rl_n64_run *r)
{
    rl_sched_post(r->s, &r->timer, rl_sched_now(r->k) + rl_mips_timer_cycles(r->c));
}

static void timer_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_n64_run *r = e->opaque;
    rl_sched_break(r->k);
    post_timer(r);
}

void rl_n64_cp0_break(rl_ctx *c)
{
    (void)c;
    rl_sched_break(g_run->k);
}

int rl_n64_cp0_sync(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    rl_mips_cp0_sync(c);
    post_timer(g_run);
    return rl_sync(c, mem, next);
}

int rl_n64_tlb(rl_ctx *c, uint8_t *mem, uint32_t op)
{
    (void)mem;
    rl_mips_tlb(c, op, 1);
    return RL_OK;
}

static void warm_boot(rl_n64_run *r, uint64_t next);

static bool reset_ready(rl_n64_run *r)
{
    if (r->reset_control == RL_PORT_NONE || r->disk_count)
        return false;
    uint64_t now = rl_sched_cycles(r->k);
    if (now < r->reset_sample_at)
        return false;
    r->reset_sample_at = now + RL_N64_HZ / 1000u;
    rl_input_snapshot snapshot;
    rl_input_sample(&snapshot);
    bool held = rl_ports_eval(r->reset_control, &snapshot) >= 0.5f;
    if (held && !r->reset_pending) {
        r->reset_pending = true;
        r->reset_at = now + RL_N64_HZ / 2u;
    }
    return r->reset_pending && !held && now >= r->reset_at;
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    rl_n64_run *r = g_run;
    if (rl_n64_vru_result_unavailable(r->m)) {
        rl_guest_fatal(c, "n64-vru", "Joybus 0x09 requires a recognition result source");
        return RL_IRQ_REDIRECT;
    }
    if (r->check)
        r->check(r->check_user, c);
    if (reset_ready(r)) {
        warm_boot(r, next);
        return RL_IRQ_REDIRECT;
    }
    uint32_t ip = rl_n64_irq_pending(machine(c)) ? 1u << RL_N64_LINE_MI : 0u;
    if (rl_n64_dd_irq(machine(c)))
        ip |= 1u << RL_N64_LINE_CART;
    if (r->reset_pending)
        ip |= 1u << 4;
    uint64_t pc = rl_mips_irq_enter(c, next, ip);
    if (pc != RL_NO_IRQ)
        c->pc = pc;
    return pc;
}

static void cache_hook(rl_ctx *c, uint32_t op, uint64_t vaddr)
{
    if ((op & 3u) != 0 || (op != 0x00u && op != 0x10u))
        return;
    rl_n64_code_written(machine(c), (uint32_t)vaddr & 0x1FFFFFE0u, 32);
}

_Static_assert(RL_N64_DCACHE_LINES == RL_MIPS_DCACHE_LINES && RL_N64_DCACHE_VALID == RL_MIPS_LINE_VALID &&
                   RL_N64_DCACHE_DIRTY == RL_MIPS_LINE_DIRTY,
               "the machine reads the CPU's data cache tag words");

static void dline_hook(rl_ctx *c, uint32_t index, uint32_t old, uint32_t now, bool written_back)
{
    rl_n64_dline_changed(machine(c), index, old, now, written_back);
    if (written_back && c->n64_repeat)
        c->n64_repeat = rl_n64_repeat_armed(machine(c));
}

static rl_fn n64_lookup(rl_ctx *c, uint64_t pc)
{
    if (pc >= 0x80000000u)
        return rl_n64_code_sp_slot(machine(c), pc);
    uint64_t physical = UINT64_MAX;
    rl_mips_translate(c, pc, false, &physical);
    return rl_n64_code_mapped(machine(c), pc, physical);
}

bool rl_n64_tlb_fetch_mismatch(rl_ctx *c, uint64_t pc, uint32_t expected, uint32_t word, uint32_t slot, uint32_t len)
{
    uint64_t physical = 0;
    return rl_mips_translate(c, pc, false, &physical) != RL_MIPS_XLAT_OK || physical != expected ||
           !rl_n64_code_fetch_matches(machine(c), expected, word, slot, len);
}

int rl_n64_tlb_fetch_fail(rl_ctx *c, uint64_t pc)
{
    uint64_t physical = 0;
    rl_mips_xlat x = rl_mips_translate(c, pc, false, &physical);
    if (x != RL_MIPS_XLAT_OK)
        return rl_mips_redirect(c, rl_mips_xlat_exception(c, x, false, pc, pc, false));
    c->pc = pc;
    return rl_guest_fatal(c, "n64", "mapped code at 0x%08x no longer matches the lifted run", (uint32_t)pc);
}

static void dump_rdram(rl_n64_run *r)
{
    if (!r->dump)
        return;
    char path[4096];
    snprintf(path, sizeof path, "%s.rdram", r->dump);
    uint8_t *bytes = malloc(RL_N64_RDRAM_SIZE);
    FILE *f = bytes ? fopen(path, "wb") : NULL;
    if (f)
        rl_n64_rdram_get_cpu(r->m, 0, bytes, RL_N64_RDRAM_SIZE);
    if (!f || fwrite(bytes, 1, RL_N64_RDRAM_SIZE, f) != RL_N64_RDRAM_SIZE)
        rl_log(RL_LOG_ERROR, "n64", "could not write %s", path);
    else
        rl_log(RL_LOG_ERROR, "n64", "wrote RDRAM to %s", path);
    if (f)
        fclose(f);
    free(bytes);
}

static uint64_t entry_check(rl_ctx *c, uint8_t *mem)
{
    char why[256];
    rl_fn f = rl_n64_code_check(machine(c), c->pc, why, sizeof why);
    if (f && f != entry_check)
        RL_MUSTTAIL return f(c, mem);
    if (f)
        snprintf(why, sizeof why, "the lifted run at 0x%08x has no function there", (uint32_t)c->pc);
    dump_rdram(g_run);
    return rl_guest_fatal(c, "n64", "missed code: %s", why);
}

#ifdef RL_N64_TRACE
/** @brief A call site the trace saw: its return address, the VI frame and cycle of its first call, its calls and the frame of its last. */
typedef struct trace_site {
    uint64_t ret;
    uint64_t frame;
    uint64_t cycle;
    uint64_t count;
    uint64_t last;
} trace_site;

static struct {
    trace_site *sites;
    size_t cap;
    size_t count;
    const char *path;
} g_trace;

static void trace_call(rl_ctx *c, uint64_t ret)
{
    size_t mask = g_trace.cap - 1u;
    size_t i = (size_t)((ret >> 2) * UINT64_C(0x9E3779B97F4A7C15) >> 32) & mask;
    while (g_trace.sites[i].ret) {
        if (g_trace.sites[i].ret == ret) {
            g_trace.sites[i].count++;
            g_trace.sites[i].last = rl_n64_get_stats(machine(c))->frames;
            return;
        }
        i = (i + 1u) & mask;
    }
    if (g_trace.count * 2u >= g_trace.cap)
        return;
    uint64_t frame = rl_n64_get_stats(machine(c))->frames;
    g_trace.sites[i] = (trace_site){ret, frame, rl_sched_now(g_run->k), 1, frame};
    g_trace.count++;
}

static int by_cycle(const void *a, const void *b)
{
    const trace_site *x = a, *y = b;
    return x->cycle < y->cycle ? -1 : x->cycle > y->cycle;
}

void rl_n64_trace_calls(const char *path)
{
    g_trace.cap = (size_t)1 << 20;
    g_trace.sites = calloc(g_trace.cap, sizeof *g_trace.sites);
    if (!g_trace.sites)
        return;
    g_trace.path = path;
    rl_mips_call_trace = trace_call;
}

void rl_n64_trace_write(void)
{
    if (!g_trace.sites)
        return;
    rl_mips_call_trace = NULL;
    size_t n = 0;
    for (size_t i = 0; i < g_trace.cap; i++)
        if (g_trace.sites[i].ret)
            g_trace.sites[n++] = g_trace.sites[i];
    qsort(g_trace.sites, n, sizeof *g_trace.sites, by_cycle);
    FILE *f = fopen(g_trace.path, "w");
    if (!f) {
        rl_log(RL_LOG_ERROR, "n64", "could not write %s", g_trace.path);
        return;
    }
    fprintf(f, "call\tframe\tcycle\tcount\tlast_frame\n");
    for (size_t i = 0; i < n; i++) {
        const trace_site *t = &g_trace.sites[i];
        fprintf(f, "0x%08x\t%llu\t%llu\t%llu\t%llu\n", (uint32_t)(t->ret - 8u), (unsigned long long)t->frame,
                (unsigned long long)t->cycle, (unsigned long long)t->count, (unsigned long long)t->last);
    }
    fclose(f);
    free(g_trace.sites);
    g_trace.sites = NULL;
}
#endif

static uint64_t rsp_run(void *user, uint32_t *pc, uint64_t from, uint64_t to, bool step, bool discard)
{
    return rl_rsp_run_mode(user, pc, from, to, step, discard);
}

static void rsp_imem(void *user, uint32_t offset, uint32_t len) { rl_rsp_imem_written(user, offset, len); }

static const rl_n64_rsp_ops g_rsp_ops = {rsp_run, rsp_imem};

static uint32_t rsp_mfc0(void *user, uint32_t rd, uint64_t cycle) { return rl_n64_rsp_mfc0(user, rd, cycle); }

static void rsp_mtc0(void *user, uint32_t rd, uint32_t value, uint64_t cycle)
{
    rl_n64_rsp_mtc0(user, rd, value, cycle);
}

static void rsp_brk(void *user, uint64_t cycle) { rl_n64_rsp_break(user, cycle); }

static bool rsp_halted(void *user) { return rl_n64_rsp_halted(user); }

static const rl_rsp_bus g_rsp_bus = {rsp_mfc0, rsp_mtc0, rsp_brk, rsp_halted};

int rl_n64_run_rsp(rl_n64_run *r, const rl_rsp_image *const *images, uint32_t count, char *why, size_t n)
{
    if (!rl_rsp_images_ok(images, count, why, n))
        return -1;
    uint8_t *sp = rl_n64_spmem(r->m);
    rl_rsp *rsp = rl_rsp_create(sp, sp + 0x1000, images, count, &g_rsp_bus, r->m);
    if (!rsp) {
        snprintf(why, n, "out of memory for the RSP");
        return -1;
    }
    rl_rsp_set_dump(rsp, r->dump);
    r->rsp = rsp;
    rl_n64_set_rsp(r->m, &g_rsp_ops, rsp);
    return 0;
}

/** @brief The seed the boot variant leaves in s6. */
static uint64_t seed(uint32_t cic)
{
    switch (cic) {
    case 6103:
        return 0x78;
    case 6105:
        return 0x91;
    case 6106:
        return 0x85;
    case 8303:
        return 0xDD;
    default:
        return 0x3F;
    }
}

static uint64_t sext(uint32_t v) { return (uint64_t)(int64_t)(int32_t)v; }

/** @brief Where the PIF's boot starts the CPU: the boot code in DMEM. */
#define BOOT_CODE 0xA4000040u

/**
 * @brief The CPU state the PIF's boot leaves at the jump to the boot code
 * (ra in the PIF's boot; s3 cartridge boot, s4 TV type, s5 cold boot, s6 the
 * CIC seed), which the boot code keeps until it jumps to the game: ra then
 * holds the return address of its last call.
 */
static void boot_cpu(rl_ctx *c, uint32_t cic, uint32_t tv, uint32_t ra)
{
    memset(c->r, 0, sizeof c->r);
    c->r[11] = sext(BOOT_CODE);
    c->r[20] = tv;
    c->r[22] = seed(cic);
    c->r[29] = sext(0xA4001FF0u);
    c->r[31] = sext(ra);
    c->cp0_status = 0x34000000u;
    c->cp0_cause = 0;
    c->cp0_config = 0x7006E463u;
    c->cp0_compare = 0;
    c->cp0_wired = 0;
    c->cp0_error_epc = 0;
    c->cp0_epc = 0;
    c->fcr31 = 0;
}

static void warm_boot(rl_n64_run *r, uint64_t next)
{
    rl_ctx *c = r->c;
    r->reset_pending = false;
    rl_mips_nmi(c, next);
    uint64_t interrupted = c->cp0_error_epc;
    bool ipl = rl_n64_pif_boot(r->m);
    if (!ipl) {
        rl_n64_boot(r->m, &r->reset_boot);
        static const uint8_t reset_type[] = {0, 0, 0, 1};
        rl_n64_rdram_put(r->m, 0x30Cu, reset_type, sizeof reset_type);
    }
    boot_cpu(c, r->reset_boot.cic, rl_n64_is_pal(r->m), ipl ? 0xA4001554u : 0xA4001550u);
    c->cp0_error_epc = interrupted;
    c->cp0_ll_bit = 0;
    c->r[21] = 1;
    rl_mips_set_count(c, 0);
    rl_mips_cp0_sync(c);
    post_timer(r);
    rl_mips_redirect(c, r->entry);
}

static void publish_run(void *data)
{
    rl_n64_run *r = data;
    rl_mips_set_bus(&g_bus);
    rl_mips_set_cache_hook(cache_hook);
    rl_mips_set_dline_hook(dline_hook);
    rl_mips_set_lookup_hook(n64_lookup);
    __atomic_store_n(&g_run, r, __ATOMIC_RELEASE);
}

static int run_init(rl_n64_run *r, rl_n64 *m, uint32_t cic, uint32_t entry, const rl_n64_dd_boot_copy *dd,
                    uint32_t dd_count)
{
    memset(r, 0, sizeof *r);
    r->m = m;
    rl_prompt prompt;
    r->reset_control = !dd && (rl_ports_prompt("n64_system", "reset", true, &prompt) ||
                              rl_ports_prompt("n64_system", "reset", false, &prompt))
                           ? rl_ports_find("n64_system", "reset") : RL_PORT_NONE;
    r->reset_boot = (rl_n64_boot_info){.cic = cic, .entry = entry};
    r->s = rl_sched_create(NULL);
    r->k = r->s ? rl_sched_add_cpu(r->s, 1) : NULL;
    r->t = rl_thread_alloc();
    if (!r->k || !r->t || rl_n64_attach(m, r->s, r->k) != 0 || rl_sched_attach(r->k, r->t) != 0) {
        rl_n64_run_free(r);
        return -1;
    }
    rl_thread_bind(r->t);
    r->c = r->t->ctx;
    r->c->machine = m;
    rl_sched_set_irq(r->k, irq_enter);
    rl_sched_set_irq_return(r->k, rl_mips_irq_return);
    rl_n64_set_dcache(m, r->c->dcache);
    rl_n64_code_set_stub(m, entry_check);
    rl_n64_set_cic(m, cic);
    r->timer.fire = timer_fire;
    r->timer.opaque = r;
    if (dd) {
        if (!rl_n64_dd_boot(m, dd, dd_count)) {
            rl_n64_run_free(r);
            return -1;
        }
        boot_cpu(r->c, cic, rl_n64_tv_type(m), 0xA4001550u);
        r->entry = sext(entry);
    } else if (rl_n64_pif_boot(m)) {
        boot_cpu(r->c, cic, rl_n64_tv_type(m), 0xA4001554u);
        r->entry = sext(BOOT_CODE);
    } else {
        rl_n64_boot_info b = {.cic = cic, .entry = entry};
        rl_n64_boot(m, &b);
        boot_cpu(r->c, cic, rl_n64_tv_type(m), 0xA4001550u);
        r->entry = sext(entry);
    }
    rl_mips_set_count(r->c, 0);
    rl_mips_cp0_sync(r->c);
    post_timer(r);
    rl_startup *tx = rl_startup_current();
    if (tx) {
        if (rl_startup_defer(tx, publish_run, NULL, r) != 0) {
            rl_n64_run_free(r);
            return -1;
        }
    } else {
        publish_run(r);
    }
    return 0;
}

int rl_n64_run_init(rl_n64_run *r, rl_n64 *m, uint32_t cic, uint32_t entry)
{
    return run_init(r, m, cic, entry, NULL, 0);
}

int rl_n64_run_init_disk(rl_n64_run *r, rl_n64 *m, const rl_n64_dd_boot_copy *copies, uint32_t count, uint32_t entry)
{
    return run_init(r, m, 8303, entry, copies, count);
}

void rl_n64_run_free(rl_n64_run *r)
{
    if (r->s) {
        rl_sched_cancel(r->s, &r->timer);
        rl_sched_destroy(r->s);
    }
    if (g_run == r) {
        rl_mips_set_bus(NULL);
        rl_mips_set_cache_hook(NULL);
        rl_mips_set_dline_hook(NULL);
        rl_mips_set_lookup_hook(NULL);
    }
    if (r->m)
        rl_n64_set_dcache(r->m, NULL);
    if (r->rsp) {
        rl_n64_set_rsp(r->m, NULL, NULL);
        rl_rsp_destroy(r->rsp);
        r->rsp = NULL;
    }
    if (g_run == r)
        __atomic_store_n(&g_run, NULL, __ATOMIC_RELEASE);
    if (r->t && rl_thread_current() == r->t)
        rl_thread_bind(NULL);
    rl_thread_free(r->t);
    r->t = NULL;
    r->c = NULL;
    r->s = NULL;
    r->k = NULL;
}

#if defined(RL_DEBUG_STUB)
/** @brief The SP memory window, DMEM then IMEM, in the CPU's physical map. */
#define SP_MEM 0x04000000u
#define SP_IMEM 0x04001000u

/**
 * docgen:region rsp
 * @brief The RSP as the GDB server's thread 2, in the same mips register numbering: r0 to r31 sign-extended from 32
 * bits, pc the IMEM address SP_PC names in the CPU's map (0x04001000 + SP_PC), the rest zero. It runs in slices inside
 * the CPU's device catch-up, so while the CPU is stopped it is between slices. Its registers are read-only here.
 * Thread 2 reads the SP memory window (0x04000000 to 0x04001FFF, DMEM then IMEM, also by its kseg0 and kseg1
 * addresses), where the RSP's code and data are.
 * docgen:end
 */
static void rsp_reg_read(const rl_ctx *c, uint32_t n, uint8_t *o)
{
    const rl_rsp *rsp = (const rl_rsp *)(const void *)c;
    uint64_t v = n < 32 ? (uint64_t)(int64_t)(int32_t)rl_rsp_gpr(rsp, n)
                 : n == 37 && g_run ? SP_IMEM + (rl_n64_sp_pc(g_run->m) & 0xFFCu)
                                    : 0;
    for (int i = 0; i < 8; i++)
        o[i] = (uint8_t)(v >> (56 - 8 * i));
}

static void rsp_reg_write(rl_ctx *c, uint32_t n, const uint8_t *in)
{
    (void)c;
    (void)n;
    (void)in;
}

static uint32_t rsp_reg_size(uint32_t n)
{
    (void)n;
    return 8;
}

static uint64_t rsp_pc(const rl_ctx *c)
{
    (void)c;
    return g_run ? SP_IMEM + (rl_n64_sp_pc(g_run->m) & 0xFFCu) : 0;
}

static const rl_gdb_cpu g_rsp_gdb = {
    .reg_size = rsp_reg_size, .reg_read = rsp_reg_read, .reg_write = rsp_reg_write, .pc = rsp_pc, .pc_reg = 37,
    .big_endian = true,
};

/** @brief The GDB server's threads: 1 the VR4300, 2 the RSP where the program runs one. */
static uint32_t gdb_threads(rl_gdb_thread *out, uint32_t max)
{
    if (!g_run || !g_run->c)
        return 0;
    uint32_t n = 0;
    if (n < max)
        out[n++] = (rl_gdb_thread){ .id = 1, .ctx = g_run->c, .core = 0, .running = true };
    if (n < max && g_run->rsp)
        out[n++] = (rl_gdb_thread){ .id = 2, .ctx = (rl_ctx *)(void *)g_run->rsp, .core = 1, .has_pc = true,
                                    .pc_exact = true, .pc = rsp_pc(NULL), .cpu = &g_rsp_gdb };
    return n;
}

/** @brief The physical address the CPU's load of a would use, with a 32-bit address sign-extended. */
static bool gdb_xlat(uint64_t a, bool write, uint64_t *p)
{
    if (a <= UINT32_MAX)
        a = (uint64_t)(int64_t)(int32_t)(uint32_t)a;
    return g_run && rl_mips_translate(g_run->c, a, write, p) == RL_MIPS_XLAT_OK;
}

/**
 * docgen:region gdb-memory
 * @brief Memory for the GDB server by the VR4300's virtual address, translated as its loads are (rl_mips_translate,
 * kseg0 and kseg1 directly, the rest through the TLB; a 32-bit address is sign-extended, as gdb in a 32-bit ABI sends
 * it). RDRAM reads as the CPU sees it, its data cache's dirty lines
 * included, with no side effect; writes are the CPU's stores. Other physical addresses (registers, cartridge) are not
 * the SP, DP, MI, VI, AI, PI, RI and SI registers read by rl_n64_peek, as the devices last ran (no RSP catch-up, so a
 * value can lag the CPU); the cartridge ROM reads from its image; the PIF bus is refused. Register writes are refused.
 * docgen:end
 */
static bool gdb_paddr(uint64_t a, bool write, uint32_t *pa)
{
    uint64_t p;
    /* gdb in a 32-bit ABI sends 0x80000000 for kseg0, where the CPU's 64-bit address is its sign extension. */
    if (a <= UINT32_MAX)
        a = (uint64_t)(int64_t)(int32_t)(uint32_t)a;
    if (!g_run || rl_mips_translate(g_run->c, a, write, &p) != RL_MIPS_XLAT_OK || (p & 0x1FFFFFFFu) >= RL_N64_RDRAM_SIZE)
        return false;
    *pa = (uint32_t)(p & 0x1FFFFFFFu);
    return true;
}

/** @brief Thread 2's SP window offset of a, or -1. */
static int sp_off(uint64_t a)
{
    uint32_t pa = (uint32_t)a & 0x1FFFFFFFu;
    return (a <= UINT32_MAX || a >> 32 == 0xFFFFFFFFu) && pa >= SP_MEM && pa < SP_MEM + 0x2000u ? (int)(pa - SP_MEM) : -1;
}

static size_t gdb_read(uint64_t tid, uint64_t a, uint8_t *dst, size_t n)
{
    size_t i = 0;
    if (tid == 2) {
        for (int o; g_run && i < n && (o = sp_off(a + i)) >= 0; i++)
            dst[i] = rl_n64_spmem(g_run->m)[o];
        return i;
    }
    for (; i < n; i++) {
        uint64_t p, v;
        if (!gdb_xlat(a + i, false, &p))
            break;
        p &= 0x1FFFFFFFu;
        if (p < RL_N64_RDRAM_SIZE)
            rl_n64_rdram_get_cpu(g_run->m, (uint32_t)p, &dst[i], 1);
        else if (rl_n64_peek(g_run->m, (uint32_t)p, 1, &v))
            dst[i] = (uint8_t)v;
        else
            break;
    }
    return i;
}

static bool gdb_write(uint64_t tid, uint64_t a, const uint8_t *src, size_t n)
{
    uint32_t pa;
    if (tid == 2)
        return false;
    for (size_t i = 0; i < n; i++) {
        if (!gdb_paddr(a + i, true, &pa))
            return false;
        rl_n64_write(g_run->m, pa, 1, src[i]);
    }
    return true;
}

/** @brief A watched virtual address as the stores report it: the physical address the VR4300 translates it to. */
static bool gdb_watch_addr(uint64_t tid, uint64_t a, uint64_t *bus)
{
    (void)tid;
    return gdb_xlat(a, true, bus);
}

static const rl_gdb_guest g_gdb_guest = {
    .threads = gdb_threads, .mem_read = gdb_read, .mem_write = gdb_write, .clocked = true,
    .pc_breaks = true, .bus_watch = true, .watch_addr = gdb_watch_addr
};
#endif

int rl_n64_run_start(rl_n64_run *r)
{
#if defined(RL_DEBUG_STUB)
    rl_gdb_start(rl_mips_gdb(), &g_gdb_guest);
#endif
    rl_sched_run(r->k);
    return rl_mips_run(r->c, rl_n64_rdram(r->m), r->entry);
}