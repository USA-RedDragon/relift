/**
 * @file eeprom.h
 * @brief The Pokémon Mini's save memory: a 24LC64-class 64 Kbit (8 KB)
 * serial EEPROM on a two-wire (I2C) bus whose SDA and SCL lines are bits 2
 * and 3 of the I/O port (port.h). The chip is modelled from the Microchip
 * 24AA64/24LC64 datasheet (DS21189), the part pm-dev-docs PM_I_O_Port
 * names:
 *
 * - START (SDA falls while SCL is high) selects the chip from any state and
 *   discards a page not yet committed; STOP (SDA rises while SCL is high)
 *   returns it to standby. Where one port write changes both lines, the
 *   START or STOP is taken first (SCL's new level decides), as PokeMini
 *   does; the datasheet leaves simultaneous edges undefined.
 * - A byte is eight bits sampled on SCL's rising edges, most significant
 *   first; the receiver pulls SDA low from the eighth falling edge to the
 *   ninth (the acknowledge).
 * - The control byte is 1010 A2 A1 A0 R/W. The chip acknowledges only its
 *   own device code with A2-A0 equal to its address pins (tied to 000,
 *   PM_EEPROM_CHIP), and not while a write cycle runs (acknowledge
 *   polling); else it returns to standby until the next START.
 * - Write: the high address byte (bits 4-0, A12-A8; bits 7-5 are don't
 *   care), the low address byte, then data bytes into a 32-byte page
 *   buffer; each data byte advances the low five address bits only, so a
 *   write past the page's end wraps to its start and overwrites. A STOP
 *   in the first SCL high after an acknowledged data byte (at a byte
 *   boundary) writes the bytes received into the array and starts the
 *   write cycle
 *   (PM_EEPROM_TWC clocks, the datasheet's 5 ms maximum); a STOP or START
 *   anywhere else abandons the page.
 * - Read: the chip sends the byte at its address counter, most
 *   significant bit first, each bit put on SDA after SCL's falling edge,
 *   and releases SDA for the master's acknowledge. The counter advances by
 *   one over the whole array (wrapping $1FFF to $0000) after each byte; on
 *   the master's acknowledge the next byte follows, on its NACK the chip
 *   returns to standby. A random read is a write of the address with no
 *   data, a START and a read; a current address read uses the counter.
 *
 * The lines are wired-AND: SDA on the bus is low when the CPU drives it
 * low or the chip pulls it low, high by the pull-up otherwise. The chip's
 * acknowledge and data change only while SCL is low.
 *
 * The rules (PM_EEPROM_PM_*) reproduce PokeMini's simpler chip, for the
 * oracle (check/oracle/pokemini) to measure the rest; relift's machine runs
 * with none of them.
 *
 * Relift's own code from the datasheet and pm-dev-docs PM_I_O_Port (commit
 * f35f0c6023795ce8b508a452720ebb17e1a57b07).
 */
#ifndef RELIFT_POKEMINI_EEPROM_H
#define RELIFT_POKEMINI_EEPROM_H

#include <stddef.h>
#include <stdint.h>

/** @brief The array: 8192 bytes, addresses $0000-$1FFF. */
#define PM_EEPROM_SIZE 0x2000u
/** @brief The page buffer of a write. */
#define PM_EEPROM_PAGE 32u
/** @brief The write cycle in oscillator 1 clocks: the datasheet's 5 ms maximum at 4 MHz. */
#define PM_EEPROM_TWC 20000u
/** @brief A2-A0 of the control byte the chip answers (its address pins tied low). */
#define PM_EEPROM_CHIP 0u

/** @brief PokeMini's rule: no write cycle, so the chip never refuses a control byte. */
#define PM_EEPROM_PM_NOWAIT 0x01u
/** @brief PokeMini's rule: every control byte is acknowledged; 1010 xxx x selects whatever A2-A0, others leave the chip waiting for a control byte. */
#define PM_EEPROM_PM_ANYCHIP 0x02u
/** @brief PokeMini's rule: each data byte is written at once and advances the address over the whole array. */
#define PM_EEPROM_PM_LINEAR 0x04u
/** @brief PokeMini's rule: a released SDA reaches the chip as 0, the chip does not see its own drive, and it pulls SDA low from a START to SCL's next fall. */
#define PM_EEPROM_PM_PINS 0x08u
/** @brief PokeMini's rule: a read goes on after the master's NACK. */
#define PM_EEPROM_PM_NONACK 0x10u
/** @brief Every PokeMini rule. */
#define PM_EEPROM_PM_ALL 0x1Fu

/** @brief What the chip waits for. */
typedef enum pm_eeprom_state {
    /** @brief Standby: nothing until a START. */
    PM_EEPROM_STANDBY = 0,
    PM_EEPROM_CONTROL,
    PM_EEPROM_ADDR_HI,
    PM_EEPROM_ADDR_LO,
    PM_EEPROM_WRITE,
    PM_EEPROM_READ
} pm_eeprom_state;

/** @brief The chip. */
typedef struct pm_eeprom {
    uint8_t mem[PM_EEPROM_SIZE];
    uint8_t page[PM_EEPROM_PAGE];
    /** @brief Which page bytes the write being received has loaded. */
    uint32_t loaded;
    /** @brief The address counter (13 bits). */
    uint16_t addr;
    /** @brief A pm_eeprom_state. */
    uint8_t state;
    /** @brief SCL rising edges seen in the current byte (0 to 9). */
    uint8_t clk;
    uint8_t shift;
    /** @brief The byte being sent. */
    uint8_t data;
    /** @brief The chip's SDA output: 1 released, 0 pulling low. */
    uint8_t out;
    /** @brief The acknowledge the chip gives for the byte just received (1 acknowledge). */
    uint8_t ack;
    /** @brief The master acknowledged the byte just sent. */
    uint8_t master_ack;
    /** @brief The lines as the chip last saw them. */
    uint8_t scl, sda;
    /** @brief The CPU side of SDA as last given (1 high or released). */
    uint8_t cpu_sda;
    /** @brief PM_EEPROM_PM_* rules in force. */
    uint8_t rules;
    /** @brief The clock the write cycle ends at (0: none ran). */
    uint64_t busy_until;
    /** @brief Write cycles started and control bytes refused while busy. */
    uint32_t cycles, refused;
} pm_eeprom;

/** @brief Power on: standby, both lines high, the array formatted to 0xFF. */
void pm_eeprom_reset(pm_eeprom *e, uint8_t rules);
/**
 * @brief The CPU's side of the lines at clock now: scl the level it drives
 * on SCL, sda_out whether it drives SDA, sda its level then.
 */
void pm_eeprom_pins(pm_eeprom *e, int scl, int sda_out, int sda, uint64_t now);
/** @brief SDA on the bus as the CPU reads it while not driving it: the chip's output over the pull-up. */
int pm_eeprom_sda(const pm_eeprom *e);
/** @brief Whether a write cycle runs at clock now. */
int pm_eeprom_busy(const pm_eeprom *e, uint64_t now);
/** @brief Copies len bytes (at most PM_EEPROM_SIZE) into the array from offset 0. */
void pm_eeprom_load(pm_eeprom *e, const uint8_t *src, size_t len);
/** @brief The array, PM_EEPROM_SIZE bytes. */
const uint8_t *pm_eeprom_bytes(const pm_eeprom *e);

#endif
