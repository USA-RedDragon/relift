/**
 * @file cia.c
 * @brief MOS 6526, 6526A, 8521 and 8520 CIA, a C port of MAME's mos6526
 * (BSD-3-Clause, see NOTICE). See cia.h.
 */
#include "cia.h"

#include <string.h>

#define PRA RL_CIA_PRA
#define PRB RL_CIA_PRB
#define DDRA RL_CIA_DDRA
#define DDRB RL_CIA_DDRB
#define TA_LO RL_CIA_TA_LO
#define TA_HI RL_CIA_TA_HI
#define TB_LO RL_CIA_TB_LO
#define TB_HI RL_CIA_TB_HI
#define TOD_10THS RL_CIA_TOD_10THS
#define TOD_SEC RL_CIA_TOD_SEC
#define TOD_MIN RL_CIA_TOD_MIN
#define TOD_HR RL_CIA_TOD_HR
#define SDR RL_CIA_SDR
#define ICR RL_CIA_ICR
#define IMR RL_CIA_IMR
#define CRA RL_CIA_CRA
#define CRB RL_CIA_CRB

#define ICR_TA 0x01
#define ICR_TB 0x02
#define ICR_ALARM 0x04
#define ICR_SP 0x08
#define ICR_FLAG 0x10

#define SP_DELAY 4
#define SDR_LOAD_DELAY 2
#define SDR_RECV_DELAY 5
#define SP_ABANDON_DELAY 1

#define BIT(v, n) (((v) >> (n)) & 1)

#define CRA_INMODE_PHI2 0
#define CRA_INMODE_CNT 1

#define CRA_START 0x01
#define CRA_STARTED BIT(c->cra, 0)
#define CRA_PBON BIT(c->cra, 1)
#define CRA_OUTMODE BIT(c->cra, 2)
#define CRA_RUNMODE BIT(c->cra, 3)
#define CRA_LOAD 0x10
#define CRA_INMODE BIT(c->cra, 5)
#define CRA_SPMODE BIT(c->cra, 6)
#define CRA_TODIN BIT(c->cra, 7)

#define CRB_INMODE_PHI2 0
#define CRB_INMODE_CNT 1
#define CRB_INMODE_TA 2
#define CRB_INMODE_CNT_TA 3

#define CRB_START 0x01
#define CRB_STARTED BIT(c->crb, 0)
#define CRB_PBON BIT(c->crb, 1)
#define CRB_OUTMODE BIT(c->crb, 2)
#define CRB_RUNMODE BIT(c->crb, 3)
#define CRB_LOAD 0x10
#define CRB_INMODE ((c->crb & 0x60) >> 5)
#define CRB_ALARM BIT(c->crb, 7)

static bool is_8520(const rl_cia *c)
{
    return c->is_8520;
}

static void out_irq(rl_cia *c, bool asserted)
{
    if (c->pins.irq) {
        c->pins.irq(c->pins.user, c->cycle, asserted);
    }
}

static void out_pc(rl_cia *c, int level)
{
    if (c->pins.pc) {
        c->pins.pc(c->pins.user, c->cycle, level != 0);
    }
}

static void out_cnt(rl_cia *c, int level)
{
    if (c->pins.cnt) {
        c->pins.cnt(c->pins.user, c->cycle, level != 0);
    }
}

static void out_sp(rl_cia *c, int level)
{
    if (c->pins.sp) {
        c->pins.sp(c->pins.user, c->cycle, level != 0);
    }
}

static uint8_t in_pa(const rl_cia *c)
{
    return c->pins.pa_read ? c->pins.pa_read(c->pins.user) : 0xff;
}

static uint8_t in_pb(const rl_cia *c)
{
    return c->pins.pb_read ? c->pins.pb_read(c->pins.user) : 0xff;
}

static void update_pa(rl_cia *c)
{
    uint8_t pa = (uint8_t)(c->pra | ~c->ddra);

    if (c->pa != pa) {
        c->pa = pa;
        if (c->pins.pa_write) {
            c->pins.pa_write(c->pins.user, c->cycle, pa);
        }
    }
}

