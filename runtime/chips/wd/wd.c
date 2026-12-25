/**
 * @file wd.c
 * @brief Western Digital floppy controllers, a C port of MAME's wd_fdc
 * (src/devices/machine/wd_fdc.cpp and fdc_pll.cpp, Olivier Galibert,
 * BSD-3-Clause, see NOTICE). Internal time is picoseconds since reset; the
 * timers of the original are next-event times run in time order.
 */
#include "wd.h"

#include <stdlib.h>
#include <string.h>

#define NEVER UINT64_MAX
#define PS_PER_NS 1000ull
#define PS_PER_S 1000000000000ull
#define AS_PER_S 1000000000000000000ull
#define STATE_MAGIC 0x31445752u
#define STATE_VERSION 1u

enum {
    IDLE,
    RESTORE,
    SEEK,
    STEP,
    READ_SECTOR,
    READ_TRACK,
    READ_ID,
    WRITE_TRACK,
    WRITE_SECTOR,
    SPINUP,
    SPINUP_WAIT,
    SPINUP_DONE,
    SETTLE_WAIT,
    SETTLE_DONE,
    WRITE_PROTECT_WAIT,
    WRITE_PROTECT_DONE,
    DATA_LOAD_WAIT,
    DATA_LOAD_WAIT_DONE,
    SEEK_MOVE,
    SEEK_WAIT_STEP_TIME,
    SEEK_WAIT_STEP_TIME_DONE,
    SEEK_WAIT_STABILIZATION_TIME,
    SEEK_WAIT_STABILIZATION_TIME_DONE,
    SEEK_DONE,
    WAIT_INDEX,
    WAIT_INDEX_DONE,
    SCAN_ID,
    SCAN_ID_FAILED,
    SECTOR_READ,
    SECTOR_WRITE,
    TRACK_DONE,
    INITIAL_RESTORE,
    DUMMY,
    SEARCH_ADDRESS_MARK_HEADER,
    READ_HEADER_BLOCK_HEADER,
    READ_DATA_BLOCK_HEADER,
    READ_ID_BLOCK_TO_LOCAL,
    READ_ID_BLOCK_TO_DMA,
    READ_ID_BLOCK_TO_DMA_BYTE,
    SEARCH_ADDRESS_MARK_DATA,
    SEARCH_ADDRESS_MARK_DATA_FAILED,
    READ_SECTOR_DATA,
    READ_SECTOR_DATA_BYTE,
    READ_TRACK_DATA,
    READ_TRACK_DATA_BYTE,
    WRITE_TRACK_DATA,
    WRITE_BYTE,
    WRITE_BYTE_DONE,
    WRITE_SECTOR_PRE,
    WRITE_SECTOR_PRE_BYTE,
};

enum { PT_NONE, PT_CRC_1, PT_CRC_2 };

enum {
    S_BUSY = 0x01,
    S_DRQ = 0x02,
    S_IP = 0x02,
    S_TR00 = 0x04,
    S_LOST = 0x04,
    S_CRC = 0x08,
    S_RNF = 0x10,
    S_HLD = 0x20,
    S_SPIN = 0x20,
    S_DDM = 0x20,
    S_WP = 0x40,
    S_NRDY = 0x80,
    S_MON = 0x80,
};

enum { I_RDY = 0x01, I_NRDY = 0x02, I_IDX = 0x04, I_IMM = 0x08 };

enum { SIZE_PLAIN, SIZE_177X_LEN, SIZE_SIDE };

typedef struct {
    int step_times[4];
    int delay_register_commit;
    int delay_command_commit;
    bool disable_mfm;
    bool has_enmf;
    uint8_t bus_invert_value;
    bool side_control;
    bool side_compare;
    bool head_control;
    int hld_timeout;
    bool motor_control;
    bool ready_hooked;
    bool spinup_on_interrupt;
    bool extended_ddam;
    bool digital;
    int size_kind;
    int settle_time;
} wd_config;

#define FD179X_STEPS {6000, 12000, 20000, 30000}
#define FD176X_STEPS {12000, 24000, 40000, 60000}
#define DIGITAL_STEPS {12000, 24000, 40000, 60000}

static const wd_config CONFIGS[] = {
    [RL_WD_FD1771] = {{12000, 12000, 20000, 40000}, 16 / 2, 20 / 2, true, false, 0xff, false, false, true, 3, false, true,
                      true, true, false, SIZE_177X_LEN, 60000},
    [RL_WD_FD1781] = {{6000, 12000, 20000, 40000}, 16, 12, false, false, 0xff, false, false, true, 3, false, true, false,
                      false, false, SIZE_177X_LEN, 60000},
    [RL_WD_FD1791] = {FD179X_STEPS, 4, 12, false, false, 0xff, false, true, true, 15, false, true, false, false, false,
                      SIZE_PLAIN, 60000},
    [RL_WD_FD1792] = {FD179X_STEPS, 4, 12, true, false, 0xff, false, true, true, 15, false, true, false, false, false,
                      SIZE_PLAIN, 60000},
    [RL_WD_FD1793] = {FD179X_STEPS, 4, 12, false, false, 0x00, false, true, true, 15, false, true, false, false, false,
                      SIZE_PLAIN, 60000},
    [RL_WD_FD1794] = {FD179X_STEPS, 4, 12, true, false, 0x00, false, true, true, 15, false, true, false, false, false,
                      SIZE_PLAIN, 60000},
    [RL_WD_FD1795] = {FD179X_STEPS, 4, 12, false, false, 0xff, true, false, true, 15, false, true, false, false, false,
                      SIZE_SIDE, 60000},
    [RL_WD_FD1797] = {FD179X_STEPS, 4, 12, false, false, 0x00, true, false, true, 15, false, true, false, false, false,
                      SIZE_SIDE, 60000},
    [RL_WD_KR1818VG93] = {FD179X_STEPS, 4, 12, false, false, 0x00, false, true, true, 15, false, true, false, false,
                          false, SIZE_PLAIN, 60000},
    [RL_WD_MB8866] = {FD179X_STEPS, 4, 12, false, false, 0xff, false, true, true, 15, false, true, false, false, false,
                      SIZE_PLAIN, 60000},
    [RL_WD_MB8876] = {FD179X_STEPS, 4, 12, false, false, 0xff, false, true, true, 15, false, true, false, false, false,
                      SIZE_PLAIN, 60000},
    [RL_WD_MB8877] = {FD179X_STEPS, 4, 12, false, false, 0x00, false, true, true, 15, false, true, false, false, false,
                      SIZE_PLAIN, 60000},
    [RL_WD_FD1761] = {FD176X_STEPS, 16, 12, false, false, 0xff, false, true, true, 15, false, true, false, false, false,
                      SIZE_PLAIN, 60000},
    [RL_WD_FD1763] = {FD176X_STEPS, 16, 12, false, false, 0x00, false, true, true, 15, false, true, false, false, false,
                      SIZE_PLAIN, 60000},
    [RL_WD_FD1765] = {FD176X_STEPS, 16, 12, false, false, 0xff, true, false, true, 15, false, true, false, false, false,
                      SIZE_SIDE, 60000},
    [RL_WD_FD1767] = {FD179X_STEPS, 16, 12, false, false, 0x00, true, false, true, 15, false, true, false, false, false,
                      SIZE_SIDE, 60000},
    [RL_WD_WD2791] = {FD179X_STEPS, 16, 12, false, true, 0xff, false, true, true, 15, false, true, false, false, false,
                      SIZE_PLAIN, 60000},
    [RL_WD_WD2793] = {FD179X_STEPS, 16, 12, false, true, 0x00, false, true, true, 15, false, true, false, false, false,
                      SIZE_PLAIN, 60000},
    [RL_WD_WD2795] = {FD179X_STEPS, 16, 12, false, false, 0xff, true, false, true, 15, false, true, false, false, false,
                      SIZE_SIDE, 60000},
    [RL_WD_WD2797] = {FD179X_STEPS, 16, 12, false, false, 0x00, true, false, true, 15, false, true, false, false, false,
                      SIZE_SIDE, 60000},
    [RL_WD_WD1770] = {DIGITAL_STEPS, 16, 36, false, false, 0x00, false, false, false, 0, true, false, false, false, true,
                      SIZE_PLAIN, 60000},
    [RL_WD_WD1772] = {{12000, 24000, 4000, 6000}, 16, 48, false, false, 0x00, false, false, false, 0, true, false, true,
                      false, true, SIZE_PLAIN, 30000},
    [RL_WD_WD1773] = {DIGITAL_STEPS, 16, 48, false, false, 0x00, false, true, false, 0, false, true, false, false, true,
                      SIZE_PLAIN, 60000},
};

typedef struct {
    uint64_t tm;
    int32_t state, next_state;
    uint32_t shift_reg;
    uint16_t crc;
    int32_t bit_counter, byte_counter, previous_type;
    bool data_separator_phase, data_bit_context;
    uint8_t data_reg;
    uint8_t idbuf[6];
} wd_live;

typedef struct {
    uint64_t ctime;
    int64_t period, min_period, max_period, period_adjust_base, phase_adjust;
    int32_t freq_hist;
    uint16_t counter, increment, transition_time;
    uint8_t history, slot, phase_add, phase_sub, freq_add, freq_sub;
    uint64_t dperiod;
} wd_pll;

