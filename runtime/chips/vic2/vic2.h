/**
 * @file vic2.h
 * @brief MOS 6566, 6567 (R56A and R8), 6569, 8562 and 8565 VIC-II video
 * interface chips. A C port of MAME's mos6566 (src/devices/video/mos6566.cpp,
 * Curt Coder, BSD-3-Clause, see NOTICE): the per-cycle raster state machine
 * (63 cycles x 312 lines on the 6569, 65 x 263 on the 6567R8, 64 x 262 on the
 * 6567R56A and the 6566), the bad line and display state, VC/VCBASE/RC/VMLI,
 * the c-access and g-access fetches with the idle and refresh accesses, BA
 * going low three cycles before AEC, sprite pointer and data accesses with
 * the sprite DMA, Y expansion crunch and MCBASE handling, the graphics
 * sequencer in all eight mode combinations (the invalid ones render black),
 * the border unit (38/40 column and 24/25 row flip-flops), the sprite
 * sequencer (expansion, multicolor, priority) and the collision unit with
 * its per-dot lag, the raster, collision and light pen interrupts, the light
 * pen latch and the register file $D000-$D02E with its unused bits reading 1,
 * including MAME's queue that delays a register write to the dot at which
 * each field of the chip sees it, and its per-process differences (NMOS 6566
 * to 6569, the HMOS 8562 and 8565 with their grey dot, sprite multicolor
 * flop and output delay).
 *
 * Not ported: MAME's device framework (device_t, devcb, memory spaces,
 * save_item, screen and bitmap objects); the VIC-IIe 8564 and 8566 of the
 * C128 (registers $2F and $30, the K lines, the 2 MHz fast mode and its
 * CPU clock changes, which need the C128 board), and the PHI0/phi2 output pin
 * (the board owns the clock). The state is the plain struct below, so a
 * board saves it by copying (the framebuffer is the board's).
 *
 * Time is the board's phi2 cycle, a monotonic uint64_t counted from 1: the
 * chip does one cycle (phi1 and phi2 of MAME's execute_run) per count. A CPU
 * bus access in cycle c is made after rl_vic2_run(v, c), so the chip has done
 * cycles up to c, and sees BA and AEC as they were in cycle c. The pins
 * callbacks report BA, AEC and /IRQ at the number of the cycle in which they
 * changed (a collision interrupt is raised while the dots of a cycle are
 * drawn, which the chip does lazily, at the start of the next cycle or when
 * a register read needs them).
 *
 * The CPU is halted while BA is low on a read. rl_vic2_cpu_after tells the
 * board by which cycle a CPU has done n cycles given the BA stalls (it
 * looks ahead on a copy of the chip, as rl_a8_cpu_after does), so lifted
 * code can be run in blocks with each bus access timed; the BA callback
 * serves a board that steps the CPU cycle by cycle. A write cycle is never
 * stalled (rl_vic2_cpu_wait takes the access kind); rl_vic2_cpu_after
 * assumes every cycle is a read.
 *
 * Output: one byte per pixel, the VIC's colour index 0-15, for the visible
 * area including the border at the size MAME uses (384 x 272 for the 6569
 * and 8565, 384 x 247 for the NTSC chips), into the board's buffer. The
 * board converts with the palette tables below.
 */
#ifndef RELIFT_CHIPS_VIC2_H
#define RELIFT_CHIPS_VIC2_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    RL_VIC2_6566,
    RL_VIC2_6567R56A,
    RL_VIC2_6567,
    RL_VIC2_8562,
    RL_VIC2_6569,
    RL_VIC2_8565,
} rl_vic2_model;

enum {
    RL_VIC2_FB_WIDTH = 384,
    RL_VIC2_FB_HEIGHT_PAL = 272,
    RL_VIC2_FB_HEIGHT_NTSC = 247,
    RL_VIC2_REGS = 0x2f,
    RL_VIC2_MAX_CYCLES = 65,
};

/** Colours 0-15 as 0xRRGGBB, MAME's PAL palette (6569, 8565). */
extern const uint32_t rl_vic2_palette_pal[16];
/** Colours 0-15 as 0xRRGGBB, MAME's NTSC palette (6566, 6567R8, 8562). */
extern const uint32_t rl_vic2_palette_ntsc[16];
/** Colours 0-15 as 0xRRGGBB, MAME's palette for the old 6567R56A. */
extern const uint32_t rl_vic2_palette_ntsc_old[16];

