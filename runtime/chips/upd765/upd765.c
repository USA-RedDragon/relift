/**
 * @file upd765.c
 * @brief NEC uPD765 family floppy controllers, a C port of MAME's
 * upd765_family_device (src/devices/machine/upd765.cpp, Olivier Galibert,
 * BSD-3-Clause, see NOTICE) and of its analog data separator (fdc_pll.cpp).
 * Internal time is picoseconds since reset; the timers of the original are
 * next-event times run in time order.
 */
#include "upd765.h"

#include <stdlib.h>
#include <string.h>

#define NEVER UINT64_MAX
#define PS_PER_NS 1000ull
#define PS_PER_S 1000000000000ull
#define PS_PER_US 1000000ull

enum {
    PHASE_IDLE,
    PHASE_CMD,
    PHASE_EXEC,
    PHASE_RESULT,
};

enum {
    FIF_THR = 0x0f,
    FIF_POLL = 0x10,
    FIF_DIS = 0x20,
    FIF_EIS = 0x40,
};

enum {
    IDLE,
    RECALIBRATE,
    SEEK,
    READ_DATA,
    WRITE_DATA,
    READ_TRACK,
    FORMAT_TRACK,
    READ_ID,
    SCAN_DATA,
    COMMAND_DONE,
    SEEK_MOVE,
    SEEK_WAIT_STEP_SIGNAL_TIME,
    SEEK_WAIT_STEP_SIGNAL_TIME_DONE,
    SEEK_WAIT_STEP_TIME,
    SEEK_WAIT_STEP_TIME_DONE,
    SEEK_WAIT_DONE,
    SEEK_DONE,
    HEAD_LOAD,
    HEAD_LOAD_DONE,
    WAIT_INDEX,
    WAIT_INDEX_DONE,
    SCAN_ID,
    SCAN_ID_FAILED,
    SECTOR_READ,
    SECTOR_WRITTEN,
    TC_DONE,
    TRACK_DONE,
    SEARCH_ADDRESS_MARK_HEADER,
    READ_HEADER_BLOCK_HEADER,
    READ_DATA_BLOCK_HEADER,
    READ_ID_BLOCK,
    SEARCH_ADDRESS_MARK_DATA,
    SEARCH_ADDRESS_MARK_DATA_FAILED,
    READ_SECTOR_DATA,
    READ_SECTOR_DATA_BYTE,
    SCAN_SECTOR_DATA_BYTE,
    WRITE_SECTOR_SKIP_GAP2,
    WRITE_SECTOR_SKIP_GAP2_BYTE,
    WRITE_SECTOR_DATA,
    WRITE_SECTOR_DATA_BYTE,
    WRITE_TRACK_PRE_SECTORS,
    WRITE_TRACK_PRE_SECTORS_BYTE,
    WRITE_TRACK_SECTOR,
    WRITE_TRACK_SECTOR_BYTE,
    WRITE_TRACK_POST_SECTORS,
    WRITE_TRACK_POST_SECTORS_BYTE,
};

enum { PT_NONE, PT_CRC_1, PT_CRC_2 };

enum {
    C_FORMAT_TRACK,
    C_READ_DATA,
    C_READ_ID,
    C_READ_TRACK,
    C_RECALIBRATE,
    C_SEEK,
    C_SENSE_DRIVE_STATUS,
    C_SENSE_INTERRUPT_STATUS,
    C_SPECIFY,
    C_WRITE_DATA,
    C_SCAN_EQUAL,
    C_SCAN_LOW,
    C_SCAN_HIGH,
    C_INVALID,
    C_INCOMPLETE,
};

enum { SPEC_ND = 0x0001 };

typedef struct {
    uint64_t ctime;
    int64_t period, min_period, max_period, period_adjust_base, phase_adjust;
    int32_t freq_hist;
} upd_pll;

typedef struct {
    uint64_t tm;
    int32_t state, next_state;
    int32_t fi;
    uint16_t shift_reg;
    uint16_t crc;
    int32_t bit_counter, byte_counter, previous_type;
    bool data_separator_phase, data_bit_context;
    uint8_t data_reg;
    uint8_t idbuf[6];
    upd_pll pll;
} upd_live;

typedef struct {
    uint64_t tm;
    uint64_t idx_from;
    int32_t main_state, sub_state;
    int32_t dir, counter;
    uint8_t pcn, st0;
    bool st0_filled, st0_seek;
    bool live, index, ready;
} upd_fi;

struct rl_upd765 {
    rl_upd765_variant variant;
    uint32_t clock_hz;
    rl_floppy_drive *dev[4];
    rl_upd765_line_fn drq_fn, intrq_fn, hdl_fn;
    rl_upd765_unit_fn unit_fn;
    void *user;

    uint64_t now;
    uint64_t poll_next;
    bool ready_connected, ready_polled, select_multiplexed, ts_connected;
    bool external_ready, ts_line;
    int32_t recalibrate_steps;
    uint8_t dor;
    int32_t main_phase;
    upd_live cur_live, checkpoint_live;
    bool cur_irq, irq, drq, internal_drq, tc, tc_done, locked, mfm, scan_done;
    upd_fi fi[4];
    int32_t fifo_pos, fifo_expected, command_pos, result_pos, sectors_read;
    bool fifo_write;
    uint8_t fifo[16], command[16], result[16];
    uint8_t st1, st2, st3;
    uint8_t fifocfg;
    uint16_t spec;
    int32_t sector_size;
    int32_t cur_rate;
    int32_t selected_drive;
    uint8_t drive_busy;
    bool xfer_in_progress;
};

static void live_run(rl_upd765 *c, uint64_t limit);
static void general_continue(rl_upd765 *c, int fid);
static void check_irq(rl_upd765 *c);
static void soft_reset(rl_upd765 *c);

static uint64_t now_ns(const rl_upd765 *c) { return (c->now + PS_PER_NS - 1) / PS_PER_NS; }

static uint64_t ps_to_ns(uint64_t ps) { return ps / PS_PER_NS; }

static uint64_t cycles_to_ps(const rl_upd765 *c, uint64_t cycles) { return cycles * PS_PER_S / (uint64_t)c->cur_rate; }

static uint64_t hz_to_ps(uint64_t hz) { return PS_PER_S / hz; }

static void drq_out(rl_upd765 *c, bool level)
{
    if (c->drq_fn)
        c->drq_fn(c->user, now_ns(c), level);
}

static void intrq_out(rl_upd765 *c, bool level)
{
    if (c->intrq_fn)
        c->intrq_fn(c->user, now_ns(c), level);
}

static void hdl_out(rl_upd765 *c, bool level)
{
    if (c->hdl_fn)
        c->hdl_fn(c->user, now_ns(c), level);
}

static rl_floppy_drive *cur_dev(rl_upd765 *c) { return c->cur_live.fi >= 0 ? c->dev[c->cur_live.fi] : NULL; }

static void fl_write_start(rl_upd765 *c, uint64_t tm)
{
    rl_floppy_drive *d = cur_dev(c);
    if (d && !d->writing)
        rl_floppy_write_start(d, ps_to_ns(tm));
}

static void fl_write_end(rl_upd765 *c, uint64_t tm)
{
    rl_floppy_drive *d = cur_dev(c);
    if (d && tm != NEVER)
        rl_floppy_write_end(d, ps_to_ns(tm));
}

static void fl_write_flux(rl_upd765 *c, uint64_t tm)
{
    rl_floppy_drive *d = cur_dev(c);
    if (d)
        rl_floppy_write_flux(d, ps_to_ns(tm));
}

static uint64_t fl_next_edge(rl_upd765 *c, uint64_t from)
{
    rl_floppy_drive *d = cur_dev(c);
    if (!d)
        return NEVER;
    uint64_t e = rl_floppy_next_transition(d, ps_to_ns(from));
    while (e != UINT64_MAX && e * PS_PER_NS <= from)
        e = rl_floppy_next_transition(d, e);
    return e == UINT64_MAX ? NEVER : e * PS_PER_NS;
}

static uint64_t fl_next_index_after_now(rl_upd765 *c)
{
    rl_floppy_drive *d = cur_dev(c);
    if (!d)
        return NEVER;
    uint64_t e = rl_floppy_next_index(d, c->now / PS_PER_NS + 1);
    return e == UINT64_MAX ? NEVER : e * PS_PER_NS;
}

static void pll_set_clock(upd_pll *p, uint64_t period)
{
    p->period = (int64_t)period;
    p->period_adjust_base = p->period / 20;
    p->min_period = p->period * 3 / 4;
    p->max_period = p->period * 5 / 4;
}

static void pll_reset(upd_pll *p, uint64_t when)
{
    p->ctime = when;
    p->phase_adjust = 0;
    p->freq_hist = 0;
}

