/**
 * @file i8255.h
 * @brief The Intel 8255 programmable peripheral interface in mode 0,
 * guest-neutral (ported from neetan's i8255 system PPI, BSD-3-Clause, see
 * NOTICE). Three 8-bit ports; port C is two nibbles. Each port or nibble is
 * an input (read through the bus input callback) or an output (a latch the
 * machine's output callback sees changes of). Modes 1 and 2 are not
 * modelled: a control word selects mode 0 for every group.
 */
#ifndef RELIFT_I8255_H
#define RELIFT_I8255_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Port indexes. */
enum { RL_I8255_A = 0, RL_I8255_B = 1, RL_I8255_C = 2 };

/** @brief What the chip is wired to; any callback may be NULL (inputs then read 0). */
typedef struct rl_i8255_bus {
    void *user;
    /** @brief The level the outside drives on the input pins of port (the input bits of port C). */
    uint8_t (*in)(void *user, unsigned port);
    /** @brief The latch of port changed from old to value at ns (outputs only, mode-set clears included). */
    void (*out)(void *user, unsigned port, uint8_t value, uint8_t old, uint64_t ns);
} rl_i8255_bus;

/** @brief The chip; everything a save state holds except the bus. */
typedef struct rl_i8255 {
    uint8_t control;
    uint8_t latch[3];
    rl_i8255_bus bus;
} rl_i8255;

/** @brief Power on with a control word (80h all outputs, 9Bh all inputs) and port latches; no output callbacks. */
void rl_i8255_reset(rl_i8255 *c, uint8_t control, uint8_t a, uint8_t b, uint8_t cc, const rl_i8255_bus *bus);
/** @brief Reads port (A, B or C): inputs from the bus, outputs from the latch. */
uint8_t rl_i8255_read(const rl_i8255 *c, unsigned port);
/** @brief Writes the latch of port (stored even while an input, as on the chip). */
void rl_i8255_write(rl_i8255 *c, unsigned port, uint8_t v, uint64_t ns);
/**
 * @brief The control port: bit 7 set is a mode set (all latches clear,
 * changes reported), bit 7 clear sets or resets one port C bit (bits 3-1
 * select it, bit 0 the value).
 */
void rl_i8255_write_control(rl_i8255 *c, uint8_t v, uint64_t ns);
/** @brief Whether port (A, B) or the nibble of C (upper = 3, lower = 4) is an input. */
bool rl_i8255_is_input(const rl_i8255 *c, unsigned port);

/** @brief Size of a saved state, and save and restore. */
size_t rl_i8255_state_size(void);
void rl_i8255_save(const rl_i8255 *c, uint8_t *out);
bool rl_i8255_load(rl_i8255 *c, const uint8_t *in, size_t len);

#endif