/**
 * Pin callbacks, any of which may be NULL. read serves a 14-bit video
 * memory read at addr (the 16 KB bank the board selected through CIA2
 * port A, with the character ROM at $1000-$1FFF and $9000-$9FFF of banks
 * 0 and 2 applied); it must not change state. charrom says whether addr
 * reads the character ROM rather than RAM (MAME's charrom callback; the chip
 * uses it for the mode-change glitch of the NMOS chips); color reads colour
 * RAM at a 10-bit offset (the low four bits are used; while AEC is high, rl_vic2_aec_r, the real
 * chip reads whatever the CPU presents, which the board decides). irq,
 * ba and aec receive the level and the cycle at which it changed (irq: true
 * is asserted, the pin low; ba and aec: true is the pin high, so BA low is
 * the CPU being held and AEC low is the VIC owning the bus). frame is called
 * when the last row of the visible area has been drawn. No callback may call
 * back into the chip (the rl_vic2_*_r getters are fine).
 */
typedef struct {
    void *user;
    uint8_t (*read)(void *user, uint16_t addr);
    bool (*charrom)(void *user, uint16_t addr);
    uint8_t (*color)(void *user, uint16_t offset);
    void (*irq)(void *user, uint64_t cycle, bool asserted);
    void (*ba)(void *user, uint64_t cycle, bool level);
    void (*aec)(void *user, uint64_t cycle, bool level);
    void (*frame)(void *user, uint64_t cycle);
} rl_vic2_pins;

struct rl_vic2_timing;
struct rl_vic2_process;

/** One entry of the per-cycle decode of a raster line. Private. */
typedef struct {
    uint16_t strobes;
    int8_t spr_pointer;
    int8_t spr_data;
    uint8_t spr_ba;
} rl_vic2_decode;

/** A register write waiting for the dot at which the chip sees it. Private. */
typedef struct {
    uint8_t reg;
    uint8_t data;
    uint8_t mask;
    uint64_t when;
} rl_vic2_queued;

/** A chip. Plain state: copy it to save it. Fields are private to vic2.c. */
typedef struct {
    rl_vic2_pins pins;
    rl_vic2_model model;
    const struct rl_vic2_timing *timing;
    const struct rl_vic2_process *process;
    uint8_t *fb;
    int fb_first_row;
    int fb_first_col;
    int fb_width;
    int fb_height;
    bool ahead;
    bool ahead_hit;
    uint64_t cycle;
    uint64_t cb_cycle;
    uint64_t draw_cycle;

    bool ba;
    bool aec;
    uint8_t aec_delay;
    uint8_t reg[0x40];
    int rasterline;
    int lc;
    int raster_x;
    uint8_t last_data;
    int bus_slot;
    bool lp;
    bool lp_latched_this_frame;
    bool lp_pending;
    int ba_out;
    int aec_out;
    int beam_line;
    uint8_t irq_flags;
    uint8_t irq_enable;
    uint8_t irq_out;
    bool raster_irq_done;

    bool badline;
    bool badlines_enabled;
    bool display_state;
    uint8_t fetch_cr1;
    uint16_t vc;
    uint16_t vcbase;
    uint8_t vmli;
    uint8_t rc;
    uint8_t refresh;
    uint8_t matrix[64];
    uint8_t color[64];

    uint8_t spr_dma;
    uint8_t spr_disp;
    uint8_t spr_yff;
    uint8_t spr_mcbase[8];
    uint8_t spr_mc[8];
    uint8_t spr_pointer[8];
    uint8_t spr_byte[8][3];

    uint8_t spr_pending;
    uint8_t spr_active;
    uint8_t spr_halt;
    uint32_t spr_shift_data[8];
    uint8_t spr_xphase;
    uint8_t spr_mcphase;
    uint8_t spr_pixel[8];

    uint8_t dreg[0x40];
    uint8_t pixel_color[4];
    uint16_t pixel_row[4];
    uint16_t pixel_col[4];
    uint8_t pixel_index;
    uint8_t pixel_count;
    uint8_t color_write;
    uint8_t coll_mm[8];
    uint8_t coll_md[8];
    uint8_t coll_index;
    uint64_t coll_clear[2];
    rl_vic2_queued queue[32];
    uint8_t queue_count;
    uint64_t write_last[0x40];
    uint64_t dot;
    uint64_t cycle_dot;
    uint16_t draw_row;
    uint16_t draw_col;
    uint8_t draw_pos;

    uint8_t latch_gfx[2];
    uint16_t latch_vbuf[2];
    uint8_t seq_shift;
    uint16_t seq_vbuf;
    uint8_t seq_count;
    uint8_t seq_mc;
    bool seq_mcm;
    bool seq_cell_mc;
    uint8_t seq_bmm;
    uint8_t seq_xscroll;

    bool main_border;
    bool vert_border;
    bool vert_ff;

    rl_vic2_decode decode[RL_VIC2_MAX_CYCLES + 1];
    uint16_t phase_x[2 * RL_VIC2_MAX_CYCLES];
} rl_vic2;

