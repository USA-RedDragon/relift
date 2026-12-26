/**
 * @file machine.h
 * @brief The BBC Micro model B, B+ and Master 128 without the CPU: the memory
 * map and its paging, SHEILA, the 1 MHz cycle stretch and the interrupt
 * wiring, behind the bus functions the CPU runtime calls. The chips are the
 * stage-2 devices of this directory (CRTC, video ULA, slow bus), two shared
 * 6522 VIAs (runtime/chips/via6522) and the shared WD1770 on a 5.25" 80
 * track drive (runtime/chips/wd, runtime/chips/floppy).
 *
 * Time is the 2 MHz CPU clock, counted from power on. A CPU access starts on
 * cycle c; rl_bbc_read and rl_bbc_write take c and leave in
 * rl_bbc_machine.stretch the cycles the CPU must add (see rl_bbc_stretch).
 * The VIAs run at 1 MHz and see c / 2; the CRTC runs on the 2 MHz count; the
 * 1770 sees nanoseconds (500 per cycle).
 *
 * Memory map (CPU view):
 *   B        $0000-$7FFF RAM; $8000-$BFFF the sideways slot ROMSEL picks
 *            (low 4 bits); $C000-$FFFF the MOS ROM, $FC00-$FEFF I/O.
 *   B+       RAM is 64 KiB: $0000-$7FFF main, $8000-$AFFF the 12 KiB of
 *            paged RAM (ROMSEL bit 7 shows it over the slot), $B000-$FFFF
 *            the 20 KiB of shadow RAM. The shadow RAM replaces $3000-$7FFF
 *            when the VDUSEL latch (write $FE34 or $FE3C, bit 7) is set and
 *            the code that is running is the VDU driver: $C000-$DFFF, or
 *            $A000-$AFFF with paged RAM on (rl_bbc_set_pc says where code runs).
 *   Master   RAM is 64 KiB as the B+ (ANDY $8000-$8FFF over the slot when
 *            ROMSEL bit 7 is set, HAZEL $C000-$DFFF over the MOS when ACCCON
 *            Y is set, LYNNE $3000-$7FFF when ACCCON X is set or E is set
 *            and the code is in $C000-$DFFF) plus 64 KiB of sideways RAM in
 *            slots 4-7 (power on puts it there; rl_bbc_set_rom replaces it). ACCCON ($FE34): bit 0 D (display LYNNE), 1 E, 2 X,
 *            3 Y, 4 ITU, 5 IFJ, 6 TST (reads of $FC00-$FEFF come from the MOS
 *            ROM, writes still reach I/O), 7 IRR (an IRQ to the CPU).
 * Writes to ROM are dropped. The user supplies every ROM at run time (the
 * MOS as a 16 KiB image, each sideways ROM as a 16 KiB image); an empty slot
 * reads $FF.
 *
 * SHEILA ($FE00-$FEFF): CRTC $FE00/$FE01 (bit 0 picks address or register,
 * mirrored in 8), ACIA $FE08 (stub: status is transmit-empty, no serial),
 * serial ULA $FE10 (write only, stub; reads $FE), ADC (stub: status $40, high byte $80, low byte $00) at
 * $FEC0 on the B and B+ and $FE18 on the Master, video ULA $FE20 (even
 * control, odd palette; the Master mirrors it over $FE20-$FE23), ROMSEL
 * $FE30, system VIA $FE40, user VIA $FE60, the Tube absent ($FEE0 reads
 * $FE). B+: 1770 control latch $FE80-$FE83 (write only), registers
 * $FE84-$FE9F. Master: latch $FE24-$FE27, registers $FE28-$FE2F, ROMSEL
 * readable at $FE30, ACCCON at $FE34, INTOFF $FE38, INTON $FE3C. The 8271
 * of the B, the ADLC (Econet) and the Master's modem are absent: reads give
 * $FE (the SHEILA open value; $FF at the B's empty 8271 socket, unverified), writes are dropped.
 * FRED and JIM ($FC00-$FDFF) are open: reads give $FF.
 *
 * The 1 MHz cycle stretch: accesses to $FC00-$FDFF and, in SHEILA, to the
 * blocks $FE00-$FE1F (CRTC, ACIA, serial ULA, ADC, Econet), $FE40-$FE7F (the
 * VIAs) and $FEC0-$FEDF (ADC) are made on the 1 MHz clock: the CPU's cycle is
 * stretched to the next 1 MHz edge. The 1770 and the rest of SHEILA are at
 * 2 MHz (MAME bbc.cpp slows the same blocks; facts only).
 *
 * Interrupts: IRQ is the system VIA, the user VIA, the ACIA (never, in this
 * stub) and on the Master ACCCON IRR. NMI is the 1770's INTRQ or DRQ, the
 * ADLC's IRQ while INTON, and the 1 MHz bus NMI line. With a scheduler set
 * (rl_bbc_machine.sched) the machine raises and lowers RL_MOS6502_LINE_IRQ
 * as the wired-or level, and raises RL_MOS6502_LINE_NMI on each rising edge
 * of the NMI level until rl_bbc_take_nmi (the CPU's acknowledge) clears it.
 * The levels are always in rl_bbc_machine.irq and nmi_level. The CRTC's
 * VSYNC goes to the system VIA's CA1 and the keyboard to CA2 (slowbus.h).
 */
