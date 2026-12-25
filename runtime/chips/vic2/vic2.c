/**
 * @file vic2.c
 * @brief MOS 6566/6567/6569/8562/8565 VIC-II, a C port of MAME's mos6566
 * (BSD-3-Clause, see NOTICE). See vic2.h.
 */
#include "vic2.h"

#include <string.h>

#define BIT(v, n) (((v) >> (n)) & 1)

#define FIRST_BAD_LINE 0x30
#define LAST_BAD_LINE 0xf7

#define IRQ_RST 0x01
#define IRQ_MBC 0x02
#define IRQ_MMC 0x04
#define IRQ_LP 0x08

#define REGISTER_LPX 0x13
#define REGISTER_LPY 0x14
#define REGISTER_CR1 0x11
#define REGISTER_RASTER 0x12
#define REGISTER_CR2 0x16
#define REGISTER_MEMORY 0x18
#define REGISTER_MSE 0x15
#define REGISTER_MYE 0x17
#define REGISTER_MDP 0x1b
#define REGISTER_MMC 0x1c
#define REGISTER_MXE 0x1d
#define REGISTER_MM 0x1e
#define REGISTER_MD 0x1f
#define REGISTER_EC 0x20
#define REGISTER_B0C 0x21
#define REGISTER_MM0 0x25
#define REGISTER_MM1 0x26
#define REGISTER_M0C 0x27

#define CYCLE_DOTS 8
#define PHI2_START 4

#define SEEN_LIVE 0
#define SEEN_SPRITE_MUX 2
#define SEEN_SPRITE_DECODE 3
#define SEEN_PHI2 PHI2_START
#define SEEN_HMOS_FALL (PHI2_START + 1)
#define SEEN_CYCLE_END CYCLE_DOTS

#define NMOS_FALL_LAG_BMM 2
#define NMOS_FALL_LAG_ECM 2
#define NMOS_FALL_LAG_MCM_IN_ECM 1

#define MCM_FLOP_DOT 3
#define CELL_MC_BMM_DELAY 2

#define LIGHTPEN_LATENCY_PAL 39
#define LIGHTPEN_LATENCY_NTSC 53

#define COLLISION_LAG 8
#define COLLISION_CLEAR_HOLD (COLLISION_LAG + PHI2_START)
#define COLLISION_READ_DELAY 0

#define SPRITE_SLOT_FROZEN_HIRES 2
#define SPRITE_SLOT_HALT 3
#define SPRITE_SLOT_ACTIVE_CLEAR 10
#define SPRITE_SLOT_RELOAD 12
#define SPRITE_SLOT_RESUME 15
#define SPRITE_SLOT_DOTS 16

#define SPRITE_BA_LEAD 3
#define SPRITE_BA_CYCLES 5

#define CYCLE_VC_LOAD 14
#define CYCLE_REFRESH_FIRST 11
#define CYCLE_REFRESH_LAST 15
#define CYCLE_MATRIX_FIRST 15
#define CYCLE_MATRIX_LAST 54
#define CYCLE_BA_FIRST 12
#define CYCLE_BA_LAST 54
#define CYCLE_GRAPHICS_FIRST 16
#define CYCLE_GRAPHICS_LAST 55
#define CYCLE_SPRITE_MCBASE 16
#define CYCLE_SPRITE_YEXP 56
#define CYCLE_ROW_END 58

#define BORDER_LEFT_X_40 24
#define BORDER_LEFT_X_38 31
#define BORDER_RIGHT_X_40 344
#define BORDER_RIGHT_X_38 335

#define BORDER_TOP_LINE_25 51
#define BORDER_TOP_LINE_24 55
#define BORDER_BOTTOM_LINE_25 251
#define BORDER_BOTTOM_LINE_24 247

#define FIRST_DISP_LINE_NTSC 0x1c
#define FIRST_DISP_LINE_PAL 0x10
#define FIRST_COLUMN 92

enum {
    DECODE_LINE_START = 0x0001,
    DECODE_FRAME_START = 0x0002,
    DECODE_REFRESH = 0x0004,
    DECODE_BADLINE_BA = 0x0008,
    DECODE_VC_LOAD = 0x0010,
    DECODE_MATRIX = 0x0020,
    DECODE_GRAPHICS = 0x0040,
    DECODE_SPR_MCBASE = 0x0080,
    DECODE_SPR_DMA = 0x0100,
    DECODE_SPR_YEXP = 0x0200,
    DECODE_ROW_END = 0x0400,
    DECODE_SPR_DISPLAY = 0x0800,
    DECODE_SPR_SLOT = 0x1000,
};

const uint32_t rl_vic2_palette_pal[16] = {
    0x000000, 0xffffff, 0x96282e, 0x5bd6ce, 0x9f2dad, 0x41b936, 0x2724c4, 0xeff347,
    0x9f4815, 0x5e3500, 0xda5f66, 0x474747, 0x787878, 0x91ff84, 0x6864ff, 0xaeaeae,
};

const uint32_t rl_vic2_palette_ntsc[16] = {
    0x000000, 0xffffff, 0x7c352b, 0x5aa6b1, 0x694185, 0x5d8643, 0x212e78, 0xcfbe6f,
    0x894a26, 0x5b3300, 0xaf6459, 0x434343, 0x6b6b6b, 0xa0cb84, 0x5665b3, 0x959595,
};

const uint32_t rl_vic2_palette_ntsc_old[16] = {
    0x000000, 0xffffff, 0x6b241a, 0x87d3de, 0x9169ad, 0x68914e, 0x27347e, 0xd2c172,
    0xad6e4a, 0x5a3200, 0xb3685d, 0x383838, 0x7d7d7d, 0xa7d28b, 0x6a79c7, 0xbdbdbd,
};

static const uint8_t UNUSED_BITS[0x40] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x00, 0x01, 0x70, 0xf0, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
};

typedef struct rl_vic2_timing {
    int cycles_per_line;
    int lines;
    int line_pixels;
    int first_x;
    int x_stall_phase;
    int x_stall_length;
    int spr_first_cycle;
    int spr_dma_cycle;
    int spr_disp_cycle;
    int row_shift;
    int blank_end;
    int burst_length;
    int first_row;
    int height;
} rl_vic2_timing;

typedef struct rl_vic2_process {
    bool asymmetric_mode_edges;
    bool hmos_sprite_mc_flop;
    bool grey_dot;
    int output_lag;
    int mmc_seen;
    int lightpen_x_offset;
    bool lightpen_frame_irq_only;
    unsigned dma_delay_idle_address;
} rl_vic2_process;

typedef struct {
    uint16_t strobes;
    uint8_t cr1;
    uint8_t cr2;
    uint8_t mode;
    uint8_t mcm_flop_dot;
    bool sprites;
    bool collisions;
} dot_controls;

static const rl_vic2_timing TIMING_PAL = {
    .cycles_per_line = 63, .lines = 312, .line_pixels = 504, .first_x = 0x194,
    .x_stall_phase = 2 * 63, .x_stall_length = 0,
    .spr_first_cycle = 58, .spr_dma_cycle = 55, .spr_disp_cycle = 58,
    .row_shift = 0, .blank_end = 0x1e0, .burst_length = 2,
    .first_row = FIRST_DISP_LINE_PAL, .height = RL_VIC2_FB_HEIGHT_PAL,
};