typedef struct {
    uint64_t now;
    uint64_t t_gen, t_cmd, t_track, t_sector;
    uint64_t idx_from;
    uint64_t rng;
    uint32_t clock;
    bool dden, enmf, status_type_1, intrq, drq, hld, hlt, enp, mr;
    bool force_ready, delay_int, delay_cmd, last_ready;
    uint8_t side;
    int32_t main_state, sub_state;
    uint8_t command, track, sector, data, status, intrq_cond;
    int32_t last_dir;
    int32_t counter, motor_timeout, sector_size;
    int32_t cmd_buffer, track_buffer, sector_buffer;
    uint8_t format_last_byte;
    int32_t format_last_byte_count;
    wd_live cur_live, checkpoint_live;
    wd_pll cur_pll, checkpoint_pll;
} wd_state;

struct rl_wd {
    const wd_config *cfg;
    rl_wd_model model;
    int clock_ratio;
    rl_floppy_drive *floppy;
    rl_wd_line_fn drq_fn, intrq_fn;
    void *user;
    wd_state s;
};

static void live_run(rl_wd *w, uint64_t limit);
static void do_cmd_w(rl_wd *w);
static void interrupt_start(rl_wd *w);
static void general_continue(rl_wd *w);

static uint64_t now_ns(const rl_wd *w) { return (w->s.now + PS_PER_NS - 1) / PS_PER_NS; }

static uint64_t ps_to_ns(uint64_t ps) { return ps / PS_PER_NS; }

static void intrq_out(rl_wd *w, bool level)
{
    if (w->intrq_fn)
        w->intrq_fn(w->user, now_ns(w), level);
}

static void drq_out(rl_wd *w, bool level)
{
    if (w->drq_fn)
        w->drq_fn(w->user, now_ns(w), level);
}

static uint64_t clocks_to_ps(const rl_wd *w, uint64_t clocks)
{
    uint64_t clock = w->s.clock ? w->s.clock : 1;
    uint64_t whole = clocks / clock;
    uint64_t rem = clocks % clock;
    return whole * PS_PER_S + rem * (AS_PER_S / clock) / 1000000ull;
}

static void delay_cycles(rl_wd *w, uint64_t *timer, int cycles)
{
    *timer = w->s.now + clocks_to_ps(w, (uint64_t)cycles * (uint64_t)w->clock_ratio);
}

static uint32_t shift_reg_low(const wd_live *l, unsigned bits) { return l->shift_reg & ((1u << bits) - 1u); }

static uint8_t shift_reg_data(const wd_live *l)
{
    uint8_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = (uint8_t)((v << 1) | ((l->shift_reg >> (2 * i)) & 1u));
    return v;
}

static bool fl_trk00(rl_wd *w) { return rl_floppy_trk00_r(w->floppy, now_ns(w)); }

static bool fl_wpt(rl_wd *w) { return rl_floppy_wpt_r(w->floppy, now_ns(w)); }

static void fl_mon(rl_wd *w, bool on)
{
    if (w->floppy)
        rl_floppy_mon_w(w->floppy, now_ns(w), on);
}

static uint64_t fl_next_edge(rl_wd *w, uint64_t from)
{
    if (!w->floppy)
        return NEVER;
    uint64_t e = rl_floppy_next_transition(w->floppy, ps_to_ns(from));
    while (e != UINT64_MAX && e * PS_PER_NS <= from)
        e = rl_floppy_next_transition(w->floppy, e);
    return e == UINT64_MAX ? NEVER : e * PS_PER_NS;
}

static uint64_t fl_next_index_after_now(rl_wd *w)
{
    if (!w->floppy)
        return NEVER;
    uint64_t e = rl_floppy_next_index(w->floppy, w->s.now / PS_PER_NS + 1);
    return e == UINT64_MAX ? NEVER : e * PS_PER_NS;
}

static void fl_write_start(rl_wd *w, uint64_t tm)
{
    if (w->floppy)
        rl_floppy_write_start(w->floppy, ps_to_ns(tm));
}

static void fl_write_end(rl_wd *w, uint64_t tm)
{
    if (w->floppy && tm != NEVER)
        rl_floppy_write_end(w->floppy, ps_to_ns(tm));
}

static void fl_write_flux(rl_wd *w, uint64_t tm)
{
    if (w->floppy)
        rl_floppy_write_flux(w->floppy, ps_to_ns(tm));
}

static void pll_reset(rl_wd *w, bool fm, bool enmf, uint64_t when)
{
    wd_pll *p = &w->s.cur_pll;
    if (w->cfg->digital) {
        int clocks = 1;
        if (fm)
            clocks *= 2;
        if (enmf)
            clocks *= 2;
        p->counter = 0;
        p->increment = 128;
        p->transition_time = 0xffff;
        p->history = 0x80;
        p->slot = 0;
        p->ctime = when;
        p->phase_add = p->phase_sub = p->freq_add = p->freq_sub = 0;
        p->dperiod = clocks_to_ps(w, (uint64_t)clocks);
    } else {
        int clocks = 2;
        if (fm)
            clocks *= 2;
        if (enmf)
            clocks *= 2;
        p->ctime = when;
        p->phase_adjust = 0;
        p->freq_hist = 0;
        p->period = (int64_t)clocks_to_ps(w, (uint64_t)clocks);
        p->period_adjust_base = p->period / 20;
        p->min_period = p->period * 3 / 4;
        p->max_period = p->period * 5 / 4;
    }
}

static int analog_get_next_bit(rl_wd *w, uint64_t *tm, uint64_t limit)
{
    wd_pll *p = &w->s.cur_pll;
    uint64_t edge = fl_next_edge(w, p->ctime);
    uint64_t next = (uint64_t)((int64_t)p->ctime + p->period + p->phase_adjust);
    if (next > limit)
        return -1;
    p->ctime = next;
    *tm = next;
    if (edge == NEVER || edge > next) {
        p->phase_adjust = 0;
        return 0;
    }
    int64_t delta = (int64_t)edge - ((int64_t)next - p->period / 2);
    if (delta < 0)
        p->phase_adjust = -((-delta) * 65 / 100);
    else
        p->phase_adjust = delta * 65 / 100;
    if (delta < 0) {
        if (p->freq_hist < 0)
            p->freq_hist--;
        else
            p->freq_hist = -1;
    } else if (delta > 0) {
        if (p->freq_hist > 0)
            p->freq_hist++;
        else
            p->freq_hist = 1;
    } else
        p->freq_hist = 0;
    if (p->freq_hist) {
        int afh = p->freq_hist < 0 ? -p->freq_hist : p->freq_hist;
        if (afh > 1) {
            p->period += p->period_adjust_base * delta / p->period;
            if (p->period < p->min_period)
                p->period = p->min_period;
            else if (p->period > p->max_period)
                p->period = p->max_period;
        }
    }
    return 1;
}

static bool analog_write_next_bit(rl_wd *w, bool bit, uint64_t *tm, uint64_t limit)
{
    wd_pll *p = &w->s.cur_pll;
    uint64_t etime = p->ctime + (uint64_t)p->period;
    if (etime > limit)
        return true;
    if (bit)
        fl_write_flux(w, p->ctime + (uint64_t)(p->period / 2));
    *tm = etime;
    p->ctime = etime;
    return false;
}

static int digital_get_next_bit(rl_wd *w, uint64_t *tm, uint64_t limit)
{
    static const uint8_t pha[8] = {0xf, 0x7, 0x3, 0x1, 0, 0, 0, 0};
    static const uint8_t phs[8] = {0, 0, 0, 0, 0x1, 0x3, 0x7, 0xf};
    static const uint8_t freqa[4][8] = {
        {0xf, 0x7, 0x3, 0x1, 0, 0, 0, 0},
        {0x7, 0x3, 0x1, 0, 0, 0, 0, 0},
        {0x7, 0x3, 0x1, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0, 0, 0},
    };
    static const uint8_t freqs[4][8] = {
        {0, 0, 0, 0, 0, 0, 0, 0},
        {0, 0, 0, 0, 0, 0x1, 0x3, 0x7},
        {0, 0, 0, 0, 0, 0x1, 0x3, 0x7},
        {0, 0, 0, 0, 0x1, 0x3, 0x7, 0xf},
    };
    wd_pll *p = &w->s.cur_pll;
    uint64_t when = fl_next_edge(w, p->ctime);
    for (;;) {
        uint64_t etime = p->ctime + p->dperiod * (uint64_t)(p->slot + 1);
        if (etime > limit)
            return -1;
        if (p->transition_time == 0xffff && when != NEVER && etime >= when)
            p->transition_time = p->counter;
        if (p->slot < 8) {
            uint8_t mask = (uint8_t)(1u << p->slot);
            if (p->phase_add & mask)
                p->counter += 226;
            else if (p->phase_sub & mask)
                p->counter += 30;
            else
                p->counter += p->increment;
            if ((p->freq_add & mask) && p->increment < 140)
                p->increment++;
            else if ((p->freq_sub & mask) && p->increment > 117)
                p->increment--;
        } else
            p->counter += p->increment;
        p->slot++;
        *tm = etime;
        if (p->counter & 0x800)
            break;
    }
    int bit = p->transition_time != 0xffff;
    if (p->transition_time != 0xffff) {
        int cslot = p->transition_time >> 8;
        p->phase_add = pha[cslot];
        p->phase_sub = phs[cslot];
        int way = p->transition_time & 0x400 ? 1 : 0;
        if (p->history & 0x80)
            p->history = way ? 0x80 : 0x83;
        else if (p->history & 0x40)
            p->history = (uint8_t)(way ? p->history & 2 : (p->history & 2) | 1);
        p->freq_add = freqa[p->history & 3][cslot];
        p->freq_sub = freqs[p->history & 3][cslot];
        p->history = (uint8_t)(way ? (p->history >> 1) | 2 : p->history >> 1);
    } else
        p->phase_add = p->phase_sub = p->freq_add = p->freq_sub = 0;
    p->counter &= 0x7ff;
    p->ctime = *tm;
    p->transition_time = 0xffff;
    p->slot = 0;
    return bit;
}

