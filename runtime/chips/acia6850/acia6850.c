/**
 * @file acia6850.c
 * @brief MC6850 ACIA, a C port of MAME's acia6850
 * (src/devices/machine/6850acia.cpp, smf, BSD-3-Clause, see NOTICE). The
 * baud clock of the original's RxC and TxC pins is generated here as edges
 * at exact times (the half period is carried as a remainder in clock
 * units, never rounded per period) and run in time order.
 */
#include "acia6850.h"

#include <stdlib.h>
#include <string.h>

#define NEVER UINT64_MAX
#define NS_PER_S 1000000000ull
#define MAX_CLOCK_HZ 100000000u
#define SKIP_CHUNK_NS 1000000000ull
#define FEED_MAX 16
#define STATE_MAGIC 0x41434941u
#define STATE_VERSION 1u

enum { STATE_START, STATE_DATA, STATE_STOP };
enum { PARITY_NONE, PARITY_ODD, PARITY_EVEN };
enum { DCD_IRQ_NONE, DCD_IRQ_READ_DATA, DCD_IRQ_READ_STATUS };

static const int COUNTER_DIVIDE[4] = {1, 16, 64, 0};
static const int WORD_SELECT[8][3] = {{7, PARITY_EVEN, 2}, {7, PARITY_ODD, 2}, {7, PARITY_EVEN, 1},
                                      {7, PARITY_ODD, 1},  {8, PARITY_NONE, 2}, {8, PARITY_NONE, 1},
                                      {8, PARITY_EVEN, 1}, {8, PARITY_ODD, 1}};
static const int TX_CONTROL[4][3] = {{0, 0, 0}, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}};

struct rl_acia {
    uint32_t clock;
    rl_acia_hooks hk;
    uint64_t now;
    uint64_t next_edge;
    uint64_t acc;
    bool next_rising;

    uint8_t status, tdr, rdr;
    bool first_master_reset;
    int dcd_irq_pending;
    bool overrun_pending;
    int divide, bits, stopbits, parity, brk;
    int rts, dcd, irq;
    int txc, txd, tx_state, tx_bits, tx_shift, tx_parity, tx_counter, tx_irq_enable;
    int rxc, rxd, rx_state;
    bool rx_wait_mark;
    int rx_bits, rx_shift, rx_parity, rx_counter, rx_irq_enable;

    uint8_t feed_fifo[FEED_MAX];
    uint8_t feed_count, feed_head;
    bool feed_active;
    uint16_t feed_frame;
    uint8_t feed_nbits, feed_idx, feed_sub;
};

static void output_txd(rl_acia *a, int txd)
{
    if (a->txd != txd) {
        a->txd = txd;
        if (a->hk.txd)
            a->hk.txd(a->hk.user, a->now, txd != 0);
    }
}

static void output_rts(rl_acia *a, int rts)
{
    if (a->rts != rts) {
        a->rts = rts;
        if (a->hk.rts)
            a->hk.rts(a->hk.user, a->now, rts != 0);
    }
}

static void output_irq(rl_acia *a, int irq)
{
    if (a->irq != irq) {
        a->irq = irq;
        if (irq)
            a->status &= (uint8_t)~RL_ACIA_SR_IRQ;
        else
            a->status |= RL_ACIA_SR_IRQ;
        if (a->hk.irq)
            a->hk.irq(a->hk.user, a->now, !irq);
    }
}

static int calculate_txirq(const rl_acia *a)
{
    return !(a->tx_irq_enable && a->divide && (a->status & RL_ACIA_SR_TDRE) && !(a->status & RL_ACIA_SR_CTS));
}

static int calculate_rxirq(const rl_acia *a)
{
    return !(a->rx_irq_enable && a->divide &&
             ((a->status & RL_ACIA_SR_RDRF) || a->dcd_irq_pending != DCD_IRQ_NONE));
}

static void update_irq(rl_acia *a) { output_irq(a, calculate_txirq(a) && calculate_rxirq(a)); }