static void update_pb(rl_cia *c)
{
    uint8_t pb = (uint8_t)(c->prb | ~c->ddrb);

    if (CRA_PBON) {
        int pb6 = CRA_OUTMODE ? c->ta_pb6 : c->ta_out;

        pb &= (uint8_t)~0x40;
        pb |= (uint8_t)(pb6 << 6);
    }

    if (CRB_PBON) {
        int pb7 = CRB_OUTMODE ? c->tb_pb7 : c->tb_out;

        pb &= (uint8_t)~0x80;
        pb |= (uint8_t)(pb7 << 7);
    }

    if (c->pb != pb) {
        if (c->pins.pb_write) {
            c->pins.pb_write(c->pins.user, c->cycle, pb);
        }
        c->pb = pb;
    }
}

static void update_alarm(rl_cia *c)
{
    bool match = (c->tod == c->alarm);

    if (match && !c->alarm_match) {
        c->alarm_pending = 1;
    }

    c->alarm_match = match;
}

static void set_cra(rl_cia *c, uint8_t data)
{
    if (!CRA_STARTED && (data & CRA_START)) {
        c->ta_pb6 = 1;
    }

    if (!CRA_SPMODE && BIT(data, 6)) {
        out_sp(c, 0);
    }

    if (CRA_SPMODE && !BIT(data, 6)) {
        out_sp(c, 1);
    }

    if ((CRA_SPMODE ? 1 : 0) != BIT(data, 6)) {
        if (CRA_SPMODE) {
            int const left = (c->shift_loaded || c->bits) ? 16 - (2 * c->bits - (c->cnt ? 0 : 1)) : 0;

            if ((left > 1 && left < 15) || (left == 15 && !BIT(c->cnt_hist, 4))) {
                c->sp_delay = SP_DELAY;
            }

            bool const settled = BIT(c->cnt_hist, 3) && BIT(c->cnt_hist, 4);
            bool const toggling = BIT(c->cnt_hist, 1) != BIT(c->cnt_hist, 2);

            c->sdr_force_finish = !settled || (toggling && !(c->bits == 8 && !c->cnt));
        } else if (c->sdr_recv_delay >= 2) {
            c->sdr_recv_delay = 0;
            c->sp_delay = SP_ABANDON_DELAY;
        } else if (c->sdr_force_finish) {
            c->sdr_force_finish = false;
            c->sp_delay = SP_DELAY;
        }

        c->bits = 0;
        c->shift_loaded = false;
        c->sdr_empty = true;

        if (!c->cnt) {
            c->cnt = 1;
            out_cnt(c, c->cnt);
        }
    }

    c->cra = data & c->cra_mask;

    c->feed_a0 = (data & 0x21) == CRA_START;
    c->count_a1 = c->count_a0 = c->feed_a0;

    if (data & CRA_LOAD) {
        c->load_a0 = 1;
    }

    update_pb(c);
}

static void set_crb(rl_cia *c, uint8_t data)
{
    if (!CRB_STARTED && (data & CRB_START)) {
        c->tb_pb7 = 1;
    }

    c->crb = data & (uint8_t)~CRB_LOAD;

    c->feed_b0 = (data & 0x61) == CRB_START;
    c->count_b1 = c->count_b0 = c->feed_b0;

    if (data & CRB_LOAD) {
        c->load_b0 = 1;
    }

    update_pb(c);
}

static uint8_t increment_digits(uint8_t value)
{
    if ((value & 0x0f) == 0x09) {
        return (uint8_t)(((value & 0x70) + 0x10) & 0x7f);
    }

    return (uint8_t)((value & 0x70) | ((value + 1) & 0x0f));
}

static uint8_t increment_hour(uint8_t value)
{
    uint8_t pm = value & 0x80;
    uint8_t hour = value & 0x1f;

    if (hour == 0x11) {
        return (uint8_t)((pm ^ 0x80) | 0x12);
    }

    if (hour == 0x12) {
        return (uint8_t)(pm | 0x01);
    }

    if ((hour & 0x0f) == 0x09 && !(hour & 0x10)) {
        return (uint8_t)(pm | 0x10);
    }

    return (uint8_t)(pm | (hour & 0x10) | ((hour + 1) & 0x0f));
}