static bool digital_write_next_bit(rl_wd *w, bool bit, uint64_t *tm, uint64_t limit)
{
    wd_pll *p = &w->s.cur_pll;
    for (;;) {
        uint64_t etime = p->ctime + p->dperiod * (uint64_t)(p->slot + 1);
        if (etime > limit)
            return true;
        uint16_t pre_counter = p->counter;
        p->counter += p->increment;
        if (bit && !(pre_counter & 0x400) && (p->counter & 0x400))
            fl_write_flux(w, etime);
        p->slot++;
        *tm = etime;
        if (p->counter & 0x800)
            break;
    }
    p->counter &= 0x7ff;
    p->ctime = *tm;
    p->slot = 0;
    return false;
}

static int pll_get_next_bit(rl_wd *w, uint64_t *tm, uint64_t limit)
{
    return w->cfg->digital ? digital_get_next_bit(w, tm, limit) : analog_get_next_bit(w, tm, limit);
}

static bool pll_write_next_bit(rl_wd *w, bool bit, uint64_t *tm, uint64_t limit)
{
    return w->cfg->digital ? digital_write_next_bit(w, bit, tm, limit) : analog_write_next_bit(w, bit, tm, limit);
}

static void pll_save_checkpoint(rl_wd *w) { w->s.checkpoint_pll = w->s.cur_pll; }

static void pll_retrieve_checkpoint(rl_wd *w) { w->s.cur_pll = w->s.checkpoint_pll; }

static void pll_commit(rl_wd *w, uint64_t tm)
{
    (void)w;
    (void)tm;
}

static int calc_sector_size(const rl_wd *w, uint8_t size, uint8_t command)
{
    switch (w->cfg->size_kind) {
    case SIZE_177X_LEN:
        if (command & 0x08)
            return 128 << (size & 3);
        return size ? size << 4 : 4096;
    case SIZE_SIDE:
        if (command & 0x08)
            return 128 << (size & 3);
        return 128 << ((size + 1) & 3);
    default:
        return 128 << (size & 3);
    }
}

static void set_drq(rl_wd *w)
{
    wd_state *s = &w->s;
    if (s->drq)
        s->status |= S_LOST;
    else if (!(s->status & S_LOST)) {
        s->drq = true;
        drq_out(w, true);
    }
}

static void drop_drq(rl_wd *w)
{
    wd_state *s = &w->s;
    if (s->drq) {
        s->drq = false;
        drq_out(w, false);
        if (s->main_state == IDLE && (s->status & S_BUSY)) {
            if (s->t_cmd == NEVER)
                s->status &= (uint8_t)~S_BUSY;
            if (!s->intrq) {
                s->intrq = true;
                intrq_out(w, true);
            }
            if (s->delay_cmd) {
                s->delay_cmd = false;
                s->status |= S_BUSY;
                do_cmd_w(w);
            }
        }
    }
}

static void set_hld(rl_wd *w)
{
    if (w->cfg->head_control && !w->s.hld)
        w->s.hld = true;
}

static void drop_hld(rl_wd *w)
{
    if (w->cfg->head_control && w->s.hld)
        w->s.hld = false;
}

static void set_sso(rl_wd *w, int side)
{
    if (!w->cfg->side_control)
        return;
    w->s.side = (uint8_t)side;
    if (w->floppy)
        rl_floppy_ss_w(w->floppy, now_ns(w), (unsigned)side);
}

static void update_sso(rl_wd *w) { set_sso(w, (w->s.command & 0x02) ? 1 : 0); }

static bool is_ready(rl_wd *w)
{
    return !w->cfg->ready_hooked || w->s.force_ready || (w->floppy && rl_floppy_ready_r(w->floppy, now_ns(w)));
}

static void checkpoint(rl_wd *w)
{
    pll_commit(w, w->s.cur_live.tm);
    w->s.checkpoint_live = w->s.cur_live;
    pll_save_checkpoint(w);
}

static void rollback(rl_wd *w)
{
    w->s.cur_live = w->s.checkpoint_live;
    pll_retrieve_checkpoint(w);
}

static void live_delay(rl_wd *w, int state)
{
    w->s.cur_live.next_state = state;
    w->s.t_gen = w->s.cur_live.tm;
}

static void live_sync(rl_wd *w)
{
    wd_live *l = &w->s.cur_live;
    if (l->tm != NEVER) {
        if (l->tm > w->s.now) {
            rollback(w);
            live_run(w, w->s.now);
            pll_commit(w, l->tm);
        } else {
            pll_commit(w, l->tm);
            if (l->next_state != -1) {
                l->state = l->next_state;
                l->next_state = -1;
            }
            if (l->state == IDLE) {
                fl_write_end(w, l->tm);
                l->tm = NEVER;
            }
        }
        l->next_state = -1;
        checkpoint(w);
    }
}

static void live_abort(rl_wd *w)
{
    wd_live *l = &w->s.cur_live;
    if (l->tm != NEVER && l->tm > w->s.now) {
        rollback(w);
        live_run(w, w->s.now);
    }
    fl_write_end(w, l->tm);
    l->tm = NEVER;
    l->state = IDLE;
    l->next_state = -1;
}

static void live_start(rl_wd *w, int state)
{
    wd_live *l = &w->s.cur_live;
    l->tm = w->s.now;
    l->state = state;
    l->next_state = -1;
    l->shift_reg = 0;
    l->crc = 0xffff;
    l->bit_counter = 0;
    l->data_separator_phase = false;
    l->data_reg = 0;
    l->previous_type = PT_NONE;
    l->data_bit_context = false;
    l->byte_counter = 0;
    pll_reset(w, w->s.dden, w->s.enmf, l->tm);
    w->s.checkpoint_live = *l;
    pll_save_checkpoint(w);
    live_run(w, NEVER);
}

static void crc_bit(wd_live *l, int bit)
{
    if ((l->crc ^ (bit ? 0x8000 : 0x0000)) & 0x8000)
        l->crc = (uint16_t)((l->crc << 1) ^ 0x1021);
    else
        l->crc = (uint16_t)(l->crc << 1);
}

static bool read_one_bit(rl_wd *w, uint64_t limit)
{
    wd_live *l = &w->s.cur_live;
    int bit = pll_get_next_bit(w, &l->tm, limit);
    if (bit < 0)
        return true;
    l->shift_reg = (l->shift_reg << 1) | (uint32_t)bit;
    l->bit_counter++;
    if (l->data_separator_phase) {
        l->data_reg = (uint8_t)((l->data_reg << 1) | bit);
        crc_bit(l, bit);
    }
    l->data_separator_phase = !l->data_separator_phase;
    return false;
}

static void reset_data_sync(rl_wd *w)
{
    wd_live *l = &w->s.cur_live;
    l->data_separator_phase = false;
    l->bit_counter = 0;
    l->data_reg = shift_reg_data(l);
}

static bool write_one_bit(rl_wd *w, uint64_t limit)
{
    wd_live *l = &w->s.cur_live;
    bool bit = (l->shift_reg & 0x8000) != 0;
    if (pll_write_next_bit(w, bit, &l->tm, limit))
        return true;
    if (l->bit_counter & 1)
        crc_bit(l, bit);
    l->shift_reg = l->shift_reg << 1;
    l->bit_counter--;
    return false;
}

static void live_write_raw(rl_wd *w, uint16_t raw)
{
    w->s.cur_live.shift_reg = raw;
    w->s.cur_live.data_bit_context = raw & 1;
}

static void live_write_mfm(rl_wd *w, uint8_t mfm)
{
    wd_live *l = &w->s.cur_live;
    bool context = l->data_bit_context;
    uint16_t raw = 0;
    for (int i = 0; i < 8; i++) {
        bool bit = (mfm & (0x80 >> i)) != 0;
        if (!(bit || context))
            raw |= (uint16_t)(0x8000 >> (2 * i));
        if (bit)
            raw |= (uint16_t)(0x4000 >> (2 * i));
        context = bit;
    }
    l->shift_reg = raw;
    l->data_bit_context = context;
}

static void live_write_fm(rl_wd *w, uint8_t fm)
{
    wd_live *l = &w->s.cur_live;
    uint16_t raw = 0xaaaa;
    for (int i = 0; i < 8; i++)
        if (fm & (0x80 >> i))
            raw |= (uint16_t)(0x4000 >> (2 * i));
    l->data_reg = fm;
    l->shift_reg = raw;
    l->data_bit_context = fm & 1;
}

