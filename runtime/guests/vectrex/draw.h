/**
 * @file draw.h
 * @brief The Vectrex picture: the beam's line segments drawn into an RGB888
 * frame in software, in three looks chosen by the setting video.vectrex_style.
 *
 * Sharp draws thin lines of colour (235, 245, 255) at the beam's Z level
 * (brightness / 127). Glow adds a soft halo of colour (170, 210, 255) and
 * lines a little thicker. Phosphor is Glow with an afterglow: every segment
 * is weighted by exp(-age / (0.45 * frame length)), age being the ticks from
 * the segment's end to the frame's end, and the frame before it is kept
 * fading by the same law, so lines dim after the beam passes. A dot, or a line
 * shorter than a pixel, is brightened by how long the beam dwelt on it:
 * min(2.5, 0.6 + dwell / 20) with the dwell in clocks.
 *
 * The frame maps the screen constants of beam.h edge to edge: x of
 * -VECTREX_SCREEN_HALF_W is the left edge, +VECTREX_SCREEN_HALF_W the right
 * edge, y of +VECTREX_SCREEN_HALF_H the top. Line width and halo size scale
 * with the frame's width against the 300 pixel tube of the console. Plain
 * portable C on the CPU; nothing needs a GPU, the host or the browser to do
 * more than show the RGB frame.
 */
#ifndef RELIFT_VECTREX_DRAW_H
#define RELIFT_VECTREX_DRAW_H

#include <stddef.h>
#include <stdint.h>

#include "beam.h"

/** @brief The setting that picks the look; an enum of VECTREX_STYLE_*, live. */
#define VECTREX_STYLE_KEY "video.vectrex_style"

/** @brief The looks, in the order of the setting's choices. */
typedef enum vectrex_style {
    VECTREX_STYLE_SHARP = 0,
    VECTREX_STYLE_GLOW = 1,
    VECTREX_STYLE_PHOSPHOR = 2,
    VECTREX_STYLE_COUNT = 3
} vectrex_style;

/** @brief A frame to draw into: its size and the planes the renderer works in. */
typedef struct vectrex_draw {
    uint32_t w, h;
    float *field, *scratch, *halo, *persist;
    int phosphor_live;
} vectrex_draw;

/** @brief Declares the runtime's settings and the Vectrex's (video.vectrex_style, default Glow). */
void vectrex_draw_declare_settings(void);
/** @brief The look the setting names now; Glow when it is not declared. */
vectrex_style vectrex_draw_style(void);

/** @brief Storage for frames of w by h pixels (each at least 16). Returns 0, or -1 when memory or the size fails. */
int vectrex_draw_init(vectrex_draw *d, uint32_t w, uint32_t h);
/** @brief Releases the storage. */
void vectrex_draw_free(vectrex_draw *d);
/** @brief Forgets the afterglow. */
void vectrex_draw_reset(vectrex_draw *d);

/**
 * @brief Draws n segments in style into rgb (w * h * 3 bytes, black where nothing is lit). The frame ended at tick
 * frame_end and lasted frame_ticks (0: from the first segment's start to the last one's end). Phosphor keeps the
 * previous frames' glow; any other style forgets it.
 */
void vectrex_draw_render(vectrex_draw *d, vectrex_style style, const vectrex_segment *segs, size_t n, uint64_t frame_end,
                         uint64_t frame_ticks, uint8_t *rgb);
/** @brief vectrex_draw_render in the style of the setting at this moment, so a change shows in the next frame. */
void vectrex_draw_frame(vectrex_draw *d, const vectrex_segment *segs, size_t n, uint64_t frame_end, uint64_t frame_ticks,
                        uint8_t *rgb);

#endif
