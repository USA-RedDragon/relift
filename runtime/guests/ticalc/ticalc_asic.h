/**
 * @file ticalc_asic.h
 * @brief The ASIC of the Z80 TI calculators: the I/O port space tying the
 * devices to one clock, plus the speed, status and delay ports.
 *
 * Time is in CPU T-states counted from reset; every device is caught up to
 * the access time before the access. The CPU runs at 6 MHz or at 15 MHz
 * (port 20 value 1 to 3, nominal clocks); the crystal ticks 32768 times a
 * second, so a T-state is 32768 / 6e6 or 32768 / 15e6 crystal ticks,
 * carried exactly in an integer remainder.
 *
 * Facts: WikiTI 83Plus:Ports:02 (status bits per model), :15 (ASIC
 * version: 0x44 on the 83 Plus SE, 0x45 on the 84 Plus family), :20 (speed:
 * 0 is 6 MHz, 1 to 3 are the 15 MHz modes), :29 to :2C (LCD delay per speed
 * mode: the cycles added to an access to ports 10 to 13 are the value
 * divided by 4, rounded; bit 0 and bit 1 enable the flash and RAM wait
 * states of port 2E), :2E (bits 0-2 flash opcode read, data read and write
 * wait, bits 4-6 the same for RAM), :2F (the LCD busy time of port 02 bit 1
 * per fast speed mode, 48 + 64 n T-states; the crystal timer prescaler
 * n + 1). The reset values of ports 29 to 2C are relift's (WikiTI gives
 * only the 0x0C minimum): 0x0C on the 83 Plus SE, 0x0F on the 84 models.
 *
 * On the TI-83 Plus the port space is smaller: ports 08 to 0F mirror 00 to
 * 07, 12 and 13 mirror the LCD, 15 mirrors 05, and 17 to FF mirror ports
 * 0 to 7 by their low 3 bits; writes to the mirrors other than the LCD
 * ones are ignored (z80e asic.c). On the other models 60 to 7F mirror 40
 * to 5F. Unlisted ports read 0 and ignore writes.
 */
#ifndef RELIFT_TICALC_ASIC_H
#define RELIFT_TICALC_ASIC_H

#include "ticalc_ctimer.h"
#include "ticalc_irq.h"
#include "ticalc_keypad.h"
#include "ticalc_lcd.h"
#include "ticalc_link.h"
#include "ticalc_mem.h"
#include "ticalc_rtc.h"

/** @brief The kinds of memory access port 2E adds a wait state to. */
enum ticalc_wait_kind {
    TICALC_WAIT_FLASH_OPCODE = 0,
    TICALC_WAIT_FLASH_DATA = 1,
    TICALC_WAIT_FLASH_WRITE = 2,
    TICALC_WAIT_RAM_OPCODE = 4,
    TICALC_WAIT_RAM_DATA = 5,
    TICALC_WAIT_RAM_WRITE = 6
};

/** @brief The machine. */
typedef struct ticalc_asic {
    ticalc_model model;
    uint64_t time;
    uint64_t xtal_acc;
    uint8_t speed;
    uint8_t battery_level;
    uint8_t battery_code;
    uint8_t lcd_delay[4];
    uint8_t mem_delay;
    uint8_t lcd_wait;
    uint64_t lcd_busy_until;
    ticalc_mem mem;
    ticalc_irq irq;
    ticalc_ctimer ctimer;
    ticalc_lcd lcd;
    ticalc_keypad keypad;
    ticalc_link link;
    ticalc_rtc rtc;
} ticalc_asic;

/** @brief Power on at time 0; flash and ram are the caller's buffers (flash filled with the image). */
void ticalc_asic_init(ticalc_asic *a, ticalc_model model, uint8_t *flash, uint8_t *ram);
/** @brief Runs every device up to T-state time. */
void ticalc_asic_advance(ticalc_asic *a, uint64_t time);
/** @brief IN: catches up to time, then reads the port. */
uint8_t ticalc_asic_in(ticalc_asic *a, uint64_t time, uint8_t port);
/** @brief OUT: catches up to time, then writes the port; pc is the address of the OUT instruction. */
void ticalc_asic_out(ticalc_asic *a, uint64_t time, uint8_t port, uint8_t value, uint16_t pc);
/** @brief Catches up to time, then reports whether the interrupt line is high. */
bool ticalc_asic_irq(ticalc_asic *a, uint64_t time);
/** @brief T-states an IN or OUT of the port adds (the LCD delay of ports 10 to 13). */
uint32_t ticalc_asic_io_cost(const ticalc_asic *a, uint8_t port);
/** @brief The wait state port 2E adds to one kind of memory access (0 or 1). */
uint32_t ticalc_asic_mem_wait(const ticalc_asic *a, enum ticalc_wait_kind kind);
/** @brief The ON key goes down or up at time. */
void ticalc_asic_set_on(ticalc_asic *a, uint64_t time, bool pressed);
/** @brief A key of the matrix goes down or up at time. */
void ticalc_asic_set_key(ticalc_asic *a, uint64_t time, uint8_t code, bool pressed);
/** @brief The other calculator's link lines change at time (bit set = held low). */
void ticalc_asic_link_remote(ticalc_asic *a, uint64_t time, uint8_t low);
/** @brief A byte reaches the link assist at time (the receive assist on the TI-83 Plus). */
bool ticalc_asic_link_deliver(ticalc_asic *a, uint64_t time, uint8_t value);
/** @brief The link assist finished sending its byte at time. */
bool ticalc_asic_link_take_tx(ticalc_asic *a, uint64_t time, uint8_t *value);
/** @brief Sets the battery: 0 removed, 1 low, 2 or 3 good. */
void ticalc_asic_set_battery(ticalc_asic *a, uint8_t level);

#endif
