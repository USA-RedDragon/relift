/**
 * @file ticalcce_irq.h
 * @brief The interrupt controller of the TI-84 Plus CE (ports 5000-505F,
 * memory-mapped at 0xF00000).
 *
 * Facts: WikiTI 84PCE:Ports:5000. Two register banks, 5000-501F and
 * 5020-503F, of 22-bit fields (one little-endian 32-bit word per register,
 * one bit per source); only the first bank drives the CPU interrupt line.
 * Registers (offset): 00 raw status (the raw signal or, where the latch
 * register says 1, a latch set on a low-to-high change), 04 enable mask
 * (default 0x3011), 08 acknowledge (write 1 to clear latched bits), 0C latch
 * select (default 0x19), 10 invert (a 1 inverts the raw signal, so a latch
 * can catch a high-to-low change), 14 masked status (status and enable),
 * 50 revision 0x00010900, 54 and 55 the IRQ and FIQ input counts (22).
 * The sources are listed in ticalcce_irq_source. A source that stays
 * unnamed by the page (14, 17, 19 and up) reads as a plain input line.
 *
 * Where the page is silent: a write to a read-only register is ignored;
 * the latch set by a pulse (ticalcce_irq_pulse) is set whatever the latch
 * select says, and the second bank sees the same lines with its own
 * registers.
 */
#ifndef RELIFT_TICALCCE_IRQ_H
#define RELIFT_TICALCCE_IRQ_H

#include "ticalc_model.h"

/** @brief The source bits the page names. */
enum ticalcce_irq_source {
    TICALCCE_IRQ_ON = 0,
    TICALCCE_IRQ_TIMER1 = 1,
    TICALCCE_IRQ_TIMER2 = 2,
    TICALCCE_IRQ_TIMER3 = 3,
    TICALCCE_IRQ_OS_TIMER = 4,
    TICALCCE_IRQ_KEYPAD = 10,
    TICALCCE_IRQ_LCD = 11,
    TICALCCE_IRQ_RTC = 12,
    TICALCCE_IRQ_USB = 13,
    TICALCCE_IRQ_ALWAYS = 15,
    TICALCCE_IRQ_SPI = 18
};

/** @brief Bits of every register. */
enum { TICALCCE_IRQ_MASK = 0x003FFFFF };

/** @brief One register bank. */
typedef struct ticalcce_irq_bank {
    uint32_t enable;
    uint32_t latch_select;
    uint32_t invert;
    uint32_t latched;
} ticalcce_irq_bank;

/** @brief Everything a save state holds. */
typedef struct ticalcce_irq {
    uint32_t lines;
    ticalcce_irq_bank bank[2];
} ticalcce_irq;

/** @brief Power on: no line high, enable 0x3011, latch select 0x19, nothing inverted. */
void ticalcce_irq_init(ticalcce_irq *q);
/** @brief A source line goes high or low (a low-to-high change sets the latch where the signal is latched). */
void ticalcce_irq_set_line(ticalcce_irq *q, unsigned source, bool level);
/** @brief A source pulses: its latch is set and the raw level is left as it was. */
void ticalcce_irq_pulse(ticalcce_irq *q, unsigned source);
/** @brief Byte read of offset 0 to 0x5F. */
uint8_t ticalcce_irq_read(const ticalcce_irq *q, unsigned offset);
/** @brief Byte write of offset 0 to 0x5F. */
void ticalcce_irq_write(ticalcce_irq *q, unsigned offset, uint8_t value);
/** @brief Whether the CPU interrupt line is high (the first bank's masked status is not 0). */
bool ticalcce_irq_line(const ticalcce_irq *q);

#endif