static const rl_vic2_timing TIMING_NTSC = {
    .cycles_per_line = 65, .lines = 263, .line_pixels = 512, .first_x = 0x19c,
    .x_stall_phase = 123, .x_stall_length = 2,
    .spr_first_cycle = 59, .spr_dma_cycle = 56, .spr_disp_cycle = 59,
    .row_shift = 263 - FIRST_DISP_LINE_NTSC, .blank_end = 0x1db, .burst_length = 0,
    .first_row = 0, .height = RL_VIC2_FB_HEIGHT_NTSC,
};

static const rl_vic2_timing TIMING_NTSC_64 = {
    .cycles_per_line = 64, .lines = 262, .line_pixels = 512, .first_x = 0x19c,
    .x_stall_phase = 2 * 64, .x_stall_length = 0,
    .spr_first_cycle = 59, .spr_dma_cycle = 56, .spr_disp_cycle = 58,
    .row_shift = 262 - FIRST_DISP_LINE_NTSC, .blank_end = 0x1db, .burst_length = 0,
    .first_row = 0, .height = RL_VIC2_FB_HEIGHT_NTSC,
};

static const rl_vic2_process PROCESS_NMOS = {
    .asymmetric_mode_edges = true, .hmos_sprite_mc_flop = false, .grey_dot = false,
    .output_lag = 3, .mmc_seen = SEEN_SPRITE_DECODE, .lightpen_x_offset = 2,
    .lightpen_frame_irq_only = false, .dma_delay_idle_address = 0x38ff,
};

static const rl_vic2_process PROCESS_NMOS_OLD = {
    .asymmetric_mode_edges = true, .hmos_sprite_mc_flop = false, .grey_dot = false,
    .output_lag = 3, .mmc_seen = SEEN_SPRITE_DECODE, .lightpen_x_offset = 2,
    .lightpen_frame_irq_only = true, .dma_delay_idle_address = 0x38ff,
};

static const rl_vic2_process PROCESS_HMOS = {
    .asymmetric_mode_edges = false, .hmos_sprite_mc_flop = true, .grey_dot = true,
    .output_lag = 4, .mmc_seen = SEEN_SPRITE_MUX, .lightpen_x_offset = 1,
    .lightpen_frame_irq_only = false, .dma_delay_idle_address = 0x3807,
};

static bool is_ntsc(rl_vic2_model model)
{
    return model != RL_VIC2_6569 && model != RL_VIC2_8565;
}

static const rl_vic2_timing *timing_for(rl_vic2_model model)
{
    switch (model) {
    case RL_VIC2_6566:
    case RL_VIC2_6567R56A:
        return &TIMING_NTSC_64;
    case RL_VIC2_6567:
    case RL_VIC2_8562:
        return &TIMING_NTSC;
    default:
        return &TIMING_PAL;
    }
}

static const rl_vic2_process *process_for(rl_vic2_model model)
{
    switch (model) {
    case RL_VIC2_6567R56A:
        return &PROCESS_NMOS_OLD;
    case RL_VIC2_8562:
    case RL_VIC2_8565:
        return &PROCESS_HMOS;
    default:
        return &PROCESS_NMOS;
    }
}

unsigned rl_vic2_cycles_per_line(rl_vic2_model model) { return (unsigned)timing_for(model)->cycles_per_line; }

unsigned rl_vic2_lines(rl_vic2_model model) { return (unsigned)timing_for(model)->lines; }

unsigned rl_vic2_fb_height(rl_vic2_model model) { return (unsigned)timing_for(model)->height; }

const uint32_t *rl_vic2_palette(rl_vic2_model model)
{
    if (model == RL_VIC2_6567R56A)
        return rl_vic2_palette_ntsc_old;
    return is_ntsc(model) ? rl_vic2_palette_ntsc : rl_vic2_palette_pal;
}

static int imax(int a, int b) { return a > b ? a : b; }

static int ctz8(unsigned mask)
{
    int n = 0;
    while (!(mask & 1)) {
        mask >>= 1;
        n++;
    }
    return n;
}

static int phase_x(const rl_vic2 *v, int phase)
{
    const rl_vic2_timing *t = v->timing;
    if (phase >= t->x_stall_phase)
        phase = imax(t->x_stall_phase - 1, phase - t->x_stall_length);
    return (t->first_x + 4 * phase) % t->line_pixels;
}

static int sprite_cycle(const rl_vic2 *v, int sprite)
{
    const rl_vic2_timing *t = v->timing;
    return (t->spr_first_cycle - 1 + 2 * sprite) % t->cycles_per_line + 1;
}

static int sprite_slot_dot(const rl_vic2 *v, int dot)
{
    const rl_vic2_timing *t = v->timing;
    int slot_dot = dot + PHI2_START - CYCLE_DOTS * (t->spr_first_cycle - 1);
    if (slot_dot < 0)
        slot_dot += CYCLE_DOTS * t->cycles_per_line;
    return slot_dot;
}

static bool within(int cycle, int first, int last) { return cycle >= first && cycle <= last; }

static void build_decode(rl_vic2 *v)
{
    const rl_vic2_timing *t = v->timing;
    int cycles = t->cycles_per_line;

    for (int phase = 0; phase < 2 * cycles; phase++)
        v->phase_x[phase] = (uint16_t)phase_x(v, phase);

    for (int cycle = 1; cycle <= cycles; cycle++) {
        rl_vic2_decode *d = &v->decode[cycle];
        d->strobes = 0;
        if (cycle == 1)
            d->strobes |= DECODE_LINE_START;
        if (cycle == 2)
            d->strobes |= DECODE_FRAME_START;
        if (within(cycle, CYCLE_REFRESH_FIRST, CYCLE_REFRESH_LAST))
            d->strobes |= DECODE_REFRESH;
        if (within(cycle, CYCLE_BA_FIRST, CYCLE_BA_LAST))
            d->strobes |= DECODE_BADLINE_BA;
        if (cycle == CYCLE_VC_LOAD)
            d->strobes |= DECODE_VC_LOAD;
        if (within(cycle, CYCLE_MATRIX_FIRST, CYCLE_MATRIX_LAST))
            d->strobes |= DECODE_MATRIX;
        if (within(cycle, CYCLE_GRAPHICS_FIRST, CYCLE_GRAPHICS_LAST))
            d->strobes |= DECODE_GRAPHICS;
        if (cycle == CYCLE_SPRITE_MCBASE)
            d->strobes |= DECODE_SPR_MCBASE;
        if (within(cycle, t->spr_dma_cycle, t->spr_dma_cycle + 1))
            d->strobes |= DECODE_SPR_DMA;
        if (cycle == CYCLE_SPRITE_YEXP)
            d->strobes |= DECODE_SPR_YEXP;
        if (cycle == CYCLE_ROW_END)
            d->strobes |= DECODE_ROW_END;
        if (cycle == t->spr_disp_cycle)
            d->strobes |= DECODE_SPR_DISPLAY;
        for (int pos = 0; pos < CYCLE_DOTS; pos++)
            if (sprite_slot_dot(v, (cycle - 1) * CYCLE_DOTS + pos) < 8 * SPRITE_SLOT_DOTS)
                d->strobes |= DECODE_SPR_SLOT;

        d->spr_pointer = -1;
        d->spr_data = -1;
        d->spr_ba = 0;
        for (int i = 0; i < 8; i++) {
            int pointer = sprite_cycle(v, i);
            if (cycle == pointer)
                d->spr_pointer = (int8_t)i;
            else if (cycle == pointer % cycles + 1)
                d->spr_data = (int8_t)i;
            if (((cycle - (pointer - SPRITE_BA_LEAD) + 2 * cycles) % cycles) < SPRITE_BA_CYCLES)
                d->spr_ba |= (uint8_t)(1 << i);
        }
    }
}