static void clock_tod(rl_cia *c)
{
    if (is_8520(c)) {
        if ((c->tod & 0x000fff) == 0x000fff) {
            c->tod &= 0xfff000;
            update_alarm(c);

            c->tod = (c->tod + 0x001000) & 0xffffff;
        } else {
            c->tod++;
        }
        return;
    }

    uint8_t subsecond = (uint8_t)(c->tod >> 0);
    uint8_t second = (uint8_t)(c->tod >> 8);
    uint8_t minute = (uint8_t)(c->tod >> 16);
    uint8_t hour = (uint8_t)(c->tod >> 24);

    c->tod_count++;

    if (c->tod_count == (CRA_TODIN ? 5 : 6)) {
        c->tod_count = 0;

        if (subsecond == 0x09) {
            subsecond = 0x00;

            if (second == 0x59) {
                second = 0x00;

                if (minute == 0x59) {
                    minute = 0x00;
                    hour = increment_hour(hour);
                } else {
                    minute = increment_digits(minute);
                }
            } else {
                second = increment_digits(second);
            }
        } else {
            subsecond = (uint8_t)((subsecond + 1) & 0x0f);
        }
    }

    c->tod = ((uint32_t)subsecond << 0) | ((uint32_t)second << 8) | ((uint32_t)minute << 16) |
             ((uint32_t)hour << 24);
}

static uint8_t read_tod(const rl_cia *c, int offset)
{
    int shift = 8 * offset;

    if (c->tod_latched) {
        return (uint8_t)(c->tod_latch >> shift);
    }
    return (uint8_t)(c->tod >> shift);
}

static void write_tod(rl_cia *c, int offset, uint8_t data)
{
    int shift = 8 * offset;

    data &= (uint8_t)(c->tod_mask >> shift);

    if (CRB_ALARM) {
        c->alarm = (c->alarm & ~(0xffu << shift)) | ((uint32_t)data << shift);
    } else {
        c->tod = (c->tod & ~(0xffu << shift)) | ((uint32_t)data << shift);
    }

    update_alarm(c);
}

static void clock_tod_divider(rl_cia *c)
{
    c->tod_div = (c->tod_div + 1) & 0x03;

    if (c->tod_div) {
        return;
    }

    if (c->tod_pending) {
        c->tod_pending = 0;

        if (!c->tod_stopped) {
            clock_tod(c);
        }
    }

    update_alarm(c);
}

static void serial_input(rl_cia *c)
{
    c->shift = (uint8_t)(c->shift << 1);
    c->bits++;

    c->shift |= (uint8_t)c->sp;

    if (c->bits == 8) {
        c->bits = 0;

        c->sdr_recv = c->shift;
        c->sdr_recv_delay = SDR_RECV_DELAY;
    }
}

static void clock_ta(rl_cia *c)
{
    if (c->count_a3) {
        c->ta--;
    }

    c->ta_out = (c->count_a2 && !c->ta);

    if (c->ta_out) {
        c->ta_pb6 = !c->ta_pb6;

        if (CRA_RUNMODE || c->oneshot_a0) {
            c->cra &= (uint8_t)~CRA_START;
            c->count_a0 = c->count_a1 = c->count_a2 = 0;
            c->feed_a0 = 0;
        }

        if (CRB_STARTED && (CRB_INMODE == CRB_INMODE_TA || (CRB_INMODE == CRB_INMODE_CNT_TA && c->cnt))) {
            c->count_b1 = 1;
        }

        c->load_a1 = 1;
    }

    if (c->load_a1) {
        c->count_a2 = 0;
        c->ta = c->ta_latch;
    }
}

static void serial_load(rl_cia *c)
{
    c->shift = c->sdr;
    c->sdr_empty = true;
    c->shift_loaded = true;
    c->bits = 0;
}

static void serial_receive(rl_cia *c)
{
    if (c->sdr_recv_delay && !--c->sdr_recv_delay) {
        c->sdr = c->sdr_recv;
        c->icr |= ICR_SP;
    }
}

