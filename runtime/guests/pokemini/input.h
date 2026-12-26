/**
 * @file input.h
 * @brief The Pokémon Mini's keys ($2052 KEY_PAD), the shock sensor and the
 * battery sensor ($2010 SYS_BATT).
 *
 * KEY_PAD reads the eight keys active low: bit 0 A, 1 B, 2 C, 3 up, 4
 * down, 5 left, 6 right, 7 power; writes are ignored. Pressing a key (its
 * bit falling) raises its interrupt source: A $1C, B $1B, C $1A, up $19,
 * down $18, left $17, right $16, power $15 (pm-dev-docs PM_IRQs: a source
 * rises on its event's edge; PokeMini raises them the same way). Releasing
 * raises nothing.
 *
 * The shock sensor raises source $10 when it trips (its rising edge) and
 * has no register.
 *
 * SYS_BATT: bits 4-0 read and write (battery ADC control and threshold,
 * pm-dev-docs PM_Registers), bit 5 reads 1 while the battery is low and is
 * not written, bits 7-6 read 0.
 *
 * Relift's own code from pm-dev-docs (commit
 * f35f0c6023795ce8b508a452720ebb17e1a57b07); readable bits follow
 * PokeMini, checked by check/oracle/pokemini.
 */
#ifndef RELIFT_POKEMINI_INPUT_H
#define RELIFT_POKEMINI_INPUT_H

#include <stdint.h>

/** @brief The keys, as KEY_PAD bits (a set bit in a mask given to pm_input_keys is a key held). */
#define PM_KEY_A 0x01u
#define PM_KEY_B 0x02u
#define PM_KEY_C 0x04u
#define PM_KEY_UP 0x08u
#define PM_KEY_DOWN 0x10u
#define PM_KEY_LEFT 0x20u
#define PM_KEY_RIGHT 0x40u
#define PM_KEY_POWER 0x80u

/** @brief The interrupt source of the shock sensor. */
#define PM_INPUT_IRQ_SHOCK 0x10u
/** @brief The battery-low bit of SYS_BATT. */
#define PM_BATT_LOW 0x20u

/** @brief The keys, the shock sensor and the battery sensor. */
typedef struct pm_input {
    /** @brief The keys held (PM_KEY_* bits set). */
    uint8_t held;
    /** @brief The shock sensor's output. */
    uint8_t shock;
    /** @brief SYS_BATT. */
    uint8_t batt;
    /** @brief Key presses and shocks seen. */
    uint32_t presses, shocks;
} pm_input;

/** @brief The interrupt source of key bit (one PM_KEY_* bit): $1C for A down to $15 for power. */
uint8_t pm_input_key_irq(uint8_t bit);
/** @brief Power on: no key held, SYS_BATT as given. */
void pm_input_reset(pm_input *in, uint8_t batt);
/** @brief Whether the device answers register reg ($10, $52). */
int pm_input_owns(uint8_t reg);
/** @brief Reads register reg. */
uint8_t pm_input_read(const pm_input *in, uint8_t reg);
/** @brief Writes register reg. */
void pm_input_write(pm_input *in, uint8_t reg, uint8_t value);
/** @brief The keys held become held. Returns the PM_KEY_* bits newly pressed, whose sources rise. */
uint8_t pm_input_keys(pm_input *in, uint8_t held);
/** @brief The shock sensor's output becomes level. Returns 1 on its rising edge, which raises PM_INPUT_IRQ_SHOCK. */
int pm_input_shock(pm_input *in, int level);
/** @brief The battery sensor reports low or not. */
void pm_input_battery(pm_input *in, int low);

#endif
