/**
 * @file mfp68901.c
 * @brief MC68901 Multi-Function Peripheral, a C port of MAME's mc68901
 * (src/devices/machine/mc68901.cpp, Curt Coder and AJR, BSD-3-Clause, see
 * NOTICE). The emu_timers of the original are next-event times run in time
 * order; a periodic timer's expiry is the exact floor of its cumulative
 * period in nanoseconds, carried as a remainder in clock units.
 */
#include "mfp68901.h"

#include <stdlib.h>
#include <string.h>

#define NEVER UINT64_MAX
#define NS_PER_S 1000000000ull
#define MAX_CLOCK_HZ 100000000u
#define FEED_MAX 16
#define STATE_MAGIC 0x3130464du
#define STATE_VERSION 1u

enum { TIMER_A, TIMER_B, TIMER_C, TIMER_D };

enum {
    TCR_STOPPED = 0x00,
    TCR_EVENT = 0x08,
    TCR_PULSE_4 = 0x09,
    TCR_RESET = 0x10
};

enum {
    UCR_PARITY_ENABLED = 0x04,
    UCR_PARITY_EVEN = 0x02,
    UCR_WORD_LENGTH_MASK = 0x60,
    UCR_START_STOP_0_0 = 0x00,
    UCR_START_STOP_1_15 = 0x10,
    UCR_START_STOP_1_2 = 0x18,
    UCR_CLOCK_DIVIDE_16 = 0x80
};

enum {
    RSR_RCV_ENABLE = 0x01,
    RSR_SYNC_STRIP_ENABLE = 0x02,
    RSR_MATCH = 0x04,
    RSR_CHAR_IN_PROGRESS = 0x04,
    RSR_FOUND_SEARCH = 0x08,
    RSR_BREAK = 0x08,
    RSR_FRAME_ERROR = 0x10,
    RSR_PARITY_ERROR = 0x20,
    RSR_OVERRUN_ERROR = 0x40,
    RSR_BUFFER_FULL = 0x80
};

enum {
    TSR_XMIT_ENABLE = 0x01,
    TSR_OUTPUT_LOW = 0x02,
    TSR_OUTPUT_LOOP = 0x06,
    TSR_OUTPUT_MASK = 0x06,
    TSR_BREAK = 0x08,
    TSR_END_OF_XMIT = 0x10,
    TSR_AUTO_TURNAROUND = 0x20,
    TSR_UNDERRUN_ERROR = 0x40,
    TSR_BUFFER_EMPTY = 0x80
};

enum {
    IR_GPIP_0 = 0x0001,
    IR_GPIP_1 = 0x0002,
    IR_GPIP_2 = 0x0004,
    IR_GPIP_3 = 0x0008,
    IR_TIMER_D = 0x0010,
    IR_TIMER_C = 0x0020,
    IR_GPIP_4 = 0x0040,
    IR_GPIP_5 = 0x0080,
    IR_TIMER_B = 0x0100,
    IR_XMIT_ERROR = 0x0200,
    IR_XMIT_BUFFER_EMPTY = 0x0400,
    IR_RCV_ERROR = 0x0800,
    IR_RCV_BUFFER_FULL = 0x1000,
    IR_TIMER_A = 0x2000,
    IR_GPIP_6 = 0x4000,
    IR_GPIP_7 = 0x8000
};

static const uint16_t INT_MASK_GPIO[8] = {IR_GPIP_0, IR_GPIP_1, IR_GPIP_2, IR_GPIP_3,
                                          IR_GPIP_4, IR_GPIP_5, IR_GPIP_6, IR_GPIP_7};
static const uint16_t INT_MASK_TIMER[4] = {IR_TIMER_A, IR_TIMER_B, IR_TIMER_C, IR_TIMER_D};
static const int GPIO_TIMER[2] = {4, 3};
static const unsigned PRESCALER[8] = {0, 4, 10, 16, 50, 64, 100, 200};

typedef struct {
    bool enabled;
    uint32_t div;
    uint64_t next;
    uint64_t acc;
} mfp_timer;

struct rl_mfp {
    uint32_t clock;
    rl_mfp_hooks hk;
    uint64_t now;
    bool tdo_clocks;
    bool irq;

    uint8_t gpip, aer, ddr;
    uint16_t ier, ipr, isr, imr;
    uint8_t vr;
    uint8_t tacr, tbcr, tcdcr;
    uint8_t tdr[4];
    uint8_t scr;
    bool scr_parity;
    uint8_t ucr, tsr, rsr;
    uint8_t transmit_buffer, receive_buffer;
    uint8_t gpio_input, gpio_output;
    uint8_t tmc[4];
    uint8_t ti[4];
    uint8_t to[4];

    uint16_t rframe;
    uint8_t rclk, rbits, si_scan, next_rsr;
    bool rc, si, last_si, rparity;

    uint16_t osr;
    uint8_t tclk, tbits;
    bool tc, so, tparity, underrun;

    mfp_timer t[4];

    uint8_t feed_fifo[FEED_MAX];
    uint8_t feed_count, feed_head;
    bool feed_active;
    uint16_t feed_frame;
    uint8_t feed_nbits, feed_idx, feed_sub;
};

static bool bit16(unsigned v, unsigned n) { return (v >> n) & 1u; }

static void timer_step(mfp_timer *t, uint32_t clock)
{
    t->acc += (uint64_t)t->div * NS_PER_S;
    uint64_t step = t->acc / clock;
    t->acc %= clock;
    t->next += step;
}

