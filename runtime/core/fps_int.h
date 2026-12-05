/**
 * @file fps_int.h
 * @brief Inside the frame counter (relift/fps.h): the card's pixels for a window's overlay, and the test reset.
 */
#ifndef RELIFT_FPS_INT_H
#define RELIFT_FPS_INT_H

#include <stdint.h>

/**
 * @brief The counter's card on a canvas of the window's size (premultiplied RGBA8, rows packed), drawn again when its
 * numbers changed (at most five times a second) or its settings did, in the corner `overlay.fps_corner` says. NULL
 * when `overlay.fps` is off. dirty is the rectangle that changed since the last call (empty when none): the card's
 * old and new places together.
 */
const uint8_t *rl_fps_pixels(uint64_t now_ns, uint32_t view_w, uint32_t view_h, int32_t dirty[4]);

/** @brief The rectangle (x0, y0, x1, y1) the card is drawn in, all 0 when it shows nothing. */
void rl_fps_extent(int32_t out[4]);

/** @brief Forgets the frames, the reports and the drawing (tests). */
void rl_fps_reset(void);

#endif
