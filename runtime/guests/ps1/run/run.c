/**
 * @file run.c
 * @brief The PlayStation program under the R3000A layer (ps1run.h): the
 * bus of lifted code (a load outside RAM takes the cycles of its region,
 * less the RAM load the lifted instruction already charged), the exception entry of a guard, the return to a twin,
 * the interrupt line and the PS-EXE loader.
 */
#include "ps1run.h"
#include "ps1_int.h"

#include <stdlib.h>
#include <string.h>

static rl_ps1_run *g_run;

rl_ps1_run *rl_ps1_run_current(void)
{
    rl_ps1_run *binding = __atomic_load_n(&g_run, __ATOMIC_ACQUIRE);
    rl_startup_read_barrier();
    return binding;
}

static rl_ps1 *machine(rl_ctx *c) { return c->machine; }

static uint64_t cpu_cycle(const rl_ctx *c) { return c->time.deadline - (uint64_t)c->time.budget; }

void rl_ps1_gte_issue(rl_ctx *c, uint32_t n) { machine(c)->gte_ready = cpu_cycle(c) + n; }

void rl_ps1_gte_wait(rl_ctx *c)
{
    uint64_t ready = machine(c)->gte_ready;
    uint64_t now = cpu_cycle(c);
    if (now < ready)
        c->time.budget -= (int64_t)(ready - now);
}

void rl_ps1_cpu_fetch(rl_ctx *c, uint32_t pc)
{
    c->time.budget -= (int64_t)rl_ps1_icache_fetch(machine(c), pc);
}

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* coverage: ps1/modes bios.exe */
bool rl_ps1_load_exe(rl_ps1 *m, const uint8_t *bytes, size_t len, rl_ps1_exe *out)
{
    if (len < 0x800 || memcmp(bytes, "PS-X EXE", 8) != 0)
        return false;
    rl_ps1_exe x = {.pc = le32(bytes + 0x10), .gp = le32(bytes + 0x14), .addr = le32(bytes + 0x18), .size = le32(bytes + 0x1C), .sp = le32(bytes + 0x30)};
    uint32_t phys = x.addr & 0x1FFFFFFFu;
    if (len - 0x800 < x.size || phys >= RL_PS1_RAM_SIZE || x.size > RL_PS1_RAM_SIZE - phys)
        return false;
    memcpy(rl_ps1_ram(m) + phys, bytes + 0x800, x.size);
    *out = x;
    return true;
}

uint64_t rl_ps1_io_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size)
{
    (void)mem;
    c->time.budget -= (int64_t)rl_ps1_access_cycles((uint32_t)addr, size) - RL_PS1_LOAD_CYCLES;
    uint32_t v = 0;
    if (!rl_ps1_read(machine(c), (uint32_t)addr, size, &v))
        rl_guest_fatal(c, "ps1", "bus error: a load of %u bytes at 0x%08x", size, (uint32_t)addr);
    return v;
}

void rl_ps1_io_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value)
{
    (void)mem;
    rl_ps1_run *r = g_run;
    if (!rl_ps1_write(machine(c), (uint32_t)addr, size, (uint32_t)value))
        rl_guest_fatal(c, "ps1", "bus error: a store of %u bytes at 0x%08x", size, (uint32_t)addr);
    if (r && r->stop_on && (uint32_t)addr == r->stop_addr && size == 4 && (uint32_t)value == r->stop_value)
        rl_process_exit(0);
}

int rl_ps1_exception(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint32_t insn)
{
    (void)mem;
    uint32_t addr = 0;
    uint32_t phys = (uint32_t)pc & 0x1FFFFFFFu;
    if (phys < RL_PS1_RAM_SIZE) {
        uint32_t w = le32(rl_ps1_ram(machine(c)) + phys);
        addr = rl_r3000a_bad_vaddr(c, w);
    }
    (void)insn;
    uint32_t v = rl_r3000a_guard(c, code, (uint32_t)pc, insn, addr);
    return rl_r3000a_redirect(c, v);
}

