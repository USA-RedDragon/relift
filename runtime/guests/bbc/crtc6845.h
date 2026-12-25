/**
 * @file crtc6845.h
 * @brief The Hitachi HD6845S CRT controller of the BBC Micro: registers R0 to
 * R17, the horizontal character counter, the vertical row and raster
 * counters, the sync widths, interlace modes (R8 bits 0-1, with the
 * sync-and-video mode stepping rasters by two and alternating fields),
 * display enable and cursor skew (R8 bits 4-7), the cursor with its blink
 * rates, the light pen latch, and the DE, CURSOR, HSYNC and VSYNC outputs.
 *
 * Time is in cycles of the 2 MHz CPU clock, counted from reset. The
 * character clock is 1 MHz or 2 MHz, chosen by the video ULA: one character
 * takes div CPU cycles, div being 2 or 1. Each call catches the chip up to
 * the given time, then acts. A scanline is the unit the video ULA draws, so
 * the chip calls on_line when a line starts, with what the ULA needs to
 * fetch and draw it.
 *
 * Ported from MAME src/devices/video/mc6845.cpp (BSD-3-Clause, see the NOTICE
 * of this directory): its timers become expiry times fired in order by the
 * catch-up loop. MAME's TODO for the HD6845S, interlace and video mode, is
 * done here as the datasheet describes it.
 */
#ifndef RELIFT_BBC_CRTC6845_H
#define RELIFT_BBC_CRTC6845_H

#include <stdbool.h>
#include <stdint.h>

/** @brief The time of an event that is not scheduled. */
#define BBC_CRTC_NEVER UINT64_MAX

/** @brief What the chip hands the video ULA when a scanline starts. */
typedef struct bbc_crtc_line {
    /** @brief CPU cycle the line starts at. */
    uint64_t time;
    /** @brief MA of the first character of the line (before any ULA wrap). */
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
} bbc_crtc_line;

/** @brief Everything a save state holds. */
typedef struct bbc_crtc_state {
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
} bbc_crtc_state;

/** @brief The device and its hooks. Every hook is optional. */
typedef struct bbc_crtc {
    bbc_crtc_state s;
    void *ctx;
    void (*on_line)(void *ctx, const bbc_crtc_line *line);
    void (*out_de)(void *ctx, uint64_t time, bool level);
    void (*out_cursor)(void *ctx, uint64_t time, bool level);
    void (*out_hsync)(void *ctx, uint64_t time, bool level);
    void (*out_vsync)(void *ctx, uint64_t time, bool level);
} bbc_crtc;

/**
 * @brief Power on: registers as MAME starts them (R0 255, R4 127, R9 31, the
 * rest 0), nothing displayed until the display registers are valid, 1 MHz
 * character clock, field alternation on.
 */
void bbc_crtc_reset(bbc_crtc *c);
/** @brief Runs every event up to CPU cycle until. */
void bbc_crtc_catch_up(bbc_crtc *c, uint64_t until);
/** @brief Sets the character clock: div CPU cycles per character (2 is 1 MHz, 1 is 2 MHz). */
void bbc_crtc_set_div(bbc_crtc *c, uint64_t time, uint8_t div);
/** @brief Writes the address register (low 5 bits). */
void bbc_crtc_write_addr(bbc_crtc *c, uint64_t time, uint8_t data);
/** @brief Writes the selected register. */
void bbc_crtc_write_reg(bbc_crtc *c, uint64_t time, uint8_t data);
/** @brief Reads the selected register (R12 to R17 readable, the rest 0). */
uint8_t bbc_crtc_read_reg(bbc_crtc *c, uint64_t time);
/** @brief The status register read (the HD6845S has none: 0). */
uint8_t bbc_crtc_read_status(bbc_crtc *c, uint64_t time);
/** @brief Light pen input: a rising edge latches MA of the next character into R16 and R17. */
void bbc_crtc_lpen(bbc_crtc *c, uint64_t time, bool level);
/** @brief MA at time. */
uint16_t bbc_crtc_ma(bbc_crtc *c, uint64_t time);
/** @brief RA at time. */
uint8_t bbc_crtc_ra(bbc_crtc *c, uint64_t time);
/** @brief The next scheduled event's CPU cycle, or BBC_CRTC_NEVER. */
uint64_t bbc_crtc_next_event(const bbc_crtc *c);
/** @brief Scanlines in the frame the registers describe (R4 + 1 rows of R9 + 1 rasters, plus R5). */
unsigned bbc_crtc_frame_lines(const bbc_crtc *c);

#endif