static void write_sector_byte_done(rl_wd *w)
{
    wd_state *s = &w->s;
    wd_live *l = &s->cur_live;
    int ss = s->sector_size;
    l->state = WRITE_BYTE;
    l->bit_counter = 16;
    l->byte_counter++;
    if (s->dden) {
        if (l->byte_counter < 6)
            live_write_fm(w, 0x00);
        else if (l->byte_counter < 7) {
            l->crc = 0xffff;
            if (w->cfg->extended_ddam) {
                static const uint16_t dam[4] = {0xf56f, 0xf56e, 0xf56b, 0xf56a};
                live_write_raw(w, dam[s->command & 3]);
            } else
                live_write_raw(w, s->command & 1 ? 0xf56a : 0xf56f);
        } else if (l->byte_counter < ss + 7 - 1) {
            if (s->drq) {
                s->status |= S_LOST;
                s->data = 0;
            }
            live_write_fm(w, s->data);
            set_drq(w);
        } else if (l->byte_counter < ss + 7) {
            if (s->drq) {
                s->status |= S_LOST;
                s->data = 0;
            }
            live_write_fm(w, s->data);
        } else if (l->byte_counter < ss + 7 + 2)
            live_write_fm(w, (uint8_t)(l->crc >> 8));
        else if (l->byte_counter < ss + 7 + 3)
            live_write_fm(w, 0xff);
        else {
            fl_write_end(w, l->tm);
            l->state = IDLE;
            checkpoint(w);
            if (s->delay_int)
                interrupt_start(w);
            return;
        }
    } else {
        if (l->byte_counter < 12)
            live_write_mfm(w, 0x00);
        else if (l->byte_counter < 15)
            live_write_raw(w, 0x4489);
        else if (l->byte_counter < 16) {
            l->crc = 0xcdb4;
            live_write_mfm(w, s->command & 1 ? 0xf8 : 0xfb);
        } else if (l->byte_counter < ss + 16 - 1) {
            if (s->drq) {
                s->status |= S_LOST;
                s->data = 0;
            }
            live_write_mfm(w, s->data);
            set_drq(w);
        } else if (l->byte_counter < ss + 16) {
            if (s->drq) {
                s->status |= S_LOST;
                s->data = 0;
            }
            live_write_mfm(w, s->data);
        } else if (l->byte_counter < ss + 16 + 2)
            live_write_mfm(w, (uint8_t)(l->crc >> 8));
        else if (l->byte_counter < ss + 16 + 3)
            live_write_mfm(w, 0xff);
        else {
            fl_write_end(w, l->tm);
            l->state = IDLE;
            checkpoint(w);
            if (s->delay_int)
                interrupt_start(w);
            return;
        }
    }
    checkpoint(w);
}

static void write_track_byte(rl_wd *w)
{
    wd_state *s = &w->s;
    wd_live *l = &s->cur_live;
    if (s->drq) {
        s->status |= S_LOST;
        s->data = 0;
    }
    if (s->data != s->format_last_byte) {
        s->format_last_byte = s->data;
        s->format_last_byte_count = 1;
    } else
        s->format_last_byte_count++;
    if (s->dden) {
        switch (s->data) {
        case 0xf7:
            if (l->previous_type == PT_CRC_2) {
                l->previous_type = PT_NONE;
                live_write_fm(w, 0xf7);
            } else {
                l->previous_type = PT_CRC_1;
                live_write_fm(w, (uint8_t)(l->crc >> 8));
            }
            break;
        case 0xf8:
            live_write_raw(w, 0xf56a);
            l->crc = 0xffff;
            l->previous_type = PT_NONE;
            break;
        case 0xf9:
            live_write_raw(w, 0xf56b);
            l->crc = 0xffff;
            l->previous_type = PT_NONE;
            break;
        case 0xfa:
            live_write_raw(w, 0xf56e);
            l->crc = 0xffff;
            l->previous_type = PT_NONE;
            break;
        case 0xfb:
            live_write_raw(w, 0xf56f);
            l->crc = 0xffff;
            l->previous_type = PT_NONE;
            break;
        case 0xfc:
            live_write_raw(w, 0xf77a);
            l->previous_type = PT_NONE;
            break;
        case 0xfe:
            live_write_raw(w, 0xf57e);
            l->crc = 0xffff;
            l->previous_type = PT_NONE;
            break;
        default:
            l->previous_type = PT_NONE;
            live_write_fm(w, s->data);
            break;
        }
    } else {
        switch (s->data) {
        case 0xf5:
            live_write_raw(w, 0x4489);
            l->crc = 0x968b;
            l->previous_type = PT_NONE;
            break;
        case 0xf6:
            l->previous_type = PT_NONE;
            live_write_raw(w, 0x5224);
            break;
        case 0xf7:
            if (l->previous_type == PT_CRC_2) {
                l->previous_type = PT_NONE;
                live_write_mfm(w, 0xf7);
            } else {
                l->previous_type = PT_CRC_1;
                live_write_mfm(w, (uint8_t)(l->crc >> 8));
            }
            break;
        default:
            l->previous_type = PT_NONE;
            live_write_mfm(w, s->data);
            break;
        }
    }
    if (!s->drq) {
        s->drq = true;
        drq_out(w, true);
    }
    l->state = WRITE_BYTE;
    l->bit_counter = 16;
    checkpoint(w);
}