static void serial_output(rl_cia *c)
{
    if (c->sdr_load_delay && !--c->sdr_load_delay) {
        serial_load(c);

        if (!c->cnt) {
            c->cnt = 1;
            out_cnt(c, c->cnt);
        }
    }

    bool const shifting = CRA_SPMODE && (c->shift_loaded || c->bits);

    if (c->ta_out && shifting) {
        if (!c->ta_out_last) {
            if (c->cnt) {
                c->sp = BIT(c->shift, 7);
                out_sp(c, c->sp);

                c->shift = (uint8_t)(c->shift << 1);
                c->bits++;

                if (c->bits == 8) {
                    c->sp_delay = SP_DELAY + 1;
                    c->shift_loaded = false;
                }
            } else {
                if (c->bits == 8) {
                    c->bits = 0;

                    if (!c->sdr_empty) {
                        serial_load(c);
                    }
                }
            }

            c->cnt = !c->cnt;
            out_cnt(c, c->cnt);
        }
    }

    c->ta_out_last = c->ta_out && shifting;
    c->cnt_hist = (uint8_t)((c->cnt_hist << 1) | (c->cnt ? 1 : 0));
}

static void clock_tb(rl_cia *c)
{
    if (c->count_b3) {
        c->tb--;
    }

    c->tb_out = (c->count_b2 && !c->tb);

    if (c->tb_out) {
        c->tb_pb7 = !c->tb_pb7;

        if (CRB_RUNMODE || c->oneshot_b0) {
            c->crb &= (uint8_t)~CRB_START;
            c->count_b0 = c->count_b1 = c->count_b2 = 0;
            c->feed_b0 = 0;
        }

        c->load_b1 = 1;
    }

    if (c->load_b1) {
        c->count_b2 = 0;
        c->tb = c->tb_latch;
    }
}

static void update_interrupt(rl_cia *c)
{
    uint8_t icr = 0;

    if (c->flag_pending) {
        icr |= ICR_FLAG;
        c->flag_pending = 0;
    }

    if (c->alarm_pending) {
        icr |= ICR_ALARM;
        c->alarm_pending = 0;
    }

    if (c->sp_delay && !--c->sp_delay) {
        icr |= ICR_SP;
    }

    if (c->ta_out) {
        icr |= ICR_TA;
    }

    if (c->tb_out) {
        icr |= ICR_TB;
    }

    if (c->irq_sources_delayed) {
        uint8_t swap = icr;

        icr = c->icr_delay;
        c->icr_delay = swap;
    }

    uint8_t clear = c->icr_read ? 0x1f : 0x00;

    if (c->icr_read_loses_tb && c->icr_read_prev) {
        clear |= ICR_TB;
    }

    c->icr &= (uint8_t)~clear;
    c->icr |= icr;
    c->icr_new = icr;
}

static void clock_pipeline(rl_cia *c)
{
    c->count_a3 = c->count_a2;
    c->count_a2 = c->count_a1;
    c->count_a1 = c->count_a0;
    c->count_a0 = c->feed_a0;

    c->load_a2 = c->load_a1;
    c->load_a1 = c->load_a0;
    c->load_a0 = 0;

    c->oneshot_a0 = CRA_RUNMODE;

    c->count_b3 = c->count_b2;
    c->count_b2 = c->count_b1;
    c->count_b1 = c->count_b0;
    c->count_b0 = c->feed_b0;

    c->load_b2 = c->load_b1;
    c->load_b1 = c->load_b0;
    c->load_b0 = 0;

    c->oneshot_b0 = CRB_RUNMODE;

    if (c->icr_read && !c->irq_one_cycle_early && (c->icr_new & c->imr)) {
        c->ir_set_prev = 0;
        c->ir_set_prev2 = 0;
    }

    int const ir_set = (c->icr & c->imr) ? 1 : 0;
    int const ir_set_model = c->irq_one_cycle_early ? ir_set : c->ir_set_prev;
    int const ir_clr_model = (c->icr_read || (c->icr_read_loses_tb && c->icr_read_prev)) ? 1 : 0;

    int const pad_set = c->irq_sources_delayed ? ir_set_model : c->irq_one_cycle_early ? c->ir_set_prev : c->ir_set_prev2;

    int const ir_clr_wins = ir_clr_model && (c->irq_one_cycle_early || !ir_set_model);

    if (ir_clr_wins) {
        c->icr7 = 0;
    } else if (ir_set_model) {
        c->icr7 = 1;
    }

    if (c->irq_one_cycle_early && !c->irq_sources_delayed && pad_set && !c->ir_latch) {
        c->ir_latch = 1;
        c->ir_clr_pending = ir_clr_model;
    } else if (ir_clr_wins || c->ir_clr_pending) {
        c->ir_latch = 0;
        c->ir_clr_pending = false;
    } else if (pad_set) {
        c->ir_latch = 1;
    }

    c->ir_set_prev2 = c->ir_set_prev;
    c->ir_set_prev = ir_set;

    c->icr_read_prev = c->icr_read;
    c->icr_read = false;

    c->icr_sticky = c->icr_sticky_next;
    c->icr_sticky_next = 0;

    if (c->ir_latch && !c->irq) {
        out_irq(c, true);
        c->irq = true;
    } else if (!c->ir_latch && c->irq) {
        out_irq(c, false);
        c->irq = false;
    }
}

