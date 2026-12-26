/**
 * @file port.h
 * @brief The Pokémon Mini's 8-bit I/O port ($2060 IO_DIR, $2061 IO_DATA)
 * and $2062, with what hangs on its pins: the infrared transceiver, the
 * save EEPROM's two-wire bus (eeprom.h) and the rumble motor.
 *
 * IO_DIR sets each pin an output (1) or an input (0); IO_DATA latches what
 * the outputs drive and reads, per bit, the latch for an output and the pin
 * for an input. Pins (pm-dev-docs PM_I_O_Port, PM_Registers):
 *
 * - bit 0 IR receiver output: the level the host gives
 *   (pm_port_ir_rx), 0 while the receiver is disabled; its rising edge
 *   raises interrupt $0F (pm-dev-docs PM_IRQs: sources rise on an event's
 *   rising edge).
 * - bit 1 IR transmitter: lit while an output driving 1; its edges go to
 *   the host (ir_tx) with their clocks.
 * - bit 2 EEPROM SDA: as an input, the bus: the chip's output over the
 *   pull-up.
 * - bit 3 EEPROM SCL: driven by the CPU only; low while an input.
 * - bit 4 rumble motor: runs while an output driving 1.
 * - bit 5 IR disable: an output driving 1 disables the receiver.
 * - bits 6 and 7: nothing known is attached.
 *
 * An input with nothing driving it reads 0, as PokeMini reads it (the
 * documentation calls it floating, bit 6 "always 1 (pull-up?)", with no
 * recording); PokeMini has no infrared model at all.
 *
 * $2062 keeps bits 7-4 and reads them back (PokeMini; its use is unknown).
 *
 * Relift's own code from pm-dev-docs (commit
 * f35f0c6023795ce8b508a452720ebb17e1a57b07); readable bits follow
 * PokeMini, checked by check/oracle/pokemini.
 */
#ifndef RELIFT_POKEMINI_PORT_H
#define RELIFT_POKEMINI_PORT_H

#include <stdint.h>

#include "eeprom.h"

/** @brief The port's pins. */
#define PM_PORT_IR_RX 0x01u
#define PM_PORT_IR_TX 0x02u
#define PM_PORT_SDA 0x04u
#define PM_PORT_SCL 0x08u
#define PM_PORT_RUMBLE 0x10u
#define PM_PORT_IR_OFF 0x20u

/** @brief The interrupt source of the IR receiver. */
#define PM_PORT_IRQ_IR 0x0Fu

/** @brief Called with each IR transmitter edge: its new level and clock. */
typedef void (*pm_port_tx_fn)(void *opaque, int level, uint64_t when);

/** @brief The port and its devices. */
typedef struct pm_port {
    uint8_t dir, data, reg62;
    /** @brief The IR receiver's output as the host last set it. */
    uint8_t ir_rx;
    /** @brief The IR transmitter and the motor as the pins drive them. */
    uint8_t ir_tx, rumble;
    /** @brief Motor starts and stops, and the clock of the last. */
    uint32_t rumble_changes;
    uint64_t rumble_since;
    /** @brief Transmitter edges. */
    uint32_t tx_edges;
    pm_port_tx_fn tx;
    void *tx_opaque;
    pm_eeprom eeprom;
} pm_port;

/** @brief Power on with IO_DIR, IO_DATA and $62 as given; EEPROM rules as pm_eeprom_reset. */
void pm_port_reset(pm_port *p, uint8_t dir, uint8_t data, uint8_t reg62, uint8_t rules);
/** @brief Whether the port answers register reg ($60-$62). */
int pm_port_owns(uint8_t reg);
/** @brief Reads register reg. */
uint8_t pm_port_read(const pm_port *p, uint8_t reg);
/**
 * @brief Writes register reg at clock now. Returns 1 when enabling the
 * receiver makes a rising edge on bit 0, which raises PM_PORT_IRQ_IR.
 */
int pm_port_write(pm_port *p, uint8_t reg, uint8_t value, uint64_t now);
/** @brief The level of pin bit (PM_PORT_*) as the port drives it outside: 1 only for an output driving 1. */
int pm_port_driven(const pm_port *p, uint8_t bit);
/**
 * @brief The IR receiver's output becomes level. Returns 1
 * when that is a rising edge on bit 0, which raises PM_PORT_IRQ_IR.
 */
int pm_port_ir_rx(pm_port *p, int level);

#endif
