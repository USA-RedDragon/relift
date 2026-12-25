/**
 * @file machine.h
 * @brief The Commodore 64 without the CPU: 64 KB of RAM, colour RAM, the
 * 6510's on-chip I/O port, the PLA banking, the cartridge port, and the chips
 * (VIC-II, SID, two CIAs) behind the bus functions the CPU runtime calls.
 *
 * Time is the phi2 cycle (VIC-II time, counted from 1; the CIAs and the SID
 * use the same count). The CPU makes bus access n of its run at the cycle
 * rl_c64_cpu_after returns for it, so every VIC-II BA stall is skipped;
 * rl_c64_read and rl_c64_write take that cycle.
 *
 * The banking is rl_c64_pla, written from the published analysis (Thomas
 * Giesel, "The C64 PLA Dissected"), and the I/O layout is from the public
 * Commodore 64 Programmer's Reference Guide. Memory map (CPU view), for the
 * default LORAM/HIRAM/CHAREN of 1 and no cartridge:
 *   $0000/$0001  the 6510 port (DDR, data), also written to RAM beneath;
 *   $0002-$9FFF  RAM; $A000-$BFFF BASIC; $C000-$CFFF RAM;
 *   $D000-$DFFF  I/O (VIC-II $D000-$D3FF with a 64 byte mirror, SID
 *                $D400-$D7FF with a 32 byte mirror, colour RAM $D800-$DBFF,
 *                CIA1 $DC00-$DCFF and CIA2 $DD00-$DDFF with 16 byte
 *                mirrors, I/O1 $DE00 and I/O2 $DF00 on the cartridge port);
 *   $E000-$FFFF  KERNAL.
 * Writes to a ROM range land in the RAM beneath it. ROMs are the caller's
 * buffers (KERNAL 8 KB, BASIC 8 KB, character generator 4 KB) and may be
 * NULL. relift lifts the user's KERNAL and BASIC through the normal path and
 * has no KERNAL high level emulation: a NULL KERNAL means none is installed,
 * so the range reads the last value on the CPU data bus (the same open bus
 * as the unmapped ranges) and the CPU layer stops at the first fetch there
 * (no lifted code); a NULL BASIC or character generator reads $FF. No ROM is
 * shipped.
 *
 * Colour RAM is 1 KB by 4 bits. Only its four data lines drive the bus, so
 * the upper nibble of a read is whatever the bus holds: the byte the VIC-II
 * fetched last (rl_vic2_bus, the phi1 fetch of the same cycle), which the
 * machine runs the chip up to before it answers. The CPU drives the bus in
 * phi2 only on a write, and a read cycle has no CPU drive, so the VIC-II's
 * byte is the one left; a previous write's byte is overwritten by that
 * fetch. A read from the I/O1/I/O2 range with no cartridge and from an
 * unmapped Ultimax range returns the last value on the CPU data bus.
 *
 * The 6510 port bits 6 and 7 are not connected: a bit written while an output
 * keeps its value for the fade time of the CPU variant (rl_c64_config.cpu,
 * RL_C64_PORT_FADE_6510 and RL_C64_PORT_FADE_8500) after it becomes an
 * input, then reads 0.
 *
 * Interrupt lines: IRQ is the wired-or of the VIC-II, CIA1 and the cartridge
 * port's IRQ pin (rl_c64_cart_irq_w); NMI is CIA2, RESTORE and the cartridge
 * port's NMI pin (rl_c64_cart_nmi_w).
 */
#ifndef RELIFT_C64_MACHINE_H
#define RELIFT_C64_MACHINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cia.h"
#include "sid.h"
#include "vic2.h"

/**
 * @brief Phi2 cycles after which an unconnected port bit (6 or 7) of the
 * 6510 that became an input has decayed to 0: 350000, the value VICE's
 * emulation uses and the figure of about 350 ms the 6510 write-ups give.
 * VICE models 350000 to 420000 cycles and the real value varies by chip
 * and temperature, so this is the typical value of a range. Facts only from:
 * the VICE test programs' CPU/cpuport readme (https://sourceforge.net/p/vice-emu/code/HEAD/tree/testprogs/CPU/cpuport/),
 * which calls the unused bits a capacitor that fades "some hundred
 * microseconds" and gives the delaytime.s measurement of the next constant;
 * Nicolas Welte's 2000-07-27 cbm-hackers post "6510 and 8500 differences"
 * (http://www.softwolves.com/arkiv/cbm-hackers/3/3050.html), which finds the
 * 6510 keeps the value for a shorter time than the 8500.
 */