static void synchronize(rl_cia *c)
{
    c->prb_rw = (uint8_t)(((c->prb_rw << 1) | c->prb_access) & 0x07);
    c->prb_access = 0;

    int const pc = (BIT(c->prb_rw, 0) && !BIT(c->prb_rw, 2)) ? 0 : 1;

    if (c->pc != pc) {
        c->pc = pc;
        out_pc(c, c->pc);
    }

    clock_tod_divider(c);

    clock_ta(c);

    serial_output(c);

    clock_tb(c);

    update_pb(c);

    update_interrupt(c);

    serial_receive(c);

    clock_pipeline(c);
}

static bool idle_but_timers(const rl_cia *c)
{
    int const ir_set = (c->icr & c->imr) ? 1 : 0;

    return !c->load_a0 && !c->load_a1 && !c->load_a2 && !c->load_b0 && !c->load_b1 && !c->load_b2 &&
           !c->sp_delay && !c->sdr_load_delay && !c->sdr_recv_delay && !c->flag_pending &&
           !c->alarm_pending && !c->tod_pending && !c->icr_read && !c->icr_read_prev &&
           !c->ir_clr_pending && c->icr_delay == 0 && c->icr_new == 0 && c->icr_sticky == 0 &&
           c->icr_sticky_next == 0 && c->prb_rw == 0 && !c->prb_access && c->pc == 1 &&
           c->ir_set_prev == ir_set && c->ir_set_prev2 == ir_set && c->ir_latch == (c->irq ? 1 : 0) &&
           !c->ta_out && !c->tb_out && !c->ta_out_last && !c->shift_loaded && c->bits == 0 &&
           c->cnt_hist == (c->cnt ? 0xff : 0x00) && c->oneshot_a0 == CRA_RUNMODE &&
           c->oneshot_b0 == CRB_RUNMODE;
}

static bool timer_a_idle(const rl_cia *c)
{
    return !c->feed_a0 && !c->count_a0 && !c->count_a1 && !c->count_a2 && !c->count_a3;
}

static bool timer_b_idle(const rl_cia *c)
{
    return !c->feed_b0 && !c->count_b0 && !c->count_b1 && !c->count_b2 && !c->count_b3;
}

static bool quiescent(const rl_cia *c)
{
    return idle_but_timers(c) && timer_a_idle(c) && timer_b_idle(c);
}

void rl_cia_run(rl_cia *c, uint64_t cycle)
{
    while (c->cycle < cycle) {
        c->cycle++;
        synchronize(c);

        if (c->cycle < cycle && quiescent(c)) {
            uint64_t left = cycle - c->cycle;

            c->tod_div = (int)(((uint64_t)c->tod_div + left) & 3);
            c->cycle = cycle;
        }
    }
}

static uint64_t timer_bound(uint16_t value)
{
    return value ? value : 1;
}

uint64_t rl_cia_next_event(const rl_cia *c)
{
    if (!idle_but_timers(c)) {
        return c->cycle + 1;
    }

    uint64_t a_bound = UINT64_MAX;
    uint64_t b_bound = UINT64_MAX;

    if (!timer_a_idle(c)) {
        a_bound = timer_bound(c->ta);
    }

    if (!timer_b_idle(c)) {
        b_bound = timer_bound(c->tb);
    }

    if (CRB_STARTED && (CRB_INMODE == CRB_INMODE_TA || CRB_INMODE == CRB_INMODE_CNT_TA) && a_bound != UINT64_MAX &&
        a_bound + 1 < b_bound) {
        b_bound = a_bound + 1;
    }

    uint64_t bound = a_bound < b_bound ? a_bound : b_bound;

    if (bound == UINT64_MAX) {
        return UINT64_MAX;
    }
    return c->cycle + bound;
}

