/**
 * @file pad.h
 * @brief cellPad of sys_io (pad.c): the DualShock 3 ports a program reads,
 * fed from relift's host input, and cellSysutil's system event callbacks
 * (sysutil.c).
 */
#ifndef RELIFT_PS3_PAD_H
#define RELIFT_PS3_PAD_H

#include "ppc.h"

#include <stdint.h>

/** @brief One DualShock 3's state, in padData's terms. */
typedef struct rl_ps3_pad_state {
    /** @brief Button word 2: left, down, right, up, start, R3, L3, select from bit 7 down. */
    uint16_t digital1;
    /** @brief Button word 3: square, cross, circle, triangle, R1, L1, R2, L2 from bit 7 down. */
    uint16_t digital2;
    /** @brief Sticks, 0 to 255, centre 0x80, up and left 0. */
    uint16_t rx, ry, lx, ly;
    /** @brief Pressures 0 to 255: right, left, up, down, triangle, circle, cross, square, L1, R1, L2, R2. */
    uint16_t press[12];
    /** @brief Sensors X, Y, Z and G, 0 to 1023. */
    uint16_t sensor[4];
} rl_ps3_pad_state;

/**
 * @brief The padData button words of s for a port setting (bit 1 press mode, bit 2 sensor mode) and len: 8, 20 with
 * press mode, 24 with sensor mode. Words past len and pressures or sensors whose mode is off are 0.
 */
void rl_ps3_pad_encode(const rl_ps3_pad_state *s, uint32_t setting, uint16_t words[64], int32_t *len);
/** @brief The implementation of a sys_io pad import by FNID, and its name; NULL for none. */
uint64_t (*rl_ps3_pad_import(const char *library, uint32_t nid, const char **name))(rl_ctx *c);
/** @brief Ends the pad library and forgets the ports (a new run). */
void rl_ps3_pad_reset(void);
/** @brief The implementation of a cellSysutil system event callback import by FNID (sysutil.c), and its name. */
uint64_t (*rl_ps3_sysutil_import(const char *library, uint32_t nid, const char **name))(rl_ctx *c);
/** @brief Forgets the registered system event callbacks (a new run). */
void rl_ps3_sysutil_reset(void);

#endif