static void timer_start(rl_mfp *m, int i, unsigned div)
{
    mfp_timer *t = &m->t[i];
    t->enabled = true;
    t->div = div;
    t->acc = 0;
    t->next = m->now;
    timer_step(t, m->clock);
}

static void check_interrupts(rl_mfp *m)
{
    bool level = (m->ipr & m->imr) != 0;
    if (level != m->irq) {
        m->irq = level;
        if (m->hk.irq)
            m->hk.irq(m->hk.user, m->now, level);
    }
}

static void take_interrupt(rl_mfp *m, uint16_t mask)
{
    m->ipr |= mask;
    check_interrupts(m);
}

static void tx_buffer_empty(rl_mfp *m)
{
    if (m->ier & IR_XMIT_BUFFER_EMPTY)
        take_interrupt(m, IR_XMIT_BUFFER_EMPTY);
}

static void tx_error(rl_mfp *m)
{
    if (m->ier & IR_XMIT_ERROR)
        take_interrupt(m, IR_XMIT_ERROR);
}

static void rx_buffer_full(rl_mfp *m)
{
    if (m->ier & IR_RCV_BUFFER_FULL)
        take_interrupt(m, IR_RCV_BUFFER_FULL);
}

static void rx_error(rl_mfp *m)
{
    if (m->ier & IR_RCV_ERROR)
        take_interrupt(m, IR_RCV_ERROR);
}

static void set_so(rl_mfp *m, bool state)
{
    if (m->so != state) {
        m->so = state;
        if (m->hk.so)
            m->hk.so(m->hk.user, m->now, state);
    }
}

static void rx_clock(rl_mfp *m, bool si);
static void tx_clock(rl_mfp *m);

static void rc_edge(rl_mfp *m, bool state);
static void tc_edge(rl_mfp *m, bool state);

static void timer_out(rl_mfp *m, int index)
{
    rl_mfp_line_fn fn = NULL;
    switch (index) {
    case TIMER_A:
        fn = m->hk.tao;
        break;
    case TIMER_B:
        fn = m->hk.tbo;
        break;
    case TIMER_C:
        fn = m->hk.tco;
        break;
    default:
        fn = m->hk.tdo;
        break;
    }
    if (fn)
        fn(m->hk.user, m->now, m->to[index] != 0);
}

static void timer_count(rl_mfp *m, int index)
{
    if (m->tmc[index] == 0x01) {
        m->to[index] = !m->to[index];
        timer_out(m, index);
        if (index == TIMER_D && m->tdo_clocks) {
            rc_edge(m, m->to[index] != 0);
            tc_edge(m, m->to[index] != 0);
        }
        if (m->ier & INT_MASK_TIMER[index])
            take_interrupt(m, INT_MASK_TIMER[index]);
        m->tmc[index] = m->tdr[index];
    } else {
        m->tmc[index]--;
    }
}

static void advance(rl_mfp *m, uint64_t ns)
{
    if (ns < m->now)
        ns = m->now;
    for (;;) {
        int best = -1;
        uint64_t bt = NEVER;
        for (int i = 0; i < 4; i++) {
            if (m->t[i].enabled && m->t[i].next <= ns && m->t[i].next < bt) {
                best = i;
                bt = m->t[i].next;
            }
        }
        if (best < 0)
            break;
        m->now = bt;
        timer_step(&m->t[best], m->clock);
        timer_count(m, best);
    }
    m->now = ns;
}

static void pulse_width_gate(rl_mfp *m, int index, bool active)
{
    if (active) {
        if (!m->t[index].enabled)
            timer_start(m, index, PRESCALER[(index ? m->tbcr : m->tacr) & 0x07]);
    } else {
        m->t[index].enabled = false;
    }
}

static void timer_input(rl_mfp *m, int index, bool value)
{
    int bit = GPIO_TIMER[index];
    int aer = bit16(m->aer, bit);
    int cr = index ? m->tbcr : m->tacr;

    switch (cr & 0x0f) {
    case TCR_EVENT:
        if (((m->ti[index] ^ aer) == 1) && ((value ^ aer) == 0))
            timer_count(m, index);
        break;
    case 0x09:
    case 0x0a:
    case 0x0b:
    case 0x0c:
    case 0x0d:
    case 0x0e:
    case 0x0f:
        if (value != m->ti[index])
            pulse_width_gate(m, index, value == aer);
        if (((m->ti[index] ^ aer) == 0) && ((value ^ aer) == 1)) {
            if (m->ier & INT_MASK_GPIO[bit])
                take_interrupt(m, INT_MASK_GPIO[bit]);
        }
        break;
    default:
        break;
    }

    m->ti[index] = value;
}

static void gpio_input(rl_mfp *m, int bit, bool state)
{
    if (state != bit16(m->gpio_input, bit)) {
        if (state == bit16(m->aer, bit)) {
            if (m->ier & INT_MASK_GPIO[bit])
                take_interrupt(m, INT_MASK_GPIO[bit]);
        }
        if (state)
            m->gpio_input |= (uint8_t)(1u << bit);
        else
            m->gpio_input &= (uint8_t)~(1u << bit);
    }
}

static void gpio_output(rl_mfp *m)
{
    uint8_t out = m->gpip & m->ddr;
    if (m->gpio_output != out) {
        m->gpio_output = out;
        if (m->hk.gpio)
            m->hk.gpio(m->hk.user, m->now, out);
    }
}

