/**
 * @file prc.h
 * @brief The Pokémon Mini program rendering chip ($2080 to $208F): the
 * frame counter (PRC_CNT, 65 counts a frame, $01 to $41) and frame divider
 * (PRC_RATE: the divide rate in bits 3-1, bit 0 stored, the divider position
 * in bits 7-4), the map stage (four map sizes, the tile map at $1360, the
 * tile base, scroll clamped to the map when written, invert), the sprite
 * stage (24 sprites of 16 x 16 at $1300-$135F, mask and graphic tiles,
 * flips, invert, drawn from sprite 23 to 0), the frame copy of $1000-$12FF
 * to the LCD controller, the CPU stall while the stages run, the two
 * interrupts (source $03 when the frame is copied, $04 at the end of each
 * frame the divider selects) and the LCD refresh at every frame end.
 *
 * In a frame the divider selects (its position has reached the divide rate
 * minus one) the PRC renders the map and sprites when the count is $18 and
 * copy plus map or sprites are enabled, and copies when the count is $39
 * and copy is enabled; a stage whose enables are set later in that count
 * runs at the clock after the write. The CPU stalls from the first stage
 * until the count reaches stall_end of the next frame. At a frame's end the
 * divider position counts up, or in a selected frame goes back to 0 and
 * source $04 rises. Writing a new divide rate puts the position back to 0.
 *
 * Relift's own code from the pokemon-mini.net hardware documentation and
 * pm-dev-docs PM_PRC (commit f35f0c6023795ce8b508a452720ebb17e1a57b07): the
 * register bits, the map, sprite and copy stages, the divider and the CPU
 * time each mode takes. The frame length and the stall end follow
 * pm-dev-docs' timer measurement (pm_prc_timing_exact); the readable bits,
 * the power-on count and the clock a stage starts at follow PokeMini,
 * checked by check/oracle/pokemini.
 */
#ifndef RELIFT_POKEMINI_PRC_H
#define RELIFT_POKEMINI_PRC_H

#include <stdint.h>

#include "lcd.h"

/** @brief The interrupt sources. */
#define PM_PRC_IRQ_COPY 0x03u
#define PM_PRC_IRQ_FRAME 0x04u
/** @brief The counts of a frame: the counter shows $01 to $41 and ends the frame at $42. */
#define PM_PRC_FRAME_END 0x42u
/** @brief The counts the render and copy stages start at. */
#define PM_PRC_RENDER_COUNT 0x18u
#define PM_PRC_COPY_COUNT 0x39u

/** @brief How the counter runs. */
typedef struct pm_prc_timing {
    /** @brief One count lasts num / den clocks. */
    uint64_t num, den;
    /** @brief The count of the next frame at which the CPU stall ends. */
    uint8_t stall_end;
    /** @brief The CPU waits in steps of this many clocks from the clock it asks (1: none). */
    uint8_t stall_step;
    /** @brief The divider used until PRC_RATE is first written (0: the one PRC_RATE selects). */
    uint8_t power_on_divider;
} pm_prc_timing;

/**
 * @brief pm-dev-docs PM_PRC: a frame of 55638 clocks (the measured 55634
 * plus the 3 to 4 clocks of the measuring instructions), the stall to count
 * $03 of the next frame (44 counts with the map or sprites, 11 with copy
 * only).
 */
extern const pm_prc_timing pm_prc_timing_exact;
/**
 * @brief PokeMini's counter (2^24 / 19622 clocks a count), stall (to the
 * frame end, in steps of 32 clocks) and power-on divider (2 while PRC_RATE
 * reads rate 7), for check/oracle/pokemini only.
 */
extern const pm_prc_timing pm_prc_timing_pokemini;

/** @brief Called for each interrupt source the PRC raises, with its clock. */
typedef void pm_prc_irq(void *opaque, uint8_t irq, uint64_t when);
/** @brief Called after each LCD refresh with the frame the panel shows (pm_lcd.frame) and its clock. */
typedef void pm_prc_frame(void *opaque, const uint8_t *frame, uint64_t when);
/** @brief A byte of the 24-bit bus as the PRC reads it, with no side effect. */
typedef uint8_t pm_prc_read(void *opaque, uint32_t addr);

/** @brief The PRC. */
typedef struct pm_prc {
    /** @brief PRC_MODE, PRC_RATE and the base and scroll registers as stored (their readable bits). */
    uint8_t mode, rate, map_lo, map_mid, map_hi, scroll_y, scroll_x, spr_lo, spr_mid, spr_hi;
    /** @brief The scroll the map renders at, and the map size in tiles. */
    uint8_t map_px, map_py, map_w, map_h;
    /** @brief The count and the clock and count it is measured from. */
    uint8_t count, origin_count;
    uint64_t origin;
    /** @brief Whether this frame rendered and copied, and whether PRC_RATE was written since power on. */
    uint8_t rendered, copied, rate_written;
    /** @brief A stage enabled during its count runs at this clock (PM_NEVER: none). */
    uint64_t kick;
    /** @brief The CPU stall: from stall_from to before stall_to. */
    uint64_t stall_from, stall_to;
    /** @brief Frames ended, stages run, stalls begun. */
    uint64_t frames, renders, copies, stalls;
    /** @brief The clock the PRC has run to. */
    uint64_t now;
    /** @brief The frame buffer $1000-$12FF and the map and sprite RAM ($1000-$1FFF of the window). */
    uint8_t *ram;
    pm_prc_read *read;
    void *read_opaque;
    pm_lcd *lcd;
    const pm_prc_timing *timing;
    pm_prc_irq *irq;
    void *opaque;
    /** @brief The refresh output (NULL: none) and its opaque. */
    pm_prc_frame *frame;
    void *frame_opaque;
} pm_prc;

/** @brief Power on at clock 0 with the hardware timing. ram is the window's $1000-$1FFF. */
void pm_prc_reset(pm_prc *p, uint8_t *ram, pm_prc_read *read, void *read_opaque, pm_lcd *lcd, pm_prc_irq *irq,
                  void *opaque);
/** @brief Whether the PRC answers register reg (the low byte of $20xx). */
int pm_prc_owns(uint8_t reg);
/** @brief Runs the PRC to clock until: its stages, interrupts and LCD refreshes at their clocks. */
void pm_prc_catch_up(pm_prc *p, uint64_t until);
/** @brief The first clock after p->now at which an interrupt may rise, or PM_NEVER. */
uint64_t pm_prc_next_event(const pm_prc *p);
/** @brief Catches up to now, then reads register reg. */
uint8_t pm_prc_read_reg(pm_prc *p, uint64_t now, uint8_t reg);
/** @brief Register reg as the last catch-up left it, with no effect. */
uint8_t pm_prc_peek(const pm_prc *p, uint8_t reg);
/** @brief Catches up to now, then writes register reg. */
void pm_prc_write(pm_prc *p, uint64_t now, uint8_t reg, uint8_t value);
/** @brief Catches up to now: the clock the CPU may run again, now when it is not stalled. Asked between instructions. */
uint64_t pm_prc_stall_end(pm_prc *p, uint64_t now);
/** @brief Renders the map and sprite stages into the frame buffer now. */
void pm_prc_render(pm_prc *p);

#endif
