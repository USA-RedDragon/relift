/**
 * @file cpu.h
 * @brief The NES machine (machine.h) bound to the 6502 layer and the device
 * scheduler for the RP2A03: lifted code runs against the bus with every
 * access charged at its cycle, the picture and sound units caught up before
 * it, DMA stalls charged to the CPU, the NMI edge from the picture unit and
 * the IRQ level from the sound unit and the cartridge.
 *
 * Time: the scheduler has one CPU at ratio 1, so a tick is a CPU cycle and
 * the access at tick t is the machine's cycle t. A DMA that a read starts
 * stalls the CPU (rl_sched_stall) by the cycles it steals. Events end the
 * budget exactly where an input may change: the NMI event comes just before
 * the next vblank flag set, and is asked again a cycle at a time through
 * the few cycles where the flag and an enabled NMI can meet; the IRQ event
 * comes at the cycle a copy of the sound unit, run ahead, first drives its
 * line (a cartridge's own IRQ needs the board to say when, by the run_to
 * and irq hooks, polled each access). Both are asked again after every
 * access that can change what they predicted.
 *
 * Interrupts: the NMI edge raises RL_MOS6502_LINE_NMI and the CPU's
 * acknowledge lowers it; the IRQ level is RL_MOS6502_LINE_IRQ. An input is
 * taken at the first instruction boundary at or after the cycle it changed.
 *
 * The lifted program reads work RAM and the cartridge's ROM view directly in
 * its 64 KiB window (mem); rl_nes_cpu_init points the machine's work RAM at
 * the window's first 2 KiB and rl_nes_cpu_load_window fills 0x8000 to 0xFFFF
 * from the cartridge, so both views agree.
 */
#ifndef RELIFT_NES_CPU_H
#define RELIFT_NES_CPU_H

#include "machine.h"
#include "mos6502.h"

/** @brief The CPU runtime of one machine. */
typedef struct rl_nes_cpu {
    rl_nes_machine *m;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    uint8_t *mem;
    rl_device dev;
    rl_event wake;
    rl_mos6502_ints ints;
    rl_guest_desc guest;
    bool nmi_line, irq_line, reset, ppu_nmi;
    /** @brief The cycle the sound unit is predicted to drive its IRQ line, or UINT64_MAX. */
    uint64_t irq_at;
    uint64_t wakes, stalls;
} rl_nes_cpu;

/** @brief The CPU clock of a region in Hz. */
uint32_t rl_nes_clock_hz(rl_nes_region region);
/** @brief Binds m to a new guest thread with the 6502 layer; mem is the 64 KiB window of the lifted program, units its code and the interrupt entries. Returns 0 or -1. */
int rl_nes_cpu_init(rl_nes_cpu *h, rl_nes_machine *m, uint8_t *mem, const rl_unit *const *units, uint32_t unit_count);
/** @brief Copies the cartridge's view of 0x8000 to 0xFFFF into the window. */
void rl_nes_cpu_load_window(rl_nes_cpu *h);
/** @brief Runs from pc (RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET boots through the RESET vector). Returns RL_OK or RL_PENDING. */
int rl_nes_cpu_run(rl_nes_cpu *h, uint64_t pc);
/** @brief The cycle the CPU is at, with both units caught up to it. */
uint64_t rl_nes_cpu_now(rl_nes_cpu *h);
/** @brief After the host changed the machine (a controller, a reset): updates the lines and the wake event. */
void rl_nes_cpu_changed(rl_nes_cpu *h);
/** @brief The runtime of the thread running c. */
rl_nes_cpu *rl_nes_cpu_of(rl_ctx *c);
/** @brief Frees the scheduler and the thread. */
void rl_nes_cpu_free(rl_nes_cpu *h);

#endif
