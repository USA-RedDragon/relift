/**
 * @file upd765.h
 * @brief NEC uPD765 floppy disk controller family: uPD765A, uPD765B,
 * Intel 8272A, NEC uPD72065 and uPD72069. A C port of MAME's
 * upd765_family_device (src/devices/machine/upd765.cpp, Olivier Galibert,
 * BSD-3-Clause, see NOTICE): the same command set (read data, read deleted
 * data, write data, write deleted data, read track, read ID, format track,
 * scan equal, scan low or equal, scan high or equal, recalibrate, seek, sense
 * interrupt status, sense drive status, specify), the same ST0 to ST3 bits,
 * MFM and FM, the same timings in data-rate clocks, DMA and non-DMA
 * transfer, the terminal count input, and the same analog data separator as
 * the WD controllers (runtime/chips/wd).
 *
 * The controller reads and writes through up to four drives
 * (runtime/chips/floppy), one per unit-select value (rl_upd765_set_drive).
 * Motors belong to the board: the machine switches them with
 * rl_floppy_mon_w, as the PC-98's drive-control port does. The data rate
 * (250, 300, 500 kbps and on the uPD72069 also 600, 1000, 1250) is the
 * board's too (rl_upd765_set_rate); every timing of the original counts in
 * cycles of that rate.
 *
 * Time is in nanoseconds since machine reset, monotonic. Every register
 * access and rl_upd765_run first runs the controller up to that time. DRQ,
 * INT, head-load and unit-select changes are reported through callbacks at the
 * time they happen; rl_upd765_next_event bounds a run of lifted code: no line
 * changes before it.
 *
 * Not ported: the PS/2-style variants (i82072, n82077aa, SMC and National
 * superio parts with DOR, DSR, TDR and the configure, lock, perpendicular
 * and version commands), and save states.
 */
#ifndef RELIFT_CHIPS_UPD765_H
#define RELIFT_CHIPS_UPD765_H

#include "floppy.h"

typedef enum {
    RL_UPD765A,
    RL_UPD765B,
    RL_I8272A,
    RL_UPD72065,
    RL_UPD72069,
} rl_upd765_variant;

enum {
    RL_UPD765_MSR_DB = 0x0f,
    RL_UPD765_MSR_CB = 0x10,
    RL_UPD765_MSR_EXM = 0x20,
    RL_UPD765_MSR_DIO = 0x40,
    RL_UPD765_MSR_RQM = 0x80,

    RL_UPD765_ST0_UNIT = 0x07,
    RL_UPD765_ST0_NR = 0x08,
    RL_UPD765_ST0_EC = 0x10,
    RL_UPD765_ST0_SE = 0x20,
    RL_UPD765_ST0_FAIL = 0x40,
    RL_UPD765_ST0_UNK = 0x80,
    RL_UPD765_ST0_ABRT = 0xc0,

    RL_UPD765_ST1_MA = 0x01,
    RL_UPD765_ST1_NW = 0x02,
    RL_UPD765_ST1_ND = 0x04,
    RL_UPD765_ST1_OR = 0x10,
    RL_UPD765_ST1_DE = 0x20,
    RL_UPD765_ST1_EN = 0x80,

    RL_UPD765_ST2_MD = 0x01,
    RL_UPD765_ST2_BC = 0x02,
    RL_UPD765_ST2_SN = 0x04,
    RL_UPD765_ST2_SH = 0x08,
    RL_UPD765_ST2_WC = 0x10,
    RL_UPD765_ST2_DD = 0x20,
    RL_UPD765_ST2_CM = 0x40,

    RL_UPD765_ST3_UNIT = 0x07,
    RL_UPD765_ST3_TS = 0x08,
    RL_UPD765_ST3_T0 = 0x10,
    RL_UPD765_ST3_RY = 0x20,
    RL_UPD765_ST3_WP = 0x40,
    RL_UPD765_ST3_FT = 0x80,
};

typedef void (*rl_upd765_line_fn)(void *user, uint64_t ns, bool level);
/** Unit select output: 0-3, or -1 when no unit is selected. */
typedef void (*rl_upd765_unit_fn)(void *user, uint64_t ns, int unit);

