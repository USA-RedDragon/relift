/**
 * @file cpu.h
 * @brief The Commodore 64 machine (machine.h) bound to the 6502 layer and
 * the device scheduler: lifted code runs against the machine with exact
 * VIC-II BA stalls, the 6510 port, the PLA banking, IRQ (VIC-II, CIA1, the
 * cartridge port) and NMI (CIA2, RESTORE, the cartridge port), and dispatch
 * picks the code of the bank shown at the target.
 *
 * Time: the scheduler has one CPU at ratio 1, so a tick is a phi2 cycle and
 * the CPU's clock is kept in machine cycles. Lifted code charges CPU cycles
 * only; at every device access, every sync point and every event the cycles
 * charged since the last mark are converted with rl_c64_cpu_after and the
 * difference is stalled (rl_sched_stall), so the VIC-II's BA stalls are
 * counted exactly on reads. An access happens in the first cycle the chip
 * lets that kind of access through (a read waits for BA, a write does not).
 * Cycles are counted as the machine counts them, from 1; the CPU's clock
 * reads the number of cycles it has done. One event ends the budget when
 * the next interrupt source changes (rl_c64_next_event): it is posted at
 * the clock tick of that cycle, at most RL_C64_CPU_HORIZON cycles ahead,
 * and asked again after every device access that can change it. The wake
 * can come early by the stalls not yet converted, never late. The
 * projection after a wake is only three cycles long: a CIA that has just
 * underflowed reports no event before its next underflow until its interrupt
 * pipeline has taken the flag, which takes a cycle or two. Cycles
 * inside an instruction that are not an access are converted as reads, so a
 * dummy write cycle inside a BA stall is stalled one cycle too long.
 *
 * Interrupts: CIA2's, RESTORE's and the cartridge's NMI edge latches in the
 * machine and raises RL_MOS6502_LINE_NMI; the CPU's acknowledge clears it.
 * The IRQ outputs of the VIC-II, CIA1 and the cartridge port are wired-or
 * onto RL_MOS6502_LINE_IRQ as a level. The CPU polls both in its next to
 * last cycle. rl_c64_cpu_reset raises RL_MOS6502_LINE_RESET; taking it also
 * resets the 6510 port (rl_c64_port_reset).
 *
 * Memory: the lifted code's mem is the machine's RAM (m->ram), so stack,
 * zero page and RAM are plain loads and stores. The guest crate's I/O map
 * must send to the device hook (rl_io_read / rl_io_write) every access to
 * $0000-$0001 (the 6510 port, which the machine serves), every read of
 * $8000-$FFFF (ROM, I/O, a cartridge, interrupt vectors) and every write to
 * $D000-$DFFF; with an Ultimax cartridge it sends all accesses to
 * $1000-$7FFF and $C000-$CFFF as well, as RAM is not there. Writes to a ROM
 * range land in the RAM beneath it, as the machine does. The whole 64 KiB
 * is mapped to the device, so any access sent there is right.
 *
 * Dispatch: lifted code of what the CPU sees is given as rl_c64_code entries
 * keyed by the source shown (RL_C64_SRC_* from rl_c64_source_of, read
 * access) and the offset there (rl_c64_code_source): a KERNAL ROM routine,
 * a BASIC ROM routine, the character ROM, ROML, ROMH and RAM code are told
 * apart, so two banks with code at one address work. Ordinary units
 * (rl_units_register) hold what is the same in every bank: the interrupt
 * entry blocks and RAM code found by address. A target in a banked source
 * (not RAM) with no entry for it, or at an unmapped address, is not looked
 * up in the units; it ends in the core's discovery stop (rl_core_miss).
 * Every dispatch miss of the 6502 layer comes here (rl_mos6502_set_miss).
 * Limits: lifted code must not call or jump to another source's code
 * directly (the guest crate makes such transfers dynamic); a return into
 * code whose bank switched while the callee ran is not checked yet; RAM code
 * is found by address only, not checked against the bytes the RAM holds.
 *
 * The 1541's own CPU is a later stage: it gets its own scheduler CPU and
 * descriptor beside this one; nothing here assumes this is the only CPU of
 * the scheduler beyond the one machine thread.
 */
