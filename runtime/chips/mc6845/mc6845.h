/**
 * @file mc6845.h
 * @brief The Motorola MC6845 CRT controller family (HD6845S variant): registers
 * R0 to R17, the horizontal character counter, the vertical row and raster
 * counters, the sync widths, interlace modes (R8 bits 0-1, with the
 * sync-and-video mode stepping rasters by two and alternating fields),
 * display enable and cursor skew (R8 bits 4-7), the cursor with its blink
 * rates, the light pen latch, and the DE, CURSOR, HSYNC and VSYNC outputs.
 *
 * Time is a count of caller-chosen ticks from reset. The chip runs on the
 * character clock: one character takes div ticks. With div 1, the reset
 * default, time is counted in character clocks; a host whose clock is faster
 * counts its own ticks and sets div to the ticks per character, and may change
 * it while running. Each call catches the chip up to the given time, then
 * acts. A scanline is the unit a video generator draws, so the chip calls
 * on_line when a line starts, with what the generator needs to fetch and draw
 * it.
 *
 * Ported from MAME src/devices/video/mc6845.cpp (BSD-3-Clause, see the NOTICE
 * of this directory): its timers become expiry times fired in order by the
 * catch-up loop. MAME's TODO for the HD6845S, interlace and video mode, is
 * done here as the datasheet describes it. Zeroed state selects the HD6845S
 * exactly as the BBC Micro uses it.
 *
 * The five CRTCs of the Amstrad CPC are selected with rl_mc6845_set_type
 * after reset (RL_MC6845_TYPE_0 to RL_MC6845_TYPE_4). A chip that never had a
 * type set behaves as before, so the BBC is unchanged. A set type starts the
 * chip at once whatever R1 and R6 hold, and models as a CPC program sees it:
 *  - register read-back: R12 to R17 on type 0, R14 to R17 on types 1 and 2
 *    (the rest read 0, R31 reads 0xFF on type 1), the 3-bit register table
 *    of types 3 and 4 (R16, R17, the R10 and R11 status registers, R12 to
 *    R15); port &BExx reads as the type 1 status register (bit 6 light pen
 *    strobe until R16 or R17 is read, bit 5 vertical blanking), as the read
 *    port on types 3 and 4 and as an open bus (0xFF) on types 0 and 2;
 *  - R8: bits 7 to 2 ignored on types 1 and 2 (no skew), bits 3 and 2 on
 *    types 0, 3 and 4;
 *  - R3: vertical sync width fixed at 16 lines on types 1 and 2; an HSYNC
 *    width of 0 means no HSYNC on types 0 and 1 and 16 characters on types 2
 *    to 4; HSYNC one character later on types 3 and 4;
 *  - R0: a write during a line makes the counter run on to 255 and wrap
 *    before it meets the new value on types 0 to 2, and ends the line at
 *    once on types 3 and 4;
 *  - R9: a value below the raster counter makes it run to 31 and wrap on
 *    types 0 to 2, and ends the row on the next line on types 3 and 4;
 *  - R5 and vertical adjustment: types 3 and 4 keep the row counter and the
 *    display address during the adjustment lines, so R7 cannot match a row
 *    past R4, and a value of R5 below the line count ends it at once; types
 *    0 to 2 count the adjustment as extra rows;
 *  - R6: a write equal to the current row ends the display at the next line
 *    on types 0 to 2; types 3 and 4 only compare at the start of a row;
 *  - R12 and R13: taken at the start of the frame, and on type 1 also
 *    reloaded at every raster of the first row.
 * Type 0 differs from the zeroed (BBC) HD6845S in these modelled ways only:
 * the chip starts at once and an HSYNC width of 0 gives no HSYNC (the BBC
 * chip gives 16).
 * Left out (not modelled for any type): the interline border character when
 * R1 > R0, the R1 = 0 and R6 = 0 border conflicts, contiguous HSYNCs, the R5
 * rupture bug and R4 = 0 overflow of type 1, blocked and ghost VSYNC,
 * mid-VSYNC, VSC and HSC overflow, VSYNC starting on a character other than
 * the first of a line on types 3 and 4, the interlace differences of type 2
 * and the extra interlace line in interlace sync mode, writes to R4 and R9 on
 * the last line of a frame (types 0 and 2) and the C0 < 2 and C0 = R0 timing
 * of R9 and R5 writes, the MA' capture of type 2, R12 and R13 timing within
 * the last line of a frame, the R10 status bits 5 and 7 and the phase of the
 * R11 16-frame timer, and the unlock sequence and registers of the CPC+ ASIC.
 *
 * Sources of the type facts (facts only, no code): the CPCWiki CRTC page
 * (https://www.cpcwiki.eu/index.php/CRTC, Wayback copy of 2025-01-02, oldid
 * 121097) and the CPC CRTC Compendium V1.8 by Longshot (Logon System, CC
 * BY-NC-ND 4.0; chapters 5, 10, 11 and 21 read for facts, no text copied).
 * The model works per scanline: R4, R5, R6 and R9 are compared at line starts,
 * and R0 retimes the line in progress.
 */
#ifndef RELIFT_CHIPS_MC6845_H
#define RELIFT_CHIPS_MC6845_H

#include <stdbool.h>
#include <stdint.h>

/** @brief The time of an event that is not scheduled. */
#define RL_MC6845_NEVER UINT64_MAX

