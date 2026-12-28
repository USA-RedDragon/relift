/**
 * @file display.h
 * @brief The run with its screens (display.c): the main thread, the LCDs'
 * refresh and the window or the headless dumps.
 */
#ifndef RELIFT_3DS_DISPLAY_H
#define RELIFT_3DS_DISPLAY_H

#include "ctr.h"

#include <relift/screens.h>

#include <stdbool.h>
#include <stdint.h>

typedef enum ctr_bottom_mode { CTR_BOTTOM_BELOW, CTR_BOTTOM_BESIDE, CTR_BOTTOM_HIDDEN } ctr_bottom_mode;

typedef struct ctr_stereo_layout {
    rl_screens_picture screens;
    rl_screens_place content;
    uint32_t width;
} ctr_stereo_layout;

int ctr_declare_stereo_settings(void);
void ctr_stereo_plan(ctr_stereo_layout *layout, bool half, ctr_bottom_mode bottom);
rl_screens_pen ctr_stereo_point(const ctr_stereo_layout *layout, uint32_t x, uint32_t y);

/** @brief The run's options. */
typedef struct ctr_display_opts {
    /** @brief The window's title. */
    const char *title;
    /** @brief No window, even when the host has a display. */
    bool headless;
    /** @brief --png: both screens stacked at the end of the run. */
    const char *png;
    /** @brief --png-dir with --png-every: frames as DIR/frameNNNNNN.png. */
    const char *png_dir;
    uint32_t png_every;
    /** @brief --frames: the run ends after this many LCD frames (0: when the program ends). */
    uint32_t frames;
} ctr_display_opts;

/**
 * @brief Starts the main thread at entry with priority prio and refreshes the screens until the process ends (or the
 * window closes, or o->frames passed); the exit code in *code. Returns 0 or -1.
 */
int ctr_display_run(const ctr_display_opts *o, uint32_t entry, int32_t prio, uint32_t *code);

#endif