static void feed_clock(rl_acia *a)
{
    if (!a->feed_active && a->feed_count) {
        uint8_t byte = a->feed_fifo[a->feed_head];
        a->feed_head = (uint8_t)((a->feed_head + 1) % FEED_MAX);
        a->feed_count--;
        unsigned data = byte & ((1u << a->bits) - 1u);
        unsigned frame = 0, n = 1, ones = 0;
        for (int i = 0; i < a->bits; i++)
            ones += (data >> i) & 1u;
        frame |= data << n;
        n += (unsigned)a->bits;
        if (a->parity != PARITY_NONE) {
            bool p = a->parity == PARITY_EVEN ? (ones & 1u) : !(ones & 1u);
            frame |= (unsigned)p << n;
            n++;
        }
        frame |= 1u << n;
        n++;
        a->feed_frame = (uint16_t)frame;
        a->feed_nbits = (uint8_t)n;
        a->feed_idx = 0;
        a->feed_sub = 0;
        a->feed_active = true;
    }
    if (a->feed_active) {
        a->rxd = (a->feed_frame >> a->feed_idx) & 1;
        if (++a->feed_sub >= a->divide) {
            a->feed_sub = 0;
            if (++a->feed_idx >= a->feed_nbits)
                a->feed_active = false;
        }
    }
}

static void rxc_edge(rl_acia *a, bool state)
{
    if (a->rxc == state)
        return;
    a->rxc = state;
    if (!state || a->divide <= 0)
        return;
    feed_clock(a);
    if (a->dcd) {
        if (!(a->status & RL_ACIA_SR_DCD)) {
            a->status |= RL_ACIA_SR_DCD;
            a->dcd_irq_pending = DCD_IRQ_READ_STATUS;
        }
        a->rx_state = STATE_START;
        a->rx_counter = 0;
    } else {
        if (a->dcd_irq_pending == DCD_IRQ_NONE)
            a->status &= (uint8_t)~RL_ACIA_SR_DCD;

        a->rx_counter++;

        switch (a->rx_state) {
        case STATE_START:
            if (a->rx_wait_mark) {
                if (a->rxd)
                    a->rx_wait_mark = false;
                a->rx_counter = 0;
            } else if (a->rxd == 0) {
                if (a->rx_counter >= a->divide / 2) {
                    a->rx_state = STATE_DATA;
                    a->rx_counter = 0;
                    a->rx_shift = 0;
                    a->rx_parity = 0;
                    a->rx_bits = 0;
                }
            } else {
                a->rx_counter = 0;
            }
            break;

        case STATE_DATA:
            if (a->rx_counter == a->divide) {
                a->rx_counter = 0;
                if (a->rxd)
                    a->rx_shift |= 1 << a->rx_bits;
                a->rx_bits++;
                a->rx_parity ^= a->rxd;

                if ((a->rx_bits == a->bits && a->parity == PARITY_NONE) ||
                    (a->rx_bits == (a->bits + 1) && a->parity != PARITY_NONE)) {
                    if (a->status & RL_ACIA_SR_RDRF) {
                        a->overrun_pending = true;
                    } else {
                        if (a->parity == PARITY_ODD)
                            a->rx_parity = !a->rx_parity;
                        if (a->parity != PARITY_NONE && a->rx_parity)
                            a->status |= RL_ACIA_SR_PE;
                        else
                            a->status &= (uint8_t)~RL_ACIA_SR_PE;
                        a->rdr = (uint8_t)a->rx_shift;
                        if (a->bits == 7 && a->parity != PARITY_NONE)
                            a->rdr &= 0x7f;
                        a->status |= RL_ACIA_SR_RDRF;
                    }
                    a->rx_state = STATE_STOP;
                }
            }
            break;

        case STATE_STOP:
            if (a->rx_counter == a->divide) {
                a->rx_counter = 0;
                if (!a->rxd) {
                    a->status |= RL_ACIA_SR_FE;
                    a->rx_wait_mark = true;
                } else {
                    a->status &= (uint8_t)~RL_ACIA_SR_FE;
                }
                a->rx_state = STATE_START;
            }
            break;
        }
    }
    update_irq(a);
}