static unsigned popcount8(unsigned v)
{
    unsigned n = 0;
    for (; v; v >>= 1)
        n += v & 1u;
    return n;
}

static void rx_frame_start(rl_mfp *m)
{
    m->rframe = 0;
    m->rbits = (m->ucr & UCR_WORD_LENGTH_MASK) >> 5;
    m->rparity = (m->ucr & UCR_PARITY_EVEN) == 0;
}

static void rx_sync_found(rl_mfp *m)
{
    m->rsr |= RSR_FOUND_SEARCH;
    rx_error(m);
}

static void rx_async_frame_complete(rl_mfp *m)
{
    if (m->rsr & RSR_BUFFER_FULL) {
        m->next_rsr |= (m->rframe == 0 && !m->last_si) ? RSR_BREAK : RSR_OVERRUN_ERROR;
    } else if (m->rsr & RSR_OVERRUN_ERROR) {
        if (m->rframe == 0 && !m->last_si)
            m->rsr |= RSR_BREAK;
    } else {
        m->receive_buffer = m->rframe & 0xff;
        m->rsr |= RSR_BUFFER_FULL;
        m->rsr &= (uint8_t) ~(RSR_PARITY_ERROR | RSR_FRAME_ERROR | RSR_BREAK);
        if (m->rparity)
            m->rsr |= RSR_PARITY_ERROR;
        if (!m->last_si)
            m->rsr |= m->rframe == 0 ? RSR_BREAK : RSR_FRAME_ERROR;
        if ((m->rparity || !m->last_si) && (m->ier & IR_RCV_ERROR))
            rx_error(m);
        else
            rx_buffer_full(m);
    }
}

static void rx_sync_frame_complete(rl_mfp *m)
{
    bool match = (m->rframe & 0xff) == (m->scr & (0xff >> ((m->ucr & UCR_WORD_LENGTH_MASK) >> 5))) &&
                 !m->rparity;

    if (!match || !(m->rsr & RSR_SYNC_STRIP_ENABLE)) {
        if (m->rsr & RSR_BUFFER_FULL) {
            m->next_rsr |= RSR_OVERRUN_ERROR;
        } else if (!(m->rsr & RSR_OVERRUN_ERROR)) {
            m->receive_buffer = m->rframe & 0xff;
            m->rsr |= RSR_BUFFER_FULL;
            m->rsr &= (uint8_t) ~(RSR_FRAME_ERROR | RSR_PARITY_ERROR | RSR_MATCH);
            if (m->rparity)
                m->rsr |= RSR_PARITY_ERROR;
            if (match)
                m->rsr |= RSR_MATCH;
            if ((m->rparity || match) && (m->ier & IR_RCV_ERROR))
                rx_error(m);
            else
                rx_buffer_full(m);
        }
    }
}

static void rx_clock(rl_mfp *m, bool si)
{
    m->rclk++;
    if (m->rclk >= 244)
        m->rclk &= 15;
    m->si_scan = (uint8_t)((m->si_scan >> 1) | (si ? 0x80 : 0));
    bool rclk_sync = (m->ucr & UCR_CLOCK_DIVIDE_16) == 0 ||
                     (m->rclk >= 4 && (m->si_scan & 0xe0) == (m->last_si ? 0 : 0xe0));
    bool sync_mode = (m->ucr & UCR_START_STOP_1_2) == UCR_START_STOP_0_0;
    if (rclk_sync) {
        m->last_si = si;
        if (si && !sync_mode && !(m->rsr & RSR_CHAR_IN_PROGRESS)) {
            m->rframe = 0x100;
            if (!(m->rsr & RSR_BUFFER_FULL) && (m->rsr & RSR_BREAK)) {
                m->rsr &= (uint8_t)~RSR_BREAK;
                rx_error(m);
            }
        }
        m->rclk = 0;
    }

    if ((m->ucr & UCR_CLOCK_DIVIDE_16) == 0 || (m->rclk & 15) == 8) {
        if (sync_mode && !(m->rsr & RSR_FOUND_SEARCH)) {
            m->rframe = (uint16_t)((m->rframe >> 1) | (m->last_si ? 0x100 : 0));
            if ((m->ucr & UCR_PARITY_ENABLED) && (m->ucr & UCR_WORD_LENGTH_MASK) == 0) {
                if ((m->rframe & 0xff) == m->scr &&
                    m->last_si == ((m->ucr & UCR_PARITY_EVEN) ? m->scr_parity : !m->scr_parity)) {
                    rx_sync_found(m);
                    rx_frame_start(m);
                }
            } else {
                int frame_bits =
                    ((m->ucr & UCR_PARITY_ENABLED) ? 9 : 8) - ((m->ucr & UCR_WORD_LENGTH_MASK) >> 5);
                if ((m->rframe >> (9 - frame_bits)) == (m->scr & ((1 << frame_bits) - 1))) {
                    rx_sync_found(m);
                    rx_frame_start(m);
                }
            }
        } else if (sync_mode || (m->rsr & RSR_CHAR_IN_PROGRESS)) {
            if (m->rbits > 8) {
                rx_async_frame_complete(m);
                m->rframe = m->last_si ? 0x100 : 0;
                m->rsr &= (uint8_t)~RSR_CHAR_IN_PROGRESS;
            } else {
                m->rframe = (uint16_t)((m->rframe >> 1) | (m->last_si ? 0x100 : 0));
                if (m->last_si)
                    m->rparity = !m->rparity;
                m->rbits++;

                if (m->rbits == 8) {
                    m->rframe >>= (m->ucr & UCR_WORD_LENGTH_MASK) >> 5;
                    if (!(m->ucr & UCR_PARITY_ENABLED)) {
                        m->rframe >>= 1;
                        m->rparity = false;
                        m->rbits++;
                    }
                }

                if (m->rbits > 8 && sync_mode) {
                    rx_sync_frame_complete(m);
                    rx_frame_start(m);
                }
            }
        } else if (!m->last_si && bit16(m->rframe, 8)) {
            m->rsr |= RSR_CHAR_IN_PROGRESS;
            rx_frame_start(m);
        }
    }
}

