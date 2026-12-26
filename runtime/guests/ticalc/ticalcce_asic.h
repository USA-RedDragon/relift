/**
 * @file ticalcce_asic.h
 * @brief The TI-84 Plus CE system ports, the port I/O space, the memory
 * protection and the wiring of every CE device.
 *
 * Facts: WikiTI 84PCE:Ports:Control (the 0000-0FFF block, mirrored every
 * 0x100 bytes: unlisted ports read 0 and ignore writes) and :0000 (bits
 * 0-1 the OS timer rate: 32768 / 74, 154, 218 or 314 Hz, the rate of
 * interrupt source 4; bit 4 crashes; bit 6 turns the calculator off until
 * the ON key; bits 2-3 and 5 do not latch; bit 7 latches), :0001 (CPU speed
 * bits 0-1: 6, 12, 24, 48 MHz; bit 4 latches; default 3), :0002 (read
 * only, battery), :0003 (hardware ID, ticalc_model.h), :0005 (access
 * controls: bit 0 the F000 range, bit 1 the E000 range, bit 2 the D000 SPI
 * range, bit 3 latches, bit 4 the B000 backlight range, bit 5 writes to the
 * A000 keypad range (reads always work), bit 6 the backlight PWM; default
 * 0x76), :0006 (bit 0 latches and gates USB, bit 1 gates the LCD
 * controller, bit 2 unlocks the protected ports and the flash unlock
 * sequence and is cleared by every boot code interrupt; bit 4 reads the
 * flash lock status; default 3), :0007 to :000C (GPIO A and B direction,
 * input, output; defaults B7 7F 37 FD F8 00), :000D (power: bit 0 USB, bit
 * 1 LCD controller, bit 2 RAM D20000-D3FFFF, bit 3 VRAM; bits 4-7 read 1
 * when the matching bit is powered; default FF), :000E (latches, default
 * 0A), :000F (default 42), :001C (reads 0x80), :001D-:001F (the highest
 * privileged address, default 0xA7), :0020-:0025 (the protected memory
 * range, lower then upper limit), :0028 (flash protection: bit 0 latches;
 * bit 1 reads 0; bit 2 writable; bit 3 clear-only, set by the unlock
 * sequence while port 6 bit 2 is set and cleared by unprivileged code or
 * port 6 bit 2 dropping; flash is unlocked while bits 2 and 3 are both
 * set), :0029 to :0039 (latches), :003A-:003C (the stack protector
 * address) and :003D-:003E (the protection status and its clear port).
 *
 * Protection (:001D and :0020): code at an address up to the privileged
 * limit, or inside the protected range, is privileged. Unprivileged code
 * reads 0 from every port and from the protected range, and its port and
 * protected writes are dropped and raise a non-maskable interrupt (the status
 * bit 1 of port 3D). A write to the stack protector address always takes
 * effect and raises a non-maskable interrupt (status bit 0). Relift
 * decisions: the memory-mapped I/O blocks are not privilege checked; ports
 * 5000-5FFF and the other blocks answer through the same devices as their
 * memory-mapped addresses, folded with the mirror periods; a range gated
 * off by port 5 or 6 reads 0 and drops writes; the SHA-256 range needs
 * port 6 bit 2 and privilege and computes only while flash is unlocked; the
 * ARM coprocessor range (E000), the USB controller and the unknown blocks
 * read 0 and ignore writes; unpowered LCD (port 0D bit 1 clear) resets the
 * controller and reads 0; the OS timer pulses source 4 once per period; RAM
 * keeps its contents when unpowered.
 *
 * Time is in CPU clocks; ticalcce_asic_advance runs every device over that
 * span at the CPU speed port 1 gives, then recomputes the interrupt lines.
 */
#ifndef RELIFT_TICALCCE_ASIC_H
#define RELIFT_TICALCCE_ASIC_H

#include "ticalcce_backlight.h"
#include "ticalcce_irq.h"
#include "ticalcce_keypad.h"
#include "ticalcce_lcd.h"
#include "ticalcce_mem.h"
#include "ticalcce_rtc.h"
#include "ticalcce_sha.h"
#include "ticalcce_spi.h"
#include "ticalcce_timer.h"
#include "ticalcce_wdt.h"