#ifndef RELIFT_C64_CPU_H
#define RELIFT_C64_CPU_H

#include "machine.h"
#include "mos6502.h"

/** @brief How far ahead, in machine cycles, the wake event is projected before it is asked again. */
#define RL_C64_CPU_HORIZON 256u

/** @brief Lifted code of what the CPU sees: an rl_c64_source, the offset there (rl_c64_code_source) and the function. */
typedef struct rl_c64_code {
    uint8_t src;
    uint32_t off;
    rl_fn fn;
} rl_c64_code;

/** @brief Counters for tests. */
typedef struct rl_c64_cpu_stats {
    uint64_t conversions;
    uint64_t stalls;
    uint64_t wakes;
    uint64_t dispatches;
} rl_c64_cpu_stats;

/** @brief The CPU runtime of one machine. */
typedef struct rl_c64_cpu {
    rl_c64_machine *m;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    rl_device dev;
    rl_event wake;
    rl_mos6502_ints ints;
    rl_guest_desc guest;
    uint8_t *win;
    /** @brief The machine cycles the CPU has done as of the last conversion or access. */
    uint64_t mark;
    /** @brief The number of the CPU's last executed cycle and of the one before it: where it polls the interrupt inputs. */
    uint64_t last;
    uint64_t prev;
    /** @brief The cycle of the last device access. */
    uint64_t last_access;
    bool nmi_line, irq_line, reset;
    /** @brief The wake event fired since the last projection: the next one is short, as a chip's pipeline may still be filling. */
    bool woke;
    rl_c64_code *code;
    size_t code_count;
    rl_c64_cpu_stats st;
} rl_c64_cpu;

/**
 * @brief The source shown at pc for a read and the offset there, as
 * rl_c64_code entries are keyed: the ROM offset for BASIC, KERNAL, the
 * character ROM, ROML and ROMH, the address for RAM and I/O.
 */
rl_c64_source rl_c64_code_source(const rl_c64_machine *m, uint16_t pc, uint32_t *off);
/**
 * @brief Binds m (powered on) to a new guest thread: initialises the core
 * with the 6502 layer, registers units (bank-free code, the interrupt entry
 * blocks among them) and code (banked code, copied), uses the machine's RAM
 * as the lifted code's memory, creates the scheduler and maps the device.
 * Returns 0 or -1.
 */
int rl_c64_cpu_init(rl_c64_cpu *h, rl_c64_machine *m, const rl_unit *const *units, uint32_t unit_count,
                    const rl_c64_code *code, size_t code_count);
/**
 * @brief Runs the guest from pc: RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET
 * boots through the lifted KERNAL's RESET vector, as a guest always does;
 * a test of the machine alone may pass any lifted address. Returns RL_OK
 * or RL_PENDING (a stop).
 */
int rl_c64_cpu_run(rl_c64_cpu *h, uint64_t pc);
/** @brief The lifted function for pc in the bank shown now, or NULL. */
rl_fn rl_c64_cpu_find(rl_c64_cpu *h, uint64_t pc);
/** @brief The machine cycle the CPU is at, converting the cycles charged so far. */
uint64_t rl_c64_cpu_now(rl_c64_cpu *h);
/** @brief After the host changed the machine (inputs, a cartridge, the pins): updates the lines and the wake event. */
void rl_c64_cpu_changed(rl_c64_cpu *h);
/** @brief The RESTORE key pressed or released: its press is an NMI edge. */
void rl_c64_cpu_restore_key(rl_c64_cpu *h, bool pressed);
/** @brief The RESET line: the CPU takes RL_MOS6502_LINE_RESET and the port resets. */
void rl_c64_cpu_reset(rl_c64_cpu *h);
/** @brief The runtime of the thread running c. */
rl_c64_cpu *rl_c64_cpu_of(rl_ctx *c);
/** @brief Frees the scheduler and the thread. */
void rl_c64_cpu_free(rl_c64_cpu *h);

#endif
