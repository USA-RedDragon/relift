/**
 * @file cpu.h
 * @brief The Supervision machine (machine.h) bound to the 6502 layer and
 * the device scheduler: lifted code runs against the machine with the frame
 * NMI, the timer and audio DMA IRQ, the LCD DMA's stall and bank-aware
 * dispatch.
 *
 * Time: the scheduler has one CPU at ratio 1, so a tick is a CPU clock.
 * Every device access, sync point and event catches the machine up to the
 * clock. An LCD DMA stalls the CPU (rl_sched_stall) by the clocks
 * sv_write returns. One event ends the budget at the machine's next
 * interrupt change (sv_next_event): it brings the lines up to date at its
 * clock and posts itself again; it is asked again after every device access.
 *
 * Interrupts: the NMI edge the machine latches raises RL_MOS6502_LINE_NMI
 * and the CPU's acknowledge clears it; the IRQ level is
 * RL_MOS6502_LINE_IRQ. An input is taken at the first instruction boundary
 * at or after the clock it changed at.
 *
 * Dispatch: lifted code of the banks is given as sv_code entries keyed by
 * (bank, offset) as sv_code_source names them, so code of two banks at one
 * address is told apart. Work RAM instructions are dispatched only through
 * their byte-checked versions; interrupt entries are ordinary units.
 */
#ifndef RELIFT_SV_CPU_H
#define RELIFT_SV_CPU_H

#include "machine.h"
#include "mos6502.h"
#include <relift/ramcode.h>

/** @brief Lifted code of a source: the window bank, SV_SRC_FIXED or SV_SRC_RAM (sv_code_source), the offset there (with the path bits above 0xFFFF of a block inside an instruction) and the function. */
typedef struct sv_code {
    uint32_t src;
    uint32_t off;
    rl_fn fn;
} sv_code;

/** @brief The CPU runtime of one machine. */
typedef struct sv_cpu {
    sv_machine *m;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    rl_device dev;
    rl_event wake;
    rl_mos6502_ints ints;
    rl_guest_desc guest;
    bool nmi_line, irq_line, reset;
    sv_code *code;
    size_t code_count;
    rl_rc_view ram_view;
    rl_rc_mem *ram_mem;
    rl_rc_cpu *ram_cpu;
    uint64_t wakes, stalls, dispatches;
} sv_cpu;

/** @brief Binds m to a new guest thread with the 6502 layer; units are bank-free code (entry blocks among them). Returns 0 or -1. */
int sv_cpu_init(sv_cpu *h, sv_machine *m, const rl_unit *const *units, uint32_t unit_count, const sv_code *code,
                size_t code_count, const rl_rc_table *ram);
/** @brief Runs from pc (RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET boots through the RESET vector). Returns RL_OK or RL_PENDING. */
int sv_cpu_run(sv_cpu *h, uint64_t pc);
/** @brief The lifted function for pc in the bank shown now, or NULL. */
rl_fn sv_cpu_find(sv_cpu *h, uint64_t pc);
/** @brief The clock the CPU is at, with the machine caught up to it. */
uint64_t sv_cpu_now(sv_cpu *h);
/** @brief After the host changed the machine (the joypad): updates the lines and the wake event. */
void sv_cpu_changed(sv_cpu *h);
/** @brief The runtime of the thread running c. */
sv_cpu *sv_cpu_of(rl_ctx *c);
/** @brief Frees the scheduler and the thread. */
void sv_cpu_free(sv_cpu *h);

#endif