#ifndef RELIFT_BBC_MACHINE_H
#define RELIFT_BBC_MACHINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <relift/sched.h>

#include "crtc6845.h"
#include "display.h"
#include "slowbus.h"
#include "via6522.h"
#include "vidula.h"
#include "wd.h"

/** @brief The computer. */
typedef enum rl_bbc_model { RL_BBC_B, RL_BBC_BPLUS, RL_BBC_MASTER } rl_bbc_model;

/** @brief Sideways slots. */
#define RL_BBC_SLOTS 16u
/** @brief Bytes of a sideways ROM or RAM image. */
#define RL_BBC_SLOT_SIZE 0x4000u
/** @brief Bytes of the MOS ROM image at $C000. */
#define RL_BBC_OS_SIZE 0x4000u

/** @brief ACCCON bits (Master). */
enum {
    RL_BBC_ACC_D = 0x01, RL_BBC_ACC_E = 0x02, RL_BBC_ACC_X = 0x04, RL_BBC_ACC_Y = 0x08,
    RL_BBC_ACC_ITU = 0x10, RL_BBC_ACC_IFJ = 0x20, RL_BBC_ACC_TST = 0x40, RL_BBC_ACC_IRR = 0x80
};

/** @brief What to build. */
typedef struct rl_bbc_config {
    rl_bbc_model model;
    /** @brief The MOS ROM, RL_BBC_OS_SIZE bytes, the caller's, outliving the machine. */
    const uint8_t *os;
    size_t os_size;
    /** @brief The scheduler whose CPU's lines the machine drives, or NULL. */
    rl_sched *sched;
} rl_bbc_config;

/** @brief A sideways slot: a ROM image, a RAM buffer (both RL_BBC_SLOT_SIZE bytes, the caller's), or empty. */
typedef struct rl_bbc_slot {
    const uint8_t *rom;
    uint8_t *ram;
} rl_bbc_slot;

/** @brief The machine. */
typedef struct rl_bbc_machine {
    rl_bbc_config cfg;
    uint8_t ram[0x10000];
    /** @brief The Master's sideways RAM, slots 4-7. */
    uint8_t swram[0x10000];
    rl_bbc_slot slot[RL_BBC_SLOTS];
    /** @brief ROMSEL: the slot (low 4 bits). */
    uint8_t romsel;
    /** @brief ROMSEL bit 7: paged RAM (B+) or ANDY (Master) over the slot. */
    bool ram_page;
    /** @brief The B+ VDUSEL latch. */
    bool vdusel;
    uint8_t acccon;
    /** @brief Where code runs now (rl_bbc_set_pc): it picks the shadow view. */
    uint16_t pc;
    rl_via6522 sys, user;
    bbc_crtc crtc;
    vidula ula;
    bbc_display disp;
    bbc_slowbus bus;
    rl_wd *wd;
    rl_floppy_drive drive[2];
    /** @brief The 1770 control latch as last written. */
    uint8_t fdc_latch;
    uint8_t acia_control, serial_ula;
    /** @brief ADC control register as last written (stub). */
    uint8_t adc_control;
    /** @brief The fire buttons (bit 0, 1: pressed) on system VIA PB4 and PB5, active low at the pins. */
    uint8_t fire;
    /** @brief The user port pins the machine reads (the user VIA's inputs when nothing drives them). */
    uint8_t user_pa_in, user_pb_in;
    bool sys_irq, user_irq, acia_irq;
    bool fdc_irq, fdc_drq, adlc_ie, adlc_irq, bus_nmi;
    /** @brief The wired-or IRQ level and the NMI level, as of the last device change. */
    bool irq, nmi_level;
    /** @brief A rising NMI edge is latched and not yet taken. */
    bool nmi_pending;
    /** @brief The cycles the last access asks the CPU to add. */
    uint32_t stretch;
    /** @brief Sound-latch, screen size and LED bits of the slow bus as last written. */
    uint8_t latch;
} rl_bbc_machine;