static void tx_frame_load(rl_mfp *m, uint8_t data)
{
    m->osr = data;
    m->tbits = (uint8_t)(9 - ((m->ucr & UCR_WORD_LENGTH_MASK) >> 5));
    m->tparity = (m->ucr & UCR_PARITY_EVEN) == 0;

    if ((m->ucr & UCR_START_STOP_1_2) != UCR_START_STOP_0_0) {
        m->osr = (uint16_t)((m->osr << 1) | (1u << m->tbits));
        m->tbits += 2;
    }
}

static void tx_clock(rl_mfp *m)
{
    if (m->tclk != 0) {
        m->tclk--;
        return;
    }

    m->underrun = false;

    bool sync_mode = (m->ucr & UCR_START_STOP_1_2) == UCR_START_STOP_0_0;
    if (m->tbits == (sync_mode ? 2 : 3)) {
        if (m->ucr & UCR_PARITY_ENABLED)
            m->osr = (uint16_t)((m->osr << 1) | m->tparity);
        else
            m->tbits--;
    }

    bool send_break = !sync_mode && (m->tsr & TSR_BREAK);
    bool tbusy = false;
    if (m->tbits != 0) {
        m->tbits--;
        if (m->tbits != 0) {
            tbusy = true;
        } else if (!(m->tsr & TSR_XMIT_ENABLE)) {
            m->tsr |= TSR_END_OF_XMIT;
            tx_error(m);
            if (m->tsr & TSR_AUTO_TURNAROUND) {
                m->rsr |= RSR_RCV_ENABLE;
                m->tsr &= (uint8_t)~TSR_AUTO_TURNAROUND;
            }
        } else if ((m->tsr & TSR_BUFFER_EMPTY) && !(m->tsr & TSR_UNDERRUN_ERROR) && !send_break) {
            m->tsr |= TSR_UNDERRUN_ERROR;
            m->underrun = true;
            tx_error(m);
        }
    }

    if (!tbusy && (m->tsr & TSR_XMIT_ENABLE)) {
        if (!(m->tsr & TSR_BUFFER_EMPTY) && !send_break) {
            m->tsr |= TSR_BUFFER_EMPTY;
            tx_buffer_empty(m);
            tx_frame_load(m, m->transmit_buffer);
            if (m->hk.tx_byte)
                m->hk.tx_byte(m->hk.user, m->now, m->transmit_buffer);
            tbusy = true;
        } else if (sync_mode) {
            tx_frame_load(m, m->scr);
            tbusy = true;
        }
    }

    if (tbusy) {
        set_so(m, m->osr & 1u);
        if (m->osr & 1u)
            m->tparity = !m->tparity;
        m->osr >>= 1;

        if (m->tbits == 1 && (m->ucr & UCR_START_STOP_1_2) >= UCR_START_STOP_1_15) {
            if (m->ucr & UCR_CLOCK_DIVIDE_16)
                m->tclk = (m->ucr & UCR_START_STOP_1_2) == UCR_START_STOP_1_2 ? 31 : 23;
            else
                m->tclk = (m->ucr & UCR_START_STOP_1_2) == UCR_START_STOP_1_2 ? 1 : 0;
        } else if (m->ucr & UCR_CLOCK_DIVIDE_16) {
            m->tclk = 15;
        }
    } else if (!(m->tsr & TSR_XMIT_ENABLE)) {
        set_so(m, (m->tsr & TSR_OUTPUT_MASK) != TSR_OUTPUT_LOW);
    } else if (send_break) {
        set_so(m, false);
        m->tbits = 1;
    } else {
        set_so(m, true);
    }
}

static void feed_clock(rl_mfp *m)
{
    if (!m->feed_active && m->feed_count) {
        uint8_t byte = m->feed_fifo[m->feed_head];
        m->feed_head = (uint8_t)((m->feed_head + 1) % FEED_MAX);
        m->feed_count--;
        unsigned wl = 8 - ((m->ucr & UCR_WORD_LENGTH_MASK) >> 5);
        unsigned data = byte & ((1u << wl) - 1u);
        unsigned frame = 0;
        unsigned n = 0;
        bool async = (m->ucr & UCR_START_STOP_1_2) != UCR_START_STOP_0_0;
        if (async)
            n++;
        frame |= data << n;
        n += wl;
        if (m->ucr & UCR_PARITY_ENABLED) {
            unsigned ones = popcount8(data);
            bool p = (m->ucr & UCR_PARITY_EVEN) ? (ones & 1u) : !(ones & 1u);
            frame |= (unsigned)p << n;
            n++;
        }
        if (async) {
            frame |= 1u << n;
            n++;
        }
        m->feed_frame = (uint16_t)frame;
        m->feed_nbits = (uint8_t)n;
        m->feed_idx = 0;
        m->feed_sub = 0;
        m->feed_active = true;
    }
    if (m->feed_active) {
        m->si = bit16(m->feed_frame, m->feed_idx);
        unsigned div = (m->ucr & UCR_CLOCK_DIVIDE_16) ? 16 : 1;
        if (++m->feed_sub >= div) {
            m->feed_sub = 0;
            if (++m->feed_idx >= m->feed_nbits)
                m->feed_active = false;
        }
    }
}

