/**
 * @file gtia.h
 * @brief CTIA and GTIA (C014805 NTSC, C014889 PAL): the color, player/missile
 * and collision chip of the Atari 400/800, XL, XE, XEGS and the 5200.
 *
 * Time is machine cycles from reset, as in antic.h. GTIA draws what the
 * attached ANTIC sends for each color clock (playfield codes, or the raw
 * high-resolution and GTIA-mode bits) together with four players and four
 * missiles, applies priority (PRIOR) and latches collisions. Catching GTIA
 * up first catches its ANTIC up, so a register write lands on the exact
 * color clock.
 *
 * The frame holds RL_GTIA_WIDTH half color clocks per line (high-resolution
 * pixels are half a color clock) as 8-bit color codes, hue in bits 4-7 and
 * luminance in bits 1-3; row 0 is the first line of the frame. Palettes turn
 * codes into RGB.
 *
 * Inputs: the four trigger pins (joystick buttons; on the 5200 the
 * controller's lower buttons) and the CONSOL keys. CONSOL bits 0-3 written
 * are outputs: the computers' keyboard speaker is bit 3, read by
 * rl_gtia_consol_out; the 5200 uses bit 2 to enable the pots and bits 0-1
 * to pick the controller port, which the machine reads the same way. A
 * machine that feeds CONSOL to POKEY's key or pot scan (the 5200) calls
 * rl_pokey_catch_up(p, cycle) before rl_gtia_write of CONSOL at cycle, so
 * scans before the write see the old port.
 */
#ifndef RELIFT_CHIPS_GTIA_H
#define RELIFT_CHIPS_GTIA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "antic.h"

/** @brief Half color clocks per frame line. */
#define RL_GTIA_WIDTH 456u
/** @brief Lines the frame holds (PAL). */
#define RL_GTIA_MAX_LINES 312u

/** @brief Write registers (address bits 0-4). */
enum rl_gtia_wreg {
    RL_GTIA_HPOSP0 = 0x00, RL_GTIA_HPOSP1, RL_GTIA_HPOSP2, RL_GTIA_HPOSP3, RL_GTIA_HPOSM0,
    RL_GTIA_HPOSM1, RL_GTIA_HPOSM2, RL_GTIA_HPOSM3, RL_GTIA_SIZEP0, RL_GTIA_SIZEP1, RL_GTIA_SIZEP2,
    RL_GTIA_SIZEP3, RL_GTIA_SIZEM, RL_GTIA_GRAFP0, RL_GTIA_GRAFP1, RL_GTIA_GRAFP2, RL_GTIA_GRAFP3,
    RL_GTIA_GRAFM, RL_GTIA_COLPM0, RL_GTIA_COLPM1, RL_GTIA_COLPM2, RL_GTIA_COLPM3, RL_GTIA_COLPF0,
    RL_GTIA_COLPF1, RL_GTIA_COLPF2, RL_GTIA_COLPF3, RL_GTIA_COLBK, RL_GTIA_PRIOR, RL_GTIA_VDELAY,
    RL_GTIA_GRACTL, RL_GTIA_HITCLR, RL_GTIA_CONSOL
};
/** @brief Read registers (address bits 0-4). */
enum rl_gtia_rreg {
    RL_GTIA_M0PF = 0x00, RL_GTIA_M1PF, RL_GTIA_M2PF, RL_GTIA_M3PF, RL_GTIA_P0PF, RL_GTIA_P1PF,
    RL_GTIA_P2PF, RL_GTIA_P3PF, RL_GTIA_M0PL, RL_GTIA_M1PL, RL_GTIA_M2PL, RL_GTIA_M3PL, RL_GTIA_P0PL,
    RL_GTIA_P1PL, RL_GTIA_P2PL, RL_GTIA_P3PL, RL_GTIA_TRIG0, RL_GTIA_TRIG1, RL_GTIA_TRIG2,
    RL_GTIA_TRIG3, RL_GTIA_PAL, RL_GTIA_CONSOL_R = 0x1F
};
/** @brief CONSOL key bits (low = pressed on the pins; the API takes pressed = true). */
enum rl_gtia_consol {
    RL_GTIA_START = 1u << 0, RL_GTIA_SELECT = 1u << 1, RL_GTIA_OPTION = 1u << 2
};
/** @brief Which chip: the CTIA has no GTIA modes (PRIOR bits 6-7). */
typedef enum rl_gtia_kind { RL_GTIA_KIND_GTIA, RL_GTIA_KIND_CTIA } rl_gtia_kind;