void rl_cia_reset(rl_cia *c, uint64_t cycle)
{
    c->cycle = cycle;

    c->irq = false;
    c->ir_set_prev = 0;
    c->ir_set_prev2 = 0;
    c->icr7 = 0;
    c->ir_latch = 0;
    c->icr = 0;
    c->imr = 0;
    c->icr_read = false;
    c->icr_read_prev = false;
    c->ir_clr_pending = false;
    c->icr_delay = 0;
    c->icr_new = 0;
    c->icr_sticky = 0;
    c->icr_sticky_next = 0;

    c->pc = 1;
    c->prb_access = 0;
    c->prb_rw = 0;
    c->flag = 1;
    c->flag_pending = 0;
    c->pra = 0;
    c->prb = 0;
    c->ddra = 0;
    c->ddrb = 0;
    c->pa = 0xff;
    c->pb = 0xff;
    c->pa_in = 0;
    c->pb_in = 0;

    c->sp = 1;
    c->cnt = 1;
    c->sdr = 0;
    c->shift = 0;
    c->sdr_empty = true;
    c->shift_loaded = false;
    c->bits = 0;
    c->sp_delay = 0;
    c->cnt_hist = 0xff;
    c->ta_out_last = 0;
    c->sdr_load_delay = 0;
    c->sdr_force_finish = false;
    c->sdr_recv = 0;
    c->sdr_recv_delay = 0;

    c->ta_out = 0;
    c->tb_out = 0;
    c->ta_pb6 = 0;
    c->tb_pb7 = 0;
    c->count_a0 = c->count_a1 = c->count_a2 = c->count_a3 = 0;
    c->feed_a0 = 0;
    c->load_a0 = c->load_a1 = c->load_a2 = 0;
    c->oneshot_a0 = 0;
    c->count_b0 = c->count_b1 = c->count_b2 = c->count_b3 = 0;
    c->feed_b0 = 0;
    c->load_b0 = c->load_b1 = c->load_b2 = 0;
    c->oneshot_b0 = 0;
    c->ta = 0xffff;
    c->tb = 0xffff;
    c->ta_latch = 0xffff;
    c->tb_latch = 0xffff;
    c->cra = 0;
    c->crb = 0;

    c->tod_in = 0;
    c->tod_pending = 0;
    c->tod_div = 0;
    c->alarm_pending = 0;
    c->tod_count = 0;
    c->tod = c->tod_reset_value;
    c->tod_latch = 0;
    c->alarm = 0;
    c->tod_stopped = true;
    c->tod_latched = false;
    c->alarm_match = (c->tod == c->alarm);

    out_irq(c, false);
    out_pc(c, c->pc);
    out_sp(c, c->sp);
    out_cnt(c, c->cnt);
}

void rl_cia_init(rl_cia *c, rl_cia_model model, const rl_cia_pins *pins, uint64_t cycle)
{
    memset(c, 0, sizeof *c);
    if (pins) {
        c->pins = *pins;
    }

    bool const is_6526 = model == RL_CIA_6526;
    bool const is_8520_model = model == RL_CIA_8520;

    c->is_8520 = is_8520_model;
    c->icr_read_loses_tb = is_6526;
    c->icr_read_sticky = !is_6526;
    c->irq_one_cycle_early = !is_6526;
    c->timer_hi_starts_oneshot = is_8520_model;
    c->irq_sources_delayed = is_8520_model;
    c->tod_mask = is_8520_model ? 0xffffffffu : 0x9f7f7f0fu;
    c->tod_reset_value = is_8520_model ? 0 : 0x01000000u;
    c->cra_mask = is_8520_model ? 0x6f : 0xef;

    rl_cia_reset(c, cycle);
}