/** A controller. Fields are private to upd765.c. */
typedef struct rl_upd765 rl_upd765;

/**
 * Make a controller of a variant. clock_hz is the chip's clock, kept for
 * the board (MAME times everything by the data rate). Returns NULL when out
 * of memory. The controller starts out of reset, the data rate at 250 kbps,
 * every line connected as for an uPD765 on its own drives.
 */
rl_upd765 *rl_upd765_new(rl_upd765_variant variant, uint32_t clock_hz);
void rl_upd765_free(rl_upd765 *c);
/** Hardware reset (device reset: also clears the lock-less state of a
 * power-on). */
void rl_upd765_reset(rl_upd765 *c, uint64_t ns);
/** RESET line: true holds the controller in reset, false releases it. */
void rl_upd765_reset_w(rl_upd765 *c, uint64_t ns, bool level);
/** DRQ and INT callbacks (either may be NULL); a callback must not call
 * back into this controller. */
void rl_upd765_callbacks(rl_upd765 *c, rl_upd765_line_fn drq, rl_upd765_line_fn intrq, void *user);
/** Head-load output (raised by every data command) and unit-select output
 * callbacks, for the board's drive-control logic. */
void rl_upd765_select_callbacks(rl_upd765 *c, rl_upd765_line_fn hdl, rl_upd765_unit_fn unit);

/** Connect the drive of unit 0-3 (NULL: none). */
void rl_upd765_set_drive(rl_upd765 *c, uint64_t ns, unsigned unit, rl_floppy_drive *d);
/** Data rate in kbps (250, 300, 500, 1000; 600 and 1250 on the uPD72069). */
void rl_upd765_set_rate(rl_upd765 *c, uint64_t ns, unsigned kbps);
/** READY pin wired to the drives (default true). When false the board
 * drives it with rl_upd765_ready_w. */
void rl_upd765_set_ready_line_connected(rl_upd765 *c, bool connected);
/** READY pin level when not wired to the drives: true is not ready, as
 * MAME's ready_w. */
void rl_upd765_ready_w(rl_upd765 *c, uint64_t ns, bool level);
/** The unit-select lines drive the drives directly (default true). */
void rl_upd765_set_select_lines_connected(rl_upd765 *c, bool connected);
/** Two-sided status comes from the drive (default true); when false from
 * rl_upd765_ts_w (true: two-sided). */
void rl_upd765_set_ts_line_connected(rl_upd765 *c, bool connected);
void rl_upd765_ts_w(rl_upd765 *c, uint64_t ns, bool two_sided);
/** Terminal count input. */
void rl_upd765_tc_w(rl_upd765 *c, uint64_t ns, bool level);

/** Main status register. */
uint8_t rl_upd765_msr_r(rl_upd765 *c, uint64_t ns);
/** Data register read and write (the CPU side). */
uint8_t rl_upd765_fifo_r(rl_upd765 *c, uint64_t ns);
void rl_upd765_fifo_w(rl_upd765 *c, uint64_t ns, uint8_t value);
/** The same register as seen by DMA (MAME's dma_r and dma_w). */
uint8_t rl_upd765_dma_r(rl_upd765 *c, uint64_t ns);
void rl_upd765_dma_w(rl_upd765 *c, uint64_t ns, uint8_t value);
/** uPD72065 and uPD72069 auxiliary command write (the MSR address, write
 * side); ignored by the other variants. */
void rl_upd765_auxcmd_w(rl_upd765 *c, uint64_t ns, uint8_t value);

/** Run to ns. */
void rl_upd765_run(rl_upd765 *c, uint64_t ns);
bool rl_upd765_drq(rl_upd765 *c, uint64_t ns);
bool rl_upd765_irq(rl_upd765 *c, uint64_t ns);
/** The earliest time after ns at which DRQ or INT may change, UINT64_MAX
 * when idle. */
uint64_t rl_upd765_next_event(rl_upd765 *c, uint64_t ns);

#endif