void rl_vic2_reset(rl_vic2 *v)
{
    memset(v->reg, 0, sizeof v->reg);

    v->rasterline = 0;
    v->beam_line = 0;
    v->lc = 14;
    v->raster_x = phase_x(v, 2 * (v->lc - 1));
    v->last_data = 0;
    v->bus_slot = -1;
    v->lp_latched_this_frame = false;
    v->lp_pending = false;
    v->lp = true;

    v->ba = true;
    v->aec = true;
    v->aec_delay = 0xff;
    v->ba_out = -1;
    v->aec_out = -1;

    v->irq_flags = 0;
    v->irq_enable = 0;
    v->irq_out = 0;
    v->raster_irq_done = false;

    v->badline = false;
    v->badlines_enabled = false;
    v->display_state = false;
    v->fetch_cr1 = 0;
    v->vc = 0;
    v->vcbase = 0;
    v->vmli = 0;
    v->rc = 7;
    v->refresh = 0xff;
    memset(v->matrix, 0, sizeof v->matrix);
    memset(v->color, 0, sizeof v->color);

    v->spr_dma = 0;
    v->spr_disp = 0;
    v->spr_yff = 0xff;
    memset(v->spr_mcbase, 0, sizeof v->spr_mcbase);
    memset(v->spr_mc, 0, sizeof v->spr_mc);
    memset(v->spr_pointer, 0, sizeof v->spr_pointer);
    memset(v->spr_byte, 0, sizeof v->spr_byte);
    v->spr_pending = 0;
    v->spr_active = 0;
    v->spr_halt = 0;
    memset(v->spr_shift_data, 0, sizeof v->spr_shift_data);
    v->spr_xphase = 0;
    v->spr_mcphase = 0;
    memset(v->spr_pixel, 0, sizeof v->spr_pixel);

    memset(v->dreg, 0, sizeof v->dreg);
    memset(v->pixel_color, 0, sizeof v->pixel_color);
    memset(v->pixel_row, 0, sizeof v->pixel_row);
    memset(v->pixel_col, 0, sizeof v->pixel_col);
    v->pixel_index = 0;
    v->pixel_count = 0;
    v->color_write = 0xff;
    memset(v->coll_mm, 0, sizeof v->coll_mm);
    memset(v->coll_md, 0, sizeof v->coll_md);
    v->coll_index = 0;
    memset(v->coll_clear, 0, sizeof v->coll_clear);
    memset(v->write_last, 0, sizeof v->write_last);
    v->queue_count = 0;
    v->dot = 0;
    v->cycle_dot = 0;
    v->draw_row = 0;
    v->draw_col = 0;
    v->draw_pos = 8;
    v->draw_cycle = v->cycle;
    memset(v->latch_gfx, 0, sizeof v->latch_gfx);
    memset(v->latch_vbuf, 0, sizeof v->latch_vbuf);
    v->seq_shift = 0;
    v->seq_vbuf = 0;
    v->seq_count = 0;
    v->seq_mc = 0;
    v->seq_mcm = false;
    v->seq_cell_mc = false;
    v->seq_bmm = 0;
    v->seq_xscroll = 0;

    v->main_border = true;
    v->vert_border = true;
    v->vert_ff = true;
}

void rl_vic2_init(rl_vic2 *v, rl_vic2_model model, const rl_vic2_pins *pins, uint8_t *fb, uint64_t cycle)
{
    memset(v, 0, sizeof *v);
    v->pins = *pins;
    v->model = model;
    v->timing = timing_for(model);
    v->process = process_for(model);
    v->fb = fb;
    v->fb_first_row = v->timing->first_row;
    v->fb_first_col = FIRST_COLUMN;
    v->fb_width = RL_VIC2_FB_WIDTH;
    v->fb_height = v->timing->height;
    v->cycle = cycle;
    build_decode(v);
    rl_vic2_reset(v);
}

static void set_ba(rl_vic2 *v, bool state)
{
    if (v->ba != state) {
        v->ba = state;
        if (v->ba)
            v->aec_delay = 0xff;
    }
}

static void update_irq(rl_vic2 *v)
{
    uint8_t state = (v->irq_flags & v->irq_enable) != 0 ? 1 : 0;

    if (state != v->irq_out) {
        v->irq_out = state;
        if (v->ahead)
            v->ahead_hit = true;
        else if (v->pins.irq)
            v->pins.irq(v->pins.user, v->cb_cycle, state != 0);
    }
}

static void raise_irq(rl_vic2 *v, uint8_t mask)
{
    v->irq_flags |= mask;
    update_irq(v);
}

static void check_raster_irq(rl_vic2 *v)
{
    int compare = (BIT(v->reg[REGISTER_CR1], 7) << 8) | v->reg[REGISTER_RASTER];

    if (!v->raster_irq_done && v->rasterline == compare) {
        v->raster_irq_done = true;
        raise_irq(v, IRQ_RST);
    }
}

static uint8_t fetch(rl_vic2 *v, unsigned address)
{
    if (v->ahead)
        return 0xff;
    v->last_data = v->pins.read ? v->pins.read(v->pins.user, (uint16_t)(address & 0x3fff)) : 0xff;
    return v->last_data;
}

static uint8_t fetch_phi2(rl_vic2 *v, unsigned address)
{
    if (v->aec)
        return 0xff;
    return fetch(v, address);
}

static uint8_t read_color(rl_vic2 *v, unsigned offset)
{
    if (v->ahead || !v->pins.color)
        return 0;
    return v->pins.color(v->pins.user, (uint16_t)(offset & 0x3ff)) & 0x0f;
}

static bool is_charrom(rl_vic2 *v, unsigned address)
{
    if (v->ahead || !v->pins.charrom)
        return false;
    return v->pins.charrom(v->pins.user, (uint16_t)address);
}

static void line_start(rl_vic2 *v)
{
    v->beam_line = (v->beam_line == v->timing->lines - 1) ? 0 : (v->beam_line + 1);

    if (v->beam_line != 0)
        v->rasterline = v->beam_line;
}

static void update_badline(rl_vic2 *v)
{
    if (v->rasterline == FIRST_BAD_LINE && BIT(v->reg[REGISTER_CR1], 4))
        v->badlines_enabled = true;

    v->badline = v->badlines_enabled
            && v->rasterline >= FIRST_BAD_LINE
            && v->rasterline <= LAST_BAD_LINE
            && (v->rasterline & 7) == (v->reg[REGISTER_CR1] & 7);

    if (v->badline)
        v->display_state = true;
}

static void sprite_dma_check(rl_vic2 *v)
{
    for (int i = 0; i < 8; i++) {
        uint8_t mask = (uint8_t)(1 << i);

        if ((v->reg[REGISTER_MSE] & mask) && !(v->spr_dma & mask) && v->reg[1 + 2 * i] == (v->rasterline & 0xff)) {
            v->spr_dma |= mask;
            v->spr_mcbase[i] = 0;
            v->spr_yff |= mask;
        }
    }
}

