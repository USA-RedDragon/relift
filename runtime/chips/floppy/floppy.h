/**
 * @file floppy.h
 * @brief Floppy disks and drives shared by every floppy controller
 * (runtime/chips/wd, runtime/chips/upd765): a disk whose tracks are either
 * flux cell streams or sector lists, and a drive that spins it, steps its
 * head and gives the controller the next flux transition, index, ready,
 * track 0 and write protect.
 *
 * Cells follow MAME (src/lib/formats/flopimg.h, imagedev/floppy.cpp,
 * BSD-3-Clause, see NOTICE): one revolution is RL_FLOPPY_ROTATION units
 * whatever the speed; a cell is a position in the low 28 bits and a kind in
 * the top 4: a flux transition (MG_F), the start of an unmagnetized zone
 * (MG_N, reads as random transitions, new on every revolution), the start
 * of a damaged zone (MG_D, random and not writable) or the end of either
 * (MG_E).
 *
 * A track is one of:
 * - unformatted (RL_FLOPPY_TRACK_NONE): no flux at all;
 * - cells: a stream as above (DMK, STX raw-only tracks, anything already
 *   flux-level);
 * - sectors: a list of sectors in order around the track (EDSK, STX, JV3,
 *   MGT, D88, raw sector images). Each sector carries its own ID field (C,
 *   H, R, N as recorded, which may differ from the physical track and may
 *   repeat on one track), stored data whose length may differ from 128 << N,
 *   flags (ID CRC error, data CRC error, deleted data mark, no data mark,
 *   no ID mark, FM on an MFM track), the raw ST1 and ST2 bytes an EDSK
 *   recorded (kept for write-back; behaviour comes from the cells), weak
 *   data as several copies that rotate one per revolution or as a fuzzy
 *   mask whose set bits read random on every revolution, a position of its
 *   ID mark in data bits from the index (Pasti's unit) or -1, and a read
 *   time in 1/16384 of the nominal byte time. The track has its encoding,
 *   cell length in rotation units, gaps and filler, and optionally the raw
 *   bytes Read Track returns with the offset of the first sync.
 *   A sector track with count 0 is formatted and blank: gaps only, no ID
 *   mark, so Read ID or Read Address finds none. That differs from an
 *   unformatted track, which has no flux.
 *
 * rl_floppy_render turns a sector track into cells, once per revolution
 * when it has weak data. With a raw Read Track image the cells come from
 * the raw bytes (gaps, syncs, sector placement) with the sectors' data,
 * fuzzy bits and timing laid over them, as MAME's
 * wd_generate_track_from_sectors_and_track does, so Read Address, gap
 * timing and Read Track agree. Without one the sectors are laid out with
 * the gaps; when they overflow the nominal track length the gaps shrink to
 * their minimum first, then that track's cell length shrinks so every
 * sector stays readable. A data field that runs past the index is cut at
 * the index and does not wrap.
 *
 * Writes turn a track into cells; rl_floppy_track_sectors decodes cells
 * back into sectors for write-back to the original format.
 *
 * Time: every call takes the time in nanoseconds since machine reset,
 * monotonic, in steps of any size (a +3 at 3,546,900 Hz steps unevenly).
 * The drive catches its motor and head up to each call. Results are integer,
 * seeded and the same on every host. A drive keeps its rotation phase while
 * its motor is off (MAME's stopped position) and is ready two index pulses
 * after the motor starts, counting one it stopped on; a revolution is
 * 60 / rpm s exactly, where MAME's is 2.98 ns longer at 300 rpm.
 *
 * Drives: 300 rpm 5.25" and 3.5" DD drives with 2 ms index pulses (MAME;
 * Hatari measured 3.71 ms on an Atari STF drive, 1.5 to 4 ms across
 * drives). Proven with runtime/chips/wd against MAME's floppy_image_device
 * (check/oracle/mame/README.md, wd section).
 */
#ifndef RELIFT_CHIPS_FLOPPY_H
#define RELIFT_CHIPS_FLOPPY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RL_FLOPPY_ROTATION 200000000u
#define RL_FLOPPY_POS_MASK 0x0FFFFFFFu
#define RL_FLOPPY_MG_MASK 0xF0000000u
#define RL_FLOPPY_MG_F 0x00000000u
#define RL_FLOPPY_MG_N 0x10000000u
#define RL_FLOPPY_MG_D 0x20000000u
#define RL_FLOPPY_MG_E 0x30000000u
#define RL_FLOPPY_MAX_CYLINDERS 86
#define RL_FLOPPY_MAX_HEADS 2

