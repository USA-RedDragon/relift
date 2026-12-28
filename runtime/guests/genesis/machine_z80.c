/** @file machine_z80.c
 * @brief The Z80 side of the machine. INT is the VDP pulse, the otherwise
 * unused NMI scheduler line wakes HALT on reset, and RUN wakes bus holds.
 */
#include "machine_internal.h"
#include "md_z80.h"
#include "z80.h"
#include <relift/finish.h>
#include <stdlib.h>

static uint8_t pending(void *opaque)
{
    md_machine *m = opaque;
    return m->state->zint ? RL_Z80_PEND_INT : 0;
}

static uint8_t arbitrate(void *opaque)
{
    md_machine *m = opaque;
    md_state *s = m->state;
    rl_sched_cpu *k = m->z80_cpu;
    rl_sched_order(k);
    if (!md_bus_z80_runs(&m->bus)) {
        rl_sched_set_mask(k, 1ull << MD_Z80_RUN);
        while (!md_bus_z80_runs(&m->bus)) {
            rl_sched_lower(m->sched, MD_Z80_RUN);
            if (!rl_sched_halt(k))
                rl_stop("genesis", "Z80 bus hold with no release event");
        }
        rl_z80_iff(s->z80_thread->ctx, s->z80_thread->ctx->iff1);
    }
    rl_sched_lower(m->sched, MD_Z80_RUN);
    rl_sched_stall(k, rl_sched_cycles_to_inline(k, s->release));
    if (!s->restart)
        return 0;
    s->restart = false;
    rl_sched_lower(m->sched, MD_Z80_RESET);
    return 1;
}

static inline uint32_t opcode_word(const md_machine *m, uint16_t pc)
{
    uint32_t word = 0;
    for (uint32_t i = 0; i < 4; i++)
        word |= (uint32_t)m->bus.zram[(pc + i) & 0x1fff] << (8 * i);
    return word;
}

_Noreturn void md_z80_opcode_miss(uint16_t pc)
{
    rl_stop("genesis", "unlifted Z80 upload at 0x%04x", (unsigned)pc);
}

uint32_t md_z80_opcode_word(rl_ctx *c, uint16_t pc)
{
    md_machine *m = c->ints->opaque;
    rl_sched_order(m->z80_cpu);
    return opcode_word(m, pc);
}

void md_z80_check(rl_ctx *c, uint16_t pc, uint32_t mask, uint32_t expected)
{
    md_machine *m = c->ints->opaque;
    rl_sched_order(m->z80_cpu);
    uint32_t word = 0;
    for (uint32_t i = 0; i < 4; i++)
        word |= (uint32_t)m->bus.zram[(pc + i) & 0x1fff] << (8 * i);
    if (pc >= 0x4000 || (word & mask) != expected)
        rl_stop("genesis", "unlifted Z80 upload at 0x%04x", (unsigned)pc);
}

static uint64_t access_time(md_machine *m)
{
    rl_sched_order(m->z80_cpu);
    return md_machine_master_of(m, rl_sched_now(m->z80_cpu));
}

static void advance(md_machine *m)
{
    md_machine_charge(m);
    if (m->bus.z80_wait)
        rl_sched_stall(m->z80_cpu, m->bus.z80_wait);
}

uint64_t md_z80_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size)
{
    md_machine *m = c->ints->opaque;
    uint64_t value = 0;
    for (uint32_t i = 0; i < size; i++) {
        uint16_t a = (uint16_t)(addr + i);
        mem[a] = md_bus_z80_read(&m->bus, access_time(m), a);
        value |= (uint64_t)mem[a] << (8 * i);
        advance(m);
    }
    return value;
}

void md_z80_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value)
{
    md_machine *m = c->ints->opaque;
    for (uint32_t i = 0; i < size; i++) {
        uint16_t a = (uint16_t)(addr + i);
        uint8_t b = (uint8_t)(value >> (8 * i));
        md_bus_z80_write(&m->bus, access_time(m), a, b);
        mem[a] = b;
        advance(m);
    }
}

int md_z80_init(md_machine *m)
{
    md_state *s = m->state;
    int id = rl_core_add_cpu(rl_z80_cpu());
    if (id < 0 || rl_cpu_table_build((uint32_t)id, s->cfg.z80_units, s->cfg.z80_count, &s->z80_table))
        return -1;
    s->z80_thread = rl_thread_alloc_cpu((uint32_t)id);
    s->z80_ints = malloc(sizeof *s->z80_ints);
    if (!s->z80_thread || !s->z80_ints)
        return -1;
    rl_dispatch_own(s->z80_thread->ctx, s->z80_table.table, s->z80_table.lo, s->z80_table.count);
    rl_sched_route(m->sched, MD_Z80_RUN, rl_sched_index(m->z80_cpu));
    *s->z80_ints = (rl_z80_ints){.opaque = m, .pending = pending, .line_base = MD_Z80_INT, .reset_requested = arbitrate};
    return rl_z80_attach(m->z80_cpu, s->z80_thread, s->z80_ints);
}

void md_z80_body(rl_sched_cpu *cpu, void *arg)
{
    md_machine *m = arg;
    rl_sched_run(cpu);
    (void)arbitrate(m);
    if (!m->state->z80_table.count)
        rl_stop("genesis", "unlifted Z80 upload at reset");
    int result = rl_z80_run(m->state->z80_thread->ctx, m->state->zmem, 0);
    md_machine_finish(m, result);
}