static bool sprite_phase1(rl_vic2 *v, const rl_vic2_decode *decode)
{
    if (decode->spr_pointer >= 0) {
        int i = decode->spr_pointer;
        v->spr_pointer[i] = fetch(v, ((unsigned)(v->reg[REGISTER_MEMORY] & 0xf0) << 6) | 0x3f8 | (unsigned)i);
        return true;
    }

    if (decode->spr_data >= 0) {
        int i = decode->spr_data;
        if (BIT(v->spr_dma, i)) {
            v->spr_byte[i][1] = fetch(v, ((unsigned)v->spr_pointer[i] << 6) | (v->spr_mc[i] & 0x3f));
            v->spr_mc[i] = (v->spr_mc[i] + 1) & 0x3f;
        } else {
            v->spr_byte[i][1] = fetch(v, 0x3fff);
        }
        return true;
    }

    return false;
}

static void sprite_phase2(rl_vic2 *v, const rl_vic2_decode *decode)
{
    v->bus_slot = -1;

    bool pointer_cycle = decode->spr_pointer >= 0;
    int i = pointer_cycle ? decode->spr_pointer : decode->spr_data;
    if (i < 0)
        return;

    int byte = pointer_cycle ? 0 : 2;

    if (BIT(v->spr_dma, i)) {
        v->spr_byte[i][byte] = fetch_phi2(v, ((unsigned)v->spr_pointer[i] << 6) | (v->spr_mc[i] & 0x3f));
        v->spr_mc[i] = (v->spr_mc[i] + 1) & 0x3f;
    } else {
        v->spr_byte[i][byte] = 0xff;
        v->bus_slot = 3 * i + byte;
    }
}

static uint8_t fetch_mode(const rl_vic2 *v)
{
    const rl_vic2_process *p = v->process;
    return p->asymmetric_mode_edges ? (uint8_t)(v->reg[REGISTER_CR1] | (v->fetch_cr1 & 0x60)) : v->fetch_cr1;
}

static unsigned gfx_address(const rl_vic2 *v, uint8_t chr, uint8_t cr1)
{
    unsigned address;
    if (BIT(cr1, 5))
        address = ((unsigned)(v->reg[REGISTER_MEMORY] & 0x08) << 10) | ((unsigned)(v->vc & 0x3ff) << 3) | v->rc;
    else
        address = ((unsigned)(v->reg[REGISTER_MEMORY] & 0x0e) << 10) | ((unsigned)chr << 3) | v->rc;
    return BIT(cr1, 6) ? address & 0x39ff : address;
}

static void graphics_fetch(rl_vic2 *v, bool display, bool dma_delay)
{
    const rl_vic2_process *p = v->process;
    uint8_t mode = fetch_mode(v);
    bool ecm = BIT(mode, 6);

    v->latch_gfx[1] = v->latch_gfx[0];
    v->latch_vbuf[1] = v->latch_vbuf[0];

    if (display) {
        uint8_t chr = v->matrix[v->vmli];
        unsigned address = gfx_address(v, chr, mode);
        if (p->asymmetric_mode_edges && ((v->reg[REGISTER_CR1] ^ v->fetch_cr1) & 0x20)) {
            unsigned from = gfx_address(v, chr, v->fetch_cr1);
            unsigned to = gfx_address(v, chr, v->reg[REGISTER_CR1]);
            if (!is_charrom(v, from) && is_charrom(v, to))
                address = (from & 0xff) | (to & 0x3f00);
        }

        v->latch_gfx[0] = fetch(v, address);
        v->latch_vbuf[0] = (uint16_t)((v->color[v->vmli] << 8) | chr);

        v->vmli = (v->vmli + 1) & 0x3f;
        v->vc = (v->vc + 1) & 0x3ff;
    } else {
        v->latch_gfx[0] = fetch(v, ecm ? 0x39ff : dma_delay ? p->dma_delay_idle_address : 0x3fff);
        v->latch_vbuf[0] = 0;
    }

    if (v->vert_border) {
        v->latch_gfx[0] = 0;
        v->latch_vbuf[0] = v->latch_vbuf[1];
    }
}

static void matrix_fetch(rl_vic2 *v)
{
    unsigned address = ((unsigned)(v->reg[REGISTER_MEMORY] & 0xf0) << 6) | (v->vc & 0x3ff);

    v->matrix[v->vmli] = fetch_phi2(v, address);
    v->color[v->vmli] = read_color(v, address);
}

static int register_seen(int reg)
{
    if (reg <= 0x10)
        return SEEN_PHI2;
    if (reg == REGISTER_MDP || reg == REGISTER_MXE)
        return SEEN_SPRITE_MUX;
    if (reg >= REGISTER_EC && reg < 0x2f)
        return SEEN_LIVE;
    return SEEN_CYCLE_END;
}

static void apply_register(rl_vic2 *v, uint8_t reg, uint8_t data, uint8_t mask)
{
    const rl_vic2_process *p = v->process;

    if (reg == REGISTER_MMC) {
        uint8_t toggled = v->dreg[reg] ^ data;
        if (p->hmos_sprite_mc_flop) {
            v->spr_mcphase ^= toggled & v->spr_xphase;
            v->spr_mcphase |= toggled & v->spr_xphase & ~data;
        } else {
            v->spr_mcphase &= (uint8_t)~toggled;
        }
    }

    if (reg >= REGISTER_EC && reg < 0x2f)
        v->color_write = reg;

    v->dreg[reg] = (uint8_t)((v->dreg[reg] & ~mask) | (data & mask));
}

static void queue_masked(rl_vic2 *v, uint8_t reg, uint8_t data, uint8_t mask, int seen)
{
    if (!mask)
        return;

    if (v->queue_count == sizeof v->queue / sizeof v->queue[0]) {
        apply_register(v, v->queue[0].reg, v->queue[0].data, v->queue[0].mask);
        memmove(&v->queue[0], &v->queue[1], sizeof v->queue - sizeof v->queue[0]);
        v->queue_count--;
    }

    int64_t base = (int64_t)v->cycle_dot + seen;
    uint64_t when = base > (int64_t)v->dot ? (uint64_t)base : v->dot;
    if (mask == 0xff) {
        if (v->write_last[reg] > when)
            when = v->write_last[reg];
        v->write_last[reg] = when;
    }
    rl_vic2_queued *q = &v->queue[v->queue_count++];
    q->reg = reg;
    q->data = data;
    q->mask = mask;
    q->when = when;
}

static void queue_edges(rl_vic2 *v, uint8_t reg, uint8_t data, uint8_t mask, int rise_seen, int fall_seen)
{
    if (rise_seen == fall_seen) {
        queue_masked(v, reg, data, mask, rise_seen);
    } else {
        queue_masked(v, reg, data, (uint8_t)(data & mask), rise_seen);
        queue_masked(v, reg, data, (uint8_t)(~data & mask), fall_seen);
    }
}

static int mcm_fall_lag(const rl_vic2 *v, uint8_t cr1)
{
    const rl_vic2_process *p = v->process;
    return (p->asymmetric_mode_edges && BIT(cr1, 6)) ? NMOS_FALL_LAG_MCM_IN_ECM : 0;
}