uint64_t rl_ps1_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc)
{
    (void)pc;
    /* A callee that ended in an exception or a redirect returns RL_PENDING with the redirect set; the caller passes it on, it is no guest address. */
    if (to == RL_PENDING)
        return RL_PENDING;
    return (uint64_t)rl_r3000a_redirect(c, to);
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    if (g_run && g_run->stop_requested) {
        rl_pend_exit_process(c, 0);
        return RL_IRQ_REDIRECT;
    }
    uint64_t pc = rl_r3000a_irq_enter(c, next, rl_ps1_irq_line(machine(c)) ? 1u << RL_PS1_LINE_IRQ : 0u);
    if (pc != RL_NO_IRQ)
        c->pc = pc;
    return pc;
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)mem;
    (void)expected;
    return c->pc;
}

static void publish_run(void *data)
{
    __atomic_store_n(&g_run, data, __ATOMIC_RELEASE);
    rl_ps1_kernel_install();
}

int rl_ps1_run_unit(rl_ps1_run *r, rl_ps1 *m, const rl_ps1_exe *x, const rl_unit *unit)
{
    rl_startup *tx = unit ? rl_startup_replace() : rl_startup_begin();
    if ((unit && rl_startup_units(tx, &unit, 1) != 0) || rl_startup_defer(tx, publish_run, NULL, r) != 0) {
        rl_startup_abort(tx);
        return -1;
    }
    memset(r, 0, sizeof *r);
    r->m = m;
    r->s = rl_sched_create(NULL);
    r->k = r->s ? rl_sched_add_cpu(r->s, 1) : NULL;
    r->t = rl_thread_alloc();
    if (!r->k || !r->t || rl_sched_attach(r->k, r->t) != 0) {
        rl_ps1_run_free(r);
        rl_startup_abort(tx);
        return -1;
    }
    rl_thread_bind(r->t);
    r->c = r->t->ctx;
    r->c->machine = m;
    m->gte_ready = 0;
    /* A PS-EXE starts after the BIOS has enabled the I-cache. */
    rl_ps1_write(m, RL_PS1_CACHE_CTRL, 4, 0x0001E988u);
    rl_ps1_icache_flush(m);
    rl_ps1_attach(m, r->s, r->k);
    rl_sched_set_irq(r->k, irq_enter);
    rl_sched_set_irq_return(r->k, irq_return);
    r->c->r[28] = x->gp;
    /* A header stack of 0 leaves the stack the shell had: the top of RAM (the console's shell hands over 801FFF00h). */
    uint32_t sp = x->sp ? x->sp : 0x801FFF00u;
    r->c->r[29] = sp;
    r->c->r[30] = sp;
    r->entry = x->pc;
    r->c->cp0_status = RL_R3000A_SR_CU2;
    rl_r3000a_cp0_sync(r->c);
    return rl_startup_commit(tx);
}

int rl_ps1_run_init(rl_ps1_run *r, rl_ps1 *m, const rl_ps1_exe *x)
{
    return rl_ps1_run_unit(r, m, x, NULL);
}

int rl_ps1_run_start(rl_ps1_run *r)
{
    return rl_r3000a_run(r->c, rl_ps1_ram(r->m), r->entry);
}

void rl_ps1_run_free(rl_ps1_run *r)
{
    if (r->c) {
        rl_ps1_set_now(r->m, rl_sched_now(r->k));
        rl_ps1_attach(r->m, NULL, NULL);
    }
    if (r->s)
        rl_sched_destroy(r->s);
    if (g_run == r) {
        __atomic_store_n(&g_run, NULL, __ATOMIC_RELEASE);
        rl_r3000a_set_lookup_hook(NULL);
    }
    if (r->t && rl_thread_current() == r->t)
        rl_thread_bind(NULL);
    rl_thread_free(r->t);
    r->s = NULL;
    r->k = NULL;
    r->t = NULL;
    r->c = NULL;
}