static uint8_t read_reg(rl_cia *c, unsigned reg, bool effects)
{
    uint8_t data = 0;

    if (is_8520(c)) {
        if (reg == TOD_MIN) {
            if (effects && !c->tod_latched && !CRB_ALARM) {
                c->tod_latched = true;
                c->tod_latch = c->tod;
            }

            return read_tod(c, 2);
        }

        if (reg == TOD_HR) {
            return 0xff;
        }
    }

    switch (reg & 0x0f) {
    case PRA:
        if (!effects) {
            return 0xff;
        }

        if (c->ddra != 0xff) {
            data = (uint8_t)((in_pa(c) & ~c->ddra) | (c->pra & c->ddra));
        } else {
            data = in_pa(c) & c->pra;
        }
        c->pa_in = data;
        break;

    case PRB:
        if (!effects) {
            return 0xff;
        }

        if (c->ddrb != 0xff) {
            data = (uint8_t)((in_pb(c) & ~c->ddrb) | (c->prb & c->ddrb));
        } else {
            data = in_pb(c) & c->prb;
        }
        c->pb_in = data;

        if (CRA_PBON) {
            int pb6 = CRA_OUTMODE ? c->ta_pb6 : c->ta_out;

            data &= (uint8_t)~0x40;
            data |= (uint8_t)(pb6 << 6);
        }

        if (CRB_PBON) {
            int pb7 = CRB_OUTMODE ? c->tb_pb7 : c->tb_out;

            data &= (uint8_t)~0x80;
            data |= (uint8_t)(pb7 << 7);
        }

        c->prb_access = 1;
        break;

    case DDRA:
        data = c->ddra;
        break;

    case DDRB:
        data = c->ddrb;
        break;

    case TA_LO:
        data = c->ta & 0xff;
        break;

    case TA_HI:
        data = (uint8_t)(c->ta >> 8);
        break;

    case TB_LO:
        data = c->tb & 0xff;
        break;

    case TB_HI:
        data = (uint8_t)(c->tb >> 8);
        break;

    case TOD_10THS:
        if (!effects) {
            return 0xff;
        }

        data = read_tod(c, 0);

        c->tod_latched = false;
        break;

    case TOD_SEC:
        if (!effects) {
            return 0xff;
        }

        data = read_tod(c, 1);
        break;

    case TOD_MIN:
        if (!effects) {
            return 0xff;
        }

        data = read_tod(c, 2);
        break;

    case TOD_HR:
        if (!effects) {
            return 0xff;
        }

        if (!c->tod_latched) {
            c->tod_latched = true;
            c->tod_latch = c->tod;
        }

        data = read_tod(c, 3);
        break;

    case SDR:
        data = c->sdr;
        break;

    case ICR:
        data = (uint8_t)((c->icr7 << 7) | c->icr);

        if (effects) {
            c->icr_read = true;
            c->icr_sticky_next = data;
        }

        if (c->icr_read_sticky) {
            data |= c->icr_sticky;
        }

        break;

    case CRA:
        data = c->cra;
        break;

    case CRB:
        data = c->crb;
        break;
    }

    return data;
}

uint8_t rl_cia_read(rl_cia *c, unsigned reg)
{
    return read_reg(c, reg, true);
}

uint8_t rl_cia_peek(const rl_cia *c, unsigned reg)
{
    rl_cia copy = *c;

    return read_reg(&copy, reg, false);
}

