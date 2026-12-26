/**
 * @file psg.h
 * @brief The Intellivision's AY-3-8914 PSG on the shared AY-3-8910 model
 * (runtime/chips/ay8910).
 *
 * The 8914 is an AY-3-8910 with its sixteen registers in another order
 * (jzIntv's public psg.txt, and MAME's src/devices/sound/ay8910.cpp,
 * BSD-3-Clause, used as facts). At $01F0 + n the CP1610 reaches the 8910
 * register intv_psg_reg8910[n]: $01F0-$01F2 the A, B, C period low bytes
 * (R0, R2, R4), $01F3 the envelope period low byte (R11), $01F4-$01F6 the
 * period high nibbles (R1, R3, R5), $01F7 the envelope period high byte
 * (R12), $01F8 the enables (R7), $01F9 the noise period (R6), $01FA the
 * envelope shape (R13), $01FB-$01FD the A, B, C volumes (R8-R10), $01FE
 * port A (R14, the right hand controller) and $01FF port B (R15, the left
 * hand controller).
 *
 * The chip clock is half the system clock (psg.txt: 3.579545 MHz / 2 on
 * NTSC consoles, 4 MHz / 2 on PAL ones; a tone is clock / (16 * period));
 * the CP1610 runs at a quarter of the system clock, so one CPU cycle is two
 * PSG clocks. Times passed here are CPU cycles; the chip's own time is
 * nanoseconds, converted exactly (floor) from the system clock.
 *
 * Reads give the bits the chip has: the 8910's read masks, except that the
 * 8914's three volume registers keep six bits (MAME's hardware-tested
 * masks: 0x3F for R8-R10).
 *
 * The volume registers are six bits wide: bits 3-0 the fixed volume and
 * bits 5-4 the envelope select C1 C0 (psg.txt): 00 the fixed volume, 01 the
 * envelope volume shifted right by 2, 10 the envelope shifted right by 1,
 * 11 the envelope volume itself. The shared chip has only the 8910's one
 * envelope bit, so 00 and 11 are exact (fixed volume, and the envelope bit
 * set) but 01 and 10 are not representable there: they are played as 11
 * (the unshifted envelope, louder than the console) and every such write is
 * counted in intv_psg.soft_env, a known gap until runtime/chips/ay8910
 * gains an AY-3-8914 variant with the two-bit select.
 */
#ifndef RELIFT_INTV_PSG_H
#define RELIFT_INTV_PSG_H

#include <stdint.h>

#include "ay8910.h"

/** @brief The NTSC console's system clock, Hz. */
#define INTV_SYS_HZ_NTSC 3579545u
/** @brief The PAL console's system clock, Hz. */
#define INTV_SYS_HZ_PAL 4000000u

/** @brief The 8910 register each of the 8914's sixteen addresses reaches. */
extern const uint8_t intv_psg_reg8910[16];

/** @brief The PSG. */
typedef struct intv_psg {
    rl_ay ay;
    /** @brief The system clock, Hz (the CPU's times four, the PSG's times two). */
    uint32_t sys_hz;
    /** @brief The six-bit volume registers as written (R8-R10). */
    uint8_t vol[3];
    /** @brief Volume writes with envelope select 01 or 10 since init (played as 11; see the file doc). */
    uint64_t soft_env;
} intv_psg;

/** @brief Powers on at system clock sys_hz; read_port gives the input pins of port 0 (A) or 1 (B). Returns 0, or -1. */
int intv_psg_init(intv_psg *p, uint32_t sys_hz, rl_ay_read_fn read_port, void *user);
/** @brief The reset pin at CPU cycle now: every register becomes 0; the chip's time runs on. */
void intv_psg_reset(intv_psg *p, uint64_t now);
/** @brief The chip's time, ns, at CPU cycle cycles. */
uint64_t intv_psg_ns(const intv_psg *p, uint64_t cycles);
/** @brief Reads the register at $01F0 + n (n 0-15) at CPU cycle now. */
uint8_t intv_psg_read(intv_psg *p, unsigned n, uint64_t now);
/** @brief Writes the register at $01F0 + n (n 0-15) at CPU cycle now. */
void intv_psg_write(intv_psg *p, unsigned n, uint8_t value, uint64_t now);

#endif
