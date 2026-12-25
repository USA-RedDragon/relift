/**
 * @file i8259.h
 * @brief One Intel 8259A programmable interrupt controller, guest-neutral.
 * Ported from neetan's i8259a_pic.rs (BSD-3-Clause, see NOTICE) with the
 * OCW2 rotate commands, AEOI, poll mode, special mask mode and
 * level-triggered inputs of the data sheet added.
 *
 * The chip has two register addresses (A0 = 0 and A0 = 1); the machine maps
 * its ports to them. Requests come in through rl_i8259_set_line (levels) or
 * rl_i8259_raise (pulses). A machine with a master and slaves chains chips
 * itself: it passes the pins its slaves drive as cascade_in, and an
 * acknowledge that selects a cascade pin reports RL_I8259_ACK_CASCADE with
 * the pin so the machine can acknowledge that slave for the vector.
 */
#ifndef RELIFT_I8259_H
#define RELIFT_I8259_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief One i8259A; everything a save state holds. */
typedef struct rl_i8259 {
    uint8_t icw[4];
    uint8_t imr, isr, irr;
    uint8_t ocw3;
    /** @brief The line with the lowest priority is pry - 1; the highest is pry. */
    uint8_t pry;
    /** @brief Next ICW expected at A0 = 1 (1-3), or 0 when initialised. */
    uint8_t write_icw;
    /** @brief Levels the outside drives on the request pins. */
    uint8_t lines;
    bool rotate_aeoi;
    bool poll;
    /** @brief The SP/EN pin strapped as a slave: the chip has no cascade pins and ICW3 holds its ID. */
    bool slave;
} rl_i8259;

/** @brief What an interrupt acknowledge selected. */
typedef enum rl_i8259_ack_kind {
    /** @brief Nothing was pending; vector is the spurious one (IR7). */
    RL_I8259_ACK_SPURIOUS,
    /** @brief A line of this chip; vector is its vector. */
    RL_I8259_ACK_VECTOR,
    /** @brief A cascade pin: the machine acknowledges the slave on line for the vector. */
    RL_I8259_ACK_CASCADE
} rl_i8259_ack_kind;

/** @brief The result of rl_i8259_acknowledge. */
typedef struct rl_i8259_ack {
    rl_i8259_ack_kind kind;
    /** @brief The pin 0-7 (-1 when spurious). */
    int line;
    uint8_t vector;
} rl_i8259_ack;

/** @brief Power on: uninitialised master (set slave afterwards for a slave), every line masked. */
void rl_i8259_reset(rl_i8259 *c);
/** @brief A write at A0 = 0 (ICW1, OCW2 or OCW3). */
void rl_i8259_write0(rl_i8259 *c, uint8_t data);
/** @brief A write at A0 = 1 (ICW2-4 while initialising, else OCW1, the mask). */
void rl_i8259_write1(rl_i8259 *c, uint8_t data);
/** @brief A read at A0 = 0: IRR, ISR (OCW3), or the poll word after an OCW3 poll command. */
uint8_t rl_i8259_read0(rl_i8259 *c);
/** @brief A read at A0 = 1: the mask. */
uint8_t rl_i8259_read1(const rl_i8259 *c);
/** @brief Drives request pin 0-7 to level; edge mode latches a rise, level mode follows the pin. */
void rl_i8259_set_line(rl_i8259 *c, unsigned pin, bool level);
/** @brief Latches a request on pin 0-7 as a pulse. */
void rl_i8259_raise(rl_i8259 *c, unsigned pin);
/** @brief Clears a latched request on pin 0-7. */
void rl_i8259_clear(rl_i8259 *c, unsigned pin);
/** @brief The requests the chip sees now (IRR, plus the driven levels in level mode) that are not masked. */
uint8_t rl_i8259_unmasked_requests(const rl_i8259 *c);
/** @brief Whether this chip is a master in cascade mode with a slave on pin. */
bool rl_i8259_is_cascade_pin(const rl_i8259 *c, unsigned pin);
/**
 * @brief The pin an acknowledge would select, or -1 when INT is low.
 * cascade_in has a bit per pin whose slave asserts its INT; such a pin is
 * selected only while it is a cascade pin of this chip.
 */
int rl_i8259_peek(const rl_i8259 *c, uint8_t cascade_in);
/** @brief Whether the INT output is asserted (rl_i8259_peek is not -1). */
bool rl_i8259_int_output(const rl_i8259 *c, uint8_t cascade_in);
/** @brief The CPU's interrupt acknowledge: moves the request to in-service (or applies AEOI). */
rl_i8259_ack rl_i8259_acknowledge(rl_i8259 *c, uint8_t cascade_in);

/** @brief Size of a saved state, and save and restore. */
size_t rl_i8259_state_size(void);
void rl_i8259_save(const rl_i8259 *c, uint8_t *out);
bool rl_i8259_load(rl_i8259 *c, const uint8_t *in, size_t len);

#endif
