/**
 * @file video.h
 * @brief The PC Engine's picture on master-clock time: the VDC (one, or two
 * on the SuperGrafx behind a mixer) clocked at the VCE's dot rate, lines of
 * 1365 master clocks, frames of 262 or 263 lines. pce_video_run catches the
 * chips up to a time; pce_video_next_event bounds how long lifted code may
 * run before a VDC interrupt could change.
 *
 * Each active line keeps the VDC outputs of its display dots (9-bit color
 * index, sprite and opaque bits; what the VCE or the VPC reads) and their
 * colors in the frame buffer, at the visible size the timing registers set.
 */
#ifndef RELIFT_PCE_VIDEO_H
#define RELIFT_PCE_VIDEO_H

#include <stdint.h>

#include "timing.h"
#include "vce.h"
#include "vdc.h"

/** @brief The widest display (HDW 127: 1024 dots). */
#define PCE_FB_WIDTH 1024u
/** @brief The most display lines kept. */
#define PCE_FB_LINES 263u

/**
 * @brief How two VDC outputs become one: the SuperGrafx's HuC6202 (VPC)
 * implements it. dot is the master-clock position in the line.
 */
typedef uint16_t pce_video_mixer(void *opaque, uint32_t dot, uint16_t out0, uint16_t out1);

/** @brief The video section. */
typedef struct pce_video {
    pce_vce vce;
    pce_vdc *vdc[2];
    /** @brief 1, or 2 on the SuperGrafx with mix set. */
    uint8_t vdc_count;
    pce_video_mixer *mix;
    void *mix_opaque;

    /** @brief Master clocks done; the next unit starts here. */
    uint64_t time;
    /** @brief Position in the line in master clocks, and the line. */
    uint32_t hcounter, vcounter;
    /** @brief Frames completed. */
    uint64_t frames;
    /** @brief Display dots of the current line so far, and display lines of the frame so far. */
    uint32_t x, y;
    /** @brief The visible size of the last completed frame. */
    uint32_t width, height;
    /** @brief The current display line's VDC outputs. */
    uint16_t line[PCE_FB_WIDTH];
    uint32_t fb[PCE_FB_LINES][PCE_FB_WIDTH];
} pce_video;

/** @brief Powers the VCE and vdc0 on and binds them; vdc1 is NULL until the SuperGrafx sets it. */
void pce_video_reset(pce_video *v, pce_vdc *vdc0);
/** @brief SuperGrafx hook: a second VDC and the mixer that combines them. */
void pce_video_attach_second(pce_video *v, pce_vdc *vdc1, pce_video_mixer *mix, void *opaque);
/** @brief Runs every unit (dot or line end) that completes by master clock now. */
void pce_video_run(pce_video *v, uint64_t now);
/** @brief Whether any VDC holds IRQ1. */
int pce_video_irq(const pce_video *v);
/**
 * @brief The earliest master clock after the last unit run at which a VDC
 * interrupt flag can be raised: the next sprite fetch, raster compare or
 * line end, or the next dot while a transfer runs or collisions are enabled.
 */
uint64_t pce_video_next_event(const pce_video *v);

#endif
