/**
 * @file cpu.h
 * @brief The Atari 8-bit machine (machine.h) bound to the 6502 layer and the
 * device scheduler: lifted code runs against the machine with exact ANTIC
 * halts, WSYNC, NMI (DLI, VBI, the RESET key) and IRQ (POKEY, PIA), and
 * dispatch picks the code of the bank shown at the target.
 *
 * Time: the scheduler has one CPU at ratio 1, so a tick is a machine cycle
 * and the CPU's clock is kept in machine cycles. Lifted code charges CPU
 * cycles only; at every device access, every sync point and every event the
 * cycles charged since the last mark are converted with rl_antic_cpu_after
 * and the difference is stalled (rl_sched_stall), so ANTIC's halts are
 * counted exactly. A device access happens on the first cycle ANTIC leaves
 * free; a write to WSYNC stalls by the wait rl_antic_write returns. One event
 * ends the budget when the next interrupt source changes (ANTIC's next NMI,
 * POKEY's next IRQ, the next SIO byte): it is posted at the clock tick by
 * which the CPU has run the free cycles up to that cycle (at most
 * RL_A8_CPU_HORIZON cycles ahead, then asked again), moved by every stall,
 * and asked again after every device write.
 *
 * Interrupts: ANTIC's NMI edge latches in the machine and raises
 * RL_MOS6502_LINE_NMI; the CPU's acknowledge clears it. POKEY's and the
 * PIA's IRQ outputs are wired-or onto RL_MOS6502_LINE_IRQ as a level. The
 * XL/XE RESET key raises RL_MOS6502_LINE_RESET; on the 400/800 it is
 * ANTIC's RNMI at the next VBI.
 *
 * Memory: the lifted code's mem is the machine's CPU window (rl_a8_window),
 * so RAM, ROM and the bank regions are plain loads. The guest crate's I/O
 * map must send to the device hook (rl_io_read / rl_io_write) every read of
 * $D000-$D7FF and of the cartridge windows $8000-$BFFF when the cartridge
 * switches on reads (CAR type 18), and every write to $5000-$57FF and
 * $8000-$FFFF: ROM may show there, and the machine drops writes to ROM while
 * RAM writes reach the window. The whole 64 KiB is mapped to the device, so
 * any access sent there is right.
 *
 * Dispatch: lifted code of banked regions is given as rl_a8_code entries
 * keyed by what the CPU sees (rl_a8_code_source and the offset there), so
 * two banks with code at one address are told apart; the interrupt entry
 * blocks and other bank-free code may be ordinary units. Every dispatch miss
 * of the 6502 layer comes here (rl_mos6502_set_miss) and looks the target up
 * in the bank shown now. Limits: lifted code must not call or jump to
 * another source's code directly (the guest crate makes such transfers
 * dynamic); a return into code whose bank switched while the callee ran is
 * not checked yet (a shadow stack as runtime/guests/sms/run does is the
 * guest crate's stage); RAM code is found by address only, not checked
 * against the bytes the RAM holds.
 */
#ifndef RELIFT_A8_CPU_H
#define RELIFT_A8_CPU_H

#include "machine.h"
#include "mos6502.h"

/** @brief How far ahead, in machine cycles, the wake event is projected before it is asked again. */
#define RL_A8_CPU_HORIZON 228u

/** @brief Lifted code of what the CPU sees: an rl_a8_source, the offset there (rl_a8_code_source) and the function. */
typedef struct rl_a8_code {
    uint8_t src;
    uint32_t off;
    rl_fn fn;
} rl_a8_code;

/** @brief Counters for tests. */
typedef struct rl_a8_cpu_stats {
    uint64_t conversions;
    uint64_t halts;
    uint64_t wsync;
    uint64_t wakes;
    uint64_t dispatches;
} rl_a8_cpu_stats;

/** @brief The CPU runtime of one machine. */
typedef struct rl_a8_cpu {
    rl_a8_machine *m;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    rl_device dev;
    rl_event wake;
    rl_mos6502_ints ints;
    rl_guest_desc guest;
    uint8_t *win;
    /** @brief The machine cycle the clock was last converted to: the clock reads it there. */
    uint64_t mark;
    /** @brief The cycle of the CPU's last cycle, the span the last conversion covered and the last cycle before it. */
    uint64_t last;
    uint64_t span_from;
    uint64_t span_n;
    uint64_t span_prev;
    /** @brief The cycle of the last device access. */
    uint64_t last_access;
    bool nmi_line, irq_line, reset;
    rl_a8_code *code;
    size_t code_count;
    /** @brief High level emulation of firmware (os.h): asked for a target no lifted code holds. */
    rl_fn (*hle)(void *user, uint64_t pc);
    void *hle_user;
    rl_a8_cpu_stats st;
} rl_a8_cpu;

/**
 * @brief Binds m (powered on) to a new guest thread: initialises the core
 * with the 6502 layer, registers units (bank-free code, the interrupt entry
 * blocks among them) and code (banked code, copied), turns on the CPU
 * window, creates the scheduler and maps the device. Returns 0 or -1.
 */
int rl_a8_cpu_init(rl_a8_cpu *h, rl_a8_machine *m, const rl_unit *const *units, uint32_t unit_count,
                   const rl_a8_code *code, size_t code_count);
/**
 * @brief Runs the guest from pc: RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET
 * boots through the OS's RESET vector; with no OS (high level emulation)
 * the caller passes the cartridge's or program's run address. Returns RL_OK
 * or RL_PENDING (a stop).
 */
int rl_a8_cpu_run(rl_a8_cpu *h, uint64_t pc);
/** @brief The lifted function for pc in the bank shown now, or NULL. */
rl_fn rl_a8_cpu_find(rl_a8_cpu *h, uint64_t pc);
/** @brief The machine cycle the CPU is at, converting the cycles charged so far. */
uint64_t rl_a8_cpu_now(rl_a8_cpu *h);
/** @brief After the host changed the machine (inputs, a cartridge, the PIA's C1 lines): updates the lines and the wake event. */
void rl_a8_cpu_changed(rl_a8_cpu *h);
/** @brief The RESET key: XL/XE reset the CPU through RL_MOS6502_LINE_RESET, the 400/800 take ANTIC's RNMI. */
void rl_a8_cpu_reset_key(rl_a8_cpu *h);
/** @brief Sends dispatch misses to find (user passed back) before they stop the run; NULL turns it off. */
void rl_a8_cpu_set_hle(rl_a8_cpu *h, rl_fn (*find)(void *user, uint64_t pc), void *user);
/** @brief The runtime of the thread running c. */
rl_a8_cpu *rl_a8_cpu_of(rl_ctx *c);
/** @brief Frees the scheduler and the thread and turns the CPU window off. */
void rl_a8_cpu_free(rl_a8_cpu *h);

#endif