/**
 * Sets a chip up as a model with its pin callbacks (copied) and the
 * framebuffer (RL_VIC2_FB_WIDTH by rl_vic2_fb_height(model) bytes, the
 * board's, outliving the chip; NULL draws nothing), and resets it at the
 * given cycle: the chip starts on line 0 at cycle 14 of the line, as MAME's
 * reset does, and `cycle` cycles are counted as already done.
 */
void rl_vic2_init(rl_vic2 *v, rl_vic2_model model, const rl_vic2_pins *pins, uint8_t *fb, uint64_t cycle);
/** Hardware reset; the next cycle reports BA and AEC again. */
void rl_vic2_reset(rl_vic2 *v);
/** Runs the chip up to the given cycle (a no-op when it is already there or past it). */
void rl_vic2_run(rl_vic2 *v, uint64_t cycle);
/**
 * A cycle after the chip's present one before which running changes
 * neither /IRQ, BA, AEC nor the frame callback, with the present registers
 * and no further writes: the next raster interrupt, the first BA or AEC
 * change in the next two lines (a lookahead on a copy), the end of the frame,
 * and every cycle while a collision interrupt is enabled with sprites on.
 * Running to the returned cycle minus one is safe.
 */
uint64_t rl_vic2_next_event(const rl_vic2 *v);

/** Register read with its side effects (collision and IRQ registers draw first, collision registers clear); run first. */
uint8_t rl_vic2_read(rl_vic2 *v, unsigned reg);
/** Register read without side effects, the debugger's view. */
uint8_t rl_vic2_peek(const rl_vic2 *v, unsigned reg);
/** Register write; run first. */
void rl_vic2_write(rl_vic2 *v, unsigned reg, uint8_t value);
/** Drives the light pen pin (active low); a falling edge latches the beam position once per frame. */
void rl_vic2_lp_w(rl_vic2 *v, bool level);

/**
 * The number of cycles done when a CPU that has done `cycle` cycles (and
 * the chip has been run to) has done n more, skipping every cycle in which
 * BA is low (all taken as reads). Catches up to cycle, then predicts from
 * the present registers on a copy, so ask again after a register write.
 */
uint64_t rl_vic2_cpu_after(rl_vic2 *v, uint64_t cycle, uint32_t n);
/**
 * The first cycle count at or after `cycle` + 1 in which a CPU access can
 * be made: the next one for a write, the next with BA high for a read.
 * Same prediction as rl_vic2_cpu_after.
 */
uint64_t rl_vic2_cpu_wait(rl_vic2 *v, uint64_t cycle, bool write);

/** The number of cycles the chip has done. */
uint64_t rl_vic2_cycle(const rl_vic2 *v);
/**
 * The last byte the chip fetched from memory (its phi1 or phi2 access of the
 * latest cycle run), which is what the data bus holds for the lines that
 * nothing else drives: the upper nibble of a colour RAM read. 0 after reset.
 */
uint8_t rl_vic2_bus(const rl_vic2 *v);
/** The raster line register value (0-311) as a CPU would read it now. */
unsigned rl_vic2_raster(const rl_vic2 *v);
/** The cycle of the line (1-based) that the chip does next. */
unsigned rl_vic2_line_cycle(const rl_vic2 *v);
/** True while /IRQ is asserted. */
bool rl_vic2_irq_r(const rl_vic2 *v);
/** The BA pin level (low holds the CPU). */
bool rl_vic2_ba_r(const rl_vic2 *v);
/** The AEC pin level (low means the VIC drives the bus). */
bool rl_vic2_aec_r(const rl_vic2 *v);
/** Cycles per raster line of a model. */
unsigned rl_vic2_cycles_per_line(rl_vic2_model model);
/** Raster lines per frame of a model. */
unsigned rl_vic2_lines(rl_vic2_model model);
/** Rows of the framebuffer of a model (width is RL_VIC2_FB_WIDTH). */
unsigned rl_vic2_fb_height(rl_vic2_model model);
/** The palette of a model (the NTSC chips, the old 6567R56A and the PAL chips differ). */
const uint32_t *rl_vic2_palette(rl_vic2_model model);
/**
 * Cycles from now until the beam reaches rasterline at raster x position
 * raster_x (MAME's time_until_pos), for aiming a light pen.
 */
uint64_t rl_vic2_cycles_until_pos(const rl_vic2 *v, int rasterline, int raster_x);
/** The same for a light pen crosshair given in 0-255 units of the visible picture (time_until_lightpen_pos). */
uint64_t rl_vic2_cycles_until_lightpen_pos(const rl_vic2 *v, int x255, int y255);

#endif
