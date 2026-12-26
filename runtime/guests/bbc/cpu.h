/**
 * @file cpu.h
 * @brief The BBC Micro machine (machine.h) bound to the 6502 layer and the
 * device scheduler: lifted code runs against the machine, every access to
 * $8000 and up (and the shadow views) goes through the device hook into
 * rl_bbc_read and rl_bbc_write with the 1 MHz stretch charged to the CPU's
 * clock, the machine raises RL_MOS6502_LINE_IRQ as a level and
 * RL_MOS6502_LINE_NMI on each edge, RESET is RL_MOS6502_LINE_RESET and runs
 * rl_bbc_break when taken, and a wake event at rl_bbc_next_event ends the
 * budget when a chip next changes an interrupt line.
 *
 * Time: one scheduler CPU at ratio 1: a tick is a 2 MHz cycle, the machine's
 * own time base.
 *
 * Dispatch: lifted code is keyed by the bank the target is in now (see
 * rl_bbc_code_bank) and its address; code found by address in RAM and the
 * interrupt entry blocks are ordinary units. Every dispatch tells the machine
 * where code runs (rl_bbc_set_pc). A target in a banked address with no entry
 * ends in the core's discovery stop, never an interpreter. The guest crate's
 * I/O map must send to the device every access to $8000-$FFFF and, on the B+
 * and the Master, to $3000-$7FFF as well (the shadow view follows the running
 * code).
 */
#ifndef RELIFT_BBC_CPU_H
#define RELIFT_BBC_CPU_H

#include "machine.h"
#include "mos6502.h"

/** @brief How far ahead, in cycles, the wake event is projected. */
#define RL_BBC_CPU_HORIZON 4096u

/** @brief Banks of lifted code: the MOS (and HAZEL-hidden code is RAM), a slot is RL_BBC_BANK_SLOT0 plus its number. */
enum { RL_BBC_BANK_RAM = 0, RL_BBC_BANK_MOS = 1, RL_BBC_BANK_SLOT0 = 0x10 };

/** @brief Lifted code of one bank at one address. */
typedef struct rl_bbc_code {
    uint8_t bank;
    uint16_t addr;
    rl_fn fn;
} rl_bbc_code;

/** @brief The runtime of one machine. */
typedef struct rl_bbc_cpu {
    rl_bbc_machine *m;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    rl_device dev;
    rl_event wake;
    rl_mos6502_ints ints;
    rl_guest_desc guest;
    uint8_t *win;
    bool reset;
    rl_bbc_code *code;
    size_t code_count;
    uint64_t dispatches, wakes;
} rl_bbc_cpu;

/** @brief The bank the CPU's fetch at pc is from in the machine's current paging. */
uint8_t rl_bbc_code_bank(const rl_bbc_machine *m, uint16_t pc);

/**
 * @brief Powers m on with cfg (cfg.sched is replaced by the new scheduler),
 * initialises the core with the 6502 layer, registers units and the banked
 * code (copied), uses the machine's RAM as the lifted code's memory and maps
 * the device. Returns 0 or -1.
 */
int rl_bbc_cpu_init(rl_bbc_cpu *h, rl_bbc_machine *m, const rl_bbc_config *cfg, const rl_unit *const *units,
                    uint32_t unit_count, const rl_bbc_code *code, size_t code_count);
/** @brief Runs from pc; RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET boots. Returns RL_OK or RL_PENDING. */
int rl_bbc_cpu_run(rl_bbc_cpu *h, uint64_t pc);
/** @brief The lifted function for pc in the bank shown now, or NULL. */
rl_fn rl_bbc_cpu_find(rl_bbc_cpu *h, uint64_t pc);
/** @brief The cycle the CPU is at. */
uint64_t rl_bbc_cpu_now(const rl_bbc_cpu *h);
/** @brief After the host changed the machine (a key, a disc): runs it to now and projects the wake event again. */
void rl_bbc_cpu_changed(rl_bbc_cpu *h);
/** @brief BREAK: the CPU takes RL_MOS6502_LINE_RESET and the machine's break runs. */
void rl_bbc_cpu_reset(rl_bbc_cpu *h);
/** @brief Frees the scheduler, the thread and the machine. */
void rl_bbc_cpu_free(rl_bbc_cpu *h);

#endif