/** @brief What the asic asks the CPU model for. */
enum { TICALCCE_EVENT_NMI = 1, TICALCCE_EVENT_RESET = 2, TICALCCE_EVENT_POWER_OFF = 4 };

/** @brief The machine. */
typedef struct ticalcce_asic {
    ticalc_model model;
    ticalcce_mem mem;
    ticalcce_flash flash;
    ticalcce_irq irq;
    ticalcce_timer timer;
    ticalcce_wdt wdt;
    ticalcce_rtc rtc;
    ticalcce_lcd lcd;
    ticalcce_keypad keypad;
    ticalcce_spi spi;
    ticalcce_backlight backlight;
    ticalcce_sha sha;
    uint8_t ctl[0x40];
    uint32_t privileged_limit;
    uint32_t prot_lo, prot_hi;
    uint32_t stack_addr;
    uint8_t battery;
    uint8_t events;
    uint64_t os_acc;
    uint64_t os_ticks;
} ticalcce_asic;

/** @brief Power on; serial_flash selects the revision M and later flash chip (ID bit 4). */
void ticalcce_asic_init(ticalcce_asic *a, ticalc_model model, bool serial_flash, uint8_t *flash, uint8_t *ram);
/** @brief The CPU clock in Hz (port 1 bits 0-1). */
uint32_t ticalcce_asic_cpu_hz(const ticalcce_asic *a);
/** @brief Whether the flash is unlocked (port 28 bits 2 and 3). */
bool ticalcce_asic_flash_unlocked(const ticalcce_asic *a);
/** @brief Whether code at pc is privileged. */
bool ticalcce_asic_privileged(const ticalcce_asic *a, uint32_t pc);
/** @brief Runs every device over CPU clocks and updates the interrupt lines. */
void ticalcce_asic_advance(ticalcce_asic *a, uint64_t cycles);
/** @brief Memory read; pc is the address of the executing instruction; wait receives wait states. */
uint8_t ticalcce_asic_read(ticalcce_asic *a, uint32_t addr, uint32_t pc, unsigned *wait);
/** @brief Memory write. */
void ticalcce_asic_write(ticalcce_asic *a, uint32_t addr, uint8_t value, uint32_t pc, unsigned *wait);
/** @brief IN: read of a 16-bit port from the instruction at pc. */
uint8_t ticalcce_asic_in(ticalcce_asic *a, uint16_t port, uint32_t pc);
/** @brief OUT: write of a 16-bit port from the instruction at pc. */
void ticalcce_asic_out(ticalcce_asic *a, uint16_t port, uint8_t value, uint32_t pc);
/** @brief An instruction was fetched at pc: unprivileged code locks the flash again. */
void ticalcce_asic_note_exec(ticalcce_asic *a, uint32_t pc);
/** @brief The flash unlock instruction sequence ran from privileged flash: unlocks if port 6 bit 2 is set. */
void ticalcce_asic_flash_unlock_seen(ticalcce_asic *a);
/** @brief The boot code interrupt handler ran: port 6 bit 2 is cleared. */
void ticalcce_asic_interrupt_taken(ticalcce_asic *a);
/** @brief The ON key goes down or up (interrupt source 0). */
void ticalcce_asic_set_on(ticalcce_asic *a, bool pressed);
/** @brief A matrix key goes down or up (ticalcce_key codes). */
void ticalcce_asic_set_key(ticalcce_asic *a, uint8_t code, bool pressed);
/** @brief Whether the maskable interrupt line is high. */
bool ticalcce_asic_irq_line(const ticalcce_asic *a);
/** @brief Returns and clears the TICALCCE_EVENT_* bits. */
unsigned ticalcce_asic_take_events(ticalcce_asic *a);
/** @brief The current 320 x 240 RGB565 frame (76800 values); black while the LCD is off or powered down. */
void ticalcce_asic_frame(const ticalcce_asic *a, uint16_t *out);

#endif