/** @brief What the chip hands the video generator when a scanline starts. */
typedef struct rl_mc6845_line {
    /** @brief Tick the line starts at. */
    uint64_t time;
    /** @brief MA of the first character of the line (before any wrap the host applies). */
    uint16_t ma;
    /** @brief RA, the raster address within the character row. */
    uint8_t ra;
    /** @brief True when the line is inside the displayed rows (DE rises on it). */
    bool display;
    /** @brief Characters displayed (R1). */
    uint8_t chars;
    /** @brief Offset of the cursor from the first character, or -1 when the line has none. */
    int16_t cursor_x;
    /** @brief True on the first line of a frame. */
    bool frame_start;
    /** @brief VSYNC level after this line started. */
    bool vsync;
} rl_mc6845_line;

/** @brief CPC type 0: Hitachi HD6845S, UMC UM6845. */
#define RL_MC6845_TYPE_0 0
/** @brief CPC type 1: UMC UM6845R. */
#define RL_MC6845_TYPE_1 1
/** @brief CPC type 2: Motorola MC6845. */
#define RL_MC6845_TYPE_2 2
/** @brief CPC type 3: Amstrad AMS40489, the CPC+ ASIC. */
#define RL_MC6845_TYPE_3 3
/** @brief CPC type 4: Amstrad AMS40226, the pre-ASIC. */
#define RL_MC6845_TYPE_4 4

/** @brief Everything a save state holds. */
typedef struct rl_mc6845_state {
    uint64_t now;
    uint8_t div;
    uint8_t addr;
    uint8_t htotal, hdisp, hsync_pos, sync_width;
    uint8_t vtotal, vadj, vdisp, vsync_pos;
    uint8_t mode, max_ras, cur_start, cur_end;
    uint16_t disp_start, cursor_addr, lp_addr;
    bool lp_latched;
    bool interlace_fields;
    bool de, hsync, vsync, cur;
    bool line_enable_ff, vsync_ff, adjust_active, row_end, cursor_state, started;
    uint8_t vsync_width_counter, adjust_counter, line_counter, raster, field, cursor_blink;
    uint16_t line_address;
    int16_t cursor_x;
    uint64_t line_start;
    uint64_t line_expire, de_on_expire, de_off_expire, cur_on_expire, cur_off_expire;
    uint64_t hsync_on_expire, hsync_off_expire, lp_expire;
    bool cpc;
    uint8_t type;
} rl_mc6845_state;

/** @brief The device and its hooks. Every hook is optional. */
typedef struct rl_mc6845 {
    rl_mc6845_state s;
    void *ctx;
    void (*on_line)(void *ctx, const rl_mc6845_line *line);
    void (*out_de)(void *ctx, uint64_t time, bool level);
    void (*out_cursor)(void *ctx, uint64_t time, bool level);
    void (*out_hsync)(void *ctx, uint64_t time, bool level);
    void (*out_vsync)(void *ctx, uint64_t time, bool level);
} rl_mc6845;

/**
 * @brief Power on: registers as MAME starts them (R0 255, R4 127, R9 31, the
 * rest 0), nothing displayed until the display registers are valid, one tick
 * per character, field alternation on.
 */
void rl_mc6845_reset(rl_mc6845 *c);
/**
 * @brief Selects a CPC CRTC type (RL_MC6845_TYPE_0 to RL_MC6845_TYPE_4) after
 * reset. From then on the chip runs as the CPC CRTCs do: it starts at once
 * whatever R1 and R6 hold. Values above 4 are treated as 4.
 */
void rl_mc6845_set_type(rl_mc6845 *c, uint64_t time, uint8_t type);
/** @brief Runs every event up to tick until. */
void rl_mc6845_catch_up(rl_mc6845 *c, uint64_t until);
/** @brief Sets the character clock: div ticks per character. */
void rl_mc6845_set_div(rl_mc6845 *c, uint64_t time, uint8_t div);
/** @brief Writes the address register (low 5 bits). */
void rl_mc6845_write_addr(rl_mc6845 *c, uint64_t time, uint8_t data);
/** @brief Writes the selected register. */
void rl_mc6845_write_reg(rl_mc6845 *c, uint64_t time, uint8_t data);
/** @brief Reads the selected register (by default R12 to R17 readable, the rest 0; see rl_mc6845_set_type). */
uint8_t rl_mc6845_read_reg(rl_mc6845 *c, uint64_t time);
/** @brief The status register read at port &BExx (the HD6845S has none: 0; CPC types differ). */
uint8_t rl_mc6845_read_status(rl_mc6845 *c, uint64_t time);
/** @brief Light pen input: a rising edge latches MA of the next character into R16 and R17. */
void rl_mc6845_lpen(rl_mc6845 *c, uint64_t time, bool level);
/** @brief MA at time. */
uint16_t rl_mc6845_ma(rl_mc6845 *c, uint64_t time);
/** @brief RA at time. */
uint8_t rl_mc6845_ra(rl_mc6845 *c, uint64_t time);
/** @brief The next scheduled event's tick, or RL_MC6845_NEVER. */
uint64_t rl_mc6845_next_event(const rl_mc6845 *c);
/** @brief Scanlines in the frame the registers describe (R4 + 1 rows of R9 + 1 rasters, plus R5). */
unsigned rl_mc6845_frame_lines(const rl_mc6845 *c);

#endif
