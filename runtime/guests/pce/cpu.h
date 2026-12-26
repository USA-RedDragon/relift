/**
 * @file cpu.h
 * @brief The PC Engine machine (machine.h) bound to the HuC6280 layer and the
 * device scheduler: lifted code runs against a 2 MiB physical memory with the
 * machine's devices behind it, the TIMER, IRQ1 and IRQ2 inputs, the CSL/CSH
 * clock and dispatch by the physical bank an address shows.
 *
 * Time: a tick is a master clock (21.47727 MHz). The CPU's ratio is 12 ticks
 * per cycle after CSL and 3 after CSH (rl_huc6280_clocks): it follows the
 * context's spd at every device access, interrupt poll and sync point the
 * runtime sees. Every device access brings the machine up to its tick first;
 * the VDC and VCE penalty cycles the machine returns stall the CPU
 * (rl_sched_stall). One event ends the budget at the machine's next
 * interrupt change (pce_next_event) and is asked again after every access.
 *
 * Memory: the physical space is host memory mem of PCE_PHYS_SIZE bytes. The
 * HuCard banks $00-$7F hold the ROM bank each one shows (pce_rom_bank, and
 * again after an SF2 window write), unused banks read 0xFF, and work RAM
 * lives at $1F0000 ($1F0000-$1F7FFF on the SuperGrafx). Accesses the lift's
 * I/O map sends to the device reach pce_cpu's device for the whole space:
 * the I/O page, ROM writes (the SF2 window register), the RAM mirrors of
 * banks $F9-$FB on a PC Engine, and anything else (writes dropped, reads
 * 0xFF). ST0, ST1 and ST2 store to $1FE000, $1FE002 and $1FE003, which the
 * I/O page sends to the VDC (or, on the SuperGrafx, the VPC's page).
 *
 * Interrupts: TIMER, IRQ1 (the VDC) and IRQ2 are levels after the disable
 * register (pce_pending); each is a scheduler line and the CPU takes them
 * at the first instruction boundary at or after the tick it rose at. The
 * devices release them (the timer acknowledge at $1403, the VDC status
 * read), never the CPU's entry.
 *
 * Dispatch: code is identified by the ROM bank its page shows and its
 * logical address (with the path bits above 0xFFFF of a block inside an
 * instruction), or for code in work RAM by PCE_SRC_RAM, the logical address
 * and the bytes of the entry instruction, so the same address in two banks,
 * or new code loaded into RAM, runs the code that is there. The interrupt
 * entry blocks are ordinary units.
 */
#ifndef RELIFT_PCE_CPU_H
#define RELIFT_PCE_CPU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "machine.h"
#include "mos6502.h"
#include "timing.h"

/** @brief The size of the HuC6280's physical space, the mem lifted code runs with. */
#define PCE_PHYS_SIZE 0x200000u
/** @brief The physical address of work RAM (bank $F8). */
#define PCE_RAM_BASE 0x1F0000u
/** @brief pce_code.src of code in work RAM; any other value is a ROM bank of the normalized image. */
#define PCE_SRC_RAM 0xFFFFFFFFu
/** @brief pce_cpu_source for an address whose page shows no code (the I/O page, unused banks). */
#define PCE_SRC_NONE 0xFFFFFFFEu

/**
 * @brief Lifted code of a source: the ROM bank or PCE_SRC_RAM, the logical address there (with the path bits above
 * 0xFFFF of a block inside an instruction), for RAM code the bytes the lifted code it enters was lifted from (len of
 * them from logical address at on, which must be in RAM as given for the function to run; len 0 checks nothing) and
 * the function.
 */
typedef struct pce_code {
    uint32_t src;
    uint32_t off;
    const uint8_t *bytes;
    uint16_t at;
    uint16_t len;
    rl_fn fn;
} pce_code;

/** @brief The CPU runtime of one machine. */
typedef struct pce_cpu {
    pce_machine *m;
    uint8_t *mem;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    rl_device dev;
    rl_event wake;
    rl_mos6502_ints ints;
    rl_guest_desc guest;
    uint8_t pend, spd;
    bool reset;
    uint8_t sf2_window;
    pce_code *code;
    size_t code_count;
    uint64_t wakes, stalls, dispatches, speed_changes;
} pce_cpu;

/**
 * @brief Binds m, whose cartridge is laid into mem (PCE_PHYS_SIZE bytes), to a new guest thread with the HuC6280
 * layer; units are registered bank-free code (the interrupt entry blocks among them), code the banked code. Returns
 * 0 or -1.
 */
int pce_cpu_init(pce_cpu *h, pce_machine *m, uint8_t *mem, const rl_unit *const *units, uint32_t unit_count,
                 const pce_code *code, size_t code_count);
/** @brief Runs from pc (RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET boots through the RESET vector). Returns RL_OK or RL_PENDING. */
int pce_cpu_run(pce_cpu *h, uint64_t pc);
/** @brief The source the page of logical address pc shows (a ROM bank, PCE_SRC_RAM or PCE_SRC_NONE). */
uint32_t pce_cpu_source(const pce_cpu *h, uint16_t pc);
/** @brief The lifted function for pc in the bank its page shows now, or NULL. */
rl_fn pce_cpu_find(pce_cpu *h, uint64_t pc);
/** @brief The master clock the CPU is at, with the machine caught up to it. */
uint64_t pce_cpu_now(pce_cpu *h);
/** @brief After the host changed the machine (the joypad): updates the lines and the wake event. */
void pce_cpu_changed(pce_cpu *h);
/** @brief Lays the cartridge's banks $00-$7F into mem as the machine's mapper shows them now. */
void pce_cpu_map_rom(pce_cpu *h);
/** @brief The runtime of the thread running c. */
pce_cpu *pce_cpu_of(rl_ctx *c);
/**
 * @brief The interrupt hook pce_cpu_init installs (rl_sched_set_irq): brings the clock rate, the devices and the lines
 * up to date, then enters through rl_huc6280_irq_enter. A host layer that sets its own hook calls this one.
 */
uint64_t pce_cpu_irq(rl_ctx *c, uint8_t *mem, uint64_t next);
/** @brief Frees the scheduler and the thread. */
void pce_cpu_free(pce_cpu *h);

#endif