static void live_run(rl_wd *w, uint64_t limit)
{
    wd_state *s = &w->s;
    wd_live *l = &s->cur_live;
    if (l->state == IDLE || l->next_state != -1)
        return;
    if (limit == NEVER) {
        limit = fl_next_index_after_now(w);
        if (limit == NEVER) {
            limit = s->now + PS_PER_S / 1000;
            s->t_gen = s->now + PS_PER_S / 1000;
        }
    }
    for (;;) {
        switch (l->state) {
        case SEARCH_ADDRESS_MARK_HEADER:
            if (read_one_bit(w, limit))
                return;
            if (!s->dden && shift_reg_low(l, 16) == 0x4489) {
                l->crc = 0x443b;
                reset_data_sync(w);
                l->state = READ_HEADER_BLOCK_HEADER;
            }
            if (s->dden && shift_reg_low(l, 23) == 0x2af57e) {
                l->crc = 0xef21;
                reset_data_sync(w);
                l->state = s->main_state == READ_ID ? READ_ID_BLOCK_TO_DMA : READ_ID_BLOCK_TO_LOCAL;
            }
            break;

        case READ_HEADER_BLOCK_HEADER: {
            if (read_one_bit(w, limit))
                return;
            if (l->bit_counter & 15)
                break;
            int slot = l->bit_counter >> 4;
            if (slot < 3) {
                if (shift_reg_low(l, 16) != 0x4489)
                    l->state = SEARCH_ADDRESS_MARK_HEADER;
                break;
            }
            if (l->data_reg != 0xfe && l->data_reg != 0xff) {
                l->state = SEARCH_ADDRESS_MARK_HEADER;
                break;
            }
            l->bit_counter = 0;
            l->state = s->main_state == READ_ID ? READ_ID_BLOCK_TO_DMA : READ_ID_BLOCK_TO_LOCAL;
            break;
        }

        case READ_ID_BLOCK_TO_LOCAL: {
            if (read_one_bit(w, limit))
                return;
            if (l->bit_counter & 15)
                break;
            int slot = (l->bit_counter >> 4) - 1;
            l->idbuf[slot] = l->data_reg;
            if (slot == 5) {
                live_delay(w, IDLE);
                return;
            }
            break;
        }

        case READ_ID_BLOCK_TO_DMA:
            if (read_one_bit(w, limit))
                return;
            if (l->bit_counter & 15)
                break;
            live_delay(w, READ_ID_BLOCK_TO_DMA_BYTE);
            return;

        case READ_ID_BLOCK_TO_DMA_BYTE:
            s->data = l->data_reg;
            if (l->bit_counter == 16)
                s->sector = s->data;
            set_drq(w);
            if (l->bit_counter == 16 * 6) {
                if (l->crc)
                    s->status |= S_CRC;
                l->state = IDLE;
                return;
            }
            l->state = READ_ID_BLOCK_TO_DMA;
            checkpoint(w);
            break;

        case SEARCH_ADDRESS_MARK_DATA:
            if (read_one_bit(w, limit))
                return;
            if (!s->dden) {
                if (l->bit_counter > 43 * 16) {
                    live_delay(w, SEARCH_ADDRESS_MARK_DATA_FAILED);
                    return;
                }
                if (l->bit_counter >= 28 * 16 && shift_reg_low(l, 16) == 0x4489) {
                    l->crc = 0x443b;
                    reset_data_sync(w);
                    l->state = READ_DATA_BLOCK_HEADER;
                }
            } else {
                if (l->bit_counter > 23 * 16) {
                    live_delay(w, SEARCH_ADDRESS_MARK_DATA_FAILED);
                    return;
                }
                uint32_t low = shift_reg_low(l, 16);
                if (l->bit_counter >= 11 * 16 && (low == 0xf56a || low == 0xf56b || low == 0xf56e || low == 0xf56f)) {
                    l->crc = low == 0xf56a ? 0x8fe7 : low == 0xf56b ? 0x9fc6 : low == 0xf56e ? 0xafa5 : 0xbf84;
                    reset_data_sync(w);
                    if (w->cfg->extended_ddam) {
                        if (!(l->data_reg & 1))
                            s->status |= S_DDM;
                        if (!(l->data_reg & 2))
                            s->status |= S_DDM << 1;
                    } else if ((l->data_reg & 0xfe) == 0xf8)
                        s->status |= S_DDM;
                    l->state = READ_SECTOR_DATA;
                }
            }
            break;

        case READ_DATA_BLOCK_HEADER: {
            if (read_one_bit(w, limit))
                return;
            if (l->bit_counter & 15)
                break;
            int slot = l->bit_counter >> 4;
            if (slot < 3) {
                if (shift_reg_low(l, 16) != 0x4489) {
                    live_delay(w, SEARCH_ADDRESS_MARK_DATA_FAILED);
                    return;
                }
                break;
            }
            if ((l->data_reg & 0xfe) != 0xfa && (l->data_reg & 0xfe) != 0xf8) {
                live_delay(w, SEARCH_ADDRESS_MARK_DATA_FAILED);
                return;
            }
            l->bit_counter = 0;
            if ((l->data_reg & 0xfe) == 0xf8)
                s->status |= S_DDM;
            live_delay(w, READ_SECTOR_DATA);
            return;
        }

        case SEARCH_ADDRESS_MARK_DATA_FAILED:
            s->status |= S_RNF;
            l->state = IDLE;
            return;

        case READ_SECTOR_DATA: {
            if (read_one_bit(w, limit))
                return;
            if (l->bit_counter & 15)
                break;
            int slot = (l->bit_counter >> 4) - 1;
            if (slot < s->sector_size) {
                live_delay(w, READ_SECTOR_DATA_BYTE);
                return;
            } else if (slot < s->sector_size + 2) {
                if (slot == s->sector_size + 1) {
                    live_delay(w, IDLE);
                    return;
                }
            }
            break;
        }

        case READ_SECTOR_DATA_BYTE:
            s->data = l->data_reg;
            set_drq(w);
            l->state = READ_SECTOR_DATA;
            checkpoint(w);
            break;

        case READ_TRACK_DATA: {
            if (read_one_bit(w, limit))
                return;
            if (s->dden) {
                if (shift_reg_low(l, 17) == 0xabd5) {
                    l->data_separator_phase = false;
                    l->bit_counter = 5 * 2;
                    l->data_reg = 0xff;
                    break;
                } else if (l->bit_counter == 16) {
                    l->data_separator_phase = false;
                    l->bit_counter = 0;
                    live_delay(w, READ_TRACK_DATA_BYTE);
                    return;
                }
                break;
            }
            if (l->bit_counter != 16 && !(shift_reg_low(l, 16) == 0x4489 || shift_reg_low(l, 16) == 0x5224))
                break;
            bool output_byte = l->bit_counter > 8;
            reset_data_sync(w);
            if (output_byte) {
                live_delay(w, READ_TRACK_DATA_BYTE);
                return;
            }
            break;
        }

        case READ_TRACK_DATA_BYTE:
            s->data = l->data_reg;
            set_drq(w);
            l->state = READ_TRACK_DATA;
            checkpoint(w);
            break;

        case WRITE_TRACK_DATA:
            write_track_byte(w);
            break;

        case WRITE_BYTE:
            if (write_one_bit(w, limit))
                return;
            if (l->bit_counter == 0) {
                live_delay(w, WRITE_BYTE_DONE);
                return;
            }
            break;

        case WRITE_BYTE_DONE:
            switch (s->sub_state) {
            case TRACK_DONE:
                if (l->previous_type == PT_CRC_1) {
                    l->previous_type = PT_CRC_2;
                    if (s->dden)
                        live_write_fm(w, (uint8_t)(l->crc >> 8));
                    else
                        live_write_mfm(w, (uint8_t)(l->crc >> 8));
                    l->state = WRITE_BYTE;
                    l->bit_counter = 16;
                    checkpoint(w);
                } else
                    l->state = WRITE_TRACK_DATA;
                break;
            case SECTOR_WRITE:
                write_sector_byte_done(w);
                if (l->state == IDLE)
                    return;
                break;
            default:
                live_abort(w);
                return;
            }
            break;

        case WRITE_SECTOR_PRE:
            if (read_one_bit(w, limit))
                return;
            if (l->bit_counter != 16)
                break;
            live_delay(w, WRITE_SECTOR_PRE_BYTE);
            return;

        case WRITE_SECTOR_PRE_BYTE:
            l->state = WRITE_SECTOR_PRE;
            l->byte_counter++;
            l->bit_counter = 0;
            switch (l->byte_counter) {
            case 2:
                set_drq(w);
                checkpoint(w);
                break;
            case 10:
                if (s->drq) {
                    s->status |= S_LOST;
                    l->state = IDLE;
                    return;
                }
                break;
            case 11:
                if (s->dden) {
                    l->state = WRITE_BYTE;
                    l->bit_counter = 16;
                    l->byte_counter = 0;
                    l->data_bit_context = l->data_reg & 1;
                    fl_write_start(w, l->tm);
                    live_write_fm(w, 0x00);
                }
                break;
            case 22:
                l->state = WRITE_BYTE;
                l->bit_counter = 16;
                l->byte_counter = 0;
                l->data_bit_context = l->data_reg & 1;
                fl_write_start(w, l->tm);
                live_write_mfm(w, 0x00);
                break;
            }
            break;

        default:
            return;
        }
    }
}

static void command_end(rl_wd *w)
{
    wd_state *s = &w->s;
    s->main_state = s->sub_state = IDLE;
    s->motor_timeout = 0;
    if (s->status & S_BUSY) {
        if (s->drq && (s->status & S_LOST)) {
            s->drq = false;
            drq_out(w, false);
        }
        if (s->drq)
            return;
        if (s->t_cmd == NEVER)
            s->status &= (uint8_t)~S_BUSY;
        s->intrq = true;
        intrq_out(w, true);
    }
    if (s->delay_cmd) {
        s->delay_cmd = false;
        s->status |= S_BUSY;
        do_cmd_w(w);
    }
}

static void spinup(rl_wd *w)
{
    wd_state *s = &w->s;
    if (s->command & 0x08)
        s->sub_state = SPINUP_DONE;
    else {
        s->sub_state = SPINUP_WAIT;
        s->counter = 0;
    }
    s->status |= S_MON | S_SPIN;
    fl_mon(w, true);
}

static void seek_continue(rl_wd *w)
{
    wd_state *s = &w->s;
    for (;;) {
        switch (s->sub_state) {
        case SPINUP:
            if (!(s->status & S_MON)) {
                spinup(w);
                return;
            }
            if (!(s->command & 0x08))
                s->status |= S_SPIN;
            s->sub_state = SPINUP_DONE;
            break;

        case SPINUP_WAIT:
            return;

        case SPINUP_DONE:
            if (s->main_state == RESTORE && w->floppy && fl_trk00(w)) {
                s->sub_state = SEEK_WAIT_STEP_TIME;
                delay_cycles(w, &s->t_gen, w->cfg->step_times[s->command & 3]);
            }
            if (s->main_state == SEEK && s->track == s->data) {
                if (s->command & 0x04) {
                    set_hld(w);
                    s->sub_state = SEEK_WAIT_STABILIZATION_TIME;
                    delay_cycles(w, &s->t_gen, 30000);
                    return;
                } else
                    s->sub_state = SEEK_DONE;
            }
            if (s->sub_state == SPINUP_DONE) {
                s->counter = 0;
                s->sub_state = SEEK_MOVE;
            }
            break;

        case SEEK_MOVE:
            if (w->floppy) {
                uint64_t ns = now_ns(w);
                rl_floppy_dir_w(w->floppy, ns, s->last_dir == 0);
                rl_floppy_stp_w(w->floppy, ns, true);
                rl_floppy_stp_w(w->floppy, ns, false);
            }
            if (s->main_state == STEP && (s->command & 0x10))
                s->track = (uint8_t)(s->track + (s->last_dir ? -1 : 1));
            s->counter++;
            s->sub_state = SEEK_WAIT_STEP_TIME;
            delay_cycles(w, &s->t_gen, w->cfg->step_times[s->command & 3]);
            return;

        case SEEK_WAIT_STEP_TIME:
            return;

        case SEEK_WAIT_STEP_TIME_DONE: {
            bool done = false;
            switch (s->main_state) {
            case RESTORE:
                done = w->floppy && fl_trk00(w);
                break;
            case SEEK:
                s->track = (uint8_t)(s->track + (s->last_dir ? -1 : 1));
                done = s->track == s->data;
                break;
            case STEP:
                done = true;
                break;
            }
            if (done || s->counter == 255) {
                if (s->main_state == RESTORE)
                    s->track = 0;
                if (s->command & 0x04) {
                    set_hld(w);
                    s->sub_state = SEEK_WAIT_STABILIZATION_TIME;
                    delay_cycles(w, &s->t_gen, 30000);
                    return;
                } else
                    s->sub_state = SEEK_DONE;
            } else
                s->sub_state = SEEK_MOVE;
            break;
        }

        case SEEK_WAIT_STABILIZATION_TIME:
            return;

        case SEEK_WAIT_STABILIZATION_TIME_DONE:
            s->sub_state = SEEK_DONE;
            break;

        case SEEK_DONE:
            if (s->command & 0x04) {
                if (!is_ready(w)) {
                    s->status |= S_RNF;
                    command_end(w);
                    return;
                }
                s->sub_state = SCAN_ID;
                s->counter = 0;
                live_start(w, SEARCH_ADDRESS_MARK_HEADER);
                return;
            }
            command_end(w);
            return;

        case SCAN_ID:
            if (s->cur_live.idbuf[0] != s->track) {
                live_start(w, SEARCH_ADDRESS_MARK_HEADER);
                return;
            }
            if (s->cur_live.crc) {
                s->status |= S_CRC;
                live_start(w, SEARCH_ADDRESS_MARK_HEADER);
                return;
            }
            command_end(w);
            return;

        case SCAN_ID_FAILED:
            s->status |= S_RNF;
            command_end(w);
            return;

        default:
            return;
        }
    }
}

