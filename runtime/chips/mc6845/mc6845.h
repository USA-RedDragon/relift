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
 * done here as the datasheet describes it. Zeroed state selects the HD6845S;
 * other variants are selected by a type field of the state added without
 * changing these calls.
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
/** @brief Runs every event up to tick until. */
void rl_mc6845_catch_up(rl_mc6845 *c, uint64_t until);
/** @brief Sets the character clock: div ticks per character. */
void rl_mc6845_set_div(rl_mc6845 *c, uint64_t time, uint8_t div);
/** @brief Writes the address register (low 5 bits). */
void rl_mc6845_write_addr(rl_mc6845 *c, uint64_t time, uint8_t data);
/** @brief Writes the selected register. */
void rl_mc6845_write_reg(rl_mc6845 *c, uint64_t time, uint8_t data);
/** @brief Reads the selected register (R12 to R17 readable, the rest 0). */
uint8_t rl_mc6845_read_reg(rl_mc6845 *c, uint64_t time);
/** @brief The status register read (the HD6845S has none: 0). */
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