#define RL_FLOPPY_ID_CRC 0x01u
#define RL_FLOPPY_DATA_CRC 0x02u
#define RL_FLOPPY_DELETED 0x04u
#define RL_FLOPPY_NO_DAM 0x08u
#define RL_FLOPPY_NO_IDAM 0x10u
#define RL_FLOPPY_SECTOR_FM 0x20u

#define RL_FLOPPY_RATE_250 0x01u
#define RL_FLOPPY_RATE_300 0x02u
#define RL_FLOPPY_RATE_500 0x04u
#define RL_FLOPPY_RATE_1000 0x08u

typedef enum { RL_FLOPPY_FM = 0, RL_FLOPPY_MFM = 1 } rl_floppy_encoding;

/** One sector of a sector-list track. data holds copies * length bytes,
 * copy after copy; fuzzy, when not NULL, holds length mask bytes;
 * position is the ID mark's distance from the index in data bits, or -1;
 * read_time is 0 for nominal. */
typedef struct {
    uint8_t c, h, r, n;
    uint8_t flags;
    uint8_t copies;
    uint8_t st1, st2;
    uint16_t read_time;
    int32_t position;
    uint32_t length;
    const uint8_t *data;
    const uint8_t *fuzzy;
} rl_floppy_sector;

/** A sector-list track. cell is the length of one cell in rotation units
 * (2000 for MFM double density at 300 rpm, 1200 for PC-98 2HD at 360 rpm).
 * raw, when not NULL, is what Read Track returns, its first sync raw_sync
 * bytes in. */
typedef struct {
    rl_floppy_encoding encoding;
    uint32_t cell;
    uint16_t gap4a, gap1, gap2, gap3;
    uint8_t filler;
    uint16_t count;
    rl_floppy_sector *sectors;
    const uint8_t *raw;
    uint32_t raw_len;
    uint32_t raw_sync;
} rl_floppy_sector_track;

typedef enum {
    RL_FLOPPY_TRACK_NONE = 0,
    RL_FLOPPY_TRACK_CELLS = 1,
    RL_FLOPPY_TRACK_SECTORS = 2,
} rl_floppy_track_kind;

/** One track of one side. For a sector track, cells holds the render of
 * revolution render_rev. */
typedef struct {
    rl_floppy_track_kind kind;
    uint32_t *cells;
    uint32_t count;
    uint32_t capacity;
    uint32_t write_splice;
    rl_floppy_sector_track sec;
    uint64_t render_rev;
    bool render_valid;
    bool dirty;
} rl_floppy_track;

typedef enum {
    RL_FLOPPY_FORM_3_5 = 0,
    RL_FLOPPY_FORM_5_25 = 1,
    RL_FLOPPY_FORM_8 = 2,
    RL_FLOPPY_FORM_3 = 3,
} rl_floppy_form;

/** A disk: cylinders x heads tracks, head fastest; rpm is the speed the
 * media was written at. The image owns every buffer its tracks point to. */
typedef struct {
    uint16_t cylinders;
    uint8_t heads;
    rl_floppy_form form;
    uint16_t rpm;
    bool write_protected;
    rl_floppy_track *tracks;
    uint8_t *arena;
    size_t arena_len;
} rl_floppy_image;

/** Load an RLFLOPPY file (floppy_file.md). Returns false, image left empty,
 * on a bad magic or version, a range outside the bytes, unsorted cells or a
 * zero cell length. */
bool rl_floppy_image_load(rl_floppy_image *img, const uint8_t *bytes, size_t len);
/** Bytes rl_floppy_image_save needs. */
size_t rl_floppy_image_size(const rl_floppy_image *img);
/** Write the image as RLFLOPPY (written tracks as cells, untouched sector
 * tracks as sectors); returns bytes written, 0 if out is short. */
size_t rl_floppy_image_save(const rl_floppy_image *img, uint8_t *out, size_t len);
/** Bytes and save of only the dirty tracks, for save states; load applies
 * them over an image loaded from the same file. */
