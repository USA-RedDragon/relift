/**
 * @file kge.h
 * @brief The Neo Geo Pocket's video chip: the K1GE (monochrome console) and
 * the K2GE (Pocket Color, with its K1GE-compatible palette mode). Two 8x8
 * tile scroll planes, 64 sprites with chaining, a window with an outside
 * color, a background color, a 160x152 output and the raster timing that
 * drives the HBlank and VBlank interrupt lines.
 *
 * Time is in system clocks (6.144 MHz), counted from reset. A line is 515
 * clocks and a frame has vlines + 1 lines (199 by default). On a visible line
 * (0-151) the chip renders pixel x at clock line start + 3x, after sprites
 * were cached at the line's first clock; an event at clock t is processed
 * once the caller catches up to t, and a register access at t first catches
 * up, so it lands after every event at or before t. The framebuffer holds the
 * values ares' screen holds: a 3-bit shade (K1GE) or a 12-bit 0BGR color
 * (K2GE); ngp_kge_rgb turns one into 0x00RRGGBB.
 */
#ifndef RELIFT_NGP_KGE_H
#define RELIFT_NGP_KGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NGP_KGE_WIDTH 160u
#define NGP_KGE_HEIGHT 152u
/** @brief System clocks per line. */
#define NGP_KGE_LINE_CLOCKS 515u
/** @brief Sprites on the chip. */
#define NGP_KGE_SPRITES 64u

/** @brief Which chip: the monochrome K1GE or the color K2GE. */
typedef enum ngp_kge_model {
    NGP_KGE_K1 = 0,
    NGP_KGE_K2 = 1,
} ngp_kge_model;

/** @brief The outputs the chip drives. */
typedef enum ngp_kge_line_id {
    /** @brief HBlank, to the CPU's TI0 input; low (false) while asserted. */
    NGP_KGE_TI0 = 0,
    /** @brief VBlank, to the CPU's INT4 input; low (false) while asserted. */
    NGP_KGE_INT4 = 1,
    /** @brief The framebuffer holds a whole frame (level is always true). */
    NGP_KGE_FRAME = 2,
} ngp_kge_line_id;

/** @brief Called at every assignment the chip makes to an output, at clock time. */
typedef void (*ngp_kge_line_fn)(void *user, ngp_kge_line_id line, bool level, uint64_t time);

/** @brief One sprite as the object table holds it. */
typedef struct ngp_kge_object {
    uint16_t character;
    uint8_t vchain;
    uint8_t hchain;
    uint8_t priority;
    uint8_t palette;
    uint8_t vflip;
    uint8_t hflip;
    uint8_t hoffset;
    uint8_t voffset;
    uint8_t code;
} ngp_kge_object;

/** @brief A sprite tile cached for the current line. */
typedef struct ngp_kge_tile {
    uint8_t x;
    uint8_t y;
    uint16_t character;
    uint8_t priority;
    uint8_t palette;
    uint8_t hflip;
    uint8_t code;
} ngp_kge_tile;

/** @brief A scroll plane's registers. */
typedef struct ngp_kge_plane {
    uint8_t hscroll;
    uint8_t vscroll;
    uint8_t palette[2][4];
} ngp_kge_plane;

/** @brief A tile map entry. */
typedef struct ngp_kge_attribute {
    uint16_t character;
    uint8_t code;
    uint8_t palette;
    uint8_t vflip;
    uint8_t hflip;
} ngp_kge_attribute;

/** @brief Everything a save state holds. */
typedef struct ngp_kge_state {
    ngp_kge_model model;
    uint8_t window_hoffset;
    uint8_t window_voffset;
    uint8_t window_hlength;
    uint8_t window_vlength;
    uint8_t window_color;
    ngp_kge_plane plane[2];
    ngp_kge_plane sprite;
    ngp_kge_object objects[NGP_KGE_SPRITES];
    ngp_kge_tile tiles[NGP_KGE_SPRITES];
    uint16_t colors[256];
    uint8_t color_mode;
    uint8_t negate;
    ngp_kge_attribute attributes[2048];
    uint8_t characters[512][8][8];
    uint8_t background_color;
    uint8_t background_unused;
    uint8_t background_mode;
    uint8_t led_control;
    uint8_t led_frequency;
    uint8_t vlines;
    uint8_t vcounter;
    uint16_t hcounter;
    uint8_t hblank_enable;
    uint8_t vblank_enable;
    uint8_t hblank_active;
    uint8_t vblank_active;
    uint8_t character_over;
    uint8_t plane_priority;
    uint8_t phase;
    uint8_t row;
    uint16_t px;
    uint64_t line_start;
    uint64_t next;
    uint64_t frames;
} ngp_kge_state;

/** @brief The device: the state, the framebuffer and the output callback. */
typedef struct ngp_kge {
    ngp_kge_state s;
    uint16_t fb[NGP_KGE_HEIGHT * NGP_KGE_WIDTH];
    ngp_kge_line_fn line;
    void *user;
} ngp_kge;

/** @brief Power on at clock 0: everything cleared, vlines 198, both interrupts enabled; line may be NULL. */
void ngp_kge_reset(ngp_kge *k, ngp_kge_model model, ngp_kge_line_fn line, void *user);
/**
 * @brief Processes every event before clock until: a CPU access at clock until comes before the chip's action at
 * that clock, as in ares, whose video thread runs only while its clock is behind the CPU's.
 */
void ngp_kge_catch_up(ngp_kge *k, uint64_t until);
/** @brief The clock of the next event; ngp_kge_catch_up processes it once until is past it. */
uint64_t ngp_kge_next(const ngp_kge *k);
/** @brief Catches up to clock time, then reads the byte at CPU address address (only the low 14 bits count; 0x8000-0xBFFF). */
uint8_t ngp_kge_read(ngp_kge *k, uint64_t time, uint32_t address);
/** @brief Catches up to time, then writes; privileged is the CPU's mode, which 0x87E2 (the K2GE color mode) requires. */
void ngp_kge_write(ngp_kge *k, uint64_t time, uint32_t address, uint8_t data, bool privileged);
/** @brief The color for a framebuffer value as 0x00RRGGBB (the high byte of ares' 16-bit channels). */
uint32_t ngp_kge_rgb(ngp_kge_model model, uint16_t value);
/** @brief Copies the state out. */
void ngp_kge_save(const ngp_kge *k, ngp_kge_state *out);
/** @brief Loads a state; the framebuffer keeps its pixels. */
void ngp_kge_restore(ngp_kge *k, const ngp_kge_state *in);

#endif