static void seek_start(rl_wd *w, int state)
{
    wd_state *s = &w->s;
    s->main_state = state;
    s->status &= (uint8_t) ~(S_CRC | S_RNF | S_SPIN);
    s->sub_state = w->cfg->motor_control ? SPINUP : SPINUP_DONE;
    s->status_type_1 = true;
    if (w->cfg->head_control) {
        if (s->command & 0x08)
            set_hld(w);
        else
            drop_hld(w);
    }
    seek_continue(w);
}

static bool sector_matches(const rl_wd *w)
{
    const wd_state *s = &w->s;
    if (s->cur_live.idbuf[0] != s->track || s->cur_live.idbuf[2] != s->sector)
        return false;
    if (!w->cfg->side_compare || ((s->command & 2) == 0))
        return true;
    if (s->command & 8)
        return s->cur_live.idbuf[1] & 1;
    return !(s->cur_live.idbuf[1] & 1);
}

static bool spinup_and_settle(rl_wd *w)
{
    wd_state *s = &w->s;
    switch (s->sub_state) {
    case SPINUP:
        if (!(s->status & S_MON)) {
            spinup(w);
            return true;
        }
        s->sub_state = SPINUP_DONE;
        return false;
    case SPINUP_WAIT:
        return true;
    case SPINUP_DONE:
        if (s->command & 4) {
            s->sub_state = SETTLE_WAIT;
            delay_cycles(w, &s->t_gen, w->cfg->settle_time);
            return true;
        }
        s->sub_state = SETTLE_DONE;
        return false;
    case SETTLE_WAIT:
        return true;
    }
    return false;
}

static bool is_settle_state(int sub)
{
    return sub == SPINUP || sub == SPINUP_WAIT || sub == SPINUP_DONE || sub == SETTLE_WAIT;
}

static void read_sector_continue(rl_wd *w)
{
    wd_state *s = &w->s;
    for (;;) {
        if (is_settle_state(s->sub_state)) {
            if (spinup_and_settle(w))
                return;
            continue;
        }
        switch (s->sub_state) {
        case SETTLE_DONE:
            s->sub_state = SCAN_ID;
            s->counter = 0;
            live_start(w, SEARCH_ADDRESS_MARK_HEADER);
            return;
        case SCAN_ID:
            if (!sector_matches(w)) {
                live_start(w, SEARCH_ADDRESS_MARK_HEADER);
                return;
            }
            if (s->cur_live.crc) {
                s->status |= S_CRC;
                live_start(w, SEARCH_ADDRESS_MARK_HEADER);
                return;
            }
            s->sector_size = calc_sector_size(w, s->cur_live.idbuf[3], s->command);
            s->sub_state = SECTOR_READ;
            live_start(w, SEARCH_ADDRESS_MARK_DATA);
            return;
        case SCAN_ID_FAILED:
            s->status |= S_RNF;
            command_end(w);
            return;
        case SECTOR_READ:
            if (s->cur_live.crc)
                s->status |= S_CRC;
            if (s->command & 0x10 && !(s->status & S_RNF)) {
                s->sector++;
                s->sub_state = SETTLE_DONE;
            } else {
                command_end(w);
                return;
            }
            break;
        default:
            return;
        }
    }
}

static void read_track_continue(rl_wd *w)
{
    wd_state *s = &w->s;
    for (;;) {
        if (is_settle_state(s->sub_state)) {
            if (spinup_and_settle(w))
                return;
            continue;
        }
        switch (s->sub_state) {
        case SETTLE_DONE:
            s->sub_state = WAIT_INDEX;
            return;
        case WAIT_INDEX:
            return;
        case WAIT_INDEX_DONE:
            s->sub_state = TRACK_DONE;
            live_start(w, READ_TRACK_DATA);
            return;
        case TRACK_DONE:
            command_end(w);
            return;
        default:
            return;
        }
    }
}

static void read_id_continue(rl_wd *w)
{
    wd_state *s = &w->s;
    for (;;) {
        if (is_settle_state(s->sub_state)) {
            if (spinup_and_settle(w))
                return;
            continue;
        }
        switch (s->sub_state) {
        case SETTLE_DONE:
            s->sub_state = SCAN_ID;
            s->counter = 0;
            live_start(w, SEARCH_ADDRESS_MARK_HEADER);
            return;
        case SCAN_ID:
            command_end(w);
            return;
        case SCAN_ID_FAILED:
            s->status |= S_RNF;
            command_end(w);
            return;
        default:
            return;
        }
    }
}

static void write_track_continue(rl_wd *w)
{
    wd_state *s = &w->s;
    for (;;) {
        if (is_settle_state(s->sub_state)) {
            if (spinup_and_settle(w))
                return;
            continue;
        }
        switch (s->sub_state) {
        case SETTLE_DONE:
            if (w->floppy && fl_wpt(w)) {
                s->sub_state = WRITE_PROTECT_WAIT;
                delay_cycles(w, &s->t_gen, 145);
                return;
            }
            set_drq(w);
            s->sub_state = DATA_LOAD_WAIT;
            delay_cycles(w, &s->t_gen, 192);
            return;
        case WRITE_PROTECT_WAIT:
            return;
        case WRITE_PROTECT_DONE:
            s->status |= S_WP;
            command_end(w);
            return;
        case DATA_LOAD_WAIT:
            return;
        case DATA_LOAD_WAIT_DONE:
            if (s->drq) {
                s->status |= S_LOST;
                drop_drq(w);
                command_end(w);
                return;
            }
            s->sub_state = WAIT_INDEX;
            break;
        case WAIT_INDEX:
            return;
        case WAIT_INDEX_DONE:
            s->sub_state = TRACK_DONE;
            live_start(w, WRITE_TRACK_DATA);
            fl_write_start(w, s->now);
            return;
        case TRACK_DONE:
            drop_drq(w);
            command_end(w);
            return;
        default:
            return;
        }
    }
}

static void write_sector_continue(rl_wd *w)
{
    wd_state *s = &w->s;
    for (;;) {
        if (is_settle_state(s->sub_state)) {
            if (spinup_and_settle(w))
                return;
            continue;
        }
        switch (s->sub_state) {
        case SETTLE_DONE:
            if (w->floppy && fl_wpt(w)) {
                s->sub_state = WRITE_PROTECT_WAIT;
                delay_cycles(w, &s->t_gen, 145);
                return;
            }
            s->sub_state = SCAN_ID;
            s->counter = 0;
            live_start(w, SEARCH_ADDRESS_MARK_HEADER);
            return;
        case WRITE_PROTECT_WAIT:
            return;
        case WRITE_PROTECT_DONE:
            s->status |= S_WP;
            command_end(w);
            return;
        case SCAN_ID:
            if (!sector_matches(w)) {
                live_start(w, SEARCH_ADDRESS_MARK_HEADER);
                return;
            }
            if (s->cur_live.crc) {
                s->status |= S_CRC;
                live_start(w, SEARCH_ADDRESS_MARK_HEADER);
                return;
            }
            s->sector_size = calc_sector_size(w, s->cur_live.idbuf[3], s->command);
            s->sub_state = SECTOR_WRITE;
            live_start(w, WRITE_SECTOR_PRE);
            return;
        case SCAN_ID_FAILED:
            s->status |= S_RNF;
            command_end(w);
            return;
        case SECTOR_WRITE:
            if (s->command & 0x10) {
                s->sector++;
                s->sub_state = SPINUP_DONE;
            } else {
                command_end(w);
                return;
            }
            break;
        default:
            return;
        }
    }
}

static void type2_start(rl_wd *w, int state, uint8_t clear)
{
    wd_state *s = &w->s;
    if (!is_ready(w)) {
        command_end(w);
        return;
    }
    s->main_state = state;
    s->status &= (uint8_t)~clear;
    update_sso(w);
    set_hld(w);
    s->sub_state = w->cfg->motor_control ? SPINUP : SPINUP_DONE;
    s->status_type_1 = false;
    if (state == WRITE_TRACK) {
        s->format_last_byte = 0;
        s->format_last_byte_count = 0;
    }
    general_continue(w);
}

static void interrupt_start(rl_wd *w)
{
    wd_state *s = &w->s;
    if (s->main_state == WRITE_SECTOR && s->cur_live.state == WRITE_BYTE) {
        s->delay_int = true;
        return;
    }
    s->delay_int = false;
    if (s->status & S_BUSY) {
        if (s->cur_live.tm != NEVER)
            live_abort(w);
        s->main_state = s->sub_state = IDLE;
        s->status &= (uint8_t)~S_BUSY;
        s->motor_timeout = 0;
        if (s->drq) {
            s->drq = false;
            drq_out(w, false);
        }
    } else {
        s->status_type_1 = true;
        drop_drq(w);
    }
    s->intrq_cond = s->command & 0x0f;
    if (!s->intrq && (s->command & I_IMM)) {
        s->intrq = true;
        intrq_out(w, true);
    }
    if (w->cfg->spinup_on_interrupt) {
        s->motor_timeout = 0;
        if (w->cfg->head_control)
            set_hld(w);
        if (w->cfg->motor_control) {
            s->status |= S_MON | S_SPIN;
            fl_mon(w, true);
        }
    }
}

