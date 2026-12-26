/**
 * @file fdc_pll.h
 * @brief The analog data separator and the bit-level encoders shared by the
 * floppy controllers (runtime/chips/wd, runtime/chips/upd765): a C port of
 * MAME's fdc_pll_t (src/devices/machine/fdc_pll.cpp, Olivier Galibert,
 * BSD-3-Clause, see NOTICE), the CRC-CCITT step of one bit and the FM and
 * MFM encoding of one byte into sixteen cells.
 *
 * Times are picoseconds since machine reset. The controller supplies the
 * drive: a function that gives the next flux transition after a time
 * (RL_FDC_NEVER when there is none) and, for writing, functions that start a
 * write and put a transition down.
 */
#ifndef RELIFT_CHIPS_FDC_PLL_H
#define RELIFT_CHIPS_FDC_PLL_H

#include <stdbool.h>
#include <stdint.h>

#define RL_FDC_NEVER UINT64_MAX

/** The analog PLL: its clock, the current period and its bounds, the phase
 * correction for the next window and the run of same-signed errors. */
typedef struct {
    uint64_t ctime;
    int64_t period, min_period, max_period, period_adjust_base, phase_adjust;
    int32_t freq_hist;
    uint32_t period_frac, ctime_frac;
} rl_fdc_pll;

/** The next flux transition strictly after from, or RL_FDC_NEVER. */
typedef uint64_t (*rl_fdc_edge_fn)(void *user, uint64_t from);
/** A write event at a time: the start of a write or one flux transition. */
typedef void (*rl_fdc_write_fn)(void *user, uint64_t at);

/** Set the nominal bit cell period and its 3/4 to 5/4 bounds. */
void rl_fdc_pll_set_clock(rl_fdc_pll *p, uint64_t period);
/** As rl_fdc_pll_set_clock with frac / 2^32 of a time unit more, for a
 * controller clock whose period is not a whole number of units (a
 * 998,400 Hz MB8877): the fraction carries from cell to cell so the PLL
 * does not drift against an exact one. Frequency corrections keep the
 * same fraction and round down, as MAME's attosecond arithmetic does. */
void rl_fdc_pll_set_clock_frac(rl_fdc_pll *p, uint64_t period, uint32_t frac);
/** Restart the PLL at when with no phase or frequency history. */
void rl_fdc_pll_reset(rl_fdc_pll *p, uint64_t when);
/** Read the next bit cell: 1 when a transition falls in it, 0 when none,
 * -1 when the cell would end after limit (nothing changes then); *tm gets
 * the end of the cell. */
int rl_fdc_pll_get_next_bit(rl_fdc_pll *p, rl_fdc_edge_fn edge, void *user, uint64_t *tm,
                            uint64_t limit);
/** Write the next bit cell: start (when not NULL) is called at the cell's
 * start, flux in its middle when bit is set. Returns true, writing nothing,
 * when the cell would end after limit; *tm gets the end of the cell. */
bool rl_fdc_pll_write_next_bit(rl_fdc_pll *p, bool bit, rl_fdc_write_fn start,
                               rl_fdc_write_fn flux, void *user, uint64_t *tm, uint64_t limit);

/** Shift one data bit into a CRC-CCITT (polynomial 1021h). */
uint16_t rl_fdc_crc_bit(uint16_t crc, int bit);
/** The sixteen MFM cells of a byte; *context is the last data bit before
 * it on entry and the byte's last data bit on return. */
uint16_t rl_fdc_mfm_cells(uint8_t byte, bool *context);
/** The sixteen FM cells of a byte with every clock bit set. */
uint16_t rl_fdc_fm_cells(uint8_t byte);

#endif