size_t rl_floppy_image_dirty_size(const rl_floppy_image *img);
size_t rl_floppy_image_dirty_save(const rl_floppy_image *img, uint8_t *out, size_t len);
bool rl_floppy_image_dirty_load(rl_floppy_image *img, const uint8_t *in, size_t len);
void rl_floppy_image_free(rl_floppy_image *img);
/** The track at cylinder and head, or NULL outside the image. */
rl_floppy_track *rl_floppy_image_track(rl_floppy_image *img, unsigned cylinder, unsigned head);
/** The cells of a track for revolution rev (renders a sector track);
 * count gets the cell count. */
const uint32_t *rl_floppy_render(rl_floppy_track *t, uint64_t rev, uint64_t seed, uint32_t *count);
/** Decode a cell track into sectors for write-back: fills up to max
 * sectors, their data copied into buf; returns the sector count. */
unsigned rl_floppy_track_sectors(rl_floppy_track *t, rl_floppy_encoding enc, uint32_t cell, rl_floppy_sector *out,
                                 unsigned max, uint8_t *buf, size_t buf_len);

/** Drive mechanics. rates is a mask of RL_FLOPPY_RATE_* the drive reads;
 * rpm2 is a second speed for dual-speed (3-mode) drives, or 0. */
typedef struct {
    rl_floppy_form form;
    uint8_t max_cylinders;
    uint8_t heads;
    uint16_t rpm;
    uint16_t rpm2;
    uint8_t rates;
    uint8_t spin_up_revolutions;
    uint32_t settle_ns;
} rl_floppy_drive_type;

extern const rl_floppy_drive_type rl_floppy_35_dd;
extern const rl_floppy_drive_type rl_floppy_35_hd;
/** 3.5" HD switching 300/360 rpm (rl_floppy_rpm_w), for 2DD, 1.44 MB and
 * 1.2 MB 2HD in one drive. */
extern const rl_floppy_drive_type rl_floppy_35_hd_3mode;
extern const rl_floppy_drive_type rl_floppy_525_ss40;
extern const rl_floppy_drive_type rl_floppy_525_ds40;
extern const rl_floppy_drive_type rl_floppy_525_ds80;
extern const rl_floppy_drive_type rl_floppy_525_hd;
/** 3" single-sided, 42 cylinders (tracks 40-41 hold copy protections). */
extern const rl_floppy_drive_type rl_floppy_3_ss40;
extern const rl_floppy_drive_type rl_floppy_3_ds40;

/** Index pulse edge or ready change at ns. Must not call back into the
 * drive. */
typedef void (*rl_floppy_line_fn)(void *user, uint64_t ns, bool level);

/** A drive: motor, head, side, speed and the inserted disk (not owned).
 * Fields are read-only outside drive.c. */
typedef struct {
    const rl_floppy_drive_type *type;
    rl_floppy_image *disk;
    uint64_t now, rev_start, rev_ns, rev;
    uint32_t revs_since_motor;
    uint16_t rpm;
    bool motor, ready, index, dir_in, step_level;
    uint8_t cylinder, side;
    bool writing;
    uint64_t write_from;
    uint32_t *write_buf;
    uint32_t write_count, write_cap;
    uint64_t seed;
    rl_floppy_line_fn on_index, on_ready;
    void *user;
    uint32_t stopped_pos;
    uint32_t span_ns;
    uint16_t rev_frac, start_frac;
} rl_floppy_drive;

void rl_floppy_drive_init(rl_floppy_drive *d, const rl_floppy_drive_type *type, uint64_t seed);
/** Insert a disk; a disk already in is ejected first. */
void rl_floppy_drive_insert(rl_floppy_drive *d, uint64_t ns, rl_floppy_image *disk);
/** Remove the disk. */
void rl_floppy_drive_eject(rl_floppy_drive *d, uint64_t ns);
void rl_floppy_drive_callbacks(rl_floppy_drive *d, rl_floppy_line_fn on_index, rl_floppy_line_fn on_ready, void *user);
void rl_floppy_drive_free(rl_floppy_drive *d);

/** Motor on or off. Works whether or not a controller selects the drive
 * (a shared motor line drives every drive on the cable). Ready after
 * spin_up_revolutions with a disk in. */
