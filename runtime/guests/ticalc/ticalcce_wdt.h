/**
 * @file ticalcce_wdt.h
 * @brief The watchdog timer of the TI-84 Plus CE (ports 6000-601F,
 * memory-mapped at 0xF10000).
 *
 * Facts: WikiTI 84PCE:Ports:6000. 00 counter (read), 04 load (the counter
 * takes it after reaching 0 or on a reload), 08 reload (write 0xB9), 0C
 * control (bit 0 enable, bit 1 system reset, bit 2 reset interrupt (a
 * non-maskable interrupt), bit 3 external signal, bit 4 clock: 1 the 32768
 * Hz crystal, 0 the CPU), 10 status (bit 0 set after the counter reaches 0
 * and the timer enters pulse mode), 14-17 status clear (write any value),
 * 18 pulse width (8 bits; a write reloads the pulse counter; reads the
 * pulse counter), 19-1B (a write reloads the pulse counter), 1C revision
 * 0x00010602.
 *
 * Operation (the page's Detailed Operation): counter mode counts down; one
 * CPU cycle after the counter reaches 0 it is reloaded, the status bit is
 * set and the timer switches to pulse mode. In pulse mode, while enabled,
 * the configured signals are asserted and the pulse counter counts down
 * each CPU cycle; one cycle after it reaches 0 it is reloaded with the
 * pulse width and the timer returns to counter mode. The counter does not
 * count in pulse mode. With the CPU clock the period is load + 1 + pulse
 * width + 1 cycles; with the crystal the counter phase is load + 1 ticks.
 * A pulse counter of 0 leaves pulse mode and a counter of 0 enters it even
 * while disabled (the page's initialization order relies on both), applied
 * when a register is written.
 *
 * Where the page is silent (relift decisions): every register is 0 at
 * power on; the reset and non-maskable interrupt outputs are latched until
 * taken (ticalcce_wdt_take); the crystal ticks come from CPU clocks at
 * cpu_hz by an exact remainder, the pulse phase counts CPU cycles.
 */
#ifndef RELIFT_TICALCCE_WDT_H
#define RELIFT_TICALCCE_WDT_H

#include "ticalc_model.h"

/** @brief What the watchdog asked for. */
enum { TICALCCE_WDT_RESET = 1, TICALCCE_WDT_NMI = 2 };

/** @brief Everything a save state holds. */
typedef struct ticalcce_wdt {
    uint32_t counter;
    uint32_t load;
    uint8_t control;
    uint8_t status;
    uint8_t width;
    uint8_t pulse;
    bool in_pulse;
    uint8_t out;
    uint64_t acc;
} ticalcce_wdt;

/** @brief Power on: stopped, counter mode, all 0. */
void ticalcce_wdt_init(ticalcce_wdt *w);
/** @brief Runs over CPU clocks at cpu_hz. */
void ticalcce_wdt_advance(ticalcce_wdt *w, uint64_t cycles, uint32_t cpu_hz);
/** @brief Byte read of offset 0 to 0x1F. */
uint8_t ticalcce_wdt_read(const ticalcce_wdt *w, unsigned offset);
/** @brief Byte write of offset 0 to 0x1F. */
void ticalcce_wdt_write(ticalcce_wdt *w, unsigned offset, uint8_t value);
/** @brief Returns and clears the TICALCCE_WDT_* requests raised since the last call. */
unsigned ticalcce_wdt_take(ticalcce_wdt *w);

#endif