void rl_cia_write(rl_cia *c, unsigned reg, uint8_t data)
{
    if (is_8520(c)) {
        if (reg == TOD_MIN) {
            if (!CRB_ALARM) {
                c->tod_stopped = true;
            }

            write_tod(c, 2, data);
            return;
        }

        if (reg == TOD_HR) {
            return;
        }
    }

    switch (reg & 0x0f) {
    case PRA:
        c->pra = data;
        c->pa_in = in_pa(c);
        update_pa(c);
        break;

    case PRB:
        c->prb = data;
        c->pb_in = in_pb(c);
        update_pb(c);

        c->prb_access = 1;
        break;

    case DDRA:
        c->ddra = data;
        c->pa_in = in_pa(c);
        update_pa(c);
        break;

    case DDRB:
        c->ddrb = data;
        c->pb_in = in_pb(c);
        update_pb(c);
        break;

    case TA_LO:
        c->ta_latch = (uint16_t)((c->ta_latch & 0xff00) | data);

        if (c->load_a2) {
            c->ta = (uint16_t)((c->ta & 0xff00) | data);
        }
        break;

    case TA_HI:
        c->ta_latch = (uint16_t)((data << 8) | (c->ta_latch & 0xff));

        if (!CRA_STARTED) {
            c->load_a0 = 1;
        }

        if (c->timer_hi_starts_oneshot && CRA_RUNMODE) {
            c->load_a0 = 1;
            c->cra |= CRA_START;
            c->feed_a0 = !CRA_INMODE;
            c->count_a1 = c->count_a0 = c->feed_a0;
        }

        if (c->load_a2) {
            c->ta = (uint16_t)((data << 8) | (c->ta & 0xff));
        }
        break;

    case TB_LO:
        c->tb_latch = (uint16_t)((c->tb_latch & 0xff00) | data);

        if (c->load_b2) {
            c->tb = (uint16_t)((c->tb & 0xff00) | data);
        }
        break;

    case TB_HI:
        c->tb_latch = (uint16_t)((data << 8) | (c->tb_latch & 0xff));

        if (!CRB_STARTED) {
            c->load_b0 = 1;
        }

        if (c->timer_hi_starts_oneshot && CRB_RUNMODE) {
            c->load_b0 = 1;
            c->crb |= CRB_START;
            c->feed_b0 = (CRB_INMODE == CRB_INMODE_PHI2);
            c->count_b1 = c->count_b0 = c->feed_b0;
        }

        if (c->load_b2) {
            c->tb = (uint16_t)((data << 8) | (c->tb & 0xff));
        }
        break;

    case TOD_10THS:
        write_tod(c, 0, data);

        if (!CRB_ALARM && c->tod_stopped) {
            c->tod_count = 0;
            c->tod_stopped = false;
        }
        break;

    case TOD_SEC:
        write_tod(c, 1, data);
        break;

    case TOD_MIN:
        write_tod(c, 2, data);
        break;

    case TOD_HR:
        if (!CRB_ALARM) {
            c->tod_stopped = true;
        }

        if (((data & 0x1f) == 0x12) && !CRB_ALARM) {
            data ^= 0x80;
        }

        write_tod(c, 3, data);
        break;

    case SDR:
        c->sdr = data;
        c->sdr_empty = false;

        if (CRA_SPMODE && !c->shift_loaded) {
            c->sdr_load_delay = SDR_LOAD_DELAY;
        }
        break;

    case IMR:
        if (BIT(data, 7)) {
            c->imr |= (data & 0x1f);
        } else {
            c->imr &= (uint8_t)~(data & 0x1f);
        }
        break;

    case CRA:
        set_cra(c, data);
        break;

    case CRB:
        set_crb(c, data);
        break;
    }
}

void rl_cia_sp_w(rl_cia *c, int level)
{
    if (CRA_SPMODE) {
        return;
    }

    c->sp = level != 0;
}

void rl_cia_cnt_w(rl_cia *c, int level)
{
    if (CRA_SPMODE) {
        return;
    }

    level = level != 0;

    if (!c->cnt && level) {
        serial_input(c);

        if (CRA_STARTED && CRA_INMODE == CRA_INMODE_CNT) {
            c->count_a1 = 1;
        }

        if (CRB_STARTED && CRB_INMODE == CRB_INMODE_CNT) {
            c->count_b1 = 1;
        }
    }

    c->cnt = level;
}

void rl_cia_flag_w(rl_cia *c, int level)
{
    level = level != 0;

    if (c->flag && !level) {
        c->flag_pending = 1;
    }

    c->flag = level;
}

void rl_cia_tod_w(rl_cia *c, int level)
{
    level = level != 0;

    if (level && !c->tod_in) {
        c->tod_pending = 1;
    }

    c->tod_in = level;
}

void rl_cia_tod_pulse(rl_cia *c)
{
    rl_cia_tod_w(c, 1);
    rl_cia_tod_w(c, 0);
}

int rl_cia_sp_r(const rl_cia *c)
{
    return c->sp;
}

int rl_cia_cnt_r(const rl_cia *c)
{
    return c->cnt;
}

bool rl_cia_irq_r(const rl_cia *c)
{
    return c->irq;
}

uint8_t rl_cia_pa_r(const rl_cia *c)
{
    return c->pa;
}

uint8_t rl_cia_pb_r(const rl_cia *c)
{
    return c->pb;
}