static void rc_edge(rl_mfp *m, bool state)
{
    if (state != m->rc) {
        m->rc = state;
        if (state && (m->rsr & RSR_RCV_ENABLE) && (m->tsr & TSR_OUTPUT_MASK) != TSR_OUTPUT_LOOP) {
            feed_clock(m);
            rx_clock(m, m->si);
        }
    }
}

static void tc_edge(rl_mfp *m, bool state)
{
    if (state != m->tc) {
        m->tc = state;
        if (!state && ((m->tsr & TSR_XMIT_ENABLE) || !(m->tsr & TSR_END_OF_XMIT)))
            tx_clock(m);
        else if (state && (m->rsr & RSR_RCV_ENABLE) && (m->tsr & TSR_OUTPUT_MASK) == TSR_OUTPUT_LOOP)
            rx_clock(m, m->so);
    }
}

static void timer_control(rl_mfp *m, int index, unsigned mode, unsigned div_field)
{
    if (mode == TCR_STOPPED) {
        m->t[index].enabled = false;
    } else if (mode < TCR_EVENT) {
        timer_start(m, index, PRESCALER[div_field]);
    } else if (mode == TCR_EVENT) {
        m->t[index].enabled = false;
    } else {
        m->t[index].enabled = false;
        pulse_width_gate(m, index, m->ti[index] == bit16(m->aer, GPIO_TIMER[index]));
    }
}

static void timer_data(rl_mfp *m, int index, uint8_t data)
{
    m->tdr[index] = data;
    if (!m->t[index].enabled)
        m->tmc[index] = data;
}

uint8_t rl_mfp_peek(const rl_mfp *m, unsigned reg)
{
    switch (reg) {
    case RL_MFP_GPIP:
        return (uint8_t)((m->gpio_input & ~m->ddr) | (m->gpip & m->ddr));
    case RL_MFP_AER:
        return m->aer;
    case RL_MFP_DDR:
        return m->ddr;
    case RL_MFP_IERA:
        return (uint8_t)(m->ier >> 8);
    case RL_MFP_IERB:
        return (uint8_t)m->ier;
    case RL_MFP_IPRA:
        return (uint8_t)(m->ipr >> 8);
    case RL_MFP_IPRB:
        return (uint8_t)m->ipr;
    case RL_MFP_ISRA:
        return (uint8_t)(m->isr >> 8);
    case RL_MFP_ISRB:
        return (uint8_t)m->isr;
    case RL_MFP_IMRA:
        return (uint8_t)(m->imr >> 8);
    case RL_MFP_IMRB:
        return (uint8_t)m->imr;
    case RL_MFP_VR:
        return m->vr;
    case RL_MFP_TACR:
        return m->tacr;
    case RL_MFP_TBCR:
        return m->tbcr;
    case RL_MFP_TCDCR:
        return m->tcdcr;
    case RL_MFP_TADR:
        return m->tmc[TIMER_A];
    case RL_MFP_TBDR:
        return m->tmc[TIMER_B];
    case RL_MFP_TCDR:
        return m->tmc[TIMER_C];
    case RL_MFP_TDDR:
        return m->tmc[TIMER_D];
    case RL_MFP_SCR:
        return m->scr;
    case RL_MFP_UCR:
        return m->ucr;
    case RL_MFP_RSR:
        return m->rsr;
    case RL_MFP_TSR:
        return m->tsr;
    case RL_MFP_UDR:
        return m->receive_buffer;
    default:
        return 0;
    }
}

uint8_t rl_mfp_read(rl_mfp *m, uint64_t ns, unsigned reg)
{
    advance(m, ns);
    switch (reg) {
    case RL_MFP_RSR: {
        uint8_t rsr = m->rsr;
        m->rsr &= (uint8_t)~RSR_OVERRUN_ERROR;
        return rsr;
    }
    case RL_MFP_TSR: {
        uint8_t tsr = m->tsr;
        if (!m->underrun)
            m->tsr &= (uint8_t)~TSR_UNDERRUN_ERROR;
        return tsr;
    }
    case RL_MFP_UDR:
        m->rsr &= (uint8_t)~RSR_BUFFER_FULL;
        if (m->next_rsr != 0) {
            m->rsr |= m->next_rsr;
            m->next_rsr = 0;
            rx_error(m);
        }
        if ((m->rsr & RSR_BREAK) && bit16(m->rframe, 9)) {
            m->rsr &= (uint8_t)~RSR_BREAK;
            rx_error(m);
        }
        return m->receive_buffer;
    default:
        return rl_mfp_peek(m, reg);
    }
}