static void txc_edge(rl_acia *a, bool state)
{
    if (a->txc == state)
        return;
    a->txc = state;
    if (state)
        return;
    if (a->divide > 0) {
        a->tx_counter++;

        switch (a->tx_state) {
        case STATE_START:
            a->tx_counter = 0;
            if (!(a->status & RL_ACIA_SR_TDRE) && !(a->status & RL_ACIA_SR_CTS)) {
                a->tx_state = STATE_DATA;
                a->tx_shift = a->tdr;
                a->tx_bits = 0;
                a->tx_parity = 0;
                a->status |= RL_ACIA_SR_TDRE;
                output_txd(a, 0);
                if (a->hk.tx_byte)
                    a->hk.tx_byte(a->hk.user, a->now, a->tdr);
            } else {
                output_txd(a, !a->brk);
            }
            break;

        case STATE_DATA:
            if (a->tx_counter == a->divide) {
                a->tx_counter = 0;
                if (a->tx_bits < a->bits) {
                    output_txd(a, (a->tx_shift >> a->tx_bits) & 1);
                    a->tx_bits++;
                    a->tx_parity ^= a->txd;
                } else if (a->tx_bits == a->bits && a->parity != PARITY_NONE) {
                    a->tx_bits++;
                    if (a->parity == PARITY_ODD)
                        a->tx_parity = !a->tx_parity;
                    output_txd(a, a->tx_parity);
                } else {
                    a->tx_state = STATE_STOP;
                    a->tx_bits = 0;
                    output_txd(a, 1);
                }
            }
            break;

        case STATE_STOP:
            if (a->tx_counter == a->divide) {
                a->tx_counter = 0;
                a->tx_bits++;
                if (a->tx_bits == a->stopbits)
                    a->tx_state = STATE_START;
            }
            break;
        }
    }
    update_irq(a);
}

static void edge_step(rl_acia *a)
{
    a->acc += NS_PER_S;
    a->next_edge += a->acc / (2ull * a->clock);
    a->acc %= 2ull * a->clock;
    a->next_rising = !a->next_rising;
}

static bool tx_idle(const rl_acia *a)
{
    if (a->divide <= 0)
        return true;
    return a->tx_state == STATE_START && (a->status & RL_ACIA_SR_TDRE ? true : (a->status & RL_ACIA_SR_CTS) != 0) &&
           a->txd == !a->brk;
}

static bool rx_idle(const rl_acia *a)
{
    if (a->divide <= 0)
        return true;
    if (a->feed_active || a->feed_count)
        return false;
    if (a->dcd)
        return (a->status & RL_ACIA_SR_DCD) && a->rx_state == STATE_START && a->rx_counter == 0;
    return a->rx_state == STATE_START && !a->rx_wait_mark && a->rxd && a->rx_counter == 0 &&
           (!(a->status & RL_ACIA_SR_DCD) || a->dcd_irq_pending != DCD_IRQ_NONE);
}

static void advance(rl_acia *a, uint64_t ns)
{
    if (ns < a->now)
        ns = a->now;
    if (a->clock) {
        while (a->next_edge <= ns) {
            if (tx_idle(a) && rx_idle(a)) {
                uint64_t diff = ns - a->next_edge;
                if (diff > SKIP_CHUNK_NS)
                    diff = SKIP_CHUNK_NS;
                uint64_t k = diff * 2ull * a->clock / NS_PER_S;
                if (k >= 2) {
                    k &= ~1ull;
                    uint64_t total = a->acc + k * NS_PER_S;
                    a->next_edge += total / (2ull * a->clock);
                    a->acc = total % (2ull * a->clock);
                    a->now = a->next_edge;
                    continue;
                }
            }
            a->now = a->next_edge;
            bool rising = a->next_rising;
            edge_step(a);
            if (rising) {
                rxc_edge(a, true);
                txc_edge(a, true);
            } else {
                rxc_edge(a, false);
                txc_edge(a, false);
            }
        }
    }
    a->now = ns;
}

