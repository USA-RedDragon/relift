/**
 * @file ticalc68_asic.h
 * @brief The 68000 TI calculator machine: the 24-bit bus tying the memory,
 * the I/O blocks and the devices to one clock.
 *
 * Time is in OSC1 (CPU) clocks counted from reset (10 MHz on hardware 1,
 * 12 MHz from hardware 2: ticalc_model.h); every device is caught up to the
 * access time before the access, as in the Z80 ASIC. Accesses are bytes and
 * words; a long access is two words.
 *
 * Facts: J89hw.txt (see ticalc_model.h) ADDRESS SPACE and MEMORY MAPPED I/O,
 * WikiTI 68k:Ports. The I/O block is 0x600000 to 0x60001F; the second block
 * 0x700000 to 0x70001F exists from hardware 2 (on hardware 1 it reads 0 and
 * ignores writes: the page says only that it is hardware 2+; how the OS
 * detects the hardware version is not documented, so the machine simply
 * reports the version it was built with). The block 0x710000 to 0x7100FF of
 * hardware 3 (USB and more, "to be written" in the page) reads 0 and ignores
 * writes: not built. Unlisted addresses of both blocks read 0.
 *
 * Port 600000: bits 7-4 are the pin 100 and 99 output enables and data
 * (stored), bit 2 reads 1 when the battery voltage is above the trigger
 * level chosen by 600018 bits 9-7 (4.6, 4.5, 4.3, 4.0, 3.7, 3.4, 3.2, 2.9 V);
 * on hardware 2+ it reads 0 unless 70001D bits 3 and 0 are both set. The
 * level 7 trigger (2.9 V) with a battery below it resets the calculator
 * (fault TICALC68_FAULT_BATTERY). The battery defaults to 6000 mV.
 * Port 600003 (reset 0xFF) is stored: 7 - bits 6-4 and 7 - bits 2-0 wait
 * states for non-RAM and RAM accesses (the TI-89 needs none); the machine
 * reports them, the caller applies them. 60001C and 60001D are the LCD's;
 * 700011 (reset 0x40, link speed) is stored.
 */
#ifndef RELIFT_TICALC68_ASIC_H
#define RELIFT_TICALC68_ASIC_H

#include "ticalc68_irq.h"
#include "ticalc68_keypad.h"
#include "ticalc68_lcd.h"
#include "ticalc68_link.h"
#include "ticalc68_mem.h"
#include "ticalc68_rtc.h"

/** @brief A battery reset (the fault code that follows ticalc68_fault). */
enum { TICALC68_FAULT_BATTERY = 16 };

/** @brief The machine. */
typedef struct ticalc68_asic {
    ticalc68_model model;
    unsigned hw;
    uint64_t time;
    uint8_t p600000;
    uint8_t wait;
    uint8_t p700011;
    uint16_t mask;
    uint32_t battery_mv;
    uint8_t fault;
    ticalc68_mem mem;
    ticalc68_irq irq;
    ticalc68_lcd lcd;
    ticalc68_keypad keypad;
    ticalc68_link link;
    ticalc68_rtc rtc;
} ticalc68_asic;

/** @brief Power on at time 0; flash (the model's size, filled with the image) and ram (256 KiB) are the caller's. */
void ticalc68_asic_init(ticalc68_asic *a, ticalc68_model model, unsigned hw, uint8_t *flash, uint8_t *ram);
/** @brief Runs every device up to CPU clock time. */
void ticalc68_asic_advance(ticalc68_asic *a, uint64_t time);
/** @brief Byte read at time. */
uint8_t ticalc68_asic_read8(ticalc68_asic *a, uint64_t time, uint32_t addr);
/** @brief Word read at time (addr even). */
uint16_t ticalc68_asic_read16(ticalc68_asic *a, uint64_t time, uint32_t addr);
/** @brief Byte write at time. */
void ticalc68_asic_write8(ticalc68_asic *a, uint64_t time, uint32_t addr, uint8_t value);
/** @brief Word write at time (addr even). */
void ticalc68_asic_write16(ticalc68_asic *a, uint64_t time, uint32_t addr, uint16_t value);
/** @brief Instruction word fetch at time; the fault is set when the execution protections trip. */
uint16_t ticalc68_asic_fetch16(ticalc68_asic *a, uint64_t time, uint32_t addr, bool supervisor);
/** @brief Catches up to time and returns the highest pending interrupt level, 0 when none. */
unsigned ticalc68_asic_irq_level(ticalc68_asic *a, uint64_t time);
/** @brief The CPU takes level (clears the edge sources). */
void ticalc68_asic_iack(ticalc68_asic *a, unsigned level);
/** @brief Whether port 600005 stopped the CPU clock and nothing woke it yet. */
bool ticalc68_asic_halted(const ticalc68_asic *a);
/** @brief The crash or reset the CPU must take (a ticalc68_fault value or TICALC68_FAULT_BATTERY), 0 when none. */
unsigned ticalc68_asic_fault(const ticalc68_asic *a);
/** @brief Wait states port 600003 asks for: RAM accesses when ram is true, others otherwise. */
unsigned ticalc68_asic_wait_states(const ticalc68_asic *a, bool ram);
/** @brief The ON key goes down or up at time. */
void ticalc68_asic_set_on(ticalc68_asic *a, uint64_t time, bool pressed);
/** @brief A matrix key (code = column << 3 | row) goes down or up at time. */
void ticalc68_asic_set_key(ticalc68_asic *a, uint64_t time, uint8_t code, bool pressed);
/** @brief The other calculator holds link wires low (bit 0 D0, bit 1 D1) from time. */
void ticalc68_asic_link_remote(ticalc68_asic *a, uint64_t time, uint8_t low);
/** @brief A byte reaches the link receiver at time. */
bool ticalc68_asic_link_deliver(ticalc68_asic *a, uint64_t time, uint8_t value);
/** @brief The link sender finished the byte of the transmit buffer at time. */
bool ticalc68_asic_link_take_tx(ticalc68_asic *a, uint64_t time, uint8_t *value);
/** @brief A link error (timeout or protocol violation) at time. */
void ticalc68_asic_link_error(ticalc68_asic *a, uint64_t time);
/** @brief Sets the battery voltage in millivolts. */
void ticalc68_asic_set_battery(ticalc68_asic *a, uint32_t millivolts);
/** @brief Renders the screen (see ticalc68_lcd_frame) at time. */
void ticalc68_asic_frame(ticalc68_asic *a, uint64_t time, uint8_t *out);
/** @brief The contrast, 0 to 31. */
unsigned ticalc68_asic_contrast(const ticalc68_asic *a);

#endif
