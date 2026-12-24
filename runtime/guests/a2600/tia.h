/**
 * @file tia.h
 * @brief The Atari 2600 TIA: the beam, the playfield, two players, two
 * missiles and the ball, their position counters, HMOVE, the collision
 * latches, the input ports and the two sound channels.
 *
 * Time is in color clocks (3 per CPU cycle, 228 per line), counted from
 * reset. The TIA has no frame buffer: the CPU writes registers while the
 * beam runs, so every access first catches the chip up to the color clock
 * of the bus access, then acts. An access at time t sees the chip after it
 * has run clocks 0 to t - 1. A machine whose CPU cycle n (counted from reset)
 * makes a bus access passes t = 3 * (n + 1).
 *
 * The device writes each visible line's 160 pixels into frame as 7-bit color
 * codes (the register value shifted right by one); pixels in horizontal or
 * vertical blank are 0. Row 0 is the line that starts when VSYNC is set;
 * a frame is complete when VSYNC is set again. Palettes turn the codes into
 * RGB.
 *
 * Sound: each channel is clocked twice per line (about 31.4 kHz) and the
 * chip makes one mixed sample per channel clock, the mean over the color
 * clocks since the last sample of the loaded DAC output, in 1/65535 units.
 */
#ifndef RELIFT_A2600_TIA_H
#define RELIFT_A2600_TIA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Color clocks per line. */
#define A2600_TIA_LINE 228u
/** @brief Color clocks of horizontal blank. */
#define A2600_TIA_HBLANK 68u
/** @brief Visible pixels per line. */
#define A2600_TIA_WIDTH 160u
/** @brief Lines the frame buffer holds; later lines of a long frame are dropped. */
#define A2600_TIA_MAX_LINES 320u
/** @brief Sound samples the buffer holds before it drops the oldest. */
#define A2600_TIA_AUDIO_BUF 4096u
/** @brief A paddle charge time that never trips: nothing is connected. */
#define A2600_TIA_PADDLE_OPEN UINT32_MAX

/** @brief Write registers (address bits 0-5). */
enum a2600_tia_wreg {
    A2600_VSYNC = 0x00, A2600_VBLANK, A2600_WSYNC, A2600_RSYNC, A2600_NUSIZ0, A2600_NUSIZ1,
    A2600_COLUP0, A2600_COLUP1, A2600_COLUPF, A2600_COLUBK, A2600_CTRLPF, A2600_REFP0, A2600_REFP1,
    A2600_PF0, A2600_PF1, A2600_PF2, A2600_RESP0, A2600_RESP1, A2600_RESM0, A2600_RESM1, A2600_RESBL,
    A2600_AUDC0, A2600_AUDC1, A2600_AUDF0, A2600_AUDF1, A2600_AUDV0, A2600_AUDV1, A2600_GRP0,
    A2600_GRP1, A2600_ENAM0, A2600_ENAM1, A2600_ENABL, A2600_HMP0, A2600_HMP1, A2600_HMM0,
    A2600_HMM1, A2600_HMBL, A2600_VDELP0, A2600_VDELP1, A2600_VDELBL, A2600_RESMP0, A2600_RESMP1,
    A2600_HMOVE, A2600_HMCLR, A2600_CXCLR
};

/** @brief Read registers (address bits 0-3). */
enum a2600_tia_rreg {
    A2600_CXM0P = 0x0, A2600_CXM1P, A2600_CXP0FB, A2600_CXP1FB, A2600_CXM0FB, A2600_CXM1FB,
    A2600_CXBLPF, A2600_CXPPMM, A2600_INPT0, A2600_INPT1, A2600_INPT2, A2600_INPT3, A2600_INPT4,
    A2600_INPT5
};

/** @brief The collision latches, one bit each. */
enum a2600_tia_cx {
    A2600_CX_M0P1 = 1u << 0, A2600_CX_M0P0 = 1u << 1, A2600_CX_M1P0 = 1u << 2, A2600_CX_M1P1 = 1u << 3,
    A2600_CX_P0PF = 1u << 4, A2600_CX_P0BL = 1u << 5, A2600_CX_P1PF = 1u << 6, A2600_CX_P1BL = 1u << 7,
    A2600_CX_M0PF = 1u << 8, A2600_CX_M0BL = 1u << 9, A2600_CX_M1PF = 1u << 10, A2600_CX_M1BL = 1u << 11,
    A2600_CX_BLPF = 1u << 12, A2600_CX_P0P1 = 1u << 13, A2600_CX_M0M1 = 1u << 14
};

/** @brief The TV standard: it picks the palette and the color clock rate. */
typedef enum a2600_region { A2600_NTSC, A2600_PAL, A2600_SECAM } a2600_region;

/** @brief A player: its graphics, size, position counter and scan state. */
typedef struct a2600_tia_player {
    uint8_t graphics[2];
    bool reflect;
    uint8_t size;
    uint8_t offset;
    bool moving;
    bool delay;
    int16_t counter;
    int8_t render;
    int8_t trip;
    uint8_t sample;
    int8_t divider_change;
    uint8_t divider;
    uint8_t divider_pending;
    bool rendering;
    bool output;
    uint8_t copy;
} a2600_tia_player;

/** @brief A missile. */
typedef struct a2600_tia_missile {
    bool enable;
    bool locked;
    uint8_t copies;
    uint8_t size;
    uint8_t offset;
    bool moving;
    int16_t counter;
    int8_t render;
    uint8_t width;
    bool rendering;
    bool output;
    uint8_t copy;
} a2600_tia_missile;

