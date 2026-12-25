/**
 * @file vdc.h
 * @brief The Intel 8244 (NTSC) and 8245 (PAL) video and sound chip of the
 * Odyssey 2 / Videopac: the register file, the grid, the 12 single and 4
 * quad characters (the major system) from the character ROM, the 4 user
 * sprites (the minor system), the collision register, the beam position
 * registers, the vertical blank interrupt, the T1 blank signal and the
 * 24-bit shift register sound.
 *
 * Ported from MAME's i8244.cpp (BSD-3-Clause, see NOTICE). Time is the
 * pixel clock (twice the chip clock: 7.15909 MHz on the 8244, 7.0937904 MHz
 * on the PAL console's 8245) from power on. A frame is htotal x vtotal
 * pixels (455 x 263 on the 8244, 456 x 313 on the 8245) and the picture is
 * the first O2_VDC_WIDTH x O2_VDC_HEIGHT of it. The chip is lazy:
 * o2_vdc_advance runs the beam to a pixel, clocking the sound shift
 * register at each line's horizontal blank, raising the vertical blank
 * interrupt and finishing each frame; a register write first draws the
 * picture up to the beam with the old registers, as MAME's partial screen
 * updates do, so a write lands from the pixel the beam is on.
 *
 * The character ROM (512 bytes inside the chip) is passed in by the caller:
 * MAME ships it as a ROM file, not in source, so relift does not carry it.
 */
#ifndef RELIFT_ODYSSEY2_VDC_H
#define RELIFT_ODYSSEY2_VDC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Visible pixels per line. */
#define O2_VDC_WIDTH 360u
/** @brief Visible lines. */
#define O2_VDC_HEIGHT 243u
/** @brief Bytes of the character ROM. */
#define O2_VDC_CHARSET_SIZE 0x200u
/** @brief The default host audio rate. */
#define O2_VDC_AUDIO_RATE 44100u
/** @brief The level of the sound output at volume 15 with the duty cycle full. */
#define O2_VDC_SOUND_LEVEL 0x4000
/** @brief Mono samples made and not yet taken. */
#define O2_VDC_HELD 4096u

/** @brief The register addresses and control bits the machine and tests name. */
enum o2_vdc_reg {
    O2_VDC_CONTROL = 0xA0,
    O2_VDC_STATUS = 0xA1,
    O2_VDC_COLLISION = 0xA2,
    O2_VDC_COLOR = 0xA3,
    O2_VDC_BEAM_Y = 0xA4,
    O2_VDC_BEAM_X = 0xA5,
    O2_VDC_SHIFT1 = 0xA7,
    O2_VDC_SHIFT2 = 0xA8,
    O2_VDC_SHIFT3 = 0xA9,
    O2_VDC_SOUND = 0xAA,
    O2_VDC_HGRID0 = 0xC0,
    O2_VDC_HGRID1 = 0xD0,
    O2_VDC_VGRID = 0xE0
};

/** @brief Control register (0xA0) bits. */
enum o2_vdc_control {
    O2_CTL_STROBE = 0x02,
    O2_CTL_SOUND_IRQ = 0x04,
    O2_CTL_GRID = 0x08,
    O2_CTL_OVERLAP_IRQ = 0x10,
    O2_CTL_OBJECTS = 0x20,
    O2_CTL_DOTS = 0x40,
    O2_CTL_WIDE = 0x80
};

/** @brief The chip variant. */
typedef enum o2_vdc_kind {
    O2_VDC_8244 = 0,
    O2_VDC_8245
} o2_vdc_kind;

/** @brief The chip. */
typedef struct o2_vdc {
    o2_vdc_kind kind;
    int htotal, vtotal, vblank_start, vblank_end, hblank_start, hblank_end, bgate_start;
    /** @brief The pixel clock as px_num / px_den Hz. */
    uint64_t px_num, px_den;
    const uint8_t *charset;
    uint8_t reg[0x100];
    uint16_t collision_map[0x200];
    uint8_t priority_map[0x200];
    uint8_t x_beam_pos, y_beam_pos;
    uint8_t control_status, collision_status;
    /** @brief The interrupt output, high while asserted. */
    uint8_t irq;
    /** @brief The external luminance bit (P1 bit 7 low lights the picture), ORed into every pixel drawn. */
    uint8_t lum;
    bool sh_written, sh_pending;
    uint8_t sh_prescaler, sh_count, sh_output;
    /** @brief The pixel the beam has reached, from power on. */
    uint64_t px;
    /** @brief The pixel the picture is drawn up to. */
    uint64_t drawn;
    /** @brief Frames finished. */
    uint64_t frames;
    /** @brief The picture being drawn and the last finished one, as 4-bit colour indexes. */
    uint8_t fb[O2_VDC_HEIGHT][O2_VDC_WIDTH];
    uint8_t shown[O2_VDC_HEIGHT][O2_VDC_WIDTH];
    uint32_t rate;
    uint64_t samples;
    int16_t held[O2_VDC_HELD];
    size_t at, len;
    uint64_t dropped;
} o2_vdc;

/** @brief Power on: registers zero, beam at the top left of frame 0; charset is the chip's 512-byte character ROM. */
void o2_vdc_init(o2_vdc *v, o2_vdc_kind kind, const uint8_t *charset, uint32_t audio_rate);
/** @brief Pixels per frame. */
uint64_t o2_vdc_frame_pixels(const o2_vdc *v);
/** @brief Runs the beam to pixel px. */
void o2_vdc_advance(o2_vdc *v, uint64_t px);
/** @brief The next pixel after the beam at which the chip raises its interrupt or finishes a frame on its own. */
uint64_t o2_vdc_next_event(const o2_vdc *v);
/** @brief A read of register offset at the beam. */
uint8_t o2_vdc_read(o2_vdc *v, uint8_t offset);
/** @brief A write of register offset at the beam. */
void o2_vdc_write(o2_vdc *v, uint8_t offset, uint8_t value);
/** @brief Sets the external luminance bit (0 or 8) at the beam. */
void o2_vdc_set_lum(o2_vdc *v, uint8_t lum);
/** @brief The vertical blank signal at the beam. */
bool o2_vdc_vblank(const o2_vdc *v);
/** @brief The horizontal blank signal at the beam. */
bool o2_vdc_hblank(const o2_vdc *v);
/** @brief The beam's line and pixel in its frame. */
void o2_vdc_beam(const o2_vdc *v, int *line, int *x);
/** @brief The colour of index (0-15) as 0x00RRGGBB, the RF output's palette. */
uint32_t o2_vdc_rgb(uint8_t index);
/** @brief Draws the last finished frame as 0x00RRGGBB, stride pixels per row. */
void o2_vdc_render(const o2_vdc *v, uint32_t *out, uint32_t stride);
/** @brief Takes up to max stereo frames of sound made so far; returns how many. */
size_t o2_vdc_audio_take(o2_vdc *v, int16_t *out, size_t max);

#endif
