/**
 * @file irq.h
 * @brief The Pokémon Mini interrupt controller ($2020 to $202A): the
 * priority of the nine source groups (IRQ_PRI1 to IRQ_PRI3, two bits each,
 * 0 disables the group), the enables (IRQ_ENA1 to IRQ_ENA4) and the active
 * flags (IRQ_ACT1 to IRQ_ACT4; a source sets its flag on its rising edge
 * whatever the enables say, and writing 1 to a flag clears it).
 *
 * The controller asks the S1C88 for the enabled, active source of highest
 * group priority, the lower source number first within a priority, at that
 * priority as its interrupt level (IRQ1 to IRQ3); the CPU takes it when the
 * level is above I1 I0 (runtime/cpus/s1c88). The flag stays set until the
 * program clears it, so a source is asked for again after its handler
 * returns unless it was cleared.
 *
 * Sources and groups: $03-$04 PRC (PRI1 bits 7-6), $05-$06 timer 2 (bits
 * 5-4), $07-$08 timer 1 (bits 3-2), $09-$0A timer 3 (bits 1-0), $0B-$0E the
 * 256 Hz timer (PRI2 bits 7-6), $0F-$10 IR receiver and shock sensor (PRI3
 * bits 1-0), $13-$14 cartridge (PRI2 bits 5-4), $15-$1C keys (PRI2 bits
 * 3-2) and $1D-$1F (PRI2 bits 1-0). Bits 5 and 4 of IRQ_ENA4 and IRQ_ACT4
 * ($11, $12) store and read back, but no source or group is known for them,
 * so they never ask.
 *
 * Relift's own code from the pokemon-mini.net hardware documentation,
 * pm-dev-docs (commit f35f0c6023795ce8b508a452720ebb17e1a57b07) and the Epson
 * S1C88 Core CPU Manual; readable bits and power-on values follow PokeMini,
 * checked by check/oracle/pokemini.
 */
#ifndef RELIFT_POKEMINI_IRQ_H
#define RELIFT_POKEMINI_IRQ_H

#include <stdint.h>

/** @brief The first and last source numbers the controller has. */
#define PM_IRQ_FIRST 0x03u
#define PM_IRQ_LAST 0x1Fu

/** @brief The controller's registers. */
typedef struct pm_irq {
    /** @brief IRQ_PRI1 to IRQ_PRI3. */
    uint8_t pri[3];
    /** @brief IRQ_ENA1 to IRQ_ENA4. */
    uint8_t ena[4];
    /** @brief IRQ_ACT1 to IRQ_ACT4. */
    uint8_t act[4];
} pm_irq;

/** @brief Power on: the priorities and enables PokeMini's reset gives, no flag set. */
void pm_irq_reset(pm_irq *c);
/** @brief Whether the controller answers register reg (the low byte of $20xx). */
int pm_irq_owns(uint8_t reg);
/** @brief Reads register reg ($20 to $2A). */
uint8_t pm_irq_read(const pm_irq *c, uint8_t reg);
/** @brief Writes register reg ($20 to $2A). */
void pm_irq_write(pm_irq *c, uint8_t reg, uint8_t value);
/** @brief Source irq ($03 to $1F) rises: sets its flag. */
void pm_irq_raise(pm_irq *c, uint8_t irq);
/** @brief Whether source irq's flag is set. */
int pm_irq_active(const pm_irq *c, uint8_t irq);
/**
 * @brief The request the controller makes: its priority level (1 to 3)
 * with its source number in *irq, or 0 when no enabled source is active in
 * a group of non-zero priority.
 */
uint8_t pm_irq_pending(const pm_irq *c, uint8_t *irq);

#endif
