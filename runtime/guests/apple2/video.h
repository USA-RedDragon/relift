/**
 * @file video.h
 * @brief The Apple II family video: the scanner's address sequence (and with
 * it the floating bus), every display mode, and two color renderers.
 *
 * Relift's own code from the public Apple II Reference Manual, the Apple IIe
 * and IIc Technical Reference Manuals and Sather's "Understanding the Apple
 * II" (facts only).
 *
 * Scanner: a frame is 262 lines of 65 cycles from cycle 0 of the frame; the
 * horizontal counter H is 0 on cycle 0 of a line and $40 + (cycle - 1) after,
 * so cycles 1-24 are the horizontal blank and cycles 25-64 fetch columns
 * 0-39. Every cycle fetches the byte at base + 128 * ((V >> 3) & 7) +
 * ((40 * ((V >> 6) & 3) + (H - $58)) & $7F), where V is 256 + line for lines
 * 0-255 and $FA + (line - 256) after; the hi-res pages add 1024 * (V & 7).
 * The sum is 7 bits wide with no carry into the row bits, so the blank
 * fetches the tail of the third row group. Text and lo-res use $400 (page 1)
 * or $800 (page 2), hi-res $2000 or $4000. Hi-res addressing applies when
 * HIRES is set, TEXT is clear and the line is not in the text rows of mixed
 * mode (V5 and V7 both set, lines 160-191 and 224-255 and the last 6). With
 * 80STORE the page is always 1. In 80-column and double-resolution modes
 * the main byte is the one on the bus (the auxiliary byte goes to the
 * auxiliary bus).
 *
 * Output (a2_video_frame, a2_video_line, a2_display): per line 560 dots. The
 * dots array has one byte per dot, 0 or 1, the raw monochrome 14 MHz stream
 * (text and lo-res and hi-res as the video shifter emits it); the rgba array
 * has one uint32_t per dot, bytes R, G, B, A in memory (0xAABBGGRR as a
 * little-endian integer), A always $FF. The frame is 192 lines; a2_video_double
 * makes 384.
 *
 * Dots: 40-column text is 7 pixels of 2 dots, 80-column text 7 dots per
 * character with the auxiliary character first, lo-res a 14-dot cell whose
 * 4-bit color nibble repeats every 4 dots (dot d is lit when bit d & 3 of the
 * nibble is set), double lo-res 7-dot cells with the auxiliary cell first
 * (dot d lit when bit d & 3 of its nibble is set) and the main cell's nibble
 * rotated one dot (dot d lit when bit (d + 1) & 3 is set), hi-res 280 pixels
 * of 2 dots where a byte with bit 7 set delays its 14 dots by one dot (the
 * first dot is bit 6 of the byte before it, 0 on the first column), except
 * that the delay is off while AN3 is clear on the IIe and IIc (bit 7 is
 * ignored with HIRES set and 80COL clear too, as with double hi-res), double
 * hi-res 7 dots from each of the auxiliary and main byte (bit 0 first). Dot
 * index modulo 4 is the color subcarrier phase, so the lo-res color nibble is
 * also the hi-res color of the same 4 dots; the 80-column streams (80-column
 * text, double lo-res and double hi-res) run one dot later against the burst,
 * so their 4-dot group g shows color rotl4(g, 1).
 *
 * Lo-res with 80COL and TEXT clear on the IIe and IIc while AN3 is clear and
 * a 64K auxiliary card carries it to FRCTXT' (or CONTROL-RESET is held) runs
 * at hi-res speed (Sather, Understanding the Apple IIe, p. 8-23, items 3 and 5): VID7M follows 7M, so the 8 bits the video ROM gives for the
 * nibble (inverted, the nibble twice, rotated two bits in odd columns, Table
 * 8.10 on p. 8-28) are shifted out one per 7 MHz period, 7 of them in a cell,
 * two dots each, least significant first: dot i of a cell is lit when bit
 * ((i >> 1) + 2 * (column & 1)) & 3 of the nibble is set. The colors are those
 * of undelayed hi-res.
 *
 * Modes are chosen and the dots made one 14-dot column at a time, with the
 * switches as they are when a2_display_run reaches that column's cycle, so a
 * mode switch changes the dots exactly where the beam is. A hi-res column
 * takes its first dot from the byte before it in the hi-res page even when
 * that column was drawn in another mode.
 *
 * Color: A2_COLOR_MONO shows the dots white on black. A2_COLOR_IDEAL draws
 * text white, lo-res blocks and double lo-res cells and double hi-res 4-dot
 * groups in the 16-color a2_palette, and hi-res pixels white when they touch a
 * lit neighbor, otherwise violet, green, blue or orange by column parity and
 * bit 7. A2_COLOR_NTSC decodes the dots as composite video against the
 * subcarrier: a 7-tap triangular filter (one subcarrier cycle per box) gives
 * luma and, with the synchronous demodulator at dot phases 0 to 3, the two
 * chroma components, converted by the FCC YIQ matrix; chroma is off while
 * TEXT is set (no color burst, per column). Solid areas decode to the exact
 * a2_palette entries; edges and single dots show the fringe colors the
 * filter gives. Flash is polarity inverted on the odd 16-frame phases (about
 * 1.9 Hz).
 *
 * Characters: our own 5 x 7 glyphs in 7 x 8 cells (columns 1-5, rows 0-6),
 * the lower-case set, and our own MouseText shapes; chars and attr hold the
 * glyph rows in normal polarity (bit 0 the leftmost dot) and the attribute
 * (0 normal, 1 inverse, 2 flash) for the primary and alternate sets, so a
 * caller can load a character generator image of its own.
 */