void rl_mfp_write(rl_mfp *m, uint64_t ns, unsigned reg, uint8_t data)
{
    advance(m, ns);
    switch (reg) {
    case RL_MFP_GPIP:
        m->gpip = data;
        gpio_output(m);
        break;
    case RL_MFP_AER: {
        uint8_t changed = m->aer ^ data;
        m->aer = data;
        for (int i = TIMER_A; i <= TIMER_B; i++) {
            int bit = GPIO_TIMER[i];
            int cr = i ? m->tbcr : m->tacr;
            if ((cr & 0x0f) >= TCR_PULSE_4 && bit16(changed, bit)) {
                bool active = m->ti[i] == bit16(m->aer, bit);
                pulse_width_gate(m, i, active);
                if (!active && (m->ier & INT_MASK_GPIO[bit]))
                    take_interrupt(m, INT_MASK_GPIO[bit]);
            }
        }
        break;
    }
    case RL_MFP_DDR:
        m->ddr = data;
        gpio_output(m);
        break;
    case RL_MFP_IERA:
        m->ier = (uint16_t)((data << 8) | (m->ier & 0xff));
        m->ipr &= m->ier;
        check_interrupts(m);
        break;
    case RL_MFP_IERB:
        m->ier = (uint16_t)((m->ier & 0xff00) | data);
        m->ipr &= m->ier;
        check_interrupts(m);
        break;
    case RL_MFP_IPRA:
        m->ipr &= (uint16_t)((data << 8) | (m->ipr & 0xff));
        check_interrupts(m);
        break;
    case RL_MFP_IPRB:
        m->ipr &= (uint16_t)((m->ipr & 0xff00) | data);
        check_interrupts(m);
        break;
    case RL_MFP_ISRA:
        m->isr &= (uint16_t)((data << 8) | (m->isr & 0xff));
        break;
    case RL_MFP_ISRB:
        m->isr &= (uint16_t)((m->isr & 0xff00) | data);
        break;
    case RL_MFP_IMRA:
        m->imr = (uint16_t)((data << 8) | (m->imr & 0xff));
        m->isr &= m->imr;
        check_interrupts(m);
        break;
    case RL_MFP_IMRB:
        m->imr = (uint16_t)((m->imr & 0xff00) | data);
        m->isr &= m->imr;
        check_interrupts(m);
        break;
    case RL_MFP_VR:
        m->vr = data & 0xf8;
        if (!(m->vr & RL_MFP_VR_S))
            m->isr = 0;
        break;
    case RL_MFP_TACR:
        m->tacr = data & 0x1f;
        timer_control(m, TIMER_A, m->tacr & 0x0f, m->tacr & 0x07);
        if (m->tacr & TCR_RESET) {
            m->to[TIMER_A] = 0;
            timer_out(m, TIMER_A);
        }
        break;
    case RL_MFP_TBCR:
        m->tbcr = data & 0x1f;
        timer_control(m, TIMER_B, m->tbcr & 0x0f, m->tbcr & 0x07);
        if (m->tbcr & TCR_RESET) {
            m->to[TIMER_B] = 0;
            timer_out(m, TIMER_B);
        }
        break;
    case RL_MFP_TCDCR:
        m->tcdcr = data & 0x77;
        if ((m->tcdcr & 0x07) == 0)
            m->t[TIMER_D].enabled = false;
        else
            timer_start(m, TIMER_D, PRESCALER[m->tcdcr & 0x07]);
        if (((m->tcdcr >> 4) & 0x07) == 0)
            m->t[TIMER_C].enabled = false;
        else
            timer_start(m, TIMER_C, PRESCALER[(m->tcdcr >> 4) & 0x07]);
        break;
    case RL_MFP_TADR:
        timer_data(m, TIMER_A, data);
        break;
    case RL_MFP_TBDR:
        timer_data(m, TIMER_B, data);
        break;
    case RL_MFP_TCDR:
        timer_data(m, TIMER_C, data);
        break;
    case RL_MFP_TDDR:
        timer_data(m, TIMER_D, data);
        break;
    case RL_MFP_SCR:
        m->scr = data;
        m->scr_parity = popcount8(data) & 1u;
        break;
    case RL_MFP_UCR:
        m->ucr = data;
        break;
    case RL_MFP_RSR:
        if ((data & RSR_RCV_ENABLE) == 0) {
            m->rsr = 0;
        } else {
            m->rsr |= RSR_RCV_ENABLE;
            if (data & RSR_SYNC_STRIP_ENABLE)
                m->rsr |= RSR_SYNC_STRIP_ENABLE;
            else
                m->rsr &= (uint8_t)~RSR_SYNC_STRIP_ENABLE;
            if ((m->ucr & UCR_START_STOP_1_2) == UCR_START_STOP_0_0) {
                if (data & RSR_FOUND_SEARCH)
                    m->rsr |= RSR_FOUND_SEARCH;
                else
                    m->rsr &= (uint8_t)~RSR_FOUND_SEARCH;
            }
        }
        break;
    case RL_MFP_TSR:
        m->tsr = (m->tsr & (TSR_BUFFER_EMPTY | TSR_UNDERRUN_ERROR | TSR_END_OF_XMIT)) |
                 (data & ~(TSR_BUFFER_EMPTY | TSR_UNDERRUN_ERROR | TSR_END_OF_XMIT));
        if ((data & TSR_XMIT_ENABLE) == 0) {
            m->tsr &= (uint8_t)~TSR_UNDERRUN_ERROR;
            m->underrun = false;
            if (m->tbits == 0)
                set_so(m, (m->tsr & TSR_OUTPUT_MASK) != TSR_OUTPUT_LOW);
        } else {
            m->tsr &= (uint8_t)~TSR_END_OF_XMIT;
        }
        break;
    case RL_MFP_UDR:
        m->transmit_buffer = data;
        m->tsr &= (uint8_t)~TSR_BUFFER_EMPTY;
        break;
    default:
        break;
    }
}

