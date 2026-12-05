/**
 * @file sm83.h
 * @brief A test-only SM83: the bodies of every instruction with the bus
 * accesses in the order and M-cycle placement of rustyboi's opcodes, for
 * the device checks that drive a machine through its external-CPU calls.
 * The runtime has no interpreter; lifted code plays this part there.
 */
#ifndef RELIFT_GB_DEVTESTS_SM83_H
#define RELIFT_GB_DEVTESTS_SM83_H

#include <stdint.h>

/** @brief The registers, in the layout of rlgbd_regs. */
typedef struct tsm83_regs {
    uint8_t a, f, b, c, d, e, h, l;
    uint16_t pc, sp;
    uint8_t ime;
} tsm83_regs;

/** @brief The bus a body issues its accesses to. */
typedef struct tsm83_bus {
    uint8_t (*read)(void *ctx, uint16_t addr);
    void (*write)(void *ctx, uint16_t addr, uint8_t value);
    /** @brief An internal M-cycle placed mid-instruction. */
    void (*internal)(void *ctx);
    /** @brief A 16-bit increment or decrement of a register holding pre. */
    void (*idu)(void *ctx, uint16_t pre);
    void *ctx;
} tsm83_bus;

/** @brief True for the opcodes the machine's boundary runs (HALT, STOP, DI, EI, the unused ones). */
int tsm83_is_control(uint8_t op);

/**
 * @brief Runs the body of op, whose fetch the boundary already charged: the
 * explicit accesses in order, the trailing internal cycles left to the
 * caller's end call. Returns the instruction's dots (fetch included), or -1
 * for a control opcode. RETI sets r->ime.
 */
int tsm83_body(const tsm83_bus *b, tsm83_regs *r, uint8_t op);

#endif
