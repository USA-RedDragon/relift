/**
 * @file beam.h
 * @brief The Vectrex's analog display chain as a list of drawn line segments:
 * the X integrator fed straight from the DAC, the Y integrator behind its
 * sample-and-hold, the X/Y offset, the Z (brightness) level, /ZERO, /BLANK and
 * /RAMP, with the delays of the real circuit. There is no frame buffer and no
 * rasterizing: the picture is the segments the beam traced, each with the
 * cycles it was lit for.
 *
 * Ported from vectrexy (MIT, Antonio Maiorano; see the NOTICE of this
 * directory): Screen.cpp, the Screen class, with the DelayedValueStore of
 * DelayedValueStore.h, and the analog part of Via.cpp that feeds it.
 * Positions are integer where vectrexy's are float: one unit is 1/2560 of a
 * vectrexy position unit, so one cycle of (velocity + offset) moves the beam
 * (velocity + offset) * 17 units (vectrexy: / 128 * 0.85, its LineDrawScale).
 *
 * Time is in CPU clocks (the VIA's phi2). The beam runs one step per clock.
 * Each setter first runs the beam up to its clock, then changes the input, so
 * the new value acts from that clock on.
 */
#ifndef RELIFT_VECTREX_BEAM_H
#define RELIFT_VECTREX_BEAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Beam units per vectrexy position unit. */
#define VECTREX_BEAM_UNITS 2560
/** @brief Units a velocity of one moves the beam in one clock. */
#define VECTREX_BEAM_STEP 17
/** @brief Clocks the beam waits after RAMP goes low before it moves. */
#define VECTREX_RAMP_UP_DELAY 5
/** @brief Clocks the beam keeps moving after RAMP goes high. */
#define VECTREX_RAMP_DOWN_DELAY 10
/** @brief Clocks a DAC value takes to reach the X integrator. */
#define VECTREX_VELOCITY_X_DELAY 6

/** @brief One lit line: from (x0, y0) to (x1, y1) at one brightness, lit from clock start to clock end. A dot has both ends equal and its dwell as end minus start. */
typedef struct vectrex_segment {
    int32_t x0, y0, x1, y1;
    uint8_t brightness;
    uint64_t start, end;
} vectrex_segment;

/** @brief The phase of the integrator switch. */
typedef enum vectrex_ramp {
    VECTREX_RAMP_OFF = 0,
    VECTREX_RAMP_UP,
    VECTREX_RAMP_ON,
    VECTREX_RAMP_DOWN
} vectrex_ramp;

/** @brief The beam and the segments it has drawn since the last clear. */
typedef struct vectrex_beam {
    uint64_t now;
    int32_t x, y;
    int32_t vx, vx_next, vx_left, vy;
    int32_t offset;
    uint8_t brightness;
    bool integrators, blank, zero, last_drawing;
    int32_t last_dx, last_dy;
    vectrex_ramp ramp;
    int32_t ramp_delay;
    vectrex_segment *segs;
    size_t cap, count;
    uint64_t dropped;
} vectrex_beam;

/** @brief Power on at clock 0, centred, blanked off, with storage for cap segments (kept by pointer). */
void vectrex_beam_init(vectrex_beam *b, vectrex_segment *segs, size_t cap);
/** @brief Runs the beam up to clock until. */
void vectrex_beam_catch_up(vectrex_beam *b, uint64_t until);
/** @brief Forgets the drawn segments; the beam keeps its place. */
void vectrex_beam_clear(vectrex_beam *b);
/** @brief The DAC value reaches the X integrator at clock t (after VECTREX_VELOCITY_X_DELAY). */
void vectrex_beam_set_x(vectrex_beam *b, uint64_t t, int8_t v);
/** @brief The Y sample-and-hold takes v at clock t. */
void vectrex_beam_set_y(vectrex_beam *b, uint64_t t, int8_t v);
/** @brief The X/Y offset level becomes v at clock t. */
void vectrex_beam_set_offset(vectrex_beam *b, uint64_t t, int8_t v);
/** @brief The Z level becomes v at clock t; the beam is visible for 1 to 128. */
void vectrex_beam_set_brightness(vectrex_beam *b, uint64_t t, uint8_t v);
/** @brief /BLANK is asserted (the beam is off) from clock t. */
void vectrex_beam_set_blank(vectrex_beam *b, uint64_t t, bool blank);
/** @brief /ZERO is asserted (the beam is held at the centre) from clock t. */
void vectrex_beam_set_zero(vectrex_beam *b, uint64_t t, bool zero);
/** @brief /RAMP is asserted (the integrators run) from clock t. */
void vectrex_beam_set_ramp(vectrex_beam *b, uint64_t t, bool ramp);

#endif