static void queue_register(rl_vic2 *v, uint8_t reg, uint8_t data)
{
    const rl_vic2_process *p = v->process;

    if (reg == REGISTER_CR1) {
        queue_masked(v, reg, data, 0x97, SEEN_CYCLE_END);
        queue_masked(v, reg, data, 0x08, SEEN_LIVE);
        if (p->asymmetric_mode_edges) {
            queue_edges(v, reg, data, 0x20, SEEN_LIVE, SEEN_LIVE + NMOS_FALL_LAG_BMM);
            queue_edges(v, reg, data, 0x40, SEEN_LIVE, SEEN_LIVE + NMOS_FALL_LAG_ECM);
        } else {
            queue_edges(v, reg, data, 0x60, SEEN_PHI2, SEEN_HMOS_FALL);
        }
    } else if (reg == REGISTER_CR2) {
        queue_masked(v, reg, data, 0xe0, SEEN_CYCLE_END);
        queue_masked(v, reg, data, 0x08, SEEN_LIVE);
        queue_masked(v, reg, data, 0x07, SEEN_PHI2);
        queue_edges(v, reg, data, 0x10, SEEN_LIVE, SEEN_LIVE + mcm_fall_lag(v, v->reg[REGISTER_CR1]));
    } else if (reg == REGISTER_MMC) {
        queue_masked(v, reg, data, 0xff, p->mmc_seen);
    } else {
        queue_masked(v, reg, data, 0xff, register_seen(reg));
    }
}

static void apply_registers(rl_vic2 *v, uint64_t dot)
{
    int kept = 0;

    for (int i = 0; i < v->queue_count; i++) {
        if (v->queue[i].when <= dot)
            apply_register(v, v->queue[i].reg, v->queue[i].data, v->queue[i].mask);
        else
            v->queue[kept++] = v->queue[i];
    }

    v->queue_count = (uint8_t)kept;
}

static void latch_dot_controls(const rl_vic2 *v, dot_controls *c)
{
    uint8_t cr1 = v->dreg[REGISTER_CR1];
    uint8_t cr2 = v->dreg[REGISTER_CR2];

    c->cr1 = cr1;
    c->cr2 = cr2;
    c->mode = (uint8_t)((BIT(cr1, 6) << 2) | (BIT(cr1, 5) << 1) | BIT(cr2, 4));
    c->mcm_flop_dot = (uint8_t)(MCM_FLOP_DOT + (BIT(cr2, 4) ? 0 : mcm_fall_lag(v, cr1)));
}

static void border_unit(rl_vic2 *v, int x, uint8_t cr1, uint8_t cr2)
{
    bool csel = BIT(cr2, 3);
    bool rsel = BIT(cr1, 3);

    if (x == (csel ? BORDER_RIGHT_X_40 : BORDER_RIGHT_X_38))
        v->main_border = true;

    if (x == (csel ? BORDER_LEFT_X_40 : BORDER_LEFT_X_38)) {
        if (v->rasterline == (rsel ? BORDER_BOTTOM_LINE_25 : BORDER_BOTTOM_LINE_24))
            v->vert_ff = true;

        v->vert_border = v->vert_ff;
        if (!v->vert_border)
            v->main_border = false;
    }
}

static bool graphics_sequencer(rl_vic2 *v, const dot_controls *c, int *color)
{
    int slot = v->draw_pos;
    bool next_mcm = BIT(c->cr2, 4);

    if (slot == c->mcm_flop_dot) {
        if (next_mcm && !v->seq_mcm)
            v->seq_count |= 1;
        v->seq_mcm = next_mcm;
    }

    if ((c->strobes & DECODE_GRAPHICS) && !v->vert_border)
        v->seq_xscroll = c->cr2 & 7;

    if (((slot - PHI2_START) & 7) == v->seq_xscroll) {
        int latch = (slot >= PHI2_START) ? 0 : 1;

        v->seq_shift = v->latch_gfx[latch];
        v->seq_vbuf = v->latch_vbuf[latch];
        v->seq_count = 0;
        v->seq_cell_mc = BIT(v->seq_bmm, CELL_MC_BMM_DELAY - 1) || BIT(v->seq_vbuf, 11);
    }

    uint16_t vb = v->seq_vbuf;
    if (v->seq_mcm && v->seq_cell_mc) {
        if (!(v->seq_count & 1))
            v->seq_mc = (v->seq_shift >> 6) & 3;
    } else {
        v->seq_mc = (uint8_t)(BIT(v->seq_shift, 7) << 1);
    }
    v->seq_count++;
    v->seq_shift = (uint8_t)(v->seq_shift << 1);
    v->seq_bmm = (uint8_t)((v->seq_bmm << 1) | BIT(c->cr1, 5));

    int bit = BIT(v->seq_mc, 1);
    int pair = v->seq_mc;
    bool fg = false;
    *color = 0;

    switch (c->mode) {
    case 0:
        fg = bit;
        *color = bit ? (vb >> 8) & 0x0f : REGISTER_B0C;
        break;
    case 1:
        if (BIT(vb, 11)) {
            fg = BIT(pair, 1);
            *color = (pair == 3) ? (vb >> 8) & 0x07 : REGISTER_B0C + pair;
        } else {
            fg = bit;
            *color = bit ? (vb >> 8) & 0x07 : REGISTER_B0C;
        }
        break;
    case 2:
        fg = bit;
        *color = bit ? (vb >> 4) & 0x0f : vb & 0x0f;
        break;
    case 3:
        fg = BIT(pair, 1);
        switch (pair) {
        case 0:
            *color = REGISTER_B0C;
            break;
        case 1:
            *color = (vb >> 4) & 0x0f;
            break;
        case 2:
            *color = vb & 0x0f;
            break;
        default:
            *color = (vb >> 8) & 0x0f;
            break;
        }
        break;
    case 4:
        fg = bit;
        *color = bit ? (vb >> 8) & 0x0f : REGISTER_B0C + ((vb >> 6) & 3);
        break;
    case 5:
        fg = BIT(vb, 11) ? BIT(pair, 1) : bit;
        break;
    case 6:
        fg = bit;
        break;
    default:
        fg = BIT(pair, 1);
        break;
    }

    return fg;
}

static uint8_t sprite_sequencer(rl_vic2 *v, int x, int color[8])
{
    const rl_vic2_process *p = v->process;
    int slot_dot = sprite_slot_dot(v, v->draw_col + v->draw_pos);
    if (slot_dot < 8 * SPRITE_SLOT_DOTS) {
        int i = slot_dot / SPRITE_SLOT_DOTS;
        uint8_t mask = (uint8_t)(1 << i);

        switch (slot_dot % SPRITE_SLOT_DOTS) {
        case SPRITE_SLOT_HALT:
            v->spr_halt |= mask;
            break;
        case SPRITE_SLOT_ACTIVE_CLEAR:
            v->spr_active &= (uint8_t)~mask;
            break;
        case SPRITE_SLOT_RELOAD:
            v->spr_shift_data[i] = ((uint32_t)v->spr_byte[i][0] << 16) | ((uint32_t)v->spr_byte[i][1] << 8) | v->spr_byte[i][2];
            break;
        case SPRITE_SLOT_RESUME:
            v->spr_halt &= (uint8_t)~mask;
            break;
        }
    }

    uint8_t sprite_mask = 0;

    if (v->spr_pending || v->spr_active) {
        for (int i = 0; i < 8; i++) {
            uint8_t mask = (uint8_t)(1 << i);

            if ((v->spr_pending & ~v->spr_active & ~v->spr_halt) & mask) {
                int sx = v->dreg[2 * i] | ((v->dreg[0x10] & mask) ? 0x100 : 0);
                if (sx == x) {
                    v->spr_active |= mask;
                    v->spr_xphase &= (uint8_t)~mask;
                    v->spr_mcphase |= mask;
                }
            }

            if (!(v->spr_active & mask))
                continue;

            if (!v->spr_shift_data[i] && !v->spr_pixel[i]) {
                v->spr_active &= (uint8_t)~mask;
                continue;
            }

            if (!(v->spr_halt & mask)) {
                uint32_t data = v->spr_shift_data[i];

                if (!(v->spr_xphase & mask)) {
                    if (v->dreg[REGISTER_MMC] & mask) {
                        if (v->spr_mcphase & mask)
                            v->spr_pixel[i] = (data >> 22) & 3;

                        v->spr_mcphase ^= mask;
                    } else if (!p->hmos_sprite_mc_flop || (v->spr_mcphase & mask)) {
                        v->spr_pixel[i] = (uint8_t)(BIT(data, 23) << 1);
                    } else {
                        v->spr_mcphase |= mask;
                    }

                    v->spr_shift_data[i] = (data << 1) & 0xffffff;
                }

                if (v->dreg[REGISTER_MXE] & mask)
                    v->spr_xphase ^= mask;
                else
                    v->spr_xphase &= (uint8_t)~mask;
            }

            int sp = ((v->spr_halt & mask) || (slot_dot == SPRITE_SLOT_DOTS * i + SPRITE_SLOT_FROZEN_HIRES)) ? (v->spr_pixel[i] & 2) : v->spr_pixel[i];
            if (sp) {
                sprite_mask |= mask;
                color[i] = (sp == 1) ? REGISTER_MM0 : (sp == 3) ? REGISTER_MM1 : REGISTER_M0C + i;
            }
        }
    }

    return sprite_mask;
}