#ifndef RELIFT_A2_VIDEO_H
#define RELIFT_A2_VIDEO_H

#include "machine.h"

#define A2_DOTS 560u
#define A2_VISIBLE_LINES 192u
#define A2_FLASH_FRAMES 16u

/** @brief How dots become pixels. */
typedef enum a2_color { A2_COLOR_MONO, A2_COLOR_IDEAL, A2_COLOR_NTSC } a2_color;

/** @brief Glyph attributes in a2_video.attr. */
enum { A2_ATTR_NORMAL, A2_ATTR_INVERSE, A2_ATTR_FLASH };

/** @brief Renderer settings and the character set. */
typedef struct a2_video {
    a2_color color;
    /** @brief The flash phase: flashing characters are inverted while true. */
    bool flash;
    /** @brief [0] the primary set, [1] the alternate set; 8 rows a glyph, 7 dots, bit 0 leftmost. */
    uint8_t chars[2][256][8];
    uint8_t attr[2][256];
} a2_video;

/** @brief The 16 colors as 0x00RRGGBB: lo-res color 0-15, hi-res black 0, violet 3, blue 6, orange 9, green 12, white 15. */
extern const uint32_t a2_palette[16];

/** @brief Our own character set for model, color ideal. */
void a2_video_init(a2_video *v, a2_model model);
/** @brief The address the scanner fetches at cycle (0-64) of line (0-261) with the switches of s; text and lo-res, or hi-res. */
uint16_t a2_scan_address(const a2_state *s, unsigned line, unsigned cycle);
/** @brief The byte on the bus at cycle now of the frame loop (main RAM at the scanner address). */
uint8_t a2_scan_byte(const a2_machine *m, uint64_t now);
/** @brief The floating bus callback for a2_set_float_bus; user is the a2_machine. */
uint8_t a2_video_float_bus(void *user, uint64_t now);
/** @brief Makes m's floating bus the scanner's. */
void a2_video_attach(a2_machine *m);
/**
 * @brief The dot after the last of the 560: the first dot of the horizontal blank on line 0-191, 1 when lit.
 *
 * Only the delayed hi-res pattern of the last column can spill into it. On the
 * IIe and IIc it is always 0: VID7M is forced at the first blanked video cycle
 * and LDPS' is undelayed there, which cuts off the far right delayed dot
 * (Sather, Understanding the Apple IIe, p. 8-23 item 7, Table 8.9 S5 and the
 * discussion of Figure 3.2 on p. 8-25, Figure 3.2 on p. 3-8). On the II and
 * II+ the rightmost dot is cut off or not depending on the MSB of the first
 * byte scanned during the following horizontal blank (p. 8-25),
 * read here as the delay still being selected by that byte: the dot is bit 6
 * of the last byte when both it and that byte have bit 7 set, else 0.
 */
bool a2_video_edge_dot(const a2_machine *m, unsigned line);
/** @brief Renders line 0-191 from the machine's RAM and switches: 560 dots (either pointer may be NULL) and 560 pixels. */
void a2_video_line(const a2_video *v, const a2_machine *m, unsigned line, uint8_t *dots, uint32_t *rgba);
/** @brief Renders all 192 lines: 192 x 560 dots and pixels (either pointer may be NULL). */
void a2_video_frame(const a2_video *v, const a2_machine *m, uint8_t *dots, uint32_t *rgba);
/** @brief Doubles a 192-line frame into 384 lines (every line twice). */
void a2_video_double(const uint32_t *src, uint32_t *dst);

/** @brief A frame built line by line as time passes. */
typedef struct a2_display {
    a2_video video;
    const a2_machine *m;
    uint64_t frame;
    uint64_t frames;
    unsigned next_line;
    unsigned next_col;
    uint32_t ideal_line[A2_DOTS];
    uint8_t col_flags[40];
    uint8_t dots[A2_VISIBLE_LINES][A2_DOTS];
    uint32_t rgba[A2_VISIBLE_LINES][A2_DOTS];
} a2_display;

/** @brief Starts a display of m at frame 0 and attaches the scanner to m's floating bus. */
void a2_display_init(a2_display *d, a2_machine *m);
/** @brief Renders every column whose cycle (25 + column of its line) is before cycle now with the present state, so a switch changes the dots from the column the beat is at; a line's pixels are final when its last column is done; a new frame finishes the old one first and counts in frames. */
void a2_display_run(a2_display *d, uint64_t now);

#endif
