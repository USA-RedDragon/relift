/**
 * @file wd.h
 * @brief Western Digital floppy disk controllers and their clones: FD1771,
 * FD1781, FD1791-FD1797, WD1770, WD1772, WD1773, WD2791-WD2797, MB8866,
 * MB8876, MB8877 and KR1818VG93. A C port of MAME's wd_fdc
 * (src/devices/machine/wd_fdc.cpp, Olivier Galibert, BSD-3-Clause, see
 * NOTICE): the same state machines for type I (restore, seek, step), type
 * II (read and write sector), type III (read address, read and write track)
 * and type IV (force interrupt), the same status bits, the same timings in
 * controller clocks, and the same analog (FD179x, WD279x) and digital
 * (WD177x) data separators.
 *
 * The controller reads and writes through a drive (runtime/chips/floppy);
 * the machine selects which drive and side are connected (rl_wd_set_drive,
 * rl_wd_set_side), the way a latch or a sound chip's port does on the board.
 *
 * Time is in nanoseconds since machine reset, monotonic. Every register
 * access and rl_wd_run first runs the controller up to that time. DRQ and
 * INTRQ are reported through callbacks at the time they change, so a DMA
 * chip (the Atari ST's) can take each byte as it comes; a CPU polling the
 * status register sees the same lines. rl_wd_next_event bounds a run of
 * lifted code: no line changes before it.
 *
 * Sources: Western Digital FD179X-02 Floppy Disk Formatter/Controller
 * Family data sheet (FD1791 to FD1797: commands, status bits, step rates,
 * 15 ms head settle, 5-revolution ID search); Western Digital WD177X-00
 * Floppy Disk Formatter/Controller data sheet (WD1770, WD1772, WD1773:
 * motor-on with 6-revolution spin-up and 9-revolution spin-down, the h
 * flag, the digital data separator); Western Digital FD1771 A/B-01 data
 * sheet (single density, the inverted bus, its data mark types); Fujitsu
 * MB8876A/MB8877A data sheet (FD1793 compatible, side compare). Proven
 * against MAME's wd_fdc and compared with Hatari's WD1772 (measured on an
 * Atari 520 STF): check/oracle/mame/README.md (wd) and
 * check/oracle/hatari/README.md give the remaining error per model.
 */
#ifndef RELIFT_CHIPS_WD_H
#define RELIFT_CHIPS_WD_H

#include "floppy.h"

typedef enum {
    RL_WD_FD1771,
    RL_WD_FD1781,
    RL_WD_FD1791,
    RL_WD_FD1792,
    RL_WD_FD1793,
    RL_WD_FD1794,
    RL_WD_FD1795,
    RL_WD_FD1797,
    RL_WD_KR1818VG93,
    RL_WD_MB8866,
    RL_WD_MB8876,
    RL_WD_MB8877,
    RL_WD_FD1761,
    RL_WD_FD1763,
    RL_WD_FD1765,
    RL_WD_FD1767,
    RL_WD_WD2791,
    RL_WD_WD2793,
    RL_WD_WD2795,
    RL_WD_WD2797,
    RL_WD_WD1770,
    RL_WD_WD1772,
    RL_WD_WD1773,
} rl_wd_model;

enum {
    RL_WD_STATUS = 0,
    RL_WD_COMMAND = 0,
    RL_WD_TRACK = 1,
    RL_WD_SECTOR = 2,
    RL_WD_DATA = 3,
};

typedef void (*rl_wd_line_fn)(void *user, uint64_t ns, bool level);

/** A controller. Fields are private to wd.c. */
typedef struct rl_wd rl_wd;

/**
 * Make a controller of a model with its input clock in Hz (1 MHz for the
 * 5.25" FD179x, 2 MHz for 8" or the TRS-80 Model I's FD1771 at 1 MHz, 8 MHz
 * for the WD177x). Returns NULL when out of memory.
 */
rl_wd *rl_wd_new(rl_wd_model model, uint32_t clock_hz, uint64_t seed);
void rl_wd_free(rl_wd *w);
/** Master reset (MR line). */
void rl_wd_reset(rl_wd *w, uint64_t ns);
/** DRQ and INTRQ change callbacks (either may be NULL); a callback must not
 * call back into this controller. */
void rl_wd_callbacks(rl_wd *w, rl_wd_line_fn drq, rl_wd_line_fn intrq, void *user);

/** Change the input clock while running (a board switching data rates,
 * the FM Towns' MB8877 between 2HD and 2DD). */
void rl_wd_set_clock(rl_wd *w, uint64_t ns, uint32_t clock_hz);
/** Connect the selected drive, one of up to four on the cable (NULL: none
 * selected). Motor lines of unselected drives stay the board's to drive. */
void rl_wd_set_drive(rl_wd *w, uint64_t ns, rl_floppy_drive *d);
/** Side select from the board (models without a side output). */
void rl_wd_set_side(rl_wd *w, uint64_t ns, unsigned side);
/** DDEN: true selects FM (single density) on models with both. */
void rl_wd_set_single_density(rl_wd *w, uint64_t ns, bool fm);
/** Enable the board's Ready line for models that sample it (default on). */
void rl_wd_set_ready_line(rl_wd *w, uint64_t ns, bool force_ready);
/** HLT (head load timing) input for models with head load (default high). */
void rl_wd_set_hlt(rl_wd *w, uint64_t ns, bool level);

/** Register read and write, reg 0-3 as above. */
uint8_t rl_wd_read(rl_wd *w, uint64_t ns, unsigned reg);
void rl_wd_write(rl_wd *w, uint64_t ns, unsigned reg, uint8_t value);
/** The same at a time in picoseconds, for a bus whose accesses fall between
 * nanoseconds (an oracle replaying another emulator's exact times). */
uint8_t rl_wd_read_ps(rl_wd *w, uint64_t ps, unsigned reg);
void rl_wd_write_ps(rl_wd *w, uint64_t ps, unsigned reg, uint8_t value);
/** Read a register without side effects (debugger, save states). */
uint8_t rl_wd_peek(const rl_wd *w, unsigned reg);

/** Run to ns. */
void rl_wd_run(rl_wd *w, uint64_t ns);
bool rl_wd_drq(rl_wd *w, uint64_t ns);
bool rl_wd_intrq(rl_wd *w, uint64_t ns);
/** Motor-on output of the WD177x (also returned for drive wiring). */
bool rl_wd_motor(rl_wd *w, uint64_t ns);
/** Head-load output of models that have one. */
bool rl_wd_head_load(rl_wd *w, uint64_t ns);
/** The earliest time after ns at which DRQ, INTRQ, motor or head load
 * may change, UINT64_MAX when idle. */
uint64_t rl_wd_next_event(rl_wd *w, uint64_t ns);

/** Size of a saved state, and save and restore (the drive is not saved). */
size_t rl_wd_state_size(void);
void rl_wd_save(const rl_wd *w, uint8_t *out);
bool rl_wd_load(rl_wd *w, const uint8_t *in, size_t len);

#endif
