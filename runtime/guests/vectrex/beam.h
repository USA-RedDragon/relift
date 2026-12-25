/**
 * @file beam.h
 * @brief The Vectrex's analog display chain as a list of drawn line segments:
 * the X integrator fed straight from the DAC, the Y integrator behind its
 * sample-and-hold, the X/Y offset, the Z (brightness) level, /ZERO, /BLANK and
 * /RAMP. There is no frame buffer and no rasterizing: the picture is the
 * segments the beam traced, each with the time it was lit for.
 *
 * The model is MAME's Vectrex analog driver (src/mame/miltonbradley/
 * vectrex_v.cpp, BSD-3-Clause, Mathis Rosenhauer) restated in integers: every
 * DAC, sample-and-hold, offset, Z, /RAMP and /ZERO change takes effect
 * VECTREX_ANALOG_DELAY ticks after the VIA write (MAME's ANALOG_DELAY of 8500
 * ns, 12.75 clocks), /BLANK acts at once, and while the ramp runs the beam
 * moves VECTREX_BEAM_STEP units per clock per unit of (velocity + offset)
 * (MAME's INT_PER_CLOCK of 550 scaled by VECTREX_BEAM_STEP / 550). /ZERO is
 * an event, as in MAME: it puts the beam at the offset position once and does
 * not hold it. The check/oracle/vectrex oracle runs MAME's code and measures
 * this model against it.
 *
 * Time is in CPU clocks (the VIA's phi2) at the interface and in ticks of a
 * quarter clock in the segments, because the analog delay is a quarter clock
 * off a whole one. Each setter first runs the beam up to its clock, then
 * queues the change.
 *
 * The screen: MAME's Vectrex screen shows a 400 by 300 pixel area (set_visarea
 * (0, 399, 0, 299) in vectrex.cpp) of a ROT270 display, so the tube is
 * portrait, 300 wide and 400 tall, and the X integrator is the horizontal
 * axis. The beam is centred on the visible area at /ZERO; MAME's integrator
 * runs 65536 units a pixel. With the fitted scale of 17 / 550 beam units per
 * MAME unit one pixel is 17 * 65536 / 550 beam units, which gives the half
 * extents below.
 */
#ifndef RELIFT_VECTREX_BEAM_H
#define RELIFT_VECTREX_BEAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Units a velocity (or offset) of one moves the beam in one clock. */
#define VECTREX_BEAM_STEP 17
/** @brief Segment time ticks to a clock. */
#define VECTREX_TICKS_PER_CLOCK 4
/** @brief Ticks between a VIA output changing and the analog circuit seeing it: 8500 ns at 1.5 MHz is 12.75 clocks. */
#define VECTREX_ANALOG_DELAY 51
/** @brief Half the visible width (the X axis) in beam units: MAME's 300 pixel visarea height, 150 pixels each side of the centre. */
#define VECTREX_SCREEN_HALF_W 303826
/** @brief Half the visible height (the Y axis) in beam units: MAME's 400 pixel visarea width, 200 pixels each side of the centre. */
#define VECTREX_SCREEN_HALF_H 405101
/** @brief The tube's aspect, portrait: width 3 to height 4. */
#define VECTREX_SCREEN_ASPECT_W 3
#define VECTREX_SCREEN_ASPECT_H 4
/** @brief Queued analog changes. */
#define VECTREX_BEAM_QUEUE 64

/** @brief One lit line: from (x0, y0) to (x1, y1) at one brightness (1 to 127), lit from tick start to tick end. A dot has both ends equal and its dwell as end minus start. */
typedef struct vectrex_segment {
    int32_t x0, y0, x1, y1;
    uint8_t brightness;
    uint64_t start, end;
} vectrex_segment;

/** @brief One analog change waiting for its delay. */
typedef struct vectrex_beam_event {
    uint64_t at;
    uint8_t kind;
    int8_t value;
} vectrex_beam_event;

/** @brief The beam and the segments it has drawn since the last clear. */
typedef struct vectrex_beam {
    uint64_t now;
    int64_t x4, y4;
    int8_t dac, vx, vy, offset, z;

    bool ramp, unblank;
    int32_t tail_vx, tail_vy;
    int64_t tail_x4, tail_y4;
    vectrex_segment *segs;
    size_t cap, count;
    uint64_t dropped;
    vectrex_beam_event queue[VECTREX_BEAM_QUEUE];
    size_t head, queued;
} vectrex_beam;

/** @brief Power on at tick 0, at the origin, unblanked, with storage for cap segments (kept by pointer). */
void vectrex_beam_init(vectrex_beam *b, vectrex_segment *segs, size_t cap);
/** @brief Runs the beam up to clock until, ending the lit segment there. */
void vectrex_beam_catch_up(vectrex_beam *b, uint64_t until);
/** @brief Forgets the drawn segments; the beam keeps its place. */
void vectrex_beam_clear(vectrex_beam *b);
/** @brief The DAC (port A) is v from clock t; the X integrator takes the DAC value current when the delay ends. */
void vectrex_beam_set_x(vectrex_beam *b, uint64_t t, int8_t v);
/** @brief The Y sample-and-hold is given v at clock t. */
void vectrex_beam_set_y(vectrex_beam *b, uint64_t t, int8_t v);
/** @brief The X/Y offset is given v at clock t. */
void vectrex_beam_set_offset(vectrex_beam *b, uint64_t t, int8_t v);
/** @brief The Z level is given v at clock t; the beam is visible for 1 to 127. */
void vectrex_beam_set_brightness(vectrex_beam *b, uint64_t t, uint8_t v);
/** @brief /BLANK is asserted (the beam is off) from clock t. */
void vectrex_beam_set_blank(vectrex_beam *b, uint64_t t, bool blank);
/** @brief /ZERO is driven (true is asserted); asserting puts the beam at the offset position once, after the delay. */
void vectrex_beam_set_zero(vectrex_beam *b, uint64_t t, bool zero);
/** @brief /RAMP is asserted (the integrators run) after the delay from clock t. */
void vectrex_beam_set_ramp(vectrex_beam *b, uint64_t t, bool ramp);

#endif
