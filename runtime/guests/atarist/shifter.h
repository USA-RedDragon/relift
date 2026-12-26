/**
 * @file shifter.h
 * @brief The ST and STE Shifter: bitplane pixels from the words the MMU
 * fetched for a display line, the palette with each write placed at its
 * pixel, colour 0 in the borders, and the frame that results.
 *
 * Frames. A colour monitor frame is RL_SHIFTER_COLOR_W by
 * RL_SHIFTER_COLOR_H: 416 CPU clocks of each of 276 lines, two pixels a
 * clock. Row 0 is the line RL_SHIFTER_TOP (29) lines above the first
 * display line; column 0 is the CPU clock 29 clocks before the MMU's first
 * video counter step of the line (line clock 31 at 50 Hz, 27 at 60 Hz), so
 * the display's 320 low or 640 medium resolution pixels fill columns 96 to
 * 735, a low resolution pixel two columns wide. A monochrome frame is
 * RL_SHIFTER_MONO_W by RL_SHIFTER_MONO_H, the display lines only. Rows past
 * the end of a shorter frame (a 60 Hz frame has 263 lines) stay black.
 *
 * Pixels are 12-bit levels 0x0RGB, 4 bits a gun: an ST colour v is level
 * 2v, an STE nibble n is ((n & 7) << 1) | (n >> 3), monochrome white is
 * 0x0FFF; rl_shifter_rgb gives 8 bits a gun as level * 17.
 *
 * Palette timing: a write whose bus cycle starts at CPU clock c shows from
 * column 2 (c - w) in low resolution and 2 (c - w) + 3 in medium, w the
 * clock of column 0, also when the write lands in the border. Proven
 * against Hatari 2.6.1 (unmodified) on synthetic programs that rewrite
 * colour 0 every 24 clocks: 0 pixels differ in a whole 50 Hz low and medium
 * frame (832 x 276) and in the 258 rows of a 60 Hz frame (Hatari leaves the
 * rows past the frame's end stale). On a monochrome monitor a pixel is
 * white when its bit differs from bit 0 of colour 0; a colour 0 write shows
 * from column 4 (c - w), w the first display clock. Hatari takes colour 0
 * once a frame on a monochrome monitor, so that position is not proven.
 */
#ifndef RELIFT_ATARIST_SHIFTER_H
#define RELIFT_ATARIST_SHIFTER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RL_SHIFTER_COLOR_W 832u
#define RL_SHIFTER_COLOR_H 276u
#define RL_SHIFTER_MONO_W 640u
#define RL_SHIFTER_MONO_H 400u
#define RL_SHIFTER_FB (RL_SHIFTER_COLOR_W * RL_SHIFTER_MONO_H)
#define RL_SHIFTER_TOP 29u
#define RL_SHIFTER_LEAD 29u
#define RL_SHIFTER_DISPLAY_COL 96u
#define RL_SHIFTER_EVENTS 512u

typedef struct rl_shifter_event {
    uint64_t cycle;
    uint8_t index;
    uint16_t value;
} rl_shifter_event;

/**
 * One line as the GLUE and MMU produced it. row is its frame row (see the
 * file doc), -1 for a line outside the frame; frame_start is set on the
 * first line of a frame (it finishes the frame before); w is the CPU clock
 * of column 0 (monochrome: of the first display pixel) and end the clock
 * the line ends at. data is the display words the MMU fetched (160 bytes,
 * 80 in monochrome), NULL on a line with no display. mode is the Shifter
 * resolution (0 low, 1 medium, 2 high).
 */
typedef struct rl_shifter_line {
    int row;
    bool frame_start;
    uint64_t w, end;
    const uint8_t *data;
    unsigned mode;
} rl_shifter_line;

typedef struct rl_shifter {
    bool mono, ste;
    uint16_t pal[16];
    rl_shifter_event ev[RL_SHIFTER_EVENTS];
    unsigned ev_n;
    uint16_t *fb[2];
    unsigned back;
    unsigned width, height;
    uint64_t frames;
} rl_shifter;

/** Allocates the two frames. False when out of memory. */
bool rl_shifter_init(rl_shifter *s, bool mono, bool ste);
void rl_shifter_free(rl_shifter *s);
/** Black palette, no pending writes, both frames black. */
void rl_shifter_reset(rl_shifter *s);
/** A palette write: register index (0-15) becomes value (already masked to the model) at CPU clock cycle. */
void rl_shifter_palette(rl_shifter *s, uint64_t cycle, unsigned index, uint16_t value);
/** Renders one line at its end, applying every palette write before l->end at its pixel. */
void rl_shifter_render(rl_shifter *s, const rl_shifter_line *l);
/** The last finished frame, with its size; NULL before the first. */
const uint16_t *rl_shifter_frame(const rl_shifter *s, unsigned *width, unsigned *height);
/** The level of an ST or STE palette word. */
uint16_t rl_shifter_level(uint16_t word);
/** 0x00RRGGBB of a level. */
uint32_t rl_shifter_rgb(uint16_t level);

size_t rl_shifter_state_size(const rl_shifter *s);
/** Palette and pending writes (not the frames) into out; returns the length, 0 when short. */
size_t rl_shifter_save(const rl_shifter *s, uint8_t *out, size_t len);
size_t rl_shifter_load(rl_shifter *s, const uint8_t *in, size_t len);

#endif