void rl_acia_control_w(rl_acia *a, uint64_t ns, uint8_t data)
{
    advance(a, ns);
    a->divide = COUNTER_DIVIDE[data & 3];
    int ws = (data >> 2) & 7;
    a->bits = WORD_SELECT[ws][0];
    a->parity = WORD_SELECT[ws][1];
    a->stopbits = WORD_SELECT[ws][2];
    int tc = (data >> 5) & 3;
    int rts = TX_CONTROL[tc][0];
    a->brk = TX_CONTROL[tc][1];
    a->tx_irq_enable = TX_CONTROL[tc][2];
    a->rx_irq_enable = (data >> 7) & 1;

    if (a->divide == 0) {
        if (a->first_master_reset) {
            rts = 1;
            a->first_master_reset = false;
        }
        a->dcd_irq_pending = DCD_IRQ_NONE;
        a->overrun_pending = false;
        a->rx_state = STATE_START;
        a->rx_counter = 0;
        a->rx_wait_mark = false;
        a->feed_active = false;
        a->tx_state = STATE_START;
        output_txd(a, 1);
        a->status |= RL_ACIA_SR_TDRE;
        a->status &= RL_ACIA_SR_CTS | RL_ACIA_SR_TDRE;
        if (a->dcd)
            a->status |= RL_ACIA_SR_DCD;
    }
    output_rts(a, rts);
    update_irq(a);
}

uint8_t rl_acia_peek_status(const rl_acia *a)
{
    uint8_t status = a->status;
    if (a->divide == 0 || (status & RL_ACIA_SR_CTS))
        status &= (uint8_t)~RL_ACIA_SR_TDRE;
    return status;
}

uint8_t rl_acia_peek_data(const rl_acia *a) { return a->rdr; }

uint8_t rl_acia_status_r(rl_acia *a, uint64_t ns)
{
    advance(a, ns);
    uint8_t status = rl_acia_peek_status(a);
    if (a->dcd_irq_pending == DCD_IRQ_READ_STATUS)
        a->dcd_irq_pending = DCD_IRQ_READ_DATA;
    return status;
}

void rl_acia_data_w(rl_acia *a, uint64_t ns, uint8_t data)
{
    advance(a, ns);
    if (a->divide != 0) {
        a->tdr = data;
        a->status &= (uint8_t)~RL_ACIA_SR_TDRE;
    }
    update_irq(a);
}

uint8_t rl_acia_data_r(rl_acia *a, uint64_t ns)
{
    advance(a, ns);
    if (a->overrun_pending) {
        a->status |= RL_ACIA_SR_OVRN;
        a->overrun_pending = false;
    } else {
        a->status &= (uint8_t) ~(RL_ACIA_SR_OVRN | RL_ACIA_SR_RDRF);
    }
    if (a->dcd_irq_pending == DCD_IRQ_READ_DATA)
        a->dcd_irq_pending = DCD_IRQ_NONE;
    update_irq(a);
    return a->rdr;
}

void rl_acia_write(rl_acia *a, uint64_t ns, unsigned reg, uint8_t value)
{
    if (reg & 1)
        rl_acia_data_w(a, ns, value);
    else
        rl_acia_control_w(a, ns, value);
}

uint8_t rl_acia_read(rl_acia *a, uint64_t ns, unsigned reg)
{
    return (reg & 1) ? rl_acia_data_r(a, ns) : rl_acia_status_r(a, ns);
}

void rl_acia_cts_w(rl_acia *a, uint64_t ns, bool level)
{
    advance(a, ns);
    if (level)
        a->status |= RL_ACIA_SR_CTS;
    else
        a->status &= (uint8_t)~RL_ACIA_SR_CTS;
}

void rl_acia_dcd_w(rl_acia *a, uint64_t ns, bool level)
{
    advance(a, ns);
    a->dcd = level;
}