/** @brief A player or missile: position, size, graphics and scan state. */
typedef struct rl_gtia_object {
    uint8_t hpos;
    uint8_t size;
    uint8_t graf;
} rl_gtia_object;

/** @brief Everything a save state holds. */
typedef struct rl_gtia_state {
    uint64_t cycle;
    rl_atari_region region;
    rl_gtia_kind kind;
    rl_gtia_object player[4];
    rl_gtia_object missile[4];
    uint8_t colpm[4], colpf[4], colbk;
    uint8_t prior, vdelay, gractl;
    /** @brief Collision latches: missile-playfield, player-playfield, missile-player, player-player (4 bits each object). */
    uint8_t mpf[4], ppf[4], mpl[4], ppl[4];
    /** @brief The trigger pins (true = pressed) and the GRACTL bit 2 latches. */
    bool trig_pin[4];
    bool trig_latch[4];
    /** @brief CONSOL: keys held (rl_gtia_consol bits) and the output bits written. */
    uint8_t consol_keys;
    uint8_t consol_out;
    uint32_t line;
    uint64_t frames;
} rl_gtia_state;

/** @brief The device: state and frame buffers. */
typedef struct rl_gtia {
    rl_gtia_state s;
    rl_antic *antic;
    /** @brief The frame being drawn. */
    uint8_t frame[RL_GTIA_MAX_LINES][RL_GTIA_WIDTH];
    /** @brief The last completed frame, copied at the end of the last line. */
    uint8_t done[RL_GTIA_MAX_LINES][RL_GTIA_WIDTH];
    uint32_t frame_lines;
} rl_gtia;

/** @brief Power on: kind and region, the ANTIC that feeds it (rl_antic_reset links back). */
void rl_gtia_reset(rl_gtia *g, rl_gtia_kind kind, rl_atari_region region, rl_antic *antic);
/** @brief Runs the chip up to cycle until: it catches its ANTIC up, which draws GTIA as it goes. */
void rl_gtia_catch_up(rl_gtia *g, uint64_t until);
/** @brief Catches up to cycle, then writes register addr (bits 0-4). */
void rl_gtia_write(rl_gtia *g, uint64_t cycle, uint8_t addr, uint8_t data);
/** @brief Catches up to cycle, then reads register addr (bits 0-4); bus fills undriven bits. */
uint8_t rl_gtia_read(rl_gtia *g, uint64_t cycle, uint8_t addr, uint8_t bus);
/** @brief A player/missile DMA write from ANTIC (GRAFPn or GRAFM) at cycle; ANTIC calls it, and it never calls ANTIC. */
void rl_gtia_pm_dma(rl_gtia *g, uint64_t cycle, uint8_t addr, uint8_t data);
/** @brief Draws the two color clocks of cycle x of line from ANTIC's codes; ANTIC calls it for every cycle and it never calls ANTIC. */
void rl_gtia_render(rl_gtia *g, uint32_t line, uint32_t x);
/** @brief Catches up to cycle, then sets trigger index (0-3). */
void rl_gtia_set_trigger(rl_gtia *g, uint64_t cycle, unsigned index, bool pressed);
/** @brief Catches up to cycle, then sets the held CONSOL keys (rl_gtia_consol bits). */
void rl_gtia_set_consol(rl_gtia *g, uint64_t cycle, uint8_t keys);
/** @brief The CONSOL output bits (0-3) last written: speaker (bit 3), 5200 pot enable and port select. */
uint8_t rl_gtia_consol_out(const rl_gtia *g);
/** @brief The 0xRRGGBB color of code on region's TV. */
uint32_t rl_gtia_rgb(rl_atari_region region, uint8_t code);

#endif