static int analog_get_next_bit(rl_upd765 *c, uint64_t *tm, uint64_t limit)
{
    upd_pll *p = &c->cur_live.pll;
    uint64_t edge = fl_next_edge(c, p->ctime);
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

static bool analog_write_next_bit(rl_upd765 *c, bool bit, uint64_t *tm, uint64_t limit)
{
    upd_pll *p = &c->cur_live.pll;
    uint64_t etime = p->ctime + (uint64_t)p->period;
    if (etime > limit)
        return true;
    fl_write_start(c, p->ctime);
    if (bit)
        fl_write_flux(c, p->ctime + (uint64_t)(p->period / 2));
    *tm = etime;
    p->ctime = etime;
    return false;
}

static bool get_ready(rl_upd765 *c, int fid)
{
    if (c->ready_connected)
        return c->dev[fid] ? rl_floppy_ready_r(c->dev[fid], now_ns(c)) : false;
    return !c->external_ready;
}

static void set_ds(rl_upd765 *c, int fid)
{
    if (c->selected_drive == fid)
        return;
    c->selected_drive = fid;
    if (c->unit_fn)
        c->unit_fn(c->user, now_ns(c), fid);
}

static void set_drq(rl_upd765 *c, bool state)
{
    if (state != c->drq) {
        c->drq = state;
        drq_out(c, c->drq);
    }
}

static void check_irq(rl_upd765 *c)
{
    bool old_irq = c->cur_irq;
    c->cur_irq = c->irq || c->internal_drq;
    c->cur_irq = c->cur_irq && (c->dor & 4) && (c->dor & 8);
    if (c->cur_irq != old_irq)
        intrq_out(c, c->cur_irq);
}

static void enable_transfer(rl_upd765 *c)
{
    if (c->spec & SPEC_ND) {
        if (!c->internal_drq) {
            c->internal_drq = true;
            check_irq(c);
        }
    }
    if (!c->drq)
        set_drq(c, true);
}

static void disable_transfer(rl_upd765 *c)
{
    if (c->spec & SPEC_ND) {
        c->internal_drq = false;
        check_irq(c);
    }
    set_drq(c, false);
}

static void fifo_push(rl_upd765 *c, uint8_t data, bool internal)
{
    if (c->fifo_expected == 0)
        return;
    if (c->fifo_pos == 16) {
        if (internal)
            c->st1 |= RL_UPD765_ST1_OR;
        return;
    }
    c->fifo[c->fifo_pos++] = data;
    c->fifo_expected--;
    int thr = (c->fifocfg & FIF_THR) + 1;
    if (!c->fifo_write && (!c->fifo_expected || c->fifo_pos >= thr || (c->fifocfg & FIF_DIS)))
        enable_transfer(c);
    if (c->fifo_write && (c->fifo_pos == 16 || !c->fifo_expected || (c->fifocfg & FIF_DIS)))
        disable_transfer(c);
}

static uint8_t fifo_pop(rl_upd765 *c, bool internal)
{
    if (!c->fifo_pos) {
        if (internal)
            c->st1 |= RL_UPD765_ST1_OR;
        return 0;
    }
    uint8_t r = c->fifo[0];
    c->fifo_pos--;
    memmove(c->fifo, c->fifo + 1, (size_t)c->fifo_pos);
    if (!c->fifo_write && !c->fifo_pos)
        disable_transfer(c);
    int thr = c->fifocfg & FIF_THR;
    if (c->fifo_write && c->fifo_expected && (c->fifo_pos <= thr || (c->fifocfg & FIF_DIS)) && !c->tc_done)
        enable_transfer(c);
    return r;
}

static void fifo_expect(rl_upd765 *c, int size, bool write)
{
    c->fifo_expected = size;
    c->fifo_write = write;
    if (c->fifo_write && !c->tc_done)
        enable_transfer(c);
}

static int calc_sector_size(uint8_t size) { return size > 7 ? 16384 : 128 << size; }

static void checkpoint(rl_upd765 *c) { c->checkpoint_live = c->cur_live; }

static void rollback(rl_upd765 *c) { c->cur_live = c->checkpoint_live; }

static void live_start(rl_upd765 *c, int fid, int state)
{
    upd_live *l = &c->cur_live;
    l->tm = c->now;
    l->state = state;
    l->next_state = -1;
    l->fi = fid;
    l->shift_reg = 0;
    l->crc = 0xffff;
    l->bit_counter = 0;
    l->data_separator_phase = false;
    l->data_reg = 0;
    l->previous_type = PT_NONE;
    l->data_bit_context = false;
    l->byte_counter = 0;
    pll_reset(&l->pll, l->tm);
    pll_set_clock(&l->pll, hz_to_ps((uint64_t)(c->mfm ? 2 * c->cur_rate : c->cur_rate)));
    c->checkpoint_live = *l;
    c->fi[fid].live = true;
    live_run(c, NEVER);
}

static void live_sync(rl_upd765 *c)
{
    upd_live *l = &c->cur_live;
    if (l->tm != NEVER) {
        if (l->tm > c->now) {
            rollback(c);
            live_run(c, c->now);
        } else {
            if (l->next_state != -1) {
                l->state = l->next_state;
                l->next_state = -1;
            }
            if (l->state == IDLE) {
                fl_write_end(c, l->tm);
                l->tm = NEVER;
                c->fi[l->fi].live = false;
                l->fi = -1;
            }
        }
        c->cur_live.next_state = -1;
        checkpoint(c);
    }
}

static void live_delay(rl_upd765 *c, int state)
{
    c->cur_live.next_state = state;
    if (c->cur_live.tm != c->now)
        c->fi[c->cur_live.fi].tm = c->cur_live.tm;
    else
        live_sync(c);
}

static void live_abort(rl_upd765 *c)
{
    upd_live *l = &c->cur_live;
    if (l->tm != NEVER && l->tm > c->now) {
        rollback(c);
        live_run(c, c->now);
    }
    if (l->fi >= 0) {
        fl_write_end(c, l->tm);
        c->fi[l->fi].live = false;
        l->fi = -1;
    }
    l->tm = NEVER;
    l->state = IDLE;
    l->next_state = -1;
}

static void crc_bit(upd_live *l, int bit)
{
    if ((l->crc ^ (bit ? 0x8000 : 0x0000)) & 0x8000)
        l->crc = (uint16_t)((l->crc << 1) ^ 0x1021);
    else
        l->crc = (uint16_t)(l->crc << 1);
}

static bool read_one_bit(rl_upd765 *c, uint64_t limit)
{
    upd_live *l = &c->cur_live;
    int bit = analog_get_next_bit(c, &l->tm, limit);
    if (bit < 0)
        return true;
    l->shift_reg = (uint16_t)((l->shift_reg << 1) | bit);
    l->bit_counter++;
    if (l->data_separator_phase) {
        l->data_reg = (uint8_t)((l->data_reg << 1) | bit);
        crc_bit(l, bit);
    }
    l->data_separator_phase = !l->data_separator_phase;
    return false;
}

static bool write_one_bit(rl_upd765 *c, uint64_t limit)
{
    upd_live *l = &c->cur_live;
    bool bit = (l->shift_reg & 0x8000) != 0;
    if (analog_write_next_bit(c, bit, &l->tm, limit))
        return true;
    if (l->bit_counter & 1)
        crc_bit(l, bit);
    l->shift_reg = (uint16_t)(l->shift_reg << 1);
    l->bit_counter--;
    return false;
}

static void live_write_raw(rl_upd765 *c, uint16_t raw)
{
    c->cur_live.shift_reg = raw;
    c->cur_live.data_bit_context = raw & 1;
}

static void live_write_mfm(rl_upd765 *c, uint8_t mfm)
{
    upd_live *l = &c->cur_live;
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
    l->data_reg = mfm;
    l->shift_reg = raw;
    l->data_bit_context = context;
}

static void live_write_fm(rl_upd765 *c, uint8_t fm)
{
    upd_live *l = &c->cur_live;
    uint16_t raw = 0xaaaa;
    for (int i = 0; i < 8; i++)
        if (fm & (0x80 >> i))
            raw |= (uint16_t)(0x4000 >> (2 * i));
    l->data_reg = fm;
    l->shift_reg = raw;
    l->data_bit_context = fm & 1;
}

static void live_run(rl_upd765 *c, uint64_t limit)
{
    upd_live *l = &c->cur_live;
    uint8_t *command = c->command;
    if (l->state == IDLE || l->next_state != -1)
        return;
    if (limit == NEVER) {
        limit = fl_next_index_after_now(c);
        if (limit == NEVER) {
            limit = c->now + PS_PER_S / 1000;
            c->fi[l->fi].tm = c->now + PS_PER_S / 1000;
        }
    }
    for (;;) {
        switch (l->state) {
        case SEARCH_ADDRESS_MARK_HEADER:
            if (read_one_bit(c, limit))
                return;
            if (c->mfm && l->shift_reg == 0x4489) {
                l->crc = 0x443b;
                l->data_separator_phase = false;
                l->bit_counter = 0;
                l->state = READ_HEADER_BLOCK_HEADER;
            }
            if (!c->mfm && l->shift_reg == 0xf57e) {
                l->crc = 0xef21;
                l->data_separator_phase = false;
                l->bit_counter = 0;
                l->state = READ_ID_BLOCK;
            }
            break;

        case READ_HEADER_BLOCK_HEADER: {
            if (read_one_bit(c, limit))
                return;
            if (l->bit_counter & 15)
                break;
            int slot = l->bit_counter >> 4;
            if (slot < 3) {
                if (l->shift_reg != 0x4489)
                    l->state = SEARCH_ADDRESS_MARK_HEADER;
                break;
            }
            if (l->data_reg != 0xfe) {
                l->state = SEARCH_ADDRESS_MARK_HEADER;
                break;
            }
            l->bit_counter = 0;
            l->state = READ_ID_BLOCK;
            break;
        }

        case READ_ID_BLOCK: {
            if (read_one_bit(c, limit))
                return;
            if (l->bit_counter & 15)
                break;
            int slot = (l->bit_counter >> 4) - 1;
            l->idbuf[slot] = l->data_reg;
            if (slot == 5) {
                live_delay(c, IDLE);
                return;
            }
            break;
        }

        case SEARCH_ADDRESS_MARK_DATA:
            if (read_one_bit(c, limit))
                return;
            if (c->mfm) {
                if (l->bit_counter > 62 * 16) {
                    live_delay(c, SEARCH_ADDRESS_MARK_DATA_FAILED);
                    return;
                }
                if (l->bit_counter >= 28 * 16 && l->shift_reg == 0x4489) {
                    l->crc = 0x443b;
                    l->data_separator_phase = false;
                    l->bit_counter = 0;
                    l->state = READ_DATA_BLOCK_HEADER;
                }
            } else {
                if (l->bit_counter > 23 * 16) {
                    live_delay(c, SEARCH_ADDRESS_MARK_DATA_FAILED);
                    return;
                }
                if (l->bit_counter >= 11 * 16 && (l->shift_reg == 0xf56a || l->shift_reg == 0xf56f)) {
                    l->crc = l->shift_reg == 0xf56a ? 0x8fe7 : 0xbf84;
                    l->data_separator_phase = false;
                    l->bit_counter = 0;
                    l->state = READ_SECTOR_DATA;
                }
            }
            break;

        case READ_DATA_BLOCK_HEADER: {
            if (read_one_bit(c, limit))
                return;
            if (l->bit_counter & 15)
                break;
            int slot = l->bit_counter >> 4;
            if (slot < 3) {
                if (l->shift_reg != 0x4489) {
                    live_delay(c, SEARCH_ADDRESS_MARK_DATA_FAILED);
                    return;
                }
                break;
            }
            if (l->data_reg != 0xfb && l->data_reg != 0xf8) {
                live_delay(c, SEARCH_ADDRESS_MARK_DATA_FAILED);
                return;
            }
            if (((command[0] & 0x08) == 0 && l->data_reg == 0xf8) || ((command[0] & 0x08) != 0 && l->data_reg == 0xfb))
                c->st2 |= RL_UPD765_ST2_CM;
            l->bit_counter = 0;
            l->state = READ_SECTOR_DATA;
            break;
        }

        case SEARCH_ADDRESS_MARK_DATA_FAILED:
            c->st1 |= RL_UPD765_ST1_MA;
            c->st2 |= RL_UPD765_ST2_MD;
            l->state = IDLE;
            return;

        case READ_SECTOR_DATA: {
            if (read_one_bit(c, limit))
                return;
            if (l->bit_counter & 15)
                break;
            int slot = (l->bit_counter >> 4) - 1;
            if (slot < c->sector_size) {
                if (c->fi[l->fi].main_state == SCAN_DATA)
                    live_delay(c, SCAN_SECTOR_DATA_BYTE);
                else
                    live_delay(c, READ_SECTOR_DATA_BYTE);
                return;
            } else if (slot < c->sector_size + 2) {
                if (slot == c->sector_size + 1) {
                    live_delay(c, IDLE);
                    return;
                }
            }
            break;
        }

        case READ_SECTOR_DATA_BYTE:
            if (!c->tc_done)
                fifo_push(c, l->data_reg, true);
            l->state = READ_SECTOR_DATA;
            checkpoint(c);
            break;

        case SCAN_SECTOR_DATA_BYTE:
            if (!c->scan_done) {
                int slot = (l->bit_counter >> 4) - 1;
                uint8_t data = fifo_pop(c, true);
                if (!slot)
                    c->st2 = (uint8_t)((c->st2 & ~RL_UPD765_ST2_SN) | RL_UPD765_ST2_SH);
                if (data != l->data_reg) {
                    c->st2 = (uint8_t)((c->st2 & ~RL_UPD765_ST2_SH) | RL_UPD765_ST2_SN);
                    if ((data < l->data_reg) && ((command[0] & 0x1f) == 0x19))
                        c->st2 &= (uint8_t)~RL_UPD765_ST2_SN;
                    if ((data > l->data_reg) && ((command[0] & 0x1f) == 0x1d))
                        c->st2 &= (uint8_t)~RL_UPD765_ST2_SN;
                }
                if ((slot == c->sector_size) && !(c->st2 & RL_UPD765_ST2_SN)) {
                    c->scan_done = true;
                    c->tc_done = true;
                }
            } else {
                if (c->fifo_pos)
                    fifo_pop(c, true);
            }
            l->state = READ_SECTOR_DATA;
            checkpoint(c);
            break;

        case WRITE_SECTOR_SKIP_GAP2:
            l->bit_counter = 0;
            l->byte_counter = 0;
            l->state = WRITE_SECTOR_SKIP_GAP2_BYTE;
            checkpoint(c);
            break;

        case WRITE_SECTOR_SKIP_GAP2_BYTE:
            if (read_one_bit(c, limit))
                return;
            if (c->mfm && l->bit_counter != 22 * 16)
                break;
            if (!c->mfm && l->bit_counter != 11 * 16)
                break;
            l->bit_counter = 0;
            l->byte_counter = 0;
            live_delay(c, WRITE_SECTOR_DATA);
            return;

        case WRITE_SECTOR_DATA:
            fl_write_start(c, l->tm);
            if (c->mfm) {
                if (l->byte_counter < 12)
                    live_write_mfm(c, 0x00);
                else if (l->byte_counter < 15)
                    live_write_raw(c, 0x4489);
                else if (l->byte_counter < 16) {
                    l->crc = 0xcdb4;
                    live_write_mfm(c, command[0] & 0x08 ? 0xf8 : 0xfb);
                } else if (l->byte_counter < 16 + c->sector_size)
                    live_write_mfm(c, c->tc_done && !c->fifo_pos ? 0x00 : fifo_pop(c, true));
                else if (l->byte_counter < 16 + c->sector_size + 2)
                    live_write_mfm(c, (uint8_t)(l->crc >> 8));
                else if (l->byte_counter < 16 + c->sector_size + 2 + command[7])
                    live_write_mfm(c, 0x4e);
                else {
                    fl_write_end(c, l->tm);
                    l->state = IDLE;
                    return;
                }
            } else {
                if (l->byte_counter < 6)
                    live_write_fm(c, 0x00);
                else if (l->byte_counter < 7) {
                    l->crc = 0xffff;
                    live_write_raw(c, command[0] & 0x08 ? 0xf56a : 0xf56f);
                } else if (l->byte_counter < 7 + c->sector_size)
                    live_write_fm(c, c->tc_done && !c->fifo_pos ? 0x00 : fifo_pop(c, true));
                else if (l->byte_counter < 7 + c->sector_size + 2)
                    live_write_fm(c, (uint8_t)(l->crc >> 8));
                else if (l->byte_counter < 7 + c->sector_size + 2 + command[7])
                    live_write_fm(c, 0xff);
                else {
                    fl_write_end(c, l->tm);
                    l->state = IDLE;
                    return;
                }
            }
            l->state = WRITE_SECTOR_DATA_BYTE;
            l->bit_counter = 16;
            checkpoint(c);
            break;

        case WRITE_TRACK_PRE_SECTORS:
            if (!l->byte_counter && command[3])
                fifo_expect(c, 4, true);
            if (c->mfm) {
                if (l->byte_counter < 80)
                    live_write_mfm(c, 0x4e);
                else if (l->byte_counter < 92)
                    live_write_mfm(c, 0x00);
                else if (l->byte_counter < 95)
                    live_write_raw(c, 0x5224);
                else if (l->byte_counter < 96)
                    live_write_mfm(c, 0xfc);
                else if (l->byte_counter < 146)
                    live_write_mfm(c, 0x4e);
                else {
                    l->state = WRITE_TRACK_SECTOR;
                    l->byte_counter = 0;
                    break;
                }
            } else {
                if (l->byte_counter < 40)
                    live_write_fm(c, 0xff);
                else if (l->byte_counter < 46)
                    live_write_fm(c, 0x00);
                else if (l->byte_counter < 47)
                    live_write_raw(c, 0xf77a);
                else if (l->byte_counter < 73)
                    live_write_fm(c, 0xff);
                else {
                    l->state = WRITE_TRACK_SECTOR;
                    l->byte_counter = 0;
                    break;
                }
            }
            l->state = WRITE_TRACK_PRE_SECTORS_BYTE;
            l->bit_counter = 16;
            checkpoint(c);
            break;

        case WRITE_TRACK_SECTOR:
            if (!l->byte_counter) {
                command[3]--;
                fifo_expect(c, 4, true);
            }
            if (c->mfm) {
                if (l->byte_counter < 12)
                    live_write_mfm(c, 0x00);
                else if (l->byte_counter < 15)
                    live_write_raw(c, 0x4489);
                else if (l->byte_counter < 16) {
                    l->crc = 0xcdb4;
                    live_write_mfm(c, 0xfe);
                } else if (l->byte_counter < 20) {
                    uint8_t byte = fifo_pop(c, true);
                    command[12 + l->byte_counter - 16] = byte;
                    live_write_mfm(c, byte);
                } else if (l->byte_counter < 22)
                    live_write_mfm(c, (uint8_t)(l->crc >> 8));
                else if (l->byte_counter < 44)
                    live_write_mfm(c, 0x4e);
                else if (l->byte_counter < 56)
                    live_write_mfm(c, 0x00);
                else if (l->byte_counter < 59)
                    live_write_raw(c, 0x4489);
                else if (l->byte_counter < 60) {
                    l->crc = 0xcdb4;
                    live_write_mfm(c, 0xfb);
                } else if (l->byte_counter < 60 + c->sector_size)
                    live_write_mfm(c, command[5]);
                else if (l->byte_counter < 62 + c->sector_size)
                    live_write_mfm(c, (uint8_t)(l->crc >> 8));
                else if (l->byte_counter < 62 + c->sector_size + command[4])
                    live_write_mfm(c, 0x4e);
                else {
                    l->byte_counter = 0;
                    l->state = command[3] ? WRITE_TRACK_SECTOR : WRITE_TRACK_POST_SECTORS;
                    break;
                }
            } else {
                if (l->byte_counter < 6)
                    live_write_fm(c, 0x00);
                else if (l->byte_counter < 7) {
                    l->crc = 0xffff;
                    live_write_raw(c, 0xf57e);
                } else if (l->byte_counter < 11) {
                    uint8_t byte = fifo_pop(c, true);
                    command[12 + l->byte_counter - 7] = byte;
                    live_write_fm(c, byte);
                } else if (l->byte_counter < 13)
                    live_write_fm(c, (uint8_t)(l->crc >> 8));
                else if (l->byte_counter < 24)
                    live_write_fm(c, 0xff);
                else if (l->byte_counter < 30)
                    live_write_fm(c, 0x00);
                else if (l->byte_counter < 31) {
                    l->crc = 0xffff;
                    live_write_raw(c, 0xf56f);
                } else if (l->byte_counter < 31 + c->sector_size)
                    live_write_fm(c, command[5]);
                else if (l->byte_counter < 33 + c->sector_size)
                    live_write_fm(c, (uint8_t)(l->crc >> 8));
                else if (l->byte_counter < 33 + c->sector_size + command[4])
                    live_write_fm(c, 0xff);
                else {
                    l->byte_counter = 0;
                    l->state = command[3] ? WRITE_TRACK_SECTOR : WRITE_TRACK_POST_SECTORS;
                    break;
                }
            }
            l->state = WRITE_TRACK_SECTOR_BYTE;
            l->bit_counter = 16;
            checkpoint(c);
            break;

        case WRITE_TRACK_POST_SECTORS:
            if (c->mfm)
                live_write_mfm(c, 0x4e);
            else
                live_write_fm(c, 0xff);
            l->state = WRITE_TRACK_POST_SECTORS_BYTE;
            l->bit_counter = 16;
            checkpoint(c);
            break;

        case WRITE_TRACK_PRE_SECTORS_BYTE:
        case WRITE_TRACK_SECTOR_BYTE:
        case WRITE_TRACK_POST_SECTORS_BYTE:
        case WRITE_SECTOR_DATA_BYTE:
            if (write_one_bit(c, limit))
                return;
            if (l->bit_counter == 0) {
                l->byte_counter++;
                live_delay(c, l->state - 1);
                return;
            }
            break;

        default:
            return;
        }
    }
}

static int check_command(rl_upd765 *c)
{
    switch (c->command[0]) {
    case 0x03:
        return c->command_pos == 3 ? C_SPECIFY : C_INCOMPLETE;
    case 0x04:
        return c->command_pos == 2 ? C_SENSE_DRIVE_STATUS : C_INCOMPLETE;
    case 0x07:
        return c->command_pos == 2 ? C_RECALIBRATE : C_INCOMPLETE;
    case 0x08:
        return C_SENSE_INTERRUPT_STATUS;
    case 0x0f:
        return c->command_pos == 3 ? C_SEEK : C_INCOMPLETE;
    }
    switch (c->command[0] & 0x1f) {
    case 0x02:
        return c->command_pos == 9 ? C_READ_TRACK : C_INCOMPLETE;
    case 0x05:
    case 0x09:
        return c->command_pos == 9 ? C_WRITE_DATA : C_INCOMPLETE;
    case 0x06:
    case 0x0c:
        return c->command_pos == 9 ? C_READ_DATA : C_INCOMPLETE;
    case 0x0a:
        return c->command_pos == 2 ? C_READ_ID : C_INCOMPLETE;
    case 0x0d:
        return c->command_pos == 6 ? C_FORMAT_TRACK : C_INCOMPLETE;
    case 0x11:
        return c->command_pos == 9 ? C_SCAN_EQUAL : C_INCOMPLETE;
    case 0x19:
        return c->command_pos == 9 ? C_SCAN_LOW : C_INCOMPLETE;
    case 0x1d:
        return c->command_pos == 9 ? C_SCAN_HIGH : C_INCOMPLETE;
    default:
        return C_INVALID;
    }
}

static void command_end(rl_upd765 *c, int fid, bool data_completion)
{
    upd_fi *fi = &c->fi[fid];
    fi->main_state = fi->sub_state = IDLE;
    c->irq = true;
    if (!data_completion) {
        fi->st0_filled = true;
        fi->st0_seek = true;
        c->drive_busy |= (uint8_t)(1 << fid);
    }
    check_irq(c);
}

static uint8_t get_st3(rl_upd765 *c, int fid)
{
    uint8_t st3 = c->command[1] & 7;
    if (c->fi[fid].ready)
        st3 |= RL_UPD765_ST3_RY;
    rl_floppy_drive *d = c->dev[fid];
    if (d) {
        uint64_t ns = now_ns(c);
        if (rl_floppy_wpt_r(d, ns))
            st3 |= RL_UPD765_ST3_WP;
        if (rl_floppy_trk00_r(d, ns))
            st3 |= RL_UPD765_ST3_T0;
        if (c->ts_connected) {
            if (rl_floppy_twosid_r(d, ns))
                st3 |= RL_UPD765_ST3_TS;
        } else if (c->ts_line)
            st3 |= RL_UPD765_ST3_TS;
    }
    return st3;
}

static void delay_cycles(rl_upd765 *c, int fid, int cycles)
{
    c->fi[fid].tm = c->now + cycles_to_ps(c, (uint64_t)cycles);
}

static void step_pulse(rl_upd765 *c, int fid, bool toward_zero)
{
    rl_floppy_drive *d = c->dev[fid];
    if (d) {
        uint64_t ns = now_ns(c);
        rl_floppy_dir_w(d, ns, !toward_zero);
        rl_floppy_stp_w(d, ns, true);
        rl_floppy_stp_w(d, ns, false);
    }
}

static void step_release(rl_upd765 *c, int fid)
{
    if (c->dev[fid])
        rl_floppy_stp_w(c->dev[fid], now_ns(c), true);
}

static void seek_continue(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    for (;;) {
        switch (fi->sub_state) {
        case SEEK_MOVE:
            step_pulse(c, fid, fi->dir != 0);
            fi->sub_state = SEEK_WAIT_STEP_SIGNAL_TIME;
            fi->tm = c->now + 2500 * PS_PER_NS;
            return;

        case SEEK_WAIT_STEP_SIGNAL_TIME:
            return;

        case SEEK_WAIT_STEP_SIGNAL_TIME_DONE:
            step_release(c, fid);
            if (fi->main_state == SEEK) {
                if (fi->pcn > c->command[2])
                    fi->pcn--;
                else
                    fi->pcn++;
            }
            fi->sub_state = SEEK_WAIT_STEP_TIME;
            delay_cycles(c, fid, 500 * (16 - (c->spec >> 12)));
            return;

        case SEEK_WAIT_STEP_TIME:
            return;

        case SEEK_WAIT_STEP_TIME_DONE: {
            bool done = false;
            switch (fi->main_state) {
            case RECALIBRATE:
                fi->counter--;
                done = c->dev[fid] && rl_floppy_trk00_r(c->dev[fid], now_ns(c));
                if (done)
                    fi->pcn = 0;
                else if (!fi->counter) {
                    fi->st0 |= (uint8_t)(RL_UPD765_ST0_FAIL | RL_UPD765_ST0_SE | RL_UPD765_ST0_EC | fid);
                    command_end(c, fid, false);
                    return;
                }
                break;
            case SEEK:
                done = fi->pcn == c->command[2];
                break;
            }
            if (done) {
                fi->sub_state = SEEK_WAIT_DONE;
                fi->tm = c->now + (fi->main_state == RECALIBRATE ? 20000ull : 10000ull) * PS_PER_NS;
                return;
            }
            fi->sub_state = SEEK_MOVE;
            break;
        }

        case SEEK_WAIT_DONE:
            fi->st0 |= (uint8_t)(RL_UPD765_ST0_SE | fid);
            command_end(c, fid, false);
            return;

        default:
            return;
        }
    }
}

static void recalibrate_start(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    fi->main_state = RECALIBRATE;
    fi->sub_state = SEEK_WAIT_STEP_TIME_DONE;
    fi->dir = 1;
    fi->counter = c->recalibrate_steps;
    fi->ready = get_ready(c, c->command[1] & 3);
    fi->st0 = c->command[1] & 3;
    if (fi->ready)
        seek_continue(c, fid);
    else {
        fi->st0 |= RL_UPD765_ST0_NR | RL_UPD765_ST0_FAIL | RL_UPD765_ST0_SE;
        command_end(c, fid, false);
    }
}

static void seek_start(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    fi->main_state = SEEK;
    fi->sub_state = SEEK_WAIT_STEP_TIME_DONE;
    fi->dir = fi->pcn > c->command[2] ? 1 : 0;
    fi->ready = get_ready(c, c->command[1] & 3);
    fi->st0 = c->command[1] & 3;
    if (fi->ready)
        seek_continue(c, fid);
    else {
        fi->st0 |= RL_UPD765_ST0_NR | RL_UPD765_ST0_FAIL | RL_UPD765_ST0_SE;
        command_end(c, fid, false);
    }
}

static bool sector_matches(const rl_upd765 *c)
{
    return c->cur_live.idbuf[0] == c->command[2] && c->cur_live.idbuf[1] == c->command[3] &&
           c->cur_live.idbuf[2] == c->command[4] && c->cur_live.idbuf[3] == c->command[5];
}

static void set_ss(rl_upd765 *c, int fid)
{
    if (c->dev[fid])
        rl_floppy_ss_w(c->dev[fid], now_ns(c), c->command[1] & 4 ? 1 : 0);
}

static void result_chrn(rl_upd765 *c, int fid)
{
    c->main_phase = PHASE_RESULT;
    c->result[0] = c->fi[fid].st0;
    c->result[1] = c->st1;
    c->result[2] = c->st2;
    c->result[3] = c->command[2];
    c->result[4] = c->command[3];
    c->result[5] = c->command[4];
    c->result[6] = c->command[5];
    c->result_pos = 7;
}

static void implied_seek_pulse(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    fi->st0 |= RL_UPD765_ST0_SE;
    step_pulse(c, fid, fi->pcn > c->command[2]);
    fi->sub_state = SEEK_WAIT_STEP_SIGNAL_TIME;
    fi->tm = c->now + 2500 * PS_PER_NS;
}

static void read_data_continue(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    rl_floppy_drive *d = c->dev[fid];
    uint8_t *command = c->command;
    for (;;) {
        switch (fi->sub_state) {
        case HEAD_LOAD:
            delay_cycles(c, fid, 500 * (c->spec & 0x00fe));
            fi->sub_state = HEAD_LOAD_DONE;
            break;
        case HEAD_LOAD_DONE:
            if (fi->pcn == command[2] || !(c->fifocfg & FIF_EIS)) {
                fi->sub_state = SEEK_DONE;
                break;
            }
            implied_seek_pulse(c, fid);
            return;

        case SEEK_WAIT_STEP_SIGNAL_TIME:
            return;

        case SEEK_WAIT_STEP_SIGNAL_TIME_DONE:
            step_release(c, fid);
            fi->sub_state = SEEK_WAIT_STEP_TIME;
            delay_cycles(c, fid, 500 * (16 - (c->spec >> 12)));
            return;

        case SEEK_WAIT_STEP_TIME:
            return;

        case SEEK_WAIT_STEP_TIME_DONE:
            if (fi->pcn > command[2])
                fi->pcn--;
            else
                fi->pcn++;
            fi->sub_state = HEAD_LOAD_DONE;
            break;

        case SEEK_DONE:
            fi->counter = 0;
            fi->sub_state = SCAN_ID;
            live_start(c, fid, SEARCH_ADDRESS_MARK_HEADER);
            return;

        case SCAN_ID:
            c->st1 &= (uint8_t)~RL_UPD765_ST1_MA;
            c->st1 |= RL_UPD765_ST1_ND;
            if (!sector_matches(c)) {
                if (c->cur_live.idbuf[0] != command[2]) {
                    if (c->cur_live.idbuf[0] == 0xff)
                        c->st2 |= RL_UPD765_ST2_WC | RL_UPD765_ST2_BC;
                    else
                        c->st2 |= RL_UPD765_ST2_WC;
                }
                live_start(c, fid, SEARCH_ADDRESS_MARK_HEADER);
                return;
            }
            if (c->cur_live.crc) {
                fi->st0 |= RL_UPD765_ST0_FAIL;
                c->st1 |= RL_UPD765_ST1_DE;
                c->st1 &= (uint8_t)~RL_UPD765_ST1_ND;
                fi->sub_state = COMMAND_DONE;
                break;
            }
            c->st1 &= (uint8_t)~RL_UPD765_ST1_ND;
            c->st2 &= (uint8_t)~RL_UPD765_ST2_WC;
            c->xfer_in_progress = true;
            c->sector_size = calc_sector_size(c->cur_live.idbuf[3]);
            if (fi->main_state == SCAN_DATA)
                fifo_expect(c, c->sector_size, true);
            else
                fifo_expect(c, c->sector_size, false);
            fi->sub_state = SECTOR_READ;
            live_start(c, fid, SEARCH_ADDRESS_MARK_DATA);
            return;

        case SCAN_ID_FAILED:
            fi->st0 |= RL_UPD765_ST0_FAIL;
            fi->sub_state = COMMAND_DONE;
            break;

        case SECTOR_READ: {
            c->xfer_in_progress = false;
            if (c->st2 & RL_UPD765_ST2_MD) {
                fi->st0 |= RL_UPD765_ST0_FAIL;
                fi->sub_state = COMMAND_DONE;
                break;
            }
            if (c->cur_live.crc) {
                fi->st0 |= RL_UPD765_ST0_FAIL;
                c->st1 |= RL_UPD765_ST1_DE;
                c->st2 |= RL_UPD765_ST2_DD;
                fi->sub_state = COMMAND_DONE;
                break;
            }
            if ((c->st2 & RL_UPD765_ST2_CM) && !(command[0] & 0x20)) {
                fi->sub_state = COMMAND_DONE;
                break;
            }
            bool done = c->tc_done;
            if (command[4] == command[6]) {
                if (command[0] & 0x80) {
                    command[3] = command[3] ^ 1;
                    command[4] = 1;
                    if ((command[3] & 1) && !done)
                        fi->st0 |= 4;
                    if (d)
                        rl_floppy_ss_w(d, now_ns(c), command[3] & 1);
                }
                if (!(command[0] & 0x80) || !(command[3] & 1)) {
                    if (!c->tc_done) {
                        fi->st0 |= RL_UPD765_ST0_FAIL;
                        c->st1 |= RL_UPD765_ST1_EN;
                    } else {
                        command[2]++;
                        command[4] = 1;
                    }
                    done = true;
                }
            } else
                command[4]++;
            if (!done) {
                fi->sub_state = SEEK_DONE;
                break;
            }
            fi->sub_state = COMMAND_DONE;
            break;
        }

        case COMMAND_DONE:
            result_chrn(c, fid);
            command_end(c, fid, true);
            return;

        default:
            return;
        }
    }
}

static void read_data_start(rl_upd765 *c, int fid, bool scan)
{
    upd_fi *fi = &c->fi[fid];
    fi->main_state = scan ? SCAN_DATA : READ_DATA;
    fi->sub_state = HEAD_LOAD;
    c->mfm = (c->command[0] & 0x40) != 0;
    fi->st0 = c->command[1] & 7;
    c->st1 = 0x00;
    c->st2 = 0x00;
    if (scan)
        c->scan_done = false;
    hdl_out(c, true);
    set_ds(c, c->command[1] & 3);
    fi->ready = get_ready(c, c->command[1] & 3);
    if (!fi->ready) {
        fi->st0 |= RL_UPD765_ST0_NR | RL_UPD765_ST0_FAIL;
        fi->sub_state = COMMAND_DONE;
        c->st1 = 0;
        c->st2 = 0;
        read_data_continue(c, fid);
        return;
    }
    set_ss(c, fid);
    c->st1 = RL_UPD765_ST1_MA | RL_UPD765_ST1_ND;
    read_data_continue(c, fid);
}

static void write_data_continue(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    rl_floppy_drive *d = c->dev[fid];
    uint8_t *command = c->command;
    for (;;) {
        switch (fi->sub_state) {
        case HEAD_LOAD:
            delay_cycles(c, fid, 500 * (c->spec & 0x00fe));
            fi->sub_state = HEAD_LOAD_DONE;
            break;
        case HEAD_LOAD_DONE:
            fi->counter = 0;
            fi->sub_state = SCAN_ID;
            live_start(c, fid, SEARCH_ADDRESS_MARK_HEADER);
            return;

        case SCAN_ID:
            c->st1 &= (uint8_t)~RL_UPD765_ST1_MA;
            c->st1 |= RL_UPD765_ST1_ND;
            if (!sector_matches(c)) {
                live_start(c, fid, SEARCH_ADDRESS_MARK_HEADER);
                return;
            }
            if (c->cur_live.crc) {
                fi->st0 |= RL_UPD765_ST0_FAIL;
                c->st1 |= RL_UPD765_ST1_DE | RL_UPD765_ST1_ND;
                fi->sub_state = COMMAND_DONE;
                break;
            }
            c->st1 &= (uint8_t)~RL_UPD765_ST1_ND;
            c->xfer_in_progress = true;
            c->sector_size = calc_sector_size(c->cur_live.idbuf[3]);
            fifo_expect(c, c->sector_size, true);
            fi->sub_state = SECTOR_WRITTEN;
            live_start(c, fid, WRITE_SECTOR_SKIP_GAP2);
            return;

        case SCAN_ID_FAILED:
            fi->st0 |= RL_UPD765_ST0_FAIL;
            fi->sub_state = COMMAND_DONE;
            break;

        case SECTOR_WRITTEN: {
            bool done = c->tc_done;
            c->xfer_in_progress = false;
            if (command[4] == command[6]) {
                if (command[0] & 0x80) {
                    command[3] = command[3] ^ 1;
                    command[4] = 1;
                    if ((command[3] & 1) && !done)
                        fi->st0 |= 4;
                    if (d)
                        rl_floppy_ss_w(d, now_ns(c), command[3] & 1);
                }
                if (!(command[0] & 0x80) || !(command[3] & 1)) {
                    if (!c->tc_done) {
                        fi->st0 |= RL_UPD765_ST0_FAIL;
                        c->st1 |= RL_UPD765_ST1_EN;
                    } else {
                        command[2]++;
                        command[4] = 1;
                    }
                    done = true;
                }
            } else
                command[4]++;
            if (!done) {
                fi->sub_state = HEAD_LOAD_DONE;
                break;
            }
            fi->sub_state = COMMAND_DONE;
            break;
        }

        case COMMAND_DONE:
            result_chrn(c, fid);
            command_end(c, fid, true);
            return;

        default:
            return;
        }
    }
}

static void write_data_start(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    fi->main_state = WRITE_DATA;
    fi->sub_state = HEAD_LOAD;
    c->mfm = (c->command[0] & 0x40) != 0;
    set_ss(c, fid);
    fi->st0 = c->command[1] & 7;
    c->st1 = 0x00;
    c->st2 = 0x00;
    hdl_out(c, true);
    set_ds(c, c->command[1] & 3);
    fi->ready = get_ready(c, c->command[1] & 3);
    if (!fi->ready) {
        fi->st0 |= RL_UPD765_ST0_NR | RL_UPD765_ST0_FAIL;
        fi->sub_state = COMMAND_DONE;
        c->st1 = 0;
        c->st2 = 0;
        write_data_continue(c, fid);
        return;
    } else if (c->dev[fid] && rl_floppy_wpt_r(c->dev[fid], now_ns(c))) {
        fi->st0 |= RL_UPD765_ST0_FAIL;
        fi->sub_state = COMMAND_DONE;
        c->st1 = RL_UPD765_ST1_NW;
        c->st2 = 0;
        write_data_continue(c, fid);
        return;
    }
    c->st1 = RL_UPD765_ST1_MA | RL_UPD765_ST1_ND;
    write_data_continue(c, fid);
}

static void read_track_continue(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    uint8_t *command = c->command;
    for (;;) {
        switch (fi->sub_state) {
        case HEAD_LOAD:
            delay_cycles(c, fid, 500 * (c->spec & 0x00fe));
            fi->sub_state = HEAD_LOAD_DONE;
            break;
        case HEAD_LOAD_DONE:
            if (fi->pcn == command[2] || !(c->fifocfg & FIF_EIS)) {
                fi->sub_state = SEEK_DONE;
                break;
            }
            implied_seek_pulse(c, fid);
            return;

        case SEEK_WAIT_STEP_SIGNAL_TIME:
            return;

        case SEEK_WAIT_STEP_SIGNAL_TIME_DONE:
            step_release(c, fid);
            fi->sub_state = SEEK_WAIT_STEP_TIME;
            delay_cycles(c, fid, 500 * (16 - (c->spec >> 12)));
            return;

        case SEEK_WAIT_STEP_TIME:
            return;

        case SEEK_WAIT_STEP_TIME_DONE:
            if (fi->pcn > command[2])
                fi->pcn--;
            else
                fi->pcn++;
            fi->sub_state = HEAD_LOAD_DONE;
            break;

        case SEEK_DONE:
            fi->counter = 0;
            fi->sub_state = WAIT_INDEX;
            return;

        case WAIT_INDEX:
            return;

        case WAIT_INDEX_DONE:
            fi->sub_state = SCAN_ID;
            live_start(c, fid, SEARCH_ADDRESS_MARK_HEADER);
            return;

        case SCAN_ID:
            if (c->cur_live.crc)
                c->st1 |= RL_UPD765_ST1_DE;
            c->st1 &= (uint8_t)~RL_UPD765_ST1_MA;
            if (!sector_matches(c))
                c->st1 |= RL_UPD765_ST1_ND;
            else
                c->st1 &= (uint8_t)~RL_UPD765_ST1_ND;
            c->xfer_in_progress = true;
            c->sector_size = calc_sector_size(command[5]);
            fifo_expect(c, c->sector_size, false);
            fi->sub_state = SECTOR_READ;
            live_start(c, fid, SEARCH_ADDRESS_MARK_DATA);
            return;

        case SCAN_ID_FAILED:
            fi->st0 |= RL_UPD765_ST0_FAIL;
            fi->sub_state = COMMAND_DONE;
            break;

        case SECTOR_READ: {
            c->xfer_in_progress = false;
            if (c->st2 & RL_UPD765_ST2_MD) {
                fi->st0 |= RL_UPD765_ST0_FAIL;
                fi->sub_state = COMMAND_DONE;
                break;
            }
            if (c->cur_live.crc) {
                c->st1 |= RL_UPD765_ST1_DE;
                c->st2 |= RL_UPD765_ST2_DD;
            }
            bool done = c->tc_done;
            c->sectors_read++;
            if (c->sectors_read == command[6]) {
                if (!c->tc_done) {
                    fi->st0 |= RL_UPD765_ST0_FAIL;
                    c->st1 |= RL_UPD765_ST1_EN;
                }
                done = true;
            }
            if (!done) {
                fi->sub_state = WAIT_INDEX_DONE;
                break;
            }
            fi->sub_state = COMMAND_DONE;
            break;
        }

        case COMMAND_DONE:
            result_chrn(c, fid);
            command_end(c, fid, true);
            return;

        default:
            return;
        }
    }
}

static void read_track_start(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    fi->main_state = READ_TRACK;
    fi->sub_state = HEAD_LOAD;
    c->mfm = (c->command[0] & 0x40) != 0;
    c->sectors_read = 0;
    fi->st0 = c->command[1] & 7;
    c->st1 = 0x00;
    c->st2 = 0x00;
    hdl_out(c, true);
    set_ds(c, c->command[1] & 3);
    fi->ready = get_ready(c, c->command[1] & 3);
    if (!fi->ready) {
        fi->st0 |= RL_UPD765_ST0_NR | RL_UPD765_ST0_FAIL;
        fi->sub_state = COMMAND_DONE;
        c->st1 = 0;
        c->st2 = 0;
        read_track_continue(c, fid);
        return;
    }
    set_ss(c, fid);
    c->st1 = RL_UPD765_ST1_MA | RL_UPD765_ST1_ND;
    read_track_continue(c, fid);
}

static void format_track_continue(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    for (;;) {
        switch (fi->sub_state) {
        case HEAD_LOAD:
            delay_cycles(c, fid, 500 * (c->spec & 0x00fe));
            fi->sub_state = HEAD_LOAD_DONE;
            break;
        case HEAD_LOAD_DONE:
            fi->sub_state = WAIT_INDEX;
            break;

        case WAIT_INDEX:
            return;

        case WAIT_INDEX_DONE:
            fi->sub_state = TRACK_DONE;
            live_start(c, fid, WRITE_TRACK_PRE_SECTORS);
            fl_write_start(c, c->now);
            return;

        case TRACK_DONE:
            c->main_phase = PHASE_RESULT;
            c->result[0] = fi->st0;
            c->result[1] = c->st1;
            c->result[2] = c->st2;
            c->result[3] = 0;
            c->result[4] = 0;
            c->result[5] = 0;
            c->result[6] = c->command[2];
            c->result_pos = 7;
            command_end(c, fid, true);
            return;

        default:
            return;
        }
    }
}

static void format_track_start(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    fi->main_state = FORMAT_TRACK;
    fi->sub_state = HEAD_LOAD;
    c->mfm = (c->command[0] & 0x40) != 0;
    hdl_out(c, true);
    set_ds(c, c->command[1] & 3);
    fi->ready = get_ready(c, c->command[1] & 3);
    c->st1 = 0;
    c->st2 = 0;
    if (!fi->ready) {
        fi->st0 = (uint8_t)((c->command[1] & 7) | RL_UPD765_ST0_NR | RL_UPD765_ST0_FAIL);
        fi->sub_state = TRACK_DONE;
        format_track_continue(c, fid);
        return;
    } else if (c->dev[fid] && rl_floppy_wpt_r(c->dev[fid], now_ns(c))) {
        fi->st0 = (uint8_t)((c->command[1] & 7) | RL_UPD765_ST0_FAIL);
        fi->sub_state = TRACK_DONE;
        c->st1 = RL_UPD765_ST1_NW;
        format_track_continue(c, fid);
        return;
    }
    fi->st0 = c->command[1] & 7;
    set_ss(c, fid);
    c->sector_size = calc_sector_size(c->command[2]);
    format_track_continue(c, fid);
}

static void read_id_continue(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    for (;;) {
        switch (fi->sub_state) {
        case HEAD_LOAD:
            delay_cycles(c, fid, 500 * (c->spec & 0x00fe));
            fi->sub_state = HEAD_LOAD_DONE;
            break;
        case HEAD_LOAD_DONE:
            fi->counter = 0;
            fi->sub_state = SCAN_ID;
            live_start(c, fid, SEARCH_ADDRESS_MARK_HEADER);
            return;

        case SCAN_ID:
            if (c->cur_live.crc) {
                fi->st0 |= RL_UPD765_ST0_FAIL;
                c->st1 |= RL_UPD765_ST1_MA | RL_UPD765_ST1_DE | RL_UPD765_ST1_ND;
            }
            fi->sub_state = COMMAND_DONE;
            break;

        case SCAN_ID_FAILED:
            fi->st0 |= RL_UPD765_ST0_FAIL;
            c->st1 |= RL_UPD765_ST1_ND | RL_UPD765_ST1_MA;
            fi->sub_state = COMMAND_DONE;
            break;

        case COMMAND_DONE:
            c->main_phase = PHASE_RESULT;
            c->result[0] = fi->st0;
            c->result[1] = c->st1;
            c->result[2] = c->st2;
            c->result[3] = c->cur_live.idbuf[0];
            c->result[4] = c->cur_live.idbuf[1];
            c->result[5] = c->cur_live.idbuf[2];
            c->result[6] = c->cur_live.idbuf[3];
            c->result_pos = 7;
            command_end(c, fid, true);
            return;

        default:
            return;
        }
    }
}

static void read_id_start(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    fi->main_state = READ_ID;
    fi->sub_state = HEAD_LOAD;
    c->mfm = (c->command[0] & 0x40) != 0;
    set_ss(c, fid);
    fi->st0 = c->command[1] & 7;
    c->st1 = 0x00;
    c->st2 = 0x00;
    for (int i = 0; i < 4; i++)
        c->cur_live.idbuf[i] = 0x00;
    hdl_out(c, true);
    set_ds(c, c->command[1] & 3);
    fi->ready = get_ready(c, c->command[1] & 3);
    if (!fi->ready) {
        fi->st0 |= RL_UPD765_ST0_NR | RL_UPD765_ST0_FAIL;
        fi->sub_state = COMMAND_DONE;
        read_id_continue(c, fid);
        return;
    }
    for (int i = 0; i < 4; i++)
        c->cur_live.idbuf[i] = c->command[i + 2];
    read_id_continue(c, fid);
}

static void general_continue(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    if (fi->live && c->cur_live.state != IDLE) {
        live_run(c, NEVER);
        if (c->cur_live.state != IDLE)
            return;
    }
    switch (fi->main_state) {
    case RECALIBRATE:
    case SEEK:
        seek_continue(c, fid);
        break;
    case READ_DATA:
    case SCAN_DATA:
        read_data_continue(c, fid);
        break;
    case WRITE_DATA:
        write_data_continue(c, fid);
        break;
    case READ_TRACK:
        read_track_continue(c, fid);
        break;
    case FORMAT_TRACK:
        format_track_continue(c, fid);
        break;
    case READ_ID:
        read_id_continue(c, fid);
        break;
    default:
        break;
    }
}

static void execute_command(rl_upd765 *c, int cmd)
{
    uint8_t *command = c->command;
    int fid = command[1] & 3;
    switch (cmd) {
    case C_FORMAT_TRACK:
        format_track_start(c, fid);
        break;
    case C_READ_DATA:
        read_data_start(c, fid, false);
        break;
    case C_READ_ID:
        read_id_start(c, fid);
        break;
    case C_READ_TRACK:
        read_track_start(c, fid);
        break;
    case C_SCAN_EQUAL:
    case C_SCAN_LOW:
    case C_SCAN_HIGH:
        read_data_start(c, fid, true);
        break;
    case C_RECALIBRATE:
        recalibrate_start(c, fid);
        c->main_phase = PHASE_CMD;
        break;
    case C_SEEK:
        seek_start(c, fid);
        c->main_phase = PHASE_CMD;
        break;
    case C_SENSE_DRIVE_STATUS:
        c->main_phase = PHASE_RESULT;
        c->result[0] = get_st3(c, fid);
        c->result_pos = 1;
        break;
    case C_SENSE_INTERRUPT_STATUS: {
        c->main_phase = PHASE_RESULT;
        int f;
        for (f = 0; f < 4 && !c->fi[f].st0_filled; f++) {
        }
        if (f == 4) {
            c->result[0] = RL_UPD765_ST0_UNK;
            c->result_pos = 1;
            break;
        }
        upd_fi *fi = &c->fi[f];
        fi->st0_filled = false;
        c->result[0] = fi->st0;
        c->result[1] = fi->pcn;
        c->result_pos = 2;
        break;
    }
    case C_SPECIFY:
        c->spec = (uint16_t)((command[1] << 8) | command[2]);
        c->main_phase = PHASE_CMD;
        break;
    case C_WRITE_DATA:
        write_data_start(c, fid);
        break;
    default:
        break;
    }
}

static void start_command(rl_upd765 *c, int cmd)
{
    c->command_pos = 0;
    c->result_pos = 0;
    c->main_phase = PHASE_EXEC;
    c->tc_done = false;
    c->fifo_pos = 0;
    if (c->internal_drq) {
        c->internal_drq = false;
        check_irq(c);
    }
    execute_command(c, cmd);
}

static void end_reset(rl_upd765 *c)
{
    c->main_phase = PHASE_CMD;
    if (c->ready_polled)
        c->poll_next = c->now + 100 * PS_PER_US;
}

static void soft_reset(rl_upd765 *c)
{
    c->main_phase = PHASE_IDLE;
    for (int i = 0; i < 4; i++) {
        upd_fi *fi = &c->fi[i];
        fi->main_state = IDLE;
        fi->sub_state = IDLE;
        fi->live = false;
        fi->ready = !c->ready_polled;
        fi->st0 = (uint8_t)i;
        fi->st0_filled = false;
        fi->st0_seek = false;
    }
    c->drive_busy = 0;
    c->irq = false;
    c->internal_drq = false;
    c->fifo_pos = 0;
    c->command_pos = 0;
    c->result_pos = 0;
    if (!c->locked)
        c->fifocfg = FIF_DIS;
    c->drq = false;
    fl_write_end(c, c->cur_live.tm);
    c->cur_live.tm = NEVER;
    c->cur_live.state = IDLE;
    c->cur_live.next_state = -1;
    c->cur_live.fi = -1;
    c->tc_done = false;
    c->st1 = c->st2 = c->st3 = 0x00;
    c->xfer_in_progress = false;
    set_ds(c, c->select_multiplexed ? 0 : -1);
    check_irq(c);
    if (c->dor & 4)
        end_reset(c);
    else if (c->ready_polled)
        c->poll_next = NEVER;
}

static void poll_ready_timer(rl_upd765 *c)
{
    if (c->main_phase != PHASE_CMD || (c->fifocfg & FIF_POLL) || c->command_pos)
        return;
    for (int fid = 0; fid < 4; fid++) {
        bool ready = get_ready(c, fid);
        if (ready != c->fi[fid].ready) {
            c->fi[fid].ready = ready;
            if (!c->fi[fid].st0_filled) {
                c->fi[fid].st0 = (uint8_t)(RL_UPD765_ST0_ABRT | fid | (ready ? 0 : RL_UPD765_ST0_NR));
                c->fi[fid].st0_filled = true;
                c->fi[fid].st0_seek = false;
                c->irq = true;
            }
        }
    }
    check_irq(c);
}

static void update_floppy(rl_upd765 *c, int fid)
{
    live_sync(c);
    upd_fi *fi = &c->fi[fid];
    switch (fi->sub_state) {
    case SEEK_WAIT_STEP_SIGNAL_TIME:
        fi->sub_state = SEEK_WAIT_STEP_SIGNAL_TIME_DONE;
        break;
    case SEEK_WAIT_STEP_TIME:
        fi->sub_state = SEEK_WAIT_STEP_TIME_DONE;
        break;
    default:
        break;
    }
    general_continue(c, fid);
}

static void index_pulse(rl_upd765 *c, int fid)
{
    upd_fi *fi = &c->fi[fid];
    if (fi->live)
        live_sync(c);
    fi->index = true;
    switch (fi->sub_state) {
    case WAIT_INDEX:
        fi->sub_state = WAIT_INDEX_DONE;
        break;
    case SCAN_ID:
        fi->counter++;
        if (fi->counter == 2) {
            fi->sub_state = SCAN_ID_FAILED;
            live_abort(c);
        }
        break;
    case TRACK_DONE:
        live_abort(c);
        break;
    default:
        break;
    }
    general_continue(c, fid);
}

static bool wants_index(const upd_fi *fi)
{
    return fi->live || fi->sub_state == WAIT_INDEX || fi->sub_state == SCAN_ID || fi->sub_state == TRACK_DONE;
}

static uint64_t next_index_event(rl_upd765 *c, int fid)
{
    rl_floppy_drive *d = c->dev[fid];
    upd_fi *fi = &c->fi[fid];
    if (!d || !wants_index(fi))
        return NEVER;
    uint64_t from = (c->now + PS_PER_NS - 1) / PS_PER_NS;
    if (fi->idx_from > from)
        from = fi->idx_from;
    uint64_t e = rl_floppy_next_index(d, from);
    if (e == UINT64_MAX)
        return NEVER;
    uint64_t ps = e * PS_PER_NS;
    return ps < c->now ? c->now : ps;
}

static uint64_t earliest(rl_upd765 *c, int *which, int *unit)
{
    uint64_t t = NEVER;
    *which = -1;
    *unit = 0;
    for (int i = 0; i < 4; i++) {
        if (c->fi[i].tm < t) {
            t = c->fi[i].tm;
            *which = 0;
            *unit = i;
        }
    }
    if (c->poll_next < t) {
        t = c->poll_next;
        *which = 1;
    }
    for (int i = 0; i < 4; i++) {
        uint64_t idx = next_index_event(c, i);
        if (idx < t) {
            t = idx;
            *which = 2;
            *unit = i;
        }
    }
    return t;
}

static void run_to(rl_upd765 *c, uint64_t target)
{
    if (target < c->now)
        target = c->now;
    for (;;) {
        int which, unit;
        uint64_t t = earliest(c, &which, &unit);
        if (t == NEVER || t > target)
            break;
        if (t > c->now)
            c->now = t;
        switch (which) {
        case 0:
            c->fi[unit].tm = NEVER;
            update_floppy(c, unit);
            break;
        case 1:
            c->poll_next += 1024 * PS_PER_US;
            poll_ready_timer(c);
            break;
        default:
            c->fi[unit].idx_from = t / PS_PER_NS + 1;
            index_pulse(c, unit);
            break;
        }
    }
    c->now = target;
}

rl_upd765 *rl_upd765_new(rl_upd765_variant variant, uint32_t clock_hz)
{
    if ((unsigned)variant > RL_UPD72069)
        return NULL;
    rl_upd765 *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->variant = variant;
    c->clock_hz = clock_hz;
    c->ready_connected = true;
    c->ready_polled = true;
    c->select_multiplexed = variant != RL_UPD72069;
    c->ts_connected = true;
    c->recalibrate_steps = (variant == RL_UPD72065 || variant == RL_UPD72069) ? 255 : 77;
    c->cur_rate = 250000;
    c->selected_drive = -2;
    c->poll_next = NEVER;
    for (int i = 0; i < 4; i++)
        c->fi[i].tm = NEVER;
    c->cur_live.tm = NEVER;
    c->cur_live.state = IDLE;
    c->cur_live.next_state = -1;
    c->cur_live.fi = -1;
    c->checkpoint_live = c->cur_live;
    c->dor = 0x0c;
    rl_upd765_reset(c, 0);
    return c;
}

void rl_upd765_free(rl_upd765 *c) { free(c); }

void rl_upd765_reset(rl_upd765 *c, uint64_t ns)
{
    run_to(c, ns * PS_PER_NS);
    c->dor = 0x0c;
    c->locked = false;
    soft_reset(c);
}

void rl_upd765_reset_w(rl_upd765 *c, uint64_t ns, bool level)
{
    run_to(c, ns * PS_PER_NS);
    if (level == !(c->dor & 4))
        return;
    if (level) {
        c->dor &= 0xfb;
        soft_reset(c);
    } else {
        c->dor |= 0x04;
        end_reset(c);
    }
}

void rl_upd765_callbacks(rl_upd765 *c, rl_upd765_line_fn drq, rl_upd765_line_fn intrq, void *user)
{
    c->drq_fn = drq;
    c->intrq_fn = intrq;
    c->user = user;
}

void rl_upd765_select_callbacks(rl_upd765 *c, rl_upd765_line_fn hdl, rl_upd765_unit_fn unit)
{
    c->hdl_fn = hdl;
    c->unit_fn = unit;
}

void rl_upd765_set_drive(rl_upd765 *c, uint64_t ns, unsigned unit, rl_floppy_drive *d)
{
    run_to(c, ns * PS_PER_NS);
    if (unit > 3)
        return;
    c->dev[unit] = d;
    c->fi[unit].idx_from = ns;
}

void rl_upd765_set_rate(rl_upd765 *c, uint64_t ns, unsigned kbps)
{
    run_to(c, ns * PS_PER_NS);
    if (kbps)
        c->cur_rate = (int32_t)(kbps * 1000u);
}

void rl_upd765_set_ready_line_connected(rl_upd765 *c, bool connected) { c->ready_connected = connected; }

void rl_upd765_ready_w(rl_upd765 *c, uint64_t ns, bool level)
{
    run_to(c, ns * PS_PER_NS);
    c->external_ready = level;
}

void rl_upd765_set_ts_line_connected(rl_upd765 *c, bool connected) { c->ts_connected = connected; }

void rl_upd765_ts_w(rl_upd765 *c, uint64_t ns, bool two_sided)
{
    run_to(c, ns * PS_PER_NS);
    c->ts_line = two_sided;
}

void rl_upd765_tc_w(rl_upd765 *c, uint64_t ns, bool level)
{
    run_to(c, ns * PS_PER_NS);
    if (c->tc != level && level) {
        live_sync(c);
        c->tc_done = true;
        if (c->fifo_write)
            disable_transfer(c);
        c->tc = level;
        if (c->cur_live.fi >= 0)
            general_continue(c, c->cur_live.fi);
    } else
        c->tc = level;
}

uint8_t rl_upd765_msr_r(rl_upd765 *c, uint64_t ns)
{
    run_to(c, ns * PS_PER_NS);
    uint8_t msr = 0;
    switch (c->main_phase) {
    case PHASE_CMD:
        msr |= RL_UPD765_MSR_RQM;
        if (c->command_pos)
            msr |= RL_UPD765_MSR_CB;
        break;
    case PHASE_EXEC:
        msr |= RL_UPD765_MSR_CB;
        if ((c->spec & SPEC_ND) && c->xfer_in_progress) {
            msr |= RL_UPD765_MSR_EXM;
            if (!c->fifo_write)
                msr |= RL_UPD765_MSR_DIO;
        }
        if (c->internal_drq) {
            msr |= RL_UPD765_MSR_RQM;
            if (!c->fifo_write)
                msr |= RL_UPD765_MSR_DIO;
        }
        break;
    case PHASE_RESULT:
        msr |= RL_UPD765_MSR_RQM | RL_UPD765_MSR_DIO | RL_UPD765_MSR_CB;
        break;
    }
    for (int i = 0; i < 4; i++)
        if (c->fi[i].main_state == RECALIBRATE || c->fi[i].main_state == SEEK)
            msr |= (uint8_t)(1 << i);
    msr |= c->drive_busy;
    return msr;
}

void rl_upd765_fifo_w(rl_upd765 *c, uint64_t ns, uint8_t data)
{
    run_to(c, ns * PS_PER_NS);
    c->irq = false;
    check_irq(c);
    switch (c->main_phase) {
    case PHASE_CMD: {
        c->command[c->command_pos++] = data;
        int cmd = check_command(c);
        if (cmd == C_INCOMPLETE)
            break;
        if (cmd == C_INVALID) {
            c->main_phase = PHASE_RESULT;
            c->result[0] = RL_UPD765_ST0_UNK;
            c->result_pos = 1;
            c->command_pos = 0;
            return;
        }
        start_command(c, cmd);
        break;
    }
    case PHASE_EXEC:
        if (c->internal_drq)
            fifo_push(c, data, false);
        break;
    default:
        break;
    }
}

uint8_t rl_upd765_fifo_r(rl_upd765 *c, uint64_t ns)
{
    run_to(c, ns * PS_PER_NS);
    uint8_t r = 0xff;
    c->irq = false;
    check_irq(c);
    switch (c->main_phase) {
    case PHASE_CMD:
        if (c->command_pos)
            rl_upd765_fifo_w(c, ns, 0xff);
        break;
    case PHASE_EXEC:
        if (c->internal_drq)
            return fifo_pop(c, false);
        break;
    case PHASE_RESULT:
        r = c->result[0];
        c->result_pos--;
        memmove(c->result, c->result + 1, (size_t)c->result_pos);
        if (!c->result_pos) {
            c->main_phase = PHASE_CMD;
            for (int i = 0; i < 4; i++)
                if (c->fi[i].st0_filled && c->fi[i].st0_seek)
                    c->irq = true;
            check_irq(c);
        } else if (c->result_pos == 1) {
            for (int i = 0; i < 4; i++) {
                upd_fi *fi = &c->fi[i];
                if ((fi->main_state == RECALIBRATE || fi->main_state == SEEK) && fi->sub_state == IDLE &&
                    fi->st0_filled == false)
                    fi->main_state = IDLE;
            }
            c->drive_busy = 0;
        }
        break;
    default:
        break;
    }
    return r;
}

uint8_t rl_upd765_dma_r(rl_upd765 *c, uint64_t ns)
{
    run_to(c, ns * PS_PER_NS);
    return fifo_pop(c, false);
}

void rl_upd765_dma_w(rl_upd765 *c, uint64_t ns, uint8_t value)
{
    run_to(c, ns * PS_PER_NS);
    fifo_push(c, value, false);
}

static void aux_result(rl_upd765 *c)
{
    c->main_phase = PHASE_RESULT;
    c->result[0] = RL_UPD765_ST0_UNK;
    c->result_pos = 1;
}

void rl_upd765_auxcmd_w(rl_upd765 *c, uint64_t ns, uint8_t data)
{
    run_to(c, ns * PS_PER_NS);
    if (c->variant == RL_UPD72065) {
        if (data == 0x36)
            soft_reset(c);
        return;
    }
    if (c->variant != RL_UPD72069)
        return;
    switch (data) {
    case 0x36:
        soft_reset(c);
        break;
    case 0x0e: case 0x1e: case 0x2e: case 0x3e:
    case 0x4e: case 0x5e: case 0x6e: case 0x7e:
    case 0x8e: case 0x9e: case 0xae: case 0xbe:
    case 0xce: case 0xde: case 0xee: case 0xfe:
        for (unsigned i = 0; i < 4; i++)
            if (c->dev[i])
                rl_floppy_mon_w(c->dev[i], ns, ((data >> (i + 4)) & 1) != 0);
        aux_result(c);
        break;
    case 0x0b: case 0x1b: case 0x2b: case 0x3b:
    case 0x4b: case 0x5b: case 0x6b: case 0x7b:
    case 0x8b: case 0x9b: case 0xab: case 0xbb:
    case 0xcb: case 0xdb: case 0xeb: case 0xfb:
        switch (data & 0xc0) {
        case 0x00:
            c->cur_rate = 250000;
            break;
        case 0x40:
            c->cur_rate = 500000;
            break;
        case 0x80:
            c->cur_rate = 600000;
            break;
        case 0xc0:
            c->cur_rate = 300000;
            break;
        }
        aux_result(c);
        break;
    case 0x88: case 0x98: case 0xa8: case 0xb8:
    case 0xc8: case 0xd8: case 0xe8: case 0xf8:
        switch (data & 0x70) {
        case 0x00:
            c->cur_rate = 250000;
            break;
        case 0x10:
        case 0x40:
            c->cur_rate = 500000;
            break;
        case 0x20:
        case 0x70:
            c->cur_rate = 600000;
            break;
        case 0x30:
            c->cur_rate = 300000;
            break;
        case 0x50:
            c->cur_rate = 1000000;
            break;
        case 0x60:
            c->cur_rate = 1250000;
            break;
        }
        aux_result(c);
        break;
    case 0xc3: case 0xd3: case 0xe3: case 0xf3:
    case 0x4f: case 0x5f: case 0x35: case 0x47:
    case 0x34: case 0x33: case 0x80:
        aux_result(c);
        break;
    }
}

void rl_upd765_run(rl_upd765 *c, uint64_t ns) { run_to(c, ns * PS_PER_NS); }

bool rl_upd765_drq(rl_upd765 *c, uint64_t ns)
{
    run_to(c, ns * PS_PER_NS);
    return c->drq;
}

bool rl_upd765_irq(rl_upd765 *c, uint64_t ns)
{
    run_to(c, ns * PS_PER_NS);
    return c->cur_irq;
}

uint64_t rl_upd765_next_event(rl_upd765 *c, uint64_t ns)
{
    run_to(c, ns * PS_PER_NS);
    uint64_t t = NEVER;
    for (int i = 0; i < 4; i++)
        if (c->fi[i].tm < t)
            t = c->fi[i].tm;
    if (c->poll_next < t && c->main_phase == PHASE_CMD && !c->command_pos && !(c->fifocfg & FIF_POLL))
        t = c->poll_next;
    for (int i = 0; i < 4; i++) {
        uint64_t idx = next_index_event(c, i);
        if (idx < t)
            t = idx;
    }
    if (t == NEVER)
        return UINT64_MAX;
    uint64_t r = (t + PS_PER_NS - 1) / PS_PER_NS;
    return r > ns ? r : ns + 1;
}