uint8_t rl_mfp_iack(rl_mfp *m, uint64_t ns)
{
    advance(m, ns);
    for (int ch = 15; ch >= 0; ch--) {
        if (bit16(m->imr, ch) && bit16(m->ipr, ch)) {
            if (m->vr & RL_MFP_VR_S)
                m->isr |= (uint16_t)(1u << ch);
            m->ipr &= (uint16_t)~(1u << ch);
            check_interrupts(m);
            return (uint8_t)((m->vr & 0xf0) | ch);
        }
    }
    if (m->hk.iack_chain)
        return m->hk.iack_chain(m->hk.user, ns);
    return 0x18;
}

void rl_mfp_gpio_w(rl_mfp *m, uint64_t ns, unsigned pin, bool level)
{
    if (pin > 7)
        return;
    advance(m, ns);
    gpio_input(m, (int)pin, level);
}

void rl_mfp_tai_w(rl_mfp *m, uint64_t ns, bool level)
{
    advance(m, ns);
    timer_input(m, TIMER_A, level);
}

void rl_mfp_tbi_w(rl_mfp *m, uint64_t ns, bool level)
{
    advance(m, ns);
    timer_input(m, TIMER_B, level);
}

void rl_mfp_si_w(rl_mfp *m, uint64_t ns, bool level)
{
    advance(m, ns);
    m->si = level;
}

void rl_mfp_rc_w(rl_mfp *m, uint64_t ns, bool level)
{
    advance(m, ns);
    rc_edge(m, level);
}

void rl_mfp_tc_w(rl_mfp *m, uint64_t ns, bool level)
{
    advance(m, ns);
    tc_edge(m, level);
}

bool rl_mfp_si_byte(rl_mfp *m, uint8_t value)
{
    if (m->feed_count >= FEED_MAX)
        return false;
    m->feed_fifo[(m->feed_head + m->feed_count) % FEED_MAX] = value;
    m->feed_count++;
    return true;
}

void rl_mfp_run(rl_mfp *m, uint64_t ns) { advance(m, ns); }

uint64_t rl_mfp_next_event(rl_mfp *m, uint64_t ns)
{
    advance(m, ns);
    uint64_t best = NEVER;
    for (int i = 0; i < 4; i++) {
        const mfp_timer *t = &m->t[i];
        if (!t->enabled)
            continue;
        uint64_t fires = m->tmc[i] == 0 ? 256 : m->tmc[i];
        uint64_t extra = (t->acc + (fires - 1) * (uint64_t)t->div * NS_PER_S) / m->clock;
        uint64_t at = t->next + extra;
        if (at < best)
            best = at;
    }
    return best;
}

bool rl_mfp_irq(const rl_mfp *m) { return m->irq; }

bool rl_mfp_so(const rl_mfp *m) { return m->so; }

void rl_mfp_set_hooks(rl_mfp *m, const rl_mfp_hooks *hooks)
{
    if (hooks)
        m->hk = *hooks;
    else
        memset(&m->hk, 0, sizeof m->hk);
}

void rl_mfp_set_tdo_usart_clock(rl_mfp *m, bool on) { m->tdo_clocks = on; }

void rl_mfp_reset(rl_mfp *m, uint64_t ns)
{
    for (int i = 0; i < 4; i++)
        m->t[i].enabled = false;
    m->now = ns;
    m->rsr = 0;
    m->tsr = TSR_BUFFER_EMPTY;
    m->underrun = false;
    m->rclk = 0;
    m->tclk = 0;
    m->ipr = m->imr = 0;
    m->tacr = m->tbcr = 0;
    m->rframe = 0x100;
    m->next_rsr = 0;
    m->feed_count = 0;
    m->feed_head = 0;
    m->feed_active = false;
    memset(m->tmc, 0, sizeof m->tmc);
    memset(m->to, 0, sizeof m->to);

    static const uint8_t zero_regs[] = {RL_MFP_GPIP, RL_MFP_AER,  RL_MFP_DDR,  RL_MFP_IERA, RL_MFP_IERB,
                                        RL_MFP_IPRA, RL_MFP_IPRB, RL_MFP_ISRA, RL_MFP_ISRB, RL_MFP_IMRA,
                                        RL_MFP_IMRB, RL_MFP_VR,   RL_MFP_TACR, RL_MFP_TBCR, RL_MFP_TCDCR,
                                        RL_MFP_SCR,  RL_MFP_UCR};
    for (size_t i = 0; i < sizeof zero_regs; i++)
        rl_mfp_write(m, ns, zero_regs[i], 0);
    set_so(m, true);
    check_interrupts(m);
}

rl_mfp *rl_mfp_new(uint32_t timer_clock_hz)
{
    if (timer_clock_hz == 0 || timer_clock_hz > MAX_CLOCK_HZ)
        return NULL;
    rl_mfp *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    m->clock = timer_clock_hz;
    m->gpio_output = 0xff;
    m->si_scan = 0xff;
    m->rc = true;
    m->si = true;
    m->last_si = true;
    m->tc = true;
    rl_mfp_reset(m, 0);
    return m;
}

void rl_mfp_free(rl_mfp *m) { free(m); }

typedef struct {
    uint8_t *p;
    size_t n;
    bool load;
    bool ok;
    size_t len;
} ser;