static void general_continue(rl_wd *w)
{
    wd_state *s = &w->s;
    if (s->cur_live.state != IDLE) {
        live_run(w, NEVER);
        if (s->cur_live.state != IDLE)
            return;
    }
    switch (s->main_state) {
    case RESTORE:
    case SEEK:
    case STEP:
        seek_continue(w);
        break;
    case READ_SECTOR:
        read_sector_continue(w);
        break;
    case READ_TRACK:
        read_track_continue(w);
        break;
    case READ_ID:
        read_id_continue(w);
        break;
    case WRITE_TRACK:
        write_track_continue(w);
        break;
    case WRITE_SECTOR:
        write_sector_continue(w);
        break;
    default:
        break;
    }
}

static void do_generic(rl_wd *w)
{
    wd_state *s = &w->s;
    switch (s->sub_state) {
    case SETTLE_WAIT:
        s->sub_state = SETTLE_DONE;
        break;
    case WRITE_PROTECT_WAIT:
        s->sub_state = WRITE_PROTECT_DONE;
        break;
    case SEEK_WAIT_STEP_TIME:
        s->sub_state = SEEK_WAIT_STEP_TIME_DONE;
        break;
    case SEEK_WAIT_STABILIZATION_TIME:
        s->sub_state = SEEK_WAIT_STABILIZATION_TIME_DONE;
        break;
    case DATA_LOAD_WAIT:
        s->sub_state = DATA_LOAD_WAIT_DONE;
        break;
    case INITIAL_RESTORE:
        s->last_dir = 1;
        seek_start(w, RESTORE);
        break;
    default:
        break;
    }
}

static void do_cmd_w(rl_wd *w)
{
    wd_state *s = &w->s;
    if (s->cur_live.state != IDLE && (s->cmd_buffer & 0xf0) != 0xd0) {
        s->delay_cmd = true;
        return;
    }
    s->command = (uint8_t)s->cmd_buffer;
    s->cmd_buffer = -1;
    switch (s->command & 0xf0) {
    case 0x00:
        s->last_dir = 1;
        seek_start(w, RESTORE);
        break;
    case 0x10:
        s->last_dir = s->data > s->track ? 0 : 1;
        seek_start(w, SEEK);
        break;
    case 0x20:
    case 0x30:
        seek_start(w, STEP);
        break;
    case 0x40:
    case 0x50:
        s->last_dir = 0;
        seek_start(w, STEP);
        break;
    case 0x60:
    case 0x70:
        s->last_dir = 1;
        seek_start(w, STEP);
        break;
    case 0x80:
    case 0x90:
        type2_start(w, READ_SECTOR, S_CRC | S_LOST | S_RNF | S_WP | S_DDM);
        break;
    case 0xa0:
    case 0xb0:
        type2_start(w, WRITE_SECTOR, S_CRC | S_LOST | S_RNF | S_WP | S_DDM);
        break;
    case 0xc0:
        type2_start(w, READ_ID, S_CRC | S_WP | S_DDM | S_LOST | S_RNF);
        break;
    case 0xd0:
        interrupt_start(w);
        break;
    case 0xe0:
        type2_start(w, READ_TRACK, S_LOST | S_RNF);
        break;
    case 0xf0:
        type2_start(w, WRITE_TRACK, S_WP | S_DDM | S_LOST | S_RNF);
        break;
    }
}

static void ready_changed(rl_wd *w, bool not_ready)
{
    wd_state *s = &w->s;
    live_sync(w);
    if (!w->cfg->ready_hooked)
        return;
    if (!s->intrq && (((s->intrq_cond & I_RDY) && !not_ready) || ((s->intrq_cond & I_NRDY) && not_ready))) {
        s->intrq = true;
        intrq_out(w, true);
    }
}

static void poll_ready(rl_wd *w)
{
    if (!w->floppy)
        return;
    bool r = rl_floppy_ready_r(w->floppy, now_ns(w));
    if (r != w->s.last_ready) {
        w->s.last_ready = r;
        ready_changed(w, !r);
    }
}

static void index_pulse(rl_wd *w)
{
    wd_state *s = &w->s;
    live_sync(w);
    switch (s->sub_state) {
    case IDLE:
        if (w->cfg->motor_control || w->cfg->head_control) {
            s->motor_timeout++;
            if (w->cfg->motor_control && s->motor_timeout >= 8) {
                s->status &= (uint8_t)~S_MON;
                fl_mon(w, false);
            }
            if (w->cfg->head_control && s->motor_timeout >= w->cfg->hld_timeout)
                drop_hld(w);
        }
        if (!s->intrq && (s->intrq_cond & I_IDX)) {
            s->intrq = true;
            intrq_out(w, true);
        }
        break;
    case SPINUP_WAIT:
        s->counter++;
        if (s->counter == 6) {
            s->sub_state = SPINUP_DONE;
            if (s->status_type_1)
                s->status |= S_SPIN;
        }
        break;
    case SCAN_ID:
        s->counter++;
        if (s->counter == 5) {
            s->sub_state = SCAN_ID_FAILED;
            live_abort(w);
        }
        break;
    case WAIT_INDEX:
        s->sub_state = WAIT_INDEX_DONE;
        break;
    case TRACK_DONE:
        live_abort(w);
        break;
    case DUMMY:
        return;
    default:
        break;
    }
    general_continue(w);
}

static uint64_t next_index_event(rl_wd *w)
{
    if (!w->floppy)
        return NEVER;
    uint64_t from = (w->s.now + PS_PER_NS - 1) / PS_PER_NS;
    if (w->s.idx_from > from)
        from = w->s.idx_from;
    uint64_t e = rl_floppy_next_index(w->floppy, from);
    if (e == UINT64_MAX)
        return NEVER;
    uint64_t ps = e * PS_PER_NS;
    return ps < w->s.now ? w->s.now : ps;
}

static void run_to(rl_wd *w, uint64_t target)
{
    wd_state *s = &w->s;
    if (target < s->now)
        target = s->now;
    for (;;) {
        uint64_t idx = next_index_event(w);
        uint64_t t = s->t_gen;
        int which = 0;
        if (s->t_cmd < t) {
            t = s->t_cmd;
            which = 1;
        }
        if (s->t_track < t) {
            t = s->t_track;
            which = 2;
        }
        if (s->t_sector < t) {
            t = s->t_sector;
            which = 3;
        }
        if (idx < t) {
            t = idx;
            which = 4;
        }
        if (t == NEVER || t > target)
            break;
        if (t > s->now)
            s->now = t;
        poll_ready(w);
        switch (which) {
        case 0:
            s->t_gen = NEVER;
            live_sync(w);
            do_generic(w);
            general_continue(w);
            break;
        case 1:
            s->t_cmd = NEVER;
            live_sync(w);
            do_cmd_w(w);
            general_continue(w);
            break;
        case 2:
            s->t_track = NEVER;
            live_sync(w);
            s->track = (uint8_t)s->track_buffer;
            s->track_buffer = -1;
            general_continue(w);
            break;
        case 3:
            s->t_sector = NEVER;
            live_sync(w);
            s->sector = (uint8_t)s->sector_buffer;
            s->sector_buffer = -1;
            general_continue(w);
            break;
        default:
            s->idx_from = t / PS_PER_NS + 1;
            index_pulse(w);
            break;
        }
    }
    s->now = target;
    poll_ready(w);
}

static void mr_w(rl_wd *w, bool state)
{
    wd_state *s = &w->s;
    if (s->mr && !state) {
        s->command = 0x03;
        s->main_state = IDLE;
        s->sub_state = IDLE;
        s->cur_live.state = IDLE;
        s->sector = 0x01;
        s->status = 0x00;
        s->cmd_buffer = s->track_buffer = s->sector_buffer = -1;
        s->counter = 0;
        s->status_type_1 = true;
        s->last_dir = 1;
        s->mr = false;
        s->intrq = false;
        intrq_out(w, false);
        s->drq = false;
        drq_out(w, false);
        if (w->cfg->head_control)
            s->hld = false;
        if (w->cfg->motor_control)
            fl_mon(w, false);
        set_sso(w, 0);
        s->intrq_cond = 0;
        live_abort(w);
    } else if (state && !s->mr) {
        if (!w->cfg->motor_control) {
            s->status |= S_BUSY;
            s->sub_state = INITIAL_RESTORE;
            s->t_gen = s->now;
        }
        s->mr = true;
    }
}

rl_wd *rl_wd_new(rl_wd_model model, uint32_t clock_hz, uint64_t seed)
{
    if ((unsigned)model > RL_WD_WD1773)
        return NULL;
    rl_wd *w = calloc(1, sizeof *w);
    if (!w)
        return NULL;
    w->model = model;
    w->cfg = &CONFIGS[model];
    w->clock_ratio = w->cfg->digital ? 4 : 1;
    wd_state *s = &w->s;
    s->clock = clock_hz;
    s->rng = seed ? seed : 0x9e3779b97f4a7c15ull;
    s->hlt = true;
    s->force_ready = true;
    s->dden = w->cfg->disable_mfm;
    s->mr = true;
    s->t_gen = s->t_cmd = s->t_track = s->t_sector = NEVER;
    s->cur_live.tm = NEVER;
    s->cur_live.state = IDLE;
    s->cur_live.next_state = -1;
    s->checkpoint_live = s->cur_live;
    rl_wd_reset(w, 0);
    return w;
}