#define RL_C64_PORT_FADE_6510 350000u

/**
 * @brief The same for the 8500 of the C64C: 200000 cycles, the only
 * measurement with a number, the "$30000...$24000 == ~200000us (gpz, new
 * C64)" line of the VICE cpuport readme (a late C64, which has the 8500;
 * the readme does not name the unit of its counter). Welte's 2000 post
 * (cited at RL_C64_PORT_FADE_6510) says the 8500 holds the value longer
 * than the 6510, "several seconds" against "micro to milliseconds", from
 * peeks and pokes and as a guess; the figures disagree, so the one
 * measured number is used and docs/coverage/c64/notes.tsv records the
 * disagreement.
 */
#define RL_C64_PORT_FADE_8500 200000u

/** @brief The CPU of the machine: the 6510 of the C64 or the 8500 of the C64C. */
typedef enum rl_c64_cpu_model {
    RL_C64_CPU_6510,
    RL_C64_CPU_8500
} rl_c64_cpu_model;

/** @brief PLA input bits (the 16 inputs of the 906114-01): each is a pin level. */
enum {
    RL_C64_PLA_CAS = 1u << 0,
    RL_C64_PLA_LORAM = 1u << 1,
    RL_C64_PLA_HIRAM = 1u << 2,
    RL_C64_PLA_CHAREN = 1u << 3,
    RL_C64_PLA_VA14 = 1u << 4,
    RL_C64_PLA_A15 = 1u << 5,
    RL_C64_PLA_A14 = 1u << 6,
    RL_C64_PLA_A13 = 1u << 7,
    RL_C64_PLA_A12 = 1u << 8,
    RL_C64_PLA_BA = 1u << 9,
    RL_C64_PLA_AEC = 1u << 10,
    RL_C64_PLA_RW = 1u << 11,
    RL_C64_PLA_EXROM = 1u << 12,
    RL_C64_PLA_GAME = 1u << 13,
    RL_C64_PLA_VA13 = 1u << 14,
    RL_C64_PLA_VA12 = 1u << 15
};

/** @brief PLA output bits: each is a pin level, so 0 means the output is asserted. */
enum {
    RL_C64_PLA_CASRAM = 1u << 0,
    RL_C64_PLA_BASIC = 1u << 1,
    RL_C64_PLA_KERNAL = 1u << 2,
    RL_C64_PLA_CHAROM = 1u << 3,
    RL_C64_PLA_GRW = 1u << 4,
    RL_C64_PLA_IO = 1u << 5,
    RL_C64_PLA_ROML = 1u << 6,
    RL_C64_PLA_ROMH = 1u << 7
};

/**
 * @brief The 906114-01 PLA: from the 16 input pin levels (RL_C64_PLA_*, where
 * the pins named with a leading # in the paper are the levels of the
 * active-low pins: #CAS, #LORAM, #HIRAM, #CHAREN, #VA14, #AEC, #EXROM and
 * #GAME) to the 8 output pin levels (RL_C64_PLA_CASRAM and so on, low =
 * asserted). Written from the product terms p0 to p31 and the sum terms of
 * Thomas Giesel, "The C64 PLA Dissected", section 2.7 (Original PLA
 * Equations), with the unused terms p8 and p29 omitted as there; no chip dump
 * and no emulator source was used.
 */
uint8_t rl_c64_pla(uint16_t inputs);

/** @brief The computer's video chip and clock. */
typedef enum rl_c64_model {
    RL_C64_PAL,
    RL_C64_NTSC,
    RL_C64_NTSC_OLD
} rl_c64_model;

struct rl_c64_machine;

/** @brief What a CPU address shows, for bank-aware dispatch (rl_c64_source). */
typedef enum rl_c64_source {
    RL_C64_SRC_RAM,
    RL_C64_SRC_IO,
    RL_C64_SRC_BASIC,
    RL_C64_SRC_KERNAL,
    RL_C64_SRC_CHAR,
    RL_C64_SRC_ROML,
    RL_C64_SRC_ROMH,
    RL_C64_SRC_OPEN
} rl_c64_source;

/** @brief What to build. */
typedef struct rl_c64_config {
    rl_c64_model model;
    /** @brief The CIA variant of both chips (RL_CIA_6526 when zeroed). */
    rl_cia_model cia;
    /** @brief SID output rate in Hz (44100 when 0). */
    int sid_rate;
    const uint8_t *kernal;
    const uint8_t *basic;
    const uint8_t *chargen;
    /** @brief The CPU variant: sets the port fade time (RL_C64_CPU_6510 when zeroed). */
    rl_c64_cpu_model cpu;
} rl_c64_config;

