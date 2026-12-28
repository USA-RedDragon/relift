/**
 * @file display.h
 * @brief The run with its screens (display.c): the main thread, the LCDs'
 * refresh and the window or the headless dumps.
 */
#ifndef RELIFT_3DS_DISPLAY_H
#define RELIFT_3DS_DISPLAY_H

#include "ctr.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum ctr_stereo_mode { CTR_STEREO_OFF, CTR_STEREO_FULL, CTR_STEREO_HALF } ctr_stereo_mode;

/** @brief The run's options. */
typedef struct ctr_display_opts {
    /** @brief The window's title. */
    const char *title;
    ctr_stereo_mode stereo;
    float depth;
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