/** @brief The ball. */
typedef struct a2600_tia_ball {
    bool enable[2];
    uint8_t size;
    uint8_t offset;
    bool moving;
    bool delay;
    int16_t counter;
    int8_t render;
    uint8_t width;
    int16_t last_move_counter;
    bool rendering;
    bool output;
} a2600_tia_ball;

/** @brief A register write that takes effect some color clocks later. */
typedef struct a2600_tia_pending {
    bool active;
    uint8_t addr;
    uint8_t data;
    int8_t delay;
} a2600_tia_pending;

/** @brief A sound channel: the divider, the 5-bit and 4-bit shift registers. */
typedef struct a2600_tia_channel {
    bool enable;
    uint8_t div;
    uint8_t noise;
    bool noise_feedback;
    uint8_t pulse;
    bool pulse_paused;
    bool pulse_feedback;
    uint8_t volume;
    uint8_t control;
    uint8_t frequency;
} a2600_tia_channel;

/** @brief Everything a save state holds. */
typedef struct a2600_tia_state {
    /** @brief Color clocks run since reset. */
    uint64_t clock;
    uint8_t hcounter;
    int16_t hdelta;
    bool extended_hblank;
    a2600_tia_pending writes[16];
    bool vsync;
    bool vblank;
    a2600_tia_player player[2];
    a2600_tia_missile missile[2];
    a2600_tia_ball ball;
    uint8_t move_phase;
    uint32_t pf;
    bool pf_pixel;
    bool pf_mirror;
    bool pf_mirror_active;
    uint8_t color_bk, color_p[2], color_pf;
    bool score;
    bool pf_priority;
    /** @brief The collision latches, enum a2600_tia_cx bits. */
    uint16_t cx;
    a2600_tia_channel ch[2];
    uint8_t audio_phase;
    uint32_t audio_sum;
    uint8_t audio_clocks;
    /** @brief Sound samples made since reset. */
    uint64_t samples;
    /** @brief INPT4/5: latch mode (VBLANK bit 6), latched value, the pin level. */
    bool trig_latch;
    bool trig_value[2];
    bool trig_pin[2];
    /** @brief INPT0-3: dumped to ground (VBLANK bit 7), clock the dump ended, charge clocks. */
    bool dumped;
    uint64_t dump_end;
    uint32_t paddle[4];
    /** @brief Line of the frame the beam is on, counted from VSYNC set. */
    uint32_t line;
    /** @brief Frames completed (VSYNC set) since reset. */
    uint64_t frames;
} a2600_tia_state;

/** @brief The device: state, frame buffer and sound buffer. */
typedef struct a2600_tia {
    a2600_tia_state s;
    /** @brief The frame the beam is drawing. */
    uint8_t frame[A2600_TIA_MAX_LINES][A2600_TIA_WIDTH];
    /** @brief The last completed frame, copied when VSYNC is set. */
    uint8_t done[A2600_TIA_MAX_LINES][A2600_TIA_WIDTH];
    /** @brief Lines in the last completed frame. */
    uint32_t frame_lines;
    uint16_t audio[A2600_TIA_AUDIO_BUF];
    size_t head;
    size_t count;
    /** @brief Samples dropped from a full buffer since reset. */
    uint64_t dropped;
} a2600_tia;

/** @brief Power on: every register 0, the beam at the start of line 0. */
void a2600_tia_reset(a2600_tia *t);
/** @brief Runs the chip up to color clock until. */
void a2600_tia_catch_up(a2600_tia *t, uint64_t until);
/**
 * @brief Catches up to time, then writes register addr (bits 0-5) with
 * data. Returns the CPU cycles the next CPU read waits on RDY: for WSYNC
 * the cycles to the end of the line, otherwise 0.
 */
uint32_t a2600_tia_write(a2600_tia *t, uint64_t time, uint8_t addr, uint8_t data);
/** @brief Catches up to time, then reads register addr (bits 0-3); bits 0-5 come from bus. */
uint8_t a2600_tia_read(a2600_tia *t, uint64_t time, uint8_t addr, uint8_t bus);
/** @brief Catches up to time, then sets fire button index (0 or 1); pressed drives the pin low. */
void a2600_tia_set_trigger(a2600_tia *t, uint64_t time, unsigned index, bool pressed);
/**
 * @brief Catches up to time, then sets paddle input index (0-3): the color
 * clocks its capacitor takes to charge past the trip point after the dump
 * ends, or A2600_TIA_PADDLE_OPEN.
 */
void a2600_tia_set_paddle(a2600_tia *t, uint64_t time, unsigned index, uint32_t charge);
/** @brief The color clock at which sound sample n completes. */
uint64_t a2600_tia_sample_end(uint64_t n);
/** @brief Moves up to max sound samples, oldest first, out of the buffer; returns how many. */
size_t a2600_tia_drain(a2600_tia *t, uint16_t *out, size_t max);
/** @brief The 0xRRGGBB color of code (0-127) on region's TV. */
uint32_t a2600_tia_rgb(a2600_region region, uint8_t code);
/** @brief Color clocks per second times den, and den, for region. */
uint64_t a2600_clock_hz_numerator(a2600_region region);
/** @brief The denominator of a2600_clock_hz_numerator. */
uint64_t a2600_clock_hz_denominator(a2600_region region);

#endif