/** @brief A cartridge chip packet as a CRT file lists them. */
typedef struct rl_c64_crt_chip {
    uint16_t bank;
    uint16_t load;
    uint32_t size;
    const uint8_t *data;
} rl_c64_crt_chip;

/** @brief The result of inserting a cartridge. */
typedef enum rl_c64_cart_result {
    RL_C64_CART_OK,
    RL_C64_CART_UNSUPPORTED,
    RL_C64_CART_BAD
} rl_c64_cart_result;

/** @brief Back pointer the CIA callbacks carry. */
typedef struct rl_c64_tag {
    struct rl_c64_machine *m;
    unsigned which;
} rl_c64_tag;

/** @brief The machine. */
typedef struct rl_c64_machine {
    rl_c64_config cfg;
    unsigned clock_hz;
    uint8_t ram[0x10000];
    uint8_t color[0x400];
    rl_vic2 vic;
    rl_sid sid;
    rl_cia cia1;
    rl_cia cia2;
    rl_c64_tag tag1;
    rl_c64_tag tag2;
    uint8_t fb[RL_VIC2_FB_WIDTH * RL_VIC2_FB_HEIGHT_PAL];
    uint64_t frames;
    /** @brief The 6510 port: DDR, data register, the external input levels (bit 4 is the cassette sense) and the fade of bits 6 and 7. */
    uint8_t ddr, port, port_ext;
    uint8_t fade_val;
    uint64_t fade_start[2];
    /** @brief Phi2 cycles an unconnected port bit keeps its value as an input (from the CPU variant). */
    uint32_t fade_cycles;
    /** @brief The last value on the CPU data bus. */
    uint8_t bus;
    /** @brief Cartridge: pin levels (true = high, inactive), the type and the ROML and ROMH images. */
    bool exrom, game, cart_present;
    uint16_t cart_type;
    uint8_t roml[0x2000];
    uint8_t romh[0x2000];
    char cart_error[48];
    /** @brief PLA outputs per CPU access kind (0 read, 1 write) and 4 KB page, and per VIC address bits 13 and 12. */
    uint8_t cpu_pla[2][16];
    uint8_t vic_pla[4];
    uint8_t vic_n_va14;
    uint8_t vic_bank;
    /** @brief Interrupt lines: VIC-II, CIA1, a cartridge pulling IRQ, CIA2 and RESTORE into NMI, and the NMI edge. */
    bool vic_irq, cia1_irq, exp_irq, cia2_irq, exp_nmi, restore, nmi_line, nmi;
    uint64_t nmi_cycle;
    uint64_t irq_cycle;
    bool irq_prev;
    /** @brief Keyboard: bit r of key_col[c] is the key at column c, row r. RESTORE is the restore field. */
    uint8_t key_col[8];
    /** @brief Joysticks, pressed bits: 0 up, 1 down, 2 left, 3 right, 4 fire. Index 0 is control port 1 ($DC01), 1 is port 2 ($DC00). */
    uint8_t joy[2];
    /** @brief Paddle fire buttons (bit 0 port 1 X, 1 port 1 Y, 2 port 2 X, 3 port 2 Y) and paddle values (port 1 X, Y, port 2 X, Y); $FF is an open line. */
    uint8_t paddle_buttons;
    uint8_t paddle[4];
    uint8_t pot_sel;
    /** @brief FLAG pin levels of CIA1 (cassette read, serial SRQ) and the last level sent. */
    bool cass_read, srq_dev, flag1_level;
    /** @brief The IEC bus: the device side levels (true = released) and the ATN level CIA2 FLAG last saw. */
    bool dev_atn, dev_clk, dev_data, atn_seen, iec_dirty;
    bool lp_level;
    uint64_t tod_next, tod_period;
} rl_c64_machine;