void rl_acia_rxd_w(rl_acia *a, uint64_t ns, bool level)
{
    advance(a, ns);
    a->rxd = level;
}

void rl_acia_rxc_w(rl_acia *a, uint64_t ns, bool level)
{
    advance(a, ns);
    rxc_edge(a, level);
}

void rl_acia_txc_w(rl_acia *a, uint64_t ns, bool level)
{
    advance(a, ns);
    txc_edge(a, level);
}

bool rl_acia_rx_byte(rl_acia *a, uint8_t value)
{
    if (a->feed_count >= FEED_MAX)
        return false;
    a->feed_fifo[(a->feed_head + a->feed_count) % FEED_MAX] = value;
    a->feed_count++;
    return true;
}

void rl_acia_run(rl_acia *a, uint64_t ns) { advance(a, ns); }

static uint64_t edge_ahead(const rl_acia *a, uint64_t e)
{
    return a->next_edge + (a->acc + (e - 1) * NS_PER_S) / (2ull * a->clock);
}

static uint64_t nth_edge(const rl_acia *a, bool rising, uint64_t j)
{
    uint64_t e = (a->next_rising == rising) ? 2 * j - 1 : 2 * j;
    return edge_ahead(a, e);
}

uint64_t rl_acia_next_event(rl_acia *a, uint64_t ns)
{
    advance(a, ns);
    if (!a->clock || a->divide <= 0)
        return NEVER;
    uint64_t best = NEVER;
    if (!tx_idle(a)) {
        uint64_t j = 1;
        if (a->tx_state != STATE_START && a->divide > a->tx_counter)
            j = (uint64_t)(a->divide - a->tx_counter);
        best = nth_edge(a, false, j);
    }
    if (!rx_idle(a)) {
        uint64_t j = 1;
        if (a->rx_state != STATE_START && !a->dcd && !a->feed_active && a->divide > a->rx_counter)
            j = (uint64_t)(a->divide - a->rx_counter);
        uint64_t t = nth_edge(a, true, j);
        if (t < best)
            best = t;
    }
    return best;
}

bool rl_acia_irq(const rl_acia *a) { return !a->irq; }

bool rl_acia_txd(const rl_acia *a) { return a->txd != 0; }

bool rl_acia_rts(const rl_acia *a) { return a->rts != 0; }

void rl_acia_set_hooks(rl_acia *a, const rl_acia_hooks *hooks)
{
    if (hooks)
        a->hk = *hooks;
    else
        memset(&a->hk, 0, sizeof a->hk);
}

void rl_acia_set_clock(rl_acia *a, uint64_t ns, uint32_t clock_hz)
{
    advance(a, ns);
    if (clock_hz > MAX_CLOCK_HZ)
        return;
    a->clock = clock_hz;
    a->acc = 0;
    a->next_edge = a->now;
    a->next_rising = true;
    if (clock_hz)
        edge_step(a);
    a->next_rising = true;
}

void rl_acia_reset(rl_acia *a, uint64_t ns)
{
    uint32_t clock = a->clock;
    rl_acia_hooks hk = a->hk;
    memset(a, 0, sizeof *a);
    a->hk = hk;
    a->now = ns;
    a->status = RL_ACIA_SR_TDRE;
    a->first_master_reset = true;
    a->rxd = 1;
    a->rts = 0;
    a->txd = 0;
    a->irq = 0;
    rl_acia_set_clock(a, ns, clock);
    output_txd(a, 1);
    output_rts(a, 1);
    output_irq(a, 1);
}

rl_acia *rl_acia_new(uint32_t clock_hz)
{
    if (clock_hz > MAX_CLOCK_HZ)
        return NULL;
    rl_acia *a = calloc(1, sizeof *a);
    if (!a)
        return NULL;
    a->clock = clock_hz;
    rl_acia_reset(a, 0);
    return a;
}

void rl_acia_free(rl_acia *a) { free(a); }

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

