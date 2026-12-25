/**
 * @file ppi.h
 * @brief The system i8255 of the PC-98 (ports 31h port A, 33h port B, 35h
 * port C, 37h control) and the system configuration byte at 42h, ported
 * on the shared rl_i8255 chip (chips/i8255, ported from neetan's
 * i8255_system_ppi.rs, BSD-3-Clause, see NOTICE-neetan).
 *
 * Port A reads DIP switch 2. Port B at 33h reads the RS-232C status bits
 * and, in bit 0, CDAT from the calendar clock. Port C is the output port:
 * bit 7 SHUT0, 6 PSTBM, 5 SHUT1, 4 MCHKEN, 3 buzzer stop (1 = silent),
 * 2 TXRE, 1 TXEE, 0 RXRE; the control port's bit set/reset form sets one
 * of them. Port 42h (the printer PPI's port B on the real machine) reads
 * the system configuration: bit 7 always set, bit 5 the 8 MHz lineage,
 * bit 3 the graphics extension absent, bit 1 V30 mode.
 */
#ifndef RELIFT_PC98_PPI_H
#define RELIFT_PC98_PPI_H

#include <stdbool.h>
#include <stdint.h>

#include "i8255.h"

/** @brief Port C bit masks. */
enum {
    RL_PC98_PPI_C_SHUT0 = 0x80,
    RL_PC98_PPI_C_PSTBM = 0x40,
    RL_PC98_PPI_C_SHUT1 = 0x20,
    RL_PC98_PPI_C_MCHKEN = 0x10,
    RL_PC98_PPI_C_BUZ_STOP = 0x08,
    RL_PC98_PPI_C_TXRE = 0x04,
    RL_PC98_PPI_C_TXEE = 0x02,
    RL_PC98_PPI_C_RXRE = 0x01
};

/** @brief What the PPI drives; any callback may be NULL. */
typedef struct rl_pc98_ppi_bus {
    void *user;
    /** @brief Port C changed to value at ns (the buzzer bit, shut flags, serial enables). */
    void (*port_c)(void *user, uint8_t value, uint8_t old, uint64_t ns);
} rl_pc98_ppi_bus;

/** @brief The PPI; everything a save state holds except the bus. */
typedef struct rl_pc98_ppi {
    rl_i8255 chip;
    uint8_t port_b, dip2, modem;
    bool crtt;
    rl_pc98_ppi_bus bus;
} rl_pc98_ppi;

/** @brief Power on: port B for the lineage (8 MHz or 5/10 MHz) and the DIP switch 2 byte of the profile. */
void rl_pc98_ppi_reset(rl_pc98_ppi *p, bool lineage_8mhz, uint8_t dip2, const rl_pc98_ppi_bus *bus);
/** @brief Handles a read of port (31h, 33h, 35h, 37h, 42h); false when it is not the PPI's. cdat is the calendar clock's data bit. */
bool rl_pc98_ppi_read(const rl_pc98_ppi *p, uint16_t port, bool cdat, uint8_t *value);
/** @brief Handles a write of port (35h, 37h); false when it is not the PPI's. */
bool rl_pc98_ppi_write(rl_pc98_ppi *p, uint16_t port, uint8_t v, uint64_t ns);
/** @brief Sets the V30 mode bit of port B (the 9801VM's CPU mode). */
void rl_pc98_ppi_set_v30(rl_pc98_ppi *p, bool v30);
/** @brief Sets the graphics extension bit of port B (present = bit low). */
void rl_pc98_ppi_set_graphics_ext(rl_pc98_ppi *p, bool present);
/** @brief Whether the buzzer runs (port C bit 3 low). */
bool rl_pc98_ppi_buzzer_on(const rl_pc98_ppi *p);

#endif