static void collision_unit(rl_vic2 *v, uint8_t sprite_mask, bool fg)
{
    uint8_t mm = (sprite_mask & (sprite_mask - 1)) ? sprite_mask : 0;
    uint8_t md = (sprite_mask && fg) ? sprite_mask : 0;
    uint8_t *ring_mm = &v->coll_mm[v->coll_index];
    uint8_t *ring_md = &v->coll_md[v->coll_index];

    if (*ring_mm && v->dot >= v->coll_clear[0]) {
        if (!v->reg[REGISTER_MM])
            raise_irq(v, IRQ_MMC);

        v->reg[REGISTER_MM] |= *ring_mm;
    }

    if (*ring_md && v->dot >= v->coll_clear[1]) {
        if (!v->reg[REGISTER_MD])
            raise_irq(v, IRQ_MBC);

        v->reg[REGISTER_MD] |= *ring_md;
    }

    *ring_mm = mm;
    *ring_md = md;
    v->coll_index = (v->coll_index + 1) & (COLLISION_LAG - 1);
}

static void output_stage(rl_vic2 *v, int color)
{
    const rl_vic2_process *p = v->process;
    int lag = p->output_lag;
    if (v->pixel_count == lag) {
        uint8_t selected = v->pixel_color[v->pixel_index];
        int resolved = (p->grey_dot && selected == v->color_write) ? 0x0f
                : (selected < 0x10) ? selected : v->dreg[selected] & 0x0f;
        int row = v->pixel_row[v->pixel_index] - v->fb_first_row;
        int col = v->pixel_col[v->pixel_index] - v->fb_first_col;
        if (v->fb && row >= 0 && row < v->fb_height && col >= 0 && col < v->fb_width)
            v->fb[row * v->fb_width + col] = (uint8_t)resolved;
    } else {
        v->pixel_count++;
    }

    v->pixel_color[v->pixel_index] = (uint8_t)color;
    v->pixel_row[v->pixel_index] = v->draw_row;
    v->pixel_col[v->pixel_index] = (uint16_t)(v->draw_col + v->draw_pos);
    if (++v->pixel_index == lag)
        v->pixel_index = 0;
    v->color_write = 0xff;
}

static void draw_dot(rl_vic2 *v, const dot_controls *c)
{
    const rl_vic2_timing *t = v->timing;
    int x = v->phase_x[v->draw_col / 4 + (v->draw_pos >> 2)] + (v->draw_pos & 3);

    border_unit(v, x, c->cr1, c->cr2);

    int color;
    bool fg = graphics_sequencer(v, c, &color);

    int sprite_color[8];
    uint8_t sprite_mask = c->sprites ? sprite_sequencer(v, x, sprite_color) : 0;

    if (c->collisions)
        collision_unit(v, sprite_mask, fg);
    else
        v->coll_index = (v->coll_index + 1) & (COLLISION_LAG - 1);

    if (sprite_mask) {
        int lowest = ctz8(sprite_mask);
        if (!(fg && BIT(v->dreg[REGISTER_MDP], lowest)))
            color = sprite_color[lowest];
    }

    if (v->main_border)
        color = REGISTER_EC;

    if (x >= t->blank_end && x < t->blank_end + t->burst_length)
        color = 0x01;
    else if (x > 0x17c && x < t->blank_end)
        color = 0x00;

    output_stage(v, color);
}

static void draw_until(rl_vic2 *v, uint64_t dot)
{
    if (v->ahead || v->dot >= dot || v->draw_pos >= CYCLE_DOTS)
        return;

    dot_controls c;
    c.strobes = v->decode[v->draw_col / CYCLE_DOTS + 1].strobes;
    if (v->draw_pos == 0 && (c.strobes & DECODE_SPR_DISPLAY))
        v->spr_pending = v->spr_disp;

    uint8_t ring = 0;
    for (int i = 0; i < COLLISION_LAG; i++)
        ring |= v->coll_mm[i] | v->coll_md[i];

    c.sprites = v->spr_pending || v->spr_active || (c.strobes & DECODE_SPR_SLOT);
    c.collisions = c.sprites || ring;
    latch_dot_controls(v, &c);

    uint64_t saved = v->cb_cycle;
    v->cb_cycle = v->draw_cycle;
    while (v->dot < dot && v->draw_pos < CYCLE_DOTS) {
        if (v->queue_count) {
            apply_registers(v, v->dot);
            latch_dot_controls(v, &c);
        }

        draw_dot(v, &c);
        v->draw_pos++;
        v->dot++;
    }
    v->cb_cycle = saved;
}

static void trigger_lightpen(rl_vic2 *v, int cycle)
{
    const rl_vic2_process *p = v->process;
    v->lp_pending = false;

    if (v->lp_latched_this_frame)
        return;

    v->lp_latched_this_frame = true;

    if (v->rasterline == v->timing->lines - 1 && cycle != 1)
        return;

    v->reg[REGISTER_LPX] = (uint8_t)(((v->raster_x & ~7) >> 1) + p->lightpen_x_offset);
    v->reg[REGISTER_LPY] = (uint8_t)(v->rasterline & 0xff);

    if (!p->lightpen_frame_irq_only)
        raise_irq(v, IRQ_LP);
}