/** @brief Whether the model has the 1770 (B+, Master). */
bool rl_bbc_model_has_1770(rl_bbc_model model);
/** @brief Powers on with cfg; false when the MOS size is wrong or the 1770 cannot be allocated. */
bool rl_bbc_power_on(rl_bbc_machine *m, const rl_bbc_config *cfg);
/** @brief Frees what power on allocated. */
void rl_bbc_power_off(rl_bbc_machine *m);
/** @brief Puts a ROM image in slot (read only, replaces RAM there); NULL empties it. */
void rl_bbc_set_rom(rl_bbc_machine *m, unsigned slot, const uint8_t *image);
/** @brief Puts a RAM buffer in slot (read and write); NULL empties it. */
void rl_bbc_set_ram(rl_bbc_machine *m, unsigned slot, uint8_t *buffer);
/** @brief Tells the machine where code runs (the B+ and Master shadow views follow it). */
void rl_bbc_set_pc(rl_bbc_machine *m, uint16_t pc);
/** @brief BREAK at cycle: resets the user VIA and the 1770 and drops the Econet interrupt enable (as MAME does); the system VIA, the paging latches and ACCCON keep their values. The CPU resets itself. */
void rl_bbc_break(rl_bbc_machine *m, uint64_t cycle);

/**
 * @brief The cycles to add to a CPU access to addr that starts on cycle: 0
 * for a 2 MHz address, 1 on an even cycle and 2 on an odd one for a 1 MHz
 * address (the access ends on a 1 MHz edge).
 */
uint32_t rl_bbc_stretch(const rl_bbc_machine *m, uint16_t addr, uint64_t cycle);
/** @brief A CPU read of addr starting at cycle (side effects included); sets stretch. */
uint8_t rl_bbc_read(rl_bbc_machine *m, uint16_t addr, uint64_t cycle);
/** @brief A CPU write of v to addr starting at cycle; sets stretch. */
void rl_bbc_write(rl_bbc_machine *m, uint16_t addr, uint8_t v, uint64_t cycle);
/** @brief The byte the CPU would read at addr, with no side effect (I/O reads give $FF). */
uint8_t rl_bbc_peek(const rl_bbc_machine *m, uint16_t addr);

/** @brief Runs every chip up to cycle. */
void rl_bbc_run_to(rl_bbc_machine *m, uint64_t cycle);
/** @brief The IRQ level at cycle, after catching up to it. */
bool rl_bbc_irq(rl_bbc_machine *m, uint64_t cycle);
/** @brief Whether an NMI edge is latched; taking clears it and lowers the scheduler line. */
bool rl_bbc_take_nmi(rl_bbc_machine *m);
/** @brief A cycle after cycle up to which no chip changes an interrupt line (RL_BBC_NEVER when none is scheduled). */
uint64_t rl_bbc_next_event(rl_bbc_machine *m, uint64_t cycle);
/** @brief The cycle of an event that is not scheduled. */
#define RL_BBC_NEVER UINT64_MAX

/** @brief The Econet ADLC's IRQ output (an NMI while INTON). */
void rl_bbc_set_adlc_irq(rl_bbc_machine *m, bool level);
/** @brief The 1 MHz bus NMI line. */
void rl_bbc_set_bus_nmi(rl_bbc_machine *m, bool level);
/** @brief Presses or releases a key (slow bus) at cycle. */
void rl_bbc_key(rl_bbc_machine *m, uint64_t cycle, unsigned col, unsigned row, bool down);
/** @brief Sets the function that takes each finished frame (display.h); NULL stops them. */
void rl_bbc_set_frame_hook(rl_bbc_machine *m, bbc_display_frame_fn fn, void *ctx);
/** @brief Inserts a disc image in drive 0 or 1 (NULL ejects); see runtime/chips/floppy. */
void rl_bbc_insert_disc(rl_bbc_machine *m, unsigned unit, rl_floppy_image *image, uint64_t cycle);

#endif