void rl_wd_free(rl_wd *w) { free(w); }

void rl_wd_reset(rl_wd *w, uint64_t ns)
{
    run_to(w, ns * PS_PER_NS);
    if (w->s.mr) {
        mr_w(w, false);
        mr_w(w, true);
    }
}

void rl_wd_callbacks(rl_wd *w, rl_wd_line_fn drq, rl_wd_line_fn intrq, void *user)
{
    w->drq_fn = drq;
    w->intrq_fn = intrq;
    w->user = user;
}

void rl_wd_set_clock(rl_wd *w, uint64_t ns, uint32_t clock_hz)
{
    run_to(w, ns * PS_PER_NS);
    w->s.clock = clock_hz;
}

void rl_wd_set_drive(rl_wd *w, uint64_t ns, rl_floppy_drive *d)
{
    run_to(w, ns * PS_PER_NS);
    if (w->floppy == d)
        return;
    bool prev_ready = w->floppy ? rl_floppy_ready_r(w->floppy, ns) : false;
    w->floppy = d;
    w->s.idx_from = ns;
    bool next_ready = d ? rl_floppy_ready_r(d, ns) : false;
    w->s.last_ready = next_ready;
    if (d) {
        if (w->cfg->motor_control)
            rl_floppy_mon_w(d, ns, (w->s.status & S_MON) != 0);
        rl_floppy_ss_w(d, ns, w->s.side);
    }
    if (prev_ready != next_ready && d)
        ready_changed(w, !next_ready);
}

void rl_wd_set_side(rl_wd *w, uint64_t ns, unsigned side)
{
    run_to(w, ns * PS_PER_NS);
    if (w->cfg->side_control)
        return;
    w->s.side = (uint8_t)(side & 1);
    if (w->floppy)
        rl_floppy_ss_w(w->floppy, ns, w->s.side);
}

void rl_wd_set_single_density(rl_wd *w, uint64_t ns, bool fm)
{
    run_to(w, ns * PS_PER_NS);
    if (w->cfg->disable_mfm)
        return;
    w->s.dden = fm;
}

void rl_wd_set_ready_line(rl_wd *w, uint64_t ns, bool force_ready)
{
    run_to(w, ns * PS_PER_NS);
    w->s.force_ready = force_ready;
}

void rl_wd_set_hlt(rl_wd *w, uint64_t ns, bool level)
{
    run_to(w, ns * PS_PER_NS);
    w->s.hlt = level;
}

static uint8_t status_value(rl_wd *w, uint8_t status)
{
    wd_state *s = &w->s;
    uint64_t ns = now_ns(w);
    if (s->status_type_1) {
        if (w->floppy && rl_floppy_idx_r(w->floppy, ns))
            status |= S_IP;
        else
            status &= (uint8_t)~S_IP;
    } else {
        if (s->drq)
            status |= S_DRQ;
        else
            status &= (uint8_t)~S_DRQ;
    }
    if (s->status_type_1 && w->cfg->head_control) {
        if (s->hld && s->hlt)
            status |= S_HLD;
        else
            status &= (uint8_t)~S_HLD;
    }
    if (s->status_type_1) {
        status &= (uint8_t) ~(S_TR00 | S_WP);
        if (w->floppy) {
            if (rl_floppy_wpt_r(w->floppy, ns))
                status |= S_WP;
            if (rl_floppy_trk00_r(w->floppy, ns))
                status |= S_TR00;
        }
    }
    if (w->cfg->ready_hooked) {
        if (!is_ready(w))
            status |= S_NRDY;
        else
            status &= (uint8_t)~S_NRDY;
    }
    return status;
}

static void cmd_w(rl_wd *w, uint8_t val)
{
    wd_state *s = &w->s;
    val ^= w->cfg->bus_invert_value;
    if (!s->mr)
        return;
    if (s->intrq) {
        s->intrq = false;
        intrq_out(w, false);
    }
    if (s->cmd_buffer != -1 && ((val & 0xf0) != 0xd0))
        return;
    s->cmd_buffer = val;
    if ((val & 0xf0) == 0xd0)
        delay_cycles(w, &s->t_cmd, s->dden ? w->cfg->delay_register_commit * 2 : w->cfg->delay_register_commit);
    else {
        s->intrq_cond = 0;
        s->status |= S_BUSY;
        if (val & 0x80)
            s->status_type_1 = false;
        drop_drq(w);
        delay_cycles(w, &s->t_cmd, s->dden ? w->cfg->delay_command_commit * 2 : w->cfg->delay_command_commit);
    }
}

uint8_t rl_wd_read(rl_wd *w, uint64_t ns, unsigned reg)
{
    run_to(w, ns * PS_PER_NS);
    wd_state *s = &w->s;
    uint8_t inv = w->cfg->bus_invert_value;
    switch (reg) {
    case RL_WD_STATUS:
        if (s->intrq && !(s->intrq_cond & I_IMM)) {
            s->intrq = false;
            intrq_out(w, false);
        }
        s->status = status_value(w, s->status);
        return s->status ^ inv;
    case RL_WD_TRACK:
        return s->track ^ inv;
    case RL_WD_SECTOR:
        return s->sector ^ inv;
    case RL_WD_DATA:
        drop_drq(w);
        return s->data ^ inv;
    }
    return 0xff;
}

void rl_wd_write(rl_wd *w, uint64_t ns, unsigned reg, uint8_t value)
{
    run_to(w, ns * PS_PER_NS);
    wd_state *s = &w->s;
    uint8_t inv = w->cfg->bus_invert_value;
    int commit = s->dden ? w->cfg->delay_register_commit * 2 : w->cfg->delay_register_commit;
    switch (reg) {
    case RL_WD_COMMAND:
        cmd_w(w, value);
        break;
    case RL_WD_TRACK:
        if (!s->mr)
            return;
        s->track_buffer = value ^ inv;
        delay_cycles(w, &s->t_track, commit);
        break;
    case RL_WD_SECTOR:
        if (!s->mr)
            return;
        s->sector_buffer = value ^ inv;
        if (s->t_sector == NEVER)
            delay_cycles(w, &s->t_sector, commit);
        break;
    case RL_WD_DATA:
        if (!s->mr)
            return;
        s->data = value ^ inv;
        drop_drq(w);
        break;
    }
}

uint8_t rl_wd_peek(const rl_wd *w, unsigned reg)
{
    const wd_state *s = &w->s;
    uint8_t inv = w->cfg->bus_invert_value;
    switch (reg) {
    case RL_WD_STATUS:
        return status_value((rl_wd *)w, s->status) ^ inv;
    case RL_WD_TRACK:
        return s->track ^ inv;
    case RL_WD_SECTOR:
        return s->sector ^ inv;
    case RL_WD_DATA:
        return s->data ^ inv;
    }
    return 0xff;
}

void rl_wd_run(rl_wd *w, uint64_t ns) { run_to(w, ns * PS_PER_NS); }

bool rl_wd_drq(rl_wd *w, uint64_t ns)
{
    run_to(w, ns * PS_PER_NS);
    return w->s.drq;
}

bool rl_wd_intrq(rl_wd *w, uint64_t ns)
{
    run_to(w, ns * PS_PER_NS);
    return w->s.intrq;
}

bool rl_wd_motor(rl_wd *w, uint64_t ns)
{
    run_to(w, ns * PS_PER_NS);
    return w->cfg->motor_control && (w->s.status & S_MON);
}

bool rl_wd_head_load(rl_wd *w, uint64_t ns)
{
    run_to(w, ns * PS_PER_NS);
    return w->s.hld;
}

uint64_t rl_wd_next_event(rl_wd *w, uint64_t ns)
{
    run_to(w, ns * PS_PER_NS);
    wd_state *s = &w->s;
    uint64_t t = s->t_gen;
    if (s->t_cmd < t)
        t = s->t_cmd;
    if (s->t_track < t)
        t = s->t_track;
    if (s->t_sector < t)
        t = s->t_sector;
    uint64_t idx = next_index_event(w);
    if (idx < t)
        t = idx;
    if (t == NEVER)
        return UINT64_MAX;
    uint64_t r = (t + PS_PER_NS - 1) / PS_PER_NS;
    return r > ns ? r : ns + 1;
}

size_t rl_wd_state_size(void) { return 12 + sizeof(wd_state); }

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

void rl_wd_save(const rl_wd *w, uint8_t *out)
{
    put32(out, STATE_MAGIC);
    put32(out + 4, STATE_VERSION);
    put32(out + 8, (uint32_t)w->model);
    memcpy(out + 12, &w->s, sizeof w->s);
}

bool rl_wd_load(rl_wd *w, const uint8_t *in, size_t len)
{
    if (len != rl_wd_state_size() || get32(in) != STATE_MAGIC || get32(in + 4) != STATE_VERSION ||
        get32(in + 8) != (uint32_t)w->model)
        return false;
    memcpy(&w->s, in + 12, sizeof w->s);
    return true;
}
