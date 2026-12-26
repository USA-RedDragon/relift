/**
 * @file cpu.h
 * @brief The Apple II machine (machine.h) bound to the 6502 layer and the
 * device scheduler: lifted code runs against the machine's CPU window, every
 * access to soft switches, slot I/O, the slot ROM space and any page the
 * window cannot take directly goes through the scheduler's device to
 * a2_read and a2_write at the clock of the access.
 *
 * Time: the scheduler has one CPU at ratio 1, so a tick is a CPU cycle.
 * Each IoLoad and IoStore of a lifted block is charged at its own cycle by
 * the lifted templates; the device catches the cards up to it. The IRQ level
 * is the wired-or of the cards' lines and raises RL_MOS6502_LINE_IRQ; one
 * event ends the budget at the cards' next interrupt change. RESET raises
 * RL_MOS6502_LINE_RESET after the machine's own reset (a2_reset).
 *
 * Dispatch: lifted code of ROM and of the cards' pages is given as a2_code
 * entries keyed by (source, offset) as a2_code_source names them; code in
 * RAM (and the language card's RAM) is keyed by the same pair, so code of
 * main and auxiliary memory at one address is told apart. Entry blocks and
 * plain units may also be registered as ordinary units.
 */
#ifndef RELIFT_A2_CPU_H
#define RELIFT_A2_CPU_H

#include "machine.h"
#include "mos6502.h"

/** @brief Lifted code: its source (an a2_source in the high byte, the card slot in bits 16-23 of the offset's slot), the offset there and the function. */
typedef struct a2_code {
    uint32_t src;
    uint32_t off;
    rl_fn fn;
} a2_code;

/** @brief The CPU runtime of one machine. */
typedef struct a2_cpu {
    a2_machine *m;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    rl_device dev;
    rl_event wake;
    rl_mos6502_ints ints;
    rl_guest_desc guest;
    bool irq_line, reset;
    a2_code *code;
    size_t code_count;
    uint64_t wakes, dispatches;
} a2_cpu;

/** @brief Binds m to a new guest thread with the 6502 layer; units are bank-free code (entry blocks among them). Returns 0 or -1. */
int a2_cpu_init(a2_cpu *h, a2_machine *m, const rl_unit *const *units, uint32_t unit_count, const a2_code *code,
                size_t code_count);
/** @brief Runs from pc (RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET boots through the RESET vector). Returns RL_OK or RL_PENDING. */
int a2_cpu_run(a2_cpu *h, uint64_t pc);
/** @brief The RESET key: resets the machine and raises the RESET line, taken at the next boundary. */
void a2_cpu_reset(a2_cpu *h);
/** @brief The lifted function for pc as the memory map shows it now, or NULL. */
rl_fn a2_cpu_find(a2_cpu *h, uint64_t pc);
/** @brief The clock the CPU is at, with the cards caught up to it. */
uint64_t a2_cpu_now(a2_cpu *h);
/** @brief After the host changed the machine (a key, a card): updates the line and the wake event. */
void a2_cpu_changed(a2_cpu *h);
/** @brief The runtime of the thread running c. */
a2_cpu *a2_cpu_of(rl_ctx *c);
/** @brief Frees the scheduler and the thread. */
void a2_cpu_free(a2_cpu *h);

#endif