/** @brief Powers on with cfg: false when the model is unknown. */
bool rl_c64_power_on(rl_c64_machine *m, const rl_c64_config *cfg);
/** @brief A CPU read of addr at cycle (side effects included). */
uint8_t rl_c64_read(rl_c64_machine *m, uint16_t addr, uint64_t cycle);
/** @brief A CPU write of v to addr at cycle. */
void rl_c64_write(rl_c64_machine *m, uint16_t addr, uint8_t v, uint64_t cycle);
/** @brief The byte the CPU would read at addr, with no side effect. */
uint8_t rl_c64_peek(const rl_c64_machine *m, uint16_t addr);
/** @brief What the CPU sees at addr now, for a read or a write. */
rl_c64_source rl_c64_source_of(const rl_c64_machine *m, uint16_t addr, bool write);
/** @brief The byte the VIC-II reads at the 14-bit addr of its bank (no side effect). */
uint8_t rl_c64_vic_read(const rl_c64_machine *m, uint16_t addr);
/** @brief Whether the VIC-II's read at the 14-bit addr is the character ROM. */
bool rl_c64_vic_is_charrom(const rl_c64_machine *m, uint16_t addr);
/** @brief The cycle by which a CPU starting at cycle has run n of its cycles, skipping VIC-II BA stalls. */
uint64_t rl_c64_cpu_after(rl_c64_machine *m, uint64_t cycle, uint32_t n);
/** @brief Runs every chip up to cycle. */
void rl_c64_run_to(rl_c64_machine *m, uint64_t cycle);
/** @brief The IRQ line at cycle (VIC-II, CIA1 or the cartridge asserting), after catching up to it. */
bool rl_c64_irq(rl_c64_machine *m, uint64_t cycle);
/** @brief Whether an NMI edge (CIA2 or RESTORE) fell at or before cycle and was not yet taken; taking clears it. */
bool rl_c64_take_nmi(rl_c64_machine *m, uint64_t cycle);
/**
 * @brief The first cycle after cycle at which an interrupt line or a chip
 * output may change with the present registers: the minimum of the VIC-II's
 * and the CIAs' next events and the next time of day pulse, the bound for a
 * run of lifted code.
 */
uint64_t rl_c64_next_event(rl_c64_machine *m, uint64_t cycle);
/** @brief Drives the held inputs (keyboard, joysticks, paddles, RESTORE, FLAG pins) onto the chips at cycle. */
void rl_c64_update_inputs(rl_c64_machine *m, uint64_t cycle);
/** @brief Presses or releases the key at keyboard matrix column col, row row (0-7). */
void rl_c64_key(rl_c64_machine *m, unsigned col, unsigned row, bool pressed);
/** @brief Sets the device side of the IEC bus (true = line released) at cycle; the bus is the wired AND with the C64's drive. */
void rl_c64_iec_set_device(rl_c64_machine *m, bool atn, bool clk, bool data, uint64_t cycle);
/** @brief The IEC bus levels (true = high) as the C64 and the device drive them together. */
void rl_c64_iec_lines(const rl_c64_machine *m, bool *atn, bool *clk, bool *data);
/**
 * @brief Inserts a cartridge: its hardware type, the EXROM and GAME pin
 * levels (true = high, inactive) and its chip packets. Only type 0 (generic
 * 8 KB, 16 KB and Ultimax) is implemented; any other type returns
 * RL_C64_CART_UNSUPPORTED and sets m->cart_error to "unsupported cartridge
 * type N". A packet that does not fit returns RL_C64_CART_BAD.
 */
rl_c64_cart_result rl_c64_insert_cart(rl_c64_machine *m, uint16_t type, bool exrom, bool game, const rl_c64_crt_chip *chips, size_t count);
/** @brief Removes the cartridge. */
void rl_c64_eject_cart(rl_c64_machine *m);
/** @brief The cartridge port's IRQ pin: asserted (true) or released at cycle; part of the IRQ line. */
void rl_c64_cart_irq_w(rl_c64_machine *m, bool asserted, uint64_t cycle);
/** @brief The cartridge port's NMI pin: asserted (true) or released at cycle; its falling edge is an NMI like CIA2's. */
void rl_c64_cart_nmi_w(rl_c64_machine *m, bool asserted, uint64_t cycle);
/** @brief The 6510's reset: DDR and port to 0 (the pull-ups give the default banking) and the unconnected bits' charge gone. */
void rl_c64_port_reset(rl_c64_machine *m);
/** @brief The VIC-II framebuffer (bytes of colour 0-15, RL_VIC2_FB_WIDTH wide) with its height in *height. */
const uint8_t *rl_c64_framebuffer(const rl_c64_machine *m, unsigned *width, unsigned *height);
/** @brief The 16 colours of the machine's VIC-II as 0xRRGGBB. */
const uint32_t *rl_c64_palette(const rl_c64_machine *m);
/** @brief Mono SID samples completed by cycle, into out (up to max). */
size_t rl_c64_audio(rl_c64_machine *m, uint64_t cycle, float *out, size_t max);

#endif
