/**
 * @file nick.h
 * @brief Nick, the Enterprise's video chip: the line parameter table
 * (base pointer on ports 82 and 83, 16-byte blocks of scanline count,
 * mode byte, margins, two data pointers and eight palette colours), VSYNC
 * lines, the PIXEL, LPIXEL, ATTRIBUTE, CH256, CH128 and CH64 modes in 2, 4,
 * 16 and 256 colours, the FIXBIAS (port 80) upper palette, the border
 * (port 81), and the VINT output. The walk follows MAME's nick.cpp (Curt
 * Coder, BSD-3-Clause, see NOTICE); colours follow the Nick Chip
 * Programmers Guide's formulas (section 12), which ep128emu (commit
 * 9054a7bc) also uses. The alternate colours follow the guide's sections 7
 * and 8 and, where they say nothing, ep128emu's output: in every mode and
 * colour depth ALTIND0 adds 4 to the palette index when bit 6 of the
 * character code (in PIXEL and LPIXEL modes, of the data byte) is set,
 * ALTIND1 adds 2 for bit 7, LSBALT clears bit 0 of the data byte and adds
 * 4 when it was set, MSBALT clears bit 7 and adds 2; 256-colour bytes take
 * no alternate colours. ATTRIBUTE in 4, 16 and 256 colours shows the top
 * 4, top 2 or the whole byte of the bitmap as 4, 8 or 16 pixel wide
 * pixels. check/oracle/ep128emu compares every scanline; the differences
 * left (margins outside slots 8-54, the first VSYNC line) are in
 * docs/coverage/enterprise/notes.tsv.
 *
 * Nick sees the 64K of video RAM (segments FC-FF) at its own addresses
 * 0000-FFFF. A scanline is 57 slots: 8 for the line parameter block, 46 for
 * display (slots 8-53) and 3 for refresh; the margins are slot numbers.
 * Each display slot is 16 pixels at Nick's full resolution (two PIXEL
 * bytes in 2 colours), so the frame is 46 x 16 = 736 pixels wide. Rows
 * count scanlines from the first line of a VSYNC mode line, 312 of them
 * (a normal table's frame), so the frame is 736 x 312 colour bytes.
 */
#ifndef RELIFT_NICK_H
#define RELIFT_NICK_H

#include <stdbool.h>
#include <stdint.h>

#define RL_NICK_SLOTS 57u
#define RL_NICK_FIRST_SLOT 8u
#define RL_NICK_DISPLAY_SLOTS 46u
#define RL_NICK_SLOT_PIXELS 16u
#define RL_NICK_LINE_T 256u
#define RL_NICK_FRAME_W (RL_NICK_DISPLAY_SLOTS * RL_NICK_SLOT_PIXELS)
#define RL_NICK_FRAME_H 312u

#define RL_NICK_MB_VINT 0x80u
#define RL_NICK_MB_VRES 0x10u
#define RL_NICK_MB_RELOAD 0x01u

enum {
    RL_NICK_VSYNC = 0,
    RL_NICK_PIXEL = 1,
    RL_NICK_ATTRIBUTE = 2,
    RL_NICK_CH256 = 3,
    RL_NICK_CH128 = 4,
    RL_NICK_CH64 = 5,
    RL_NICK_LPIXEL = 7,
};

enum {
    RL_NICK_2_COLOUR = 0,
    RL_NICK_4_COLOUR = 1,
    RL_NICK_16_COLOUR = 2,
    RL_NICK_256_COLOUR = 3,
};

typedef struct {
    uint8_t sc, mb, lm, rm;
    uint16_t ld1, ld2;
    uint8_t col[8];
} rl_nick_lpb;

typedef struct {
    const uint8_t *vram;
    uint8_t *frame;
    uint8_t fixbias, border, lpl, lph;
    uint8_t lpt_flags;
    uint16_t lpt_addr;
    uint16_t ld1, ld2;
    int lines_remaining;
    unsigned render_line;
    bool vsync;
    bool virq;
    uint64_t lines;
    rl_nick_lpb lpb;
} rl_nick;

/** Attach 64K of video RAM and a RL_NICK_FRAME_W x RL_NICK_FRAME_H frame
 * of colour bytes; registers take their power-on values. */
void rl_nick_init(rl_nick *n, const uint8_t *vram, uint8_t *frame);
void rl_nick_reset(rl_nick *n);
/** Port 80-83 writes (reg 0-3). */
void rl_nick_write(rl_nick *n, unsigned reg, uint8_t value);
/** Read the next line parameter block, draw one scanline, advance the
 * walk; returns the VIRQ level (VINT of this mode line). */
bool rl_nick_line(rl_nick *n);
/** RGB888 of a Nick colour byte. */
void rl_nick_colour(uint8_t colour, uint8_t rgb[3]);

#endif