static void step(rl_vic2 *v)
{
    const rl_vic2_timing *t = v->timing;
    int cycle = v->lc;
    const rl_vic2_decode *decode = &v->decode[cycle];
    uint16_t strobes = decode->strobes;
    uint64_t number = v->cycle + 1;

    draw_until(v, v->cycle_dot + CYCLE_DOTS);

    v->cb_cycle = number;
    v->aec_delay = (uint8_t)((v->aec_delay << 1) | (v->ba ? 1 : 0));
    v->aec = false;

    if (strobes & DECODE_LINE_START) {
        line_start(v);
        if ((v->beam_line + t->row_shift) % t->lines == t->first_row + t->height) {
            if (v->ahead)
                v->ahead_hit = true;
            else if (v->pins.frame)
                v->pins.frame(v->pins.user, number);
        }
    } else if (strobes & DECODE_FRAME_START) {
        if (v->beam_line == 0) {
            v->rasterline = 0;
            v->vcbase = 0;
            v->refresh = 0xff;
            v->badlines_enabled = false;
            v->lp_latched_this_frame = false;

            if (!v->lp) {
                v->lp_pending = false;
                v->lp_latched_this_frame = true;
                v->reg[REGISTER_LPX] = 0xd1;
                v->reg[REGISTER_LPY] = 0;
                raise_irq(v, IRQ_LP);
            }
        }
    }

    if (v->rasterline != ((BIT(v->reg[REGISTER_CR1], 7) << 8) | v->reg[REGISTER_RASTER]))
        v->raster_irq_done = false;
    else if (!(strobes & DECODE_LINE_START))
        check_raster_irq(v);

    bool display = v->display_state;
    update_badline(v);
    bool dma_delay = !display && v->display_state;

    bool rsel = BIT(v->reg[REGISTER_CR1], 3);
    if (v->rasterline == (rsel ? BORDER_TOP_LINE_25 : BORDER_TOP_LINE_24) && BIT(v->reg[REGISTER_CR1], 4))
        v->vert_ff = v->vert_border = false;
    if (v->rasterline == (rsel ? BORDER_BOTTOM_LINE_25 : BORDER_BOTTOM_LINE_24))
        v->vert_ff = true;
    if (strobes & DECODE_LINE_START)
        v->vert_border = v->vert_ff;

    if (strobes & DECODE_VC_LOAD) {
        v->vc = v->vcbase;
        v->vmli = 0;

        if (v->badline)
            v->rc = 0;
    } else if (strobes & DECODE_SPR_MCBASE) {
        for (int i = 0; i < 8; i++) {
            uint8_t mask = (uint8_t)(1 << i);

            v->spr_yff |= (uint8_t)(~v->reg[REGISTER_MYE] & mask);

            if (v->spr_yff & mask) {
                v->spr_mcbase[i] = v->spr_mc[i];

                if (v->spr_mcbase[i] == 63)
                    v->spr_dma &= (uint8_t)~mask;
            }
        }
    } else if (strobes & DECODE_SPR_DMA) {
        sprite_dma_check(v);
    } else if (strobes & DECODE_ROW_END) {
        if (v->rc == 7) {
            v->vcbase = v->vc;
            v->display_state = false;
        }

        if (v->badline || v->display_state) {
            v->display_state = true;
            v->rc = (v->rc + 1) & 7;
        }
    }

    if (strobes & DECODE_SPR_DISPLAY) {
        for (int i = 0; i < 8; i++) {
            uint8_t mask = (uint8_t)(1 << i);

            v->spr_mc[i] = v->spr_mcbase[i];

            if (v->spr_dma & mask) {
                if ((v->reg[REGISTER_MSE] & mask) && v->reg[1 + 2 * i] == (v->rasterline & 0xff))
                    v->spr_disp |= mask;
            } else {
                v->spr_disp &= (uint8_t)~mask;
            }
        }
    }

    if (strobes & DECODE_GRAPHICS) {
        graphics_fetch(v, display, dma_delay);
    } else {
        v->latch_gfx[1] = v->latch_gfx[0];
        v->latch_vbuf[1] = v->latch_vbuf[0];
        v->latch_gfx[0] = 0;

        if (strobes & DECODE_REFRESH)
            fetch(v, 0x3f00u | v->refresh--);
        else if (!sprite_phase1(v, decode))
            fetch(v, 0x3fff);
    }

    bool ba_low = (v->badline && (strobes & DECODE_BADLINE_BA)) || (v->spr_dma & decode->spr_ba);
    set_ba(v, !ba_low);

    v->fetch_cr1 = v->reg[REGISTER_CR1];
    v->aec = BIT(v->aec_delay, 2);

    if (strobes & DECODE_SPR_YEXP) {
        for (int i = 0; i < 8; i++) {
            uint8_t mask = (uint8_t)(1 << i);

            if ((v->reg[REGISTER_MYE] & mask) && (v->spr_dma & mask))
                v->spr_yff ^= mask;
        }
    }

    if (v->badline && (strobes & DECODE_MATRIX))
        matrix_fetch(v);

    sprite_phase2(v, decode);

    if (v->ba_out != v->ba) {
        v->ba_out = v->ba;
        if (v->ahead)
            v->ahead_hit = true;
        else if (v->pins.ba)
            v->pins.ba(v->pins.user, number, v->ba);
    }

    if (v->aec_out != v->aec) {
        v->aec_out = v->aec;
        if (v->ahead)
            v->ahead_hit = true;
        else if (v->pins.aec)
            v->pins.aec(v->pins.user, number, v->aec);
    }

    v->cycle_dot = v->dot;
    v->draw_row = (uint16_t)((v->beam_line + t->row_shift) % t->lines);
    v->draw_col = (uint16_t)((cycle - 1) * CYCLE_DOTS);
    v->draw_pos = 0;
    v->draw_cycle = number;

    if (v->lp_pending)
        trigger_lightpen(v, cycle);

    v->lc = (cycle == t->cycles_per_line) ? 1 : (cycle + 1);
    v->raster_x = phase_x(v, 2 * (v->lc - 1));
    v->cycle = number;
}

void rl_vic2_run(rl_vic2 *v, uint64_t cycle)
{
    while (v->cycle < cycle)
        step(v);
}

uint8_t rl_vic2_peek(const rl_vic2 *v, unsigned reg)
{
    reg &= 0x3f;
    uint8_t val;

    switch (reg) {
    case REGISTER_CR1:
        val = (uint8_t)((v->reg[reg] & 0x7f) | (BIT(v->rasterline, 8) << 7));
        break;
    case REGISTER_RASTER:
        val = (uint8_t)(v->rasterline & 0xff);
        break;
    case REGISTER_CR2:
        val = v->reg[reg] | 0xc0;
        break;
    case REGISTER_MEMORY:
        val = v->reg[reg] | 0x01;
        break;
    case 0x19:
        val = v->irq_flags | 0x70 | (v->irq_out ? 0x80 : 0x00);
        break;
    case 0x1a:
        val = v->irq_enable | 0xf0;
        break;
    default:
        val = (reg < 0x2f) ? v->reg[reg] : 0;
        break;
    }

    return val | UNUSED_BITS[reg];
}

uint8_t rl_vic2_read(rl_vic2 *v, unsigned reg)
{
    reg &= 0x3f;

    if (reg == 0x19 || reg == REGISTER_MM || reg == REGISTER_MD)
        draw_until(v, v->cycle_dot + PHI2_START + COLLISION_READ_DELAY);

    uint8_t val = rl_vic2_peek(v, reg);

    if (reg == REGISTER_MM || reg == REGISTER_MD) {
        v->reg[reg] = 0;
        v->coll_clear[reg - REGISTER_MM] = v->dot + COLLISION_CLEAR_HOLD;
    }

    if (v->bus_slot >= 0)
        v->spr_byte[v->bus_slot / 3][v->bus_slot % 3] = val;

    return val;
}