void rl_floppy_mon_w(rl_floppy_drive *d, uint64_t ns, bool on);
/** Step direction: true is towards the hub (higher cylinders). */
void rl_floppy_dir_w(rl_floppy_drive *d, uint64_t ns, bool in);
/** STEP line level (true high). The head moves one cylinder on the
 * falling edge, high to low, and stops at 0 and max_cylinders - 1. */
void rl_floppy_stp_w(rl_floppy_drive *d, uint64_t ns, bool level);
/** Select the side (0 or 1); a one-sided drive stays on side 0. */
void rl_floppy_ss_w(rl_floppy_drive *d, uint64_t ns, unsigned side);
/** Spindle speed for dual-speed drives (rpm or rpm2 of its type); the
 * revolution keeps RL_FLOPPY_ROTATION units, so its time changes. */
void rl_floppy_rpm_w(rl_floppy_drive *d, uint64_t ns, uint16_t rpm);

bool rl_floppy_ready_r(rl_floppy_drive *d, uint64_t ns);
bool rl_floppy_idx_r(rl_floppy_drive *d, uint64_t ns);
bool rl_floppy_trk00_r(rl_floppy_drive *d, uint64_t ns);
/** Write protected, or true with no disk in. */
bool rl_floppy_wpt_r(rl_floppy_drive *d, uint64_t ns);
bool rl_floppy_twosid_r(rl_floppy_drive *d, uint64_t ns);
unsigned rl_floppy_cylinder(const rl_floppy_drive *d);

/** Exact timing for checking against another drive model: a revolution
 * lasts rev_ps picoseconds (rev_ns and the rev_frac picoseconds after it)
 * and its 200,000,000 positions span span_ns from its start, or the whole
 * revolution with span_ns 0 (MAME at 300 rpm turns in 200,000,002,980 ps
 * and places positions 1 ns apart: span_ns 200,000,000). The rotation's
 * phase at ns is kept; a speed change with rl_floppy_rpm_w returns to
 * the nominal timing.
 * Without it the drive's times are whole nanoseconds and every result is
 * as before. */
void rl_floppy_drive_set_timing(rl_floppy_drive *d, uint64_t ns, uint64_t rev_ps, uint32_t span_ns);

/** Next index pulse at or after ns, UINT64_MAX if not turning. */
uint64_t rl_floppy_next_index(rl_floppy_drive *d, uint64_t ns);
/** Next flux transition after ns under the head, UINT64_MAX if none. */
uint64_t rl_floppy_next_transition(rl_floppy_drive *d, uint64_t ns);
/** The same in picoseconds: the next transition after ps (whole
 * nanoseconds unless rl_floppy_drive_set_timing gave exact timing) and the
 * next index pulse at or after ps. */
uint64_t rl_floppy_next_transition_ps(rl_floppy_drive *d, uint64_t ps);
uint64_t rl_floppy_next_index_ps(rl_floppy_drive *d, uint64_t ps);
/** The current track's raw Read Track bytes, its length and sync offset,
 * or NULL. */
const uint8_t *rl_floppy_raw_track(rl_floppy_drive *d, uint32_t *len, uint32_t *sync);

void rl_floppy_write_start(rl_floppy_drive *d, uint64_t ns);
void rl_floppy_write_flux(rl_floppy_drive *d, uint64_t ns);
/** A flux transition at ps picoseconds: whole nanoseconds unless
 * rl_floppy_drive_set_timing gave exact timing, when it lands on the
 * nearest position. */
void rl_floppy_write_flux_ps(rl_floppy_drive *d, uint64_t ps);
void rl_floppy_write_end(rl_floppy_drive *d, uint64_t ns);

/** Drive save states: motor, revolutions since motor on, rotation phase,
 * speed, cylinder, side, step and direction levels, a write in progress
 * and the seed. The disk's dirty tracks are saved with
 * rl_floppy_image_dirty_save. */
size_t rl_floppy_drive_state_size(void);
void rl_floppy_drive_state_save(const rl_floppy_drive *d, uint8_t *out);
bool rl_floppy_drive_state_load(rl_floppy_drive *d, const uint8_t *in, size_t len);

#endif