static void ser_bytes(ser *s, void *v, size_t k)
{
    if (s->p && s->len + k <= s->n) {
        if (s->load)
            memcpy(v, s->p + s->len, k);
        else
            memcpy(s->p + s->len, v, k);
    } else if (s->p) {
        s->ok = false;
    }
    s->len += k;
}

static void ser_u8(ser *s, uint8_t *v) { ser_bytes(s, v, 1); }

static void ser_bool(ser *s, bool *v)
{
    uint8_t b = *v;
    ser_u8(s, &b);
    if (s->load)
        *v = b != 0;
}

static void ser_u16(ser *s, uint16_t *v)
{
    uint8_t b[2] = {(uint8_t)*v, (uint8_t)(*v >> 8)};
    ser_bytes(s, b, 2);
    if (s->load)
        *v = (uint16_t)(b[0] | b[1] << 8);
}

static void ser_u32(ser *s, uint32_t *v)
{
    uint8_t b[4];
    for (int i = 0; i < 4; i++)
        b[i] = (uint8_t)(*v >> (8 * i));
    ser_bytes(s, b, 4);
    if (s->load) {
        *v = 0;
        for (int i = 0; i < 4; i++)
            *v |= (uint32_t)b[i] << (8 * i);
    }
}

static void ser_u64(ser *s, uint64_t *v)
{
    uint8_t b[8];
    for (int i = 0; i < 8; i++)
        b[i] = (uint8_t)(*v >> (8 * i));
    ser_bytes(s, b, 8);
    if (s->load) {
        *v = 0;
        for (int i = 0; i < 8; i++)
            *v |= (uint64_t)b[i] << (8 * i);
    }
}

static void ser_state(ser *s, rl_mfp *m)
{
    uint32_t magic = STATE_MAGIC, version = STATE_VERSION, clock = m->clock;
    ser_u32(s, &magic);
    ser_u32(s, &version);
    ser_u32(s, &clock);
    if (s->load && (magic != STATE_MAGIC || version != STATE_VERSION || clock != m->clock))
        s->ok = false;
    ser_u64(s, &m->now);
    ser_bool(s, &m->tdo_clocks);
    ser_bool(s, &m->irq);
    ser_u8(s, &m->gpip);
    ser_u8(s, &m->aer);
    ser_u8(s, &m->ddr);
    ser_u16(s, &m->ier);
    ser_u16(s, &m->ipr);
    ser_u16(s, &m->isr);
    ser_u16(s, &m->imr);
    ser_u8(s, &m->vr);
    ser_u8(s, &m->tacr);
    ser_u8(s, &m->tbcr);
    ser_u8(s, &m->tcdcr);
    ser_u8(s, &m->scr);
    ser_bool(s, &m->scr_parity);
    ser_u8(s, &m->ucr);
    ser_u8(s, &m->tsr);
    ser_u8(s, &m->rsr);
    ser_u8(s, &m->transmit_buffer);
    ser_u8(s, &m->receive_buffer);
    ser_u8(s, &m->gpio_input);
    ser_u8(s, &m->gpio_output);
    for (int i = 0; i < 4; i++) {
        ser_u8(s, &m->tdr[i]);
        ser_u8(s, &m->tmc[i]);
        ser_u8(s, &m->ti[i]);
        ser_u8(s, &m->to[i]);
        ser_bool(s, &m->t[i].enabled);
        ser_u32(s, &m->t[i].div);
        ser_u64(s, &m->t[i].next);
        ser_u64(s, &m->t[i].acc);
    }
    ser_u16(s, &m->rframe);
    ser_u8(s, &m->rclk);
    ser_u8(s, &m->rbits);
    ser_u8(s, &m->si_scan);
    ser_u8(s, &m->next_rsr);
    ser_bool(s, &m->rc);
    ser_bool(s, &m->si);
    ser_bool(s, &m->last_si);
    ser_bool(s, &m->rparity);
    ser_u16(s, &m->osr);
    ser_u8(s, &m->tclk);
    ser_u8(s, &m->tbits);
    ser_bool(s, &m->tc);
    ser_bool(s, &m->so);
    ser_bool(s, &m->tparity);
    ser_bool(s, &m->underrun);
    ser_bytes(s, m->feed_fifo, FEED_MAX);
    ser_u8(s, &m->feed_count);
    ser_u8(s, &m->feed_head);
    ser_bool(s, &m->feed_active);
    ser_u16(s, &m->feed_frame);
    ser_u8(s, &m->feed_nbits);
    ser_u8(s, &m->feed_idx);
    ser_u8(s, &m->feed_sub);
}

size_t rl_mfp_state_size(void)
{
    rl_mfp probe;
    memset(&probe, 0, sizeof probe);
    probe.clock = 1;
    ser s = {NULL, 0, false, true, 0};
    ser_state(&s, &probe);
    return s.len;
}

void rl_mfp_save(const rl_mfp *m, uint8_t *out)
{
    rl_mfp copy = *m;
    ser s = {out, rl_mfp_state_size(), false, true, 0};
    ser_state(&s, &copy);
}

bool rl_mfp_load(rl_mfp *m, const uint8_t *in, size_t len)
{
    if (len != rl_mfp_state_size())
        return false;
    rl_mfp copy = *m;
    ser s = {(uint8_t *)(uintptr_t)in, len, true, true, 0};
    ser_state(&s, &copy);
    if (!s.ok || copy.feed_count > FEED_MAX || copy.feed_head >= FEED_MAX)
        return false;
    *m = copy;
    return true;
}