void rl_vic2_write(rl_vic2 *v, unsigned reg, uint8_t data)
{
    reg &= 0x3f;
    v->cb_cycle = v->cycle;

    if (v->bus_slot >= 0)
        v->spr_byte[v->bus_slot / 3][v->bus_slot % 3] = data;

    switch (reg) {
    case 0x19:
        v->irq_flags &= (uint8_t)~(data & 0x0f);
        update_irq(v);
        break;
    case 0x1a:
        v->irq_enable = data & 0x0f;
        update_irq(v);
        break;
    case REGISTER_CR1:
    case REGISTER_RASTER:
        v->reg[reg] = data;
        queue_register(v, (uint8_t)reg, data);
        check_raster_irq(v);
        if (v->rasterline == FIRST_BAD_LINE && BIT(v->reg[REGISTER_CR1], 4))
            v->badlines_enabled = true;
        break;
    case REGISTER_MYE:
        if (v->decode[v->lc].strobes & DECODE_SPR_MCBASE) {
            for (int i = 0; i < 8; i++) {
                if (!BIT(data, i) && !BIT(v->spr_yff, i))
                    v->spr_mc[i] = (uint8_t)((0x2a & (v->spr_mcbase[i] & v->spr_mc[i])) | (0x15 & (v->spr_mcbase[i] | v->spr_mc[i])));
            }
        }
        v->reg[reg] = data;
        queue_register(v, (uint8_t)reg, data);
        v->spr_yff |= (uint8_t)~data;
        break;
    case REGISTER_MM:
    case REGISTER_MD:
    case REGISTER_LPX:
    case REGISTER_LPY:
        break;
    default:
        if (reg < 0x2f) {
            v->reg[reg] = data;
            queue_register(v, (uint8_t)reg, data);
        }
        break;
    }
}

void rl_vic2_lp_w(rl_vic2 *v, bool level)
{
    if (v->lp && !level)
        v->lp_pending = true;

    v->lp = level;
}

uint64_t rl_vic2_cycle(const rl_vic2 *v) { return v->cycle; }

uint8_t rl_vic2_bus(const rl_vic2 *v) { return v->last_data; }

unsigned rl_vic2_raster(const rl_vic2 *v) { return (unsigned)v->rasterline; }

unsigned rl_vic2_line_cycle(const rl_vic2 *v) { return (unsigned)v->lc; }

bool rl_vic2_irq_r(const rl_vic2 *v) { return v->irq_out != 0; }

bool rl_vic2_ba_r(const rl_vic2 *v) { return v->ba; }

bool rl_vic2_aec_r(const rl_vic2 *v) { return v->aec; }

static uint64_t steps_until(const rl_vic2 *v, int line, int cycle)
{
    const rl_vic2_timing *t = v->timing;
    int64_t cpl = t->cycles_per_line;
    int64_t total = (int64_t)t->lines * cpl;
    int next_line = (v->lc == 1) ? (v->beam_line + 1) % t->lines : v->beam_line;
    int64_t p = (int64_t)next_line * cpl + v->lc - 1;
    int64_t q = (int64_t)line * cpl + cycle - 1;

    return (uint64_t)(((q - p) % total + total) % total);
}

uint64_t rl_vic2_next_event(const rl_vic2 *v)
{
    const rl_vic2_timing *t = v->timing;
    uint64_t horizon = (uint64_t)(2 * t->cycles_per_line + 2);
    uint64_t bound = v->cycle + horizon + 1;

    rl_vic2 ahead = *v;
    ahead.ahead = true;
    for (uint64_t i = 0; i < horizon; i++) {
        ahead.ahead_hit = false;
        step(&ahead);
        if (ahead.ahead_hit) {
            bound = v->cycle + i + 1;
            break;
        }
    }

    int compare = (BIT(v->reg[REGISTER_CR1], 7) << 8) | v->reg[REGISTER_RASTER];
    if ((v->irq_enable & IRQ_RST) && compare < t->lines) {
        uint64_t at = v->cycle + steps_until(v, compare, 2) + 1;
        if (at < bound)
            bound = at;
    }

    int frame_line = ((t->first_row + t->height - t->row_shift) % t->lines + t->lines) % t->lines;
    uint64_t frame = v->cycle + steps_until(v, frame_line, 1) + 1;
    if (frame < bound)
        bound = frame;

    if ((v->irq_enable & (IRQ_MBC | IRQ_MMC)) && (v->reg[REGISTER_MSE] || v->spr_disp || v->spr_pending || v->spr_active)) {
        if (v->cycle + 1 < bound)
            bound = v->cycle + 1;
    }

    return bound;
}

static bool ba_quiet(const rl_vic2 *v)
{
    return v->ba && !v->spr_dma && !v->reg[REGISTER_MSE] && !v->badlines_enabled && !(v->reg[REGISTER_CR1] & 0x10);
}

uint64_t rl_vic2_cpu_after(rl_vic2 *v, uint64_t cycle, uint32_t n)
{
    rl_vic2_run(v, cycle);
    if (n == 0 || ba_quiet(v))
        return cycle + n;

    rl_vic2 ahead = *v;
    ahead.ahead = true;
    uint64_t c = cycle;
    uint32_t done = 0;
    uint64_t guard = (uint64_t)n + 2 * (uint64_t)v->timing->lines * (uint64_t)v->timing->cycles_per_line;
    while (done < n && guard--) {
        step(&ahead);
        c++;
        if (ahead.ba)
            done++;
    }
    return c;
}

uint64_t rl_vic2_cpu_wait(rl_vic2 *v, uint64_t cycle, bool write)
{
    rl_vic2_run(v, cycle);
    if (write || ba_quiet(v))
        return cycle + 1;

    rl_vic2 ahead = *v;
    ahead.ahead = true;
    uint64_t c = cycle;
    uint64_t guard = 2 * (uint64_t)v->timing->lines * (uint64_t)v->timing->cycles_per_line;
    do {
        step(&ahead);
        c++;
    } while (!ahead.ba && guard--);
    return c;
}

uint64_t rl_vic2_cycles_until_pos(const rl_vic2 *v, int rasterline, int raster_x)
{
    const rl_vic2_timing *t = v->timing;
    int target = 1;
    for (int cycle = 1; cycle <= t->cycles_per_line; cycle++) {
        if ((phase_x(v, 2 * (cycle - 1)) >> 3) == ((raster_x % t->line_pixels) >> 3)) {
            target = cycle;
            break;
        }
    }

    int lines_to_advance = (rasterline - v->beam_line + t->lines) % t->lines;
    if (lines_to_advance == 0)
        lines_to_advance = t->lines;

    return (uint64_t)(t->cycles_per_line - v->lc + 1) + (uint64_t)(lines_to_advance - 1) * (uint64_t)t->cycles_per_line + (uint64_t)(target - 1);
}

uint64_t rl_vic2_cycles_until_lightpen_pos(const rl_vic2 *v, int x255, int y255)
{
    const rl_vic2_timing *t = v->timing;
    bool ntsc = is_ntsc(v->model);
    int first_line = ntsc ? FIRST_DISP_LINE_NTSC : FIRST_DISP_LINE_PAL;
    int visible_lines = t->height;

    int line = (first_line + (y255 * visible_lines) / 256) % t->lines;
    int column = FIRST_COLUMN + (x255 * RL_VIC2_FB_WIDTH) / 256;
    int latency = ntsc ? LIGHTPEN_LATENCY_NTSC : LIGHTPEN_LATENCY_PAL;
    int x = (phase_x(v, column >> 2) + (column & 3) + latency) % t->line_pixels;

    return rl_vic2_cycles_until_pos(v, line, x);
}