static void ser_u32(ser *s, uint32_t *v)
{
    uint64_t w = *v;
    ser_u64(s, &w);
    if (s->load)
        *v = (uint32_t)w;
}

static void ser_int(ser *s, int *v)
{
    uint64_t w = (uint64_t)(int64_t)*v;
    ser_u64(s, &w);
    if (s->load)
        *v = (int)(int64_t)w;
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
    uint32_t w = *v;
    ser_u32(s, &w);
    if (s->load)
        *v = (uint16_t)w;
}

static void ser_state(ser *s, rl_acia *a)
{
    uint32_t magic = STATE_MAGIC, version = STATE_VERSION, clock = a->clock;
    ser_u32(s, &magic);
    ser_u32(s, &version);
    ser_u32(s, &clock);
    if (s->load && (magic != STATE_MAGIC || version != STATE_VERSION || clock != a->clock))
        s->ok = false;
    ser_u64(s, &a->now);
    ser_u64(s, &a->next_edge);
    ser_u64(s, &a->acc);
    ser_bool(s, &a->next_rising);
    ser_u8(s, &a->status);
    ser_u8(s, &a->tdr);
    ser_u8(s, &a->rdr);
    ser_bool(s, &a->first_master_reset);
    ser_int(s, &a->dcd_irq_pending);
    ser_bool(s, &a->overrun_pending);
    ser_int(s, &a->divide);
    ser_int(s, &a->bits);
    ser_int(s, &a->stopbits);
    ser_int(s, &a->parity);
    ser_int(s, &a->brk);
    ser_int(s, &a->rts);
    ser_int(s, &a->dcd);
    ser_int(s, &a->irq);
    ser_int(s, &a->txc);
    ser_int(s, &a->txd);
    ser_int(s, &a->tx_state);
    ser_int(s, &a->tx_bits);
    ser_int(s, &a->tx_shift);
    ser_int(s, &a->tx_parity);
    ser_int(s, &a->tx_counter);
    ser_int(s, &a->tx_irq_enable);
    ser_int(s, &a->rxc);
    ser_int(s, &a->rxd);
    ser_int(s, &a->rx_state);
    ser_bool(s, &a->rx_wait_mark);
    ser_int(s, &a->rx_bits);
    ser_int(s, &a->rx_shift);
    ser_int(s, &a->rx_parity);
    ser_int(s, &a->rx_counter);
    ser_int(s, &a->rx_irq_enable);
    ser_bytes(s, a->feed_fifo, FEED_MAX);
    ser_u8(s, &a->feed_count);
    ser_u8(s, &a->feed_head);
    ser_bool(s, &a->feed_active);
    ser_u16(s, &a->feed_frame);
    ser_u8(s, &a->feed_nbits);
    ser_u8(s, &a->feed_idx);
    ser_u8(s, &a->feed_sub);
}

size_t rl_acia_state_size(void)
{
    rl_acia probe;
    memset(&probe, 0, sizeof probe);
    ser s = {NULL, 0, false, true, 0};
    ser_state(&s, &probe);
    return s.len;
}

void rl_acia_save(const rl_acia *a, uint8_t *out)
{
    rl_acia copy = *a;
    ser s = {out, rl_acia_state_size(), false, true, 0};
    ser_state(&s, &copy);
}

bool rl_acia_load(rl_acia *a, const uint8_t *in, size_t len)
{
    if (len != rl_acia_state_size())
        return false;
    rl_acia copy = *a;
    ser s = {(uint8_t *)(uintptr_t)in, len, true, true, 0};
    ser_state(&s, &copy);
    if (!s.ok || copy.feed_count > FEED_MAX || copy.feed_head >= FEED_MAX || copy.tx_state < 0 ||
        copy.tx_state > STATE_STOP || copy.rx_state < 0 || copy.rx_state > STATE_STOP || copy.divide < 0 ||
        copy.divide > 64 || copy.feed_idx > 12 || copy.bits < 0 || copy.bits > 8)
        return false;
    *a = copy;
    return true;
}
