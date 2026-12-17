/**
 * @file sio.c
 * @brief SIO0 (0x1F801040 to 0x1F80104F) and what it talks to: a digital
 * pad and a memory card on each of the two ports (psx-spx "Serial
 * Interfaces (SIO)", "Controllers - Communication Sequence", "Memory Card
 * Read/Write Commands").
 *
 * Sources: psx-spx where it states a behavior (the register bits, the
 * 8-byte RX FIFO and its empty reads, bit time, the /ACK line in SR bit 7,
 * the memory card's late /ACK after the 7th byte of a read, the card's
 * commands and FLAG byte); the check/ SIO oracle where psx-spx hedges
 * ("circa"): the cycles from a byte's end to the device's /ACK.
 */
#include "ps1_int.h"

#include <string.h>

enum { SIO_BYTE_END, SIO_ACK_ON, SIO_ACK_OFF, SIO_ACTIONS };

enum {
    CR_TXEN = 1u << 0,
    CR_DTR = 1u << 1,
    CR_RXEN = 1u << 2,
    CR_ACK = 1u << 4,
    CR_RESET = 1u << 6,
    CR_TXIEN = 1u << 10,
    CR_RXIEN = 1u << 11,
    CR_DSRIEN = 1u << 12,
    CR_PORT = 1u << 13,
};

/**
 * @brief Cycles from the end of a byte to the device pulling /ACK low.
 *
 * inferred: from the check/ SIO oracle, with no hardware log: 40h for a
 * pad and 100h for a memory card. psx-spx gives the card's /ACK "circa
 * 1500 cycles after sending a byte (counted from the begin of the first
 * bit)", which at the standard rate (byte 1088 cycles) is 1344 here.
 */
/* coverage: ps1/modes sio.pad.ports */
#define PAD_ACK_DELAY 0x40u
#define CARD_ACK_DELAY 0x100u
/** @brief psx-spx: the extra delay "of circa 31000 cycles" before the /ACK after the 7th byte of a read (original Sony cards). */
#define CARD_READ_LATE 31000u
/**
 * @brief Cycles /ACK stays low.
 *
 * inferred: psx-spx says only that the device holds /ACK low "for at least
 * 2 µs" (68 cycles); 100 cycles is the figure other emulators' notes give
 * for a pad. The oracle holds it 32 cycles, below psx-spx's minimum. Checked
 * against hardware-proven software: PSn00bSDK's SPI pad driver, which waits
 * for /ACK to go high before acknowledging, exchanges exactly the pad's
 * bytes with this width and psx-spx's re-trigger on acknowledge.
 */
#define ACK_LOW 100u

static void at(rl_ps1 *m, uint32_t kind, uint64_t when);

/* coverage: ps1/modes sio.fifo */
static uint64_t bit_cycles(const ps1_sio *s)
{
    static const uint8_t shift[4] = {0, 0, 4, 6};
    uint32_t b = ((uint32_t)s->baud << shift[s->mode & 3u]) & ~1u;
    return b ? b : 1u;
}

static bool cs_low(const ps1_sio *s, uint32_t port) { return (s->ctrl & CR_DTR) && ((s->ctrl & CR_PORT) ? 1u : 0u) == port; }

/** @brief IRQ7 when an enabled condition holds (psx-spx: acknowledging with CR bit 4 while one still holds raises it again at once). */
/* coverage: ps1/modes sio.irq */
static void update_irq(rl_ps1 *m)
{
    ps1_sio *s = &m->sio;
    static const uint32_t need[4] = {1, 2, 4, 8};
    bool cond = ((s->ctrl & CR_TXIEN) && (!s->tx_full || !s->busy)) || ((s->ctrl & CR_RXIEN) && s->rx_n >= need[(s->ctrl >> 8) & 3u]) || ((s->ctrl & CR_DSRIEN) && s->ack_low);
    if (cond && !s->irq) {
        s->irq = true;
        rl_ps1_irq_raise(m, RL_PS1_IRQ_PAD);
    }
}

static void device_deselect(ps1_sio_dev *d)
{
    d->phase = 0;
    d->len = d->idx = 0;
}

static void reply(ps1_sio_dev *d, const uint8_t *b, uint32_t n)
{
    memcpy(d->out, b, n);
    d->len = n;
    d->idx = 0;
}

static void reply1(ps1_sio_dev *d, uint8_t b) { reply(d, &b, 1); }

/** @brief The digital pad (SCPH-1080) takes byte o: 01h 42h gets its ID 5A41h and the two button bytes (a pressed button reads 0); anything else ends the exchange (inferred, from the oracle: a digital pad answers no other command). */
/* coverage: ps1/modes sio.pad.digital */
static void pad_byte(ps1_sio_pad *p, uint8_t o)
{
    ps1_sio_dev *d = &p->dev;
    switch (d->phase) {
    case 0:
        if (o == 0x01) {
            reply1(d, 0x41);
            d->phase = 1;
        } else {
            d->phase = -1;
        }
        break;
    case 1:
        if (o == 0x42) {
            uint8_t b[3] = {0x5A, (uint8_t)~p->buttons, (uint8_t)(~p->buttons >> 8)};
            reply(d, b, 3);
            d->phase = 2;
        } else {
            d->phase = -1;
        }
        break;
    default:
        break;
    }
}

static void card_written(ps1_sio_card *c) { c->dirty++; }

static void advance_card_insertion(ps1_sio_card *c)
{
    if (++c->insertion == 0)
        ++c->insertion;
}

static bool card_store(ps1_sio_card *c, uint32_t offset, const uint8_t *src, uint32_t size)
{
    c->flag &= (uint8_t)~0x08u;
    if (memcmp(c->data + offset, src, size) == 0)
        return false;
    memcpy(c->data + offset, src, size);
    card_written(c);
    return true;
}

static void card_store_sector(ps1_sio_card *c, uint32_t sector, const uint8_t *src)
{
    bool changed = card_store(c, sector * 128u, src, 128);
    /* A byte-identical directory rewrite can still publish replacement file
     * data. Invalidate open descriptors without marking the image dirty. */
    if (changed || (sector >= 1 && sector <= 15)) {
        if (++c->raw_generation == 0) {
            /* Old descriptor comparisons cannot cross the wrap. Change the
             * insertion identity without changing the selected image or dirty state. */
            advance_card_insertion(c);
            memset(c->raw_stamp, 0, sizeof c->raw_stamp);
            c->raw_generation = 1;
        }
        c->raw_stamp[sector] = c->raw_generation;
    }
}

/** @brief The memory card takes byte o (psx-spx "Memory Card Read/Write Commands", a Sony card). */
static void card_byte(ps1_sio_card *c, uint8_t o)
{
    ps1_sio_dev *d = &c->dev;
    int32_t ph = d->phase;
    if (ph == 0) {
        if (o == 0x81) {
            /* coverage: ps1/modes sio.card.flag */
            reply1(d, c->flag);
            d->phase = 1;
        } else {
            d->phase = -1;
        }
        return;
    }
    if (ph == 1) {
        c->cmd = o;
        if (o == 'R' || o == 'W') {
            reply1(d, 0x5A);
            d->phase = 2;
        } else if (o == 'S') {
            /* coverage: ps1/modes sio.card.id */
            static const uint8_t id[8] = {0x5A, 0x5D, 0x5C, 0x5D, 0x04, 0x00, 0x00, 0x80};
            reply(d, id, 8);
            d->phase = -2;
        } else {
            d->phase = -1;
        }
        return;
    }
    if (ph == 2) {
        reply1(d, 0x5D);
        d->phase = 3;
        return;
    }
    if (ph == 3) {
        reply1(d, 0x00);
        d->phase = c->cmd == 'R' ? 100 : 200;
        return;
    }
    if (c->cmd == 'R') {
        switch (ph) {
        case 100:
            c->addr = (uint32_t)o << 8;
            reply1(d, o);
            d->phase = 101;
            return;
        case 101:
            c->addr |= o;
            reply1(d, 0x5C);
            d->phase = 102;
            return;
        case 102:
            if (c->addr >= 0x400u)
                c->addr = 0xFFFFu;
            reply1(d, 0x5D);
            d->late = true;
            d->phase = 103;
            return;
        case 103:
            reply1(d, (uint8_t)(c->addr >> 8));
            d->phase = 104;
            return;
        case 104: {
            reply1(d, (uint8_t)c->addr);
            if (c->addr == 0xFFFFu) {
                d->phase = -2;
                return;
            }
            uint8_t b[130];
            uint8_t x = (uint8_t)(c->addr >> 8) ^ (uint8_t)c->addr;
            for (uint32_t i = 0; i < 128; i++) {
                b[i] = c->data[c->addr * 128u + i];
                x ^= b[i];
            }
            b[128] = x;
            b[129] = 'G';
            memcpy(c->pending, b, sizeof b);
            d->phase = 105;
            return;
        }
        /* coverage: ps1/modes sio.card.read */
        case 105:
            reply(d, c->pending, 130);
            d->phase = -2;
            return;
        default:
            return;
        }
    }
    if (ph == 200) {
        c->addr = (uint32_t)o << 8;
        c->xor = o;
        reply1(d, o);
        d->phase = 201;
    } else if (ph == 201) {
        c->addr |= o;
        c->xor ^= o;
        reply1(d, o);
        d->phase = 202;
        c->n = 0;
    } else if (ph == 202) {
        c->pending[c->n++] = o;
        c->xor ^= o;
        reply1(d, o);
        if (c->n == 128)
            d->phase = 203;
    } else if (ph == 203) {
        c->wxor = o;
        reply1(d, 0x5C);
        d->phase = 204;
    } else if (ph == 204) {
        reply1(d, 0x5D);
        d->phase = 205;
    } else if (ph == 205) {
        uint8_t end;
        if (c->xor != c->wxor) {
            /* coverage: ps1/modes sio.card.write */
            end = 'N';
        } else if (c->addr >= 0x400u) {
            end = 0xFF;
        } else {
            end = 'G';
            card_store_sector(c, c->addr, c->pending);
        }
        reply1(d, end);
        d->phase = -2;
    }
}

/** @brief The byte a device drives for the transfer now ending, and moves it on. */
static uint8_t dev_out(ps1_sio_dev *d)
{
    if (d->idx < d->len)
        return d->out[d->idx++];
    return 0xFF;
}

static bool dev_acks(const ps1_sio_dev *d) { return d->idx < d->len; }

static void start_byte(rl_ps1 *m, uint64_t t)
{
    ps1_sio *s = &m->sio;
    s->shift = s->tx_buf;
    s->tx_full = false;
    s->busy = true;
    s->byte_start = t;
    at(m, SIO_BYTE_END, t + 8u * bit_cycles(s));
}

static bool can_start(const ps1_sio *s) { return s->tx_full && !s->busy && ((s->ctrl & CR_TXEN) || s->tx_latch); }

static void rx_push(ps1_sio *s, uint8_t b)
{
    for (uint32_t k = s->rx_n; k < 8; k++)
        s->rx[(s->rx_r + k) & 7u] = b;
    if (s->rx_n < 8)
        s->rx_n++;
}

static void byte_end(rl_ps1 *m, uint64_t t)
{
    ps1_sio *s = &m->sio;
    uint32_t port = (s->ctrl & CR_PORT) ? 1u : 0u;
    uint8_t in = 0xFF;
    uint32_t delay = 0;
    bool late = false;
    s->busy = false;
    if (cs_low(s, port)) {
        ps1_sio_pad *p = &s->pad[port];
        ps1_sio_card *c = &s->card[port];
        if (p->connected) {
            in &= dev_out(&p->dev);
            pad_byte(p, s->shift);
            if (dev_acks(&p->dev))
                delay = PAD_ACK_DELAY;
        }
        if (c->data) {
            in &= dev_out(&c->dev);
            c->dev.late = false;
            card_byte(c, s->shift);
            if (dev_acks(&c->dev)) {
                delay = CARD_ACK_DELAY;
                late = c->dev.late;
            }
        }
    }
    if ((s->ctrl & CR_DTR) || (s->ctrl & CR_RXEN)) {
        rx_push(s, in);
        if (!(s->ctrl & CR_DTR))
            s->ctrl &= (uint16_t)~CR_RXEN;
    }
    if (s->trace)
        s->trace(s->trace_user, s->shift, in, delay ? (uint32_t)(t - s->byte_start) + delay + (late ? CARD_READ_LATE : 0u) : 0u);
    if (delay)
        at(m, SIO_ACK_ON, t + delay + (late ? CARD_READ_LATE : 0u));
    if (can_start(s))
        start_byte(m, t);
}

static void act(rl_ps1 *m, uint32_t kind)
{
    ps1_sio *s = &m->sio;
    uint64_t t = s->due[kind];
    s->due[kind] = UINT64_MAX;
    switch (kind) {
    case SIO_BYTE_END:
        byte_end(m, t);
        break;
    case SIO_ACK_ON:
        s->ack_low = true;
        at(m, SIO_ACK_OFF, t + ACK_LOW);
        break;
    case SIO_ACK_OFF:
        s->ack_low = false;
        break;
    default:
        break;
    }
    update_irq(m);
}

/** @brief Runs every SIO event due at or before when, in time order. */
static void run_until(rl_ps1 *m, uint64_t when)
{
    ps1_sio *s = &m->sio;
    for (;;) {
        uint32_t best = SIO_ACTIONS;
        for (uint32_t k = 0; k < SIO_ACTIONS; k++)
            if (s->due[k] <= when && (best == SIO_ACTIONS || s->due[k] < s->due[best]))
                best = k;
        if (best == SIO_ACTIONS)
            break;
        act(m, best);
    }
}

static void fire(rl_sched *sc, rl_event *e, uint64_t when)
{
    (void)sc;
    rl_ps1 *m = e->opaque;
    run_until(m, when);
    at(m, SIO_ACTIONS, 0);
}

static void at(rl_ps1 *m, uint32_t kind, uint64_t when)
{
    ps1_sio *s = &m->sio;
    if (kind < SIO_ACTIONS)
        s->due[kind] = when;
    if (!m->s)
        return;
    uint64_t first = UINT64_MAX;
    for (uint32_t k = 0; k < SIO_ACTIONS; k++)
        if (s->due[k] < first)
            first = s->due[k];
    rl_event *e = &s->event;
    if (rl_event_queued(e))
        rl_sched_cancel(m->s, e);
    if (first == UINT64_MAX)
        return;
    e->fire = fire;
    e->opaque = m;
    rl_sched_post(m->s, e, first);
}

void ps1_sio_reset(rl_ps1 *m)
{
    ps1_sio *s = &m->sio;
    s->mode = s->ctrl = s->baud = 0;
    s->tx_buf = s->shift = 0;
    s->tx_full = s->tx_latch = s->busy = s->ack_low = s->irq = false;
    memset(s->rx, 0, sizeof s->rx);
    s->rx_r = s->rx_n = 0;
    s->baud_t0 = ps1_now(m);
    for (uint32_t k = 0; k < SIO_ACTIONS; k++)
        s->due[k] = UINT64_MAX;
    for (uint32_t p = 0; p < 2; p++) {
        device_deselect(&s->pad[p].dev);
        device_deselect(&s->card[p].dev);
    }
    at(m, SIO_ACTIONS, 0);
}

/**
 * @brief SR bits 11 to 31: the baud rate timer, reloaded with
 * (BR * factor) / 2 when BR is written and when it reaches 0, counting
 * down at the CPU clock (psx-spx).
 *
 * inferred: the count's phase between reloads; the oracle reads 0 here.
 */
static uint32_t baud_timer(const rl_ps1 *m)
{
    const ps1_sio *s = &m->sio;
    static const uint32_t factor[4] = {1, 1, 16, 64};
    uint64_t p = ((uint64_t)s->baud * factor[s->mode & 3u]) / 2u;
    if (!p)
        return 0;
    uint64_t e = ps1_now(m) - s->baud_t0;
    return (uint32_t)(p - e % p) & 0x1FFFFFu;
}

static uint32_t sr(const rl_ps1 *m)
{
    const ps1_sio *s = &m->sio;
    uint32_t v = 0;
    if (!s->tx_full)
        v |= 1u;
    if (s->rx_n)
        v |= 2u;
    if (!s->tx_full && !s->busy)
        v |= 4u;
    if (s->ack_low)
        v |= 0x80u;
    if (s->irq)
        v |= 0x200u;
    return v | baud_timer(m) << 11;
}

static uint8_t rx_pop(ps1_sio *s)
{
    uint8_t b = s->rx[s->rx_r];
    s->rx[s->rx_r] = 0;
    s->rx_r = (s->rx_r + 1u) & 7u;
    if (s->rx_n)
        s->rx_n--;
    return b;
}

/* coverage: ps1/registers 0x1F801040 0x1F801044 0x1F801048 0x1F80104A 0x1F80104E */
uint32_t ps1_sio_read(rl_ps1 *m, uint32_t paddr, uint32_t size)
{
    ps1_sio *s = &m->sio;
    run_until(m, ps1_now(m));
    uint32_t off = paddr & 0xFu;
    uint32_t v = 0;
    if (off < 4) {
        for (uint32_t i = 0; i < 4; i++)
            v |= (uint32_t)s->rx[(s->rx_r + i) & 7u] << (8u * i);
        uint32_t pops = size == 4 ? 4u : 1u;
        for (uint32_t i = 0; i < pops; i++)
            rx_pop(s);
        v >>= 8u * off;
    } else if (off < 8) {
        v = sr(m) >> (8u * (off - 4u));
    } else {
        uint32_t w = off < 0xC ? (uint32_t)s->mode | (uint32_t)s->ctrl << 16 : (uint32_t)s->baud << 16;
        v = w >> (8u * (off & 3u));
    }
    update_irq(m);
    return size == 4 ? v : v & ((1u << (8u * size)) - 1u);
}

static void ctrl_write(rl_ps1 *m, uint16_t v)
{
    ps1_sio *s = &m->sio;
    uint32_t old_port = (s->ctrl & CR_PORT) ? 1u : 0u;
    bool old_cs = (s->ctrl & CR_DTR) != 0;
    if (v & CR_RESET) {
        ps1_sio_reset(m);
        s->irq = false;
        return;
    }
    s->ctrl = (uint16_t)(v & 0x3F2Fu);
    if (v & CR_ACK)
        s->irq = false;
    uint32_t port = (s->ctrl & CR_PORT) ? 1u : 0u;
    bool cs = (s->ctrl & CR_DTR) != 0;
    if (old_cs && (!cs || port != old_port)) {
        device_deselect(&s->pad[old_port].dev);
        device_deselect(&s->card[old_port].dev);
    }
    if (!cs) {
        device_deselect(&s->pad[port].dev);
        device_deselect(&s->card[port].dev);
    }
}

void ps1_sio_write(rl_ps1 *m, uint32_t paddr, uint32_t size, uint32_t value)
{
    ps1_sio *s = &m->sio;
    uint64_t now = ps1_now(m);
    run_until(m, now);
    uint32_t off = paddr & 0xFu;
    if (off < 4) {
        s->tx_buf = (uint8_t)(value >> (8u * off));
        s->tx_full = true;
        s->tx_latch = (s->ctrl & CR_TXEN) != 0;
    } else if (off == 8 || off == 9) {
        uint32_t w = value << (8u * (off & 1u));
        s->mode = (uint16_t)(w & 0x13Fu);
        if (size == 4)
            ctrl_write(m, (uint16_t)(value >> 16));
    } else if (off == 0xA || off == 0xB) {
        ctrl_write(m, (uint16_t)(value << (8u * (off & 1u))));
    } else if (off >= 0xE) {
        s->baud = (uint16_t)(value << (8u * (off & 1u)));
        s->baud_t0 = now;
    }
    if (can_start(s))
        start_byte(m, now);
    update_irq(m);
}

void rl_ps1_set_pad(rl_ps1 *m, uint32_t port, bool connected, uint16_t buttons)
{
    if (port > 1)
        return;
    run_until(m, ps1_now(m));
    m->sio.pad[port].connected = connected;
    m->sio.pad[port].buttons = buttons;
}

bool rl_ps1_pad_data(const rl_ps1 *m, uint32_t port, uint8_t out[4])
{
    if (port > 1 || !m->sio.pad[port].connected) {
        out[0] = 0xFF;
        return false;
    }
    uint16_t buttons = (uint16_t)~m->sio.pad[port].buttons;
    out[0] = 0;
    out[1] = 0x41;
    out[2] = (uint8_t)buttons;
    out[3] = (uint8_t)(buttons >> 8);
    return true;
}

void rl_ps1_set_card(rl_ps1 *m, uint32_t slot, uint8_t *data)
{
    if (slot > 1)
        return;
    run_until(m, ps1_now(m));
    ps1_sio_card *c = &m->sio.card[slot];
    c->data = data;
    advance_card_insertion(c);
    c->flag = 0x08;
    device_deselect(&c->dev);
}

const uint8_t *rl_ps1_card_image(rl_ps1 *m, uint32_t slot)
{
    if (slot >= 2)
        return NULL;
    run_until(m, ps1_now(m));
    return m->sio.card[slot].data;
}

uint64_t rl_ps1_card_insertion(const rl_ps1 *m, uint32_t slot)
{
    return slot < 2 && m->sio.card[slot].data ? m->sio.card[slot].insertion : 0;
}

bool rl_ps1_card_write_bytes(rl_ps1 *m, uint32_t slot, uint32_t offset, const uint8_t *src, uint32_t size)
{
    if (offset > RL_PS1_CARD_SIZE || size > RL_PS1_CARD_SIZE - offset ||
        !rl_ps1_card_image(m, slot))
        return false;
    if (size)
        card_store(&m->sio.card[slot], offset, src, size);
    return true;
}

bool rl_ps1_card_write_sector(rl_ps1 *m, uint32_t slot, uint32_t sector, const uint8_t *src)
{
    if (sector >= RL_PS1_CARD_SIZE / 128 || !rl_ps1_card_image(m, slot))
        return false;
    card_store_sector(&m->sio.card[slot], sector, src);
    return true;
}

uint64_t rl_ps1_card_raw_generation(const rl_ps1 *m, uint32_t slot)
{
    return slot < 2 ? m->sio.card[slot].raw_generation : 0;
}

bool rl_ps1_card_raw_changed(const rl_ps1 *m, uint32_t slot, uint32_t sector, uint32_t count, uint64_t since)
{
    if (slot >= 2 || sector > RL_PS1_CARD_SIZE / 128 || count > RL_PS1_CARD_SIZE / 128 - sector)
        return true;
    for (uint32_t i = 0; i < count; ++i)
        if (m->sio.card[slot].raw_stamp[sector + i] > since)
            return true;
    return false;
}

bool rl_ps1_card_format_inserted(rl_ps1 *m, uint32_t slot)
{
    if (!rl_ps1_card_image(m, slot))
        return false;
    ps1_sio_card *c = &m->sio.card[slot];
    rl_ps1_card_format(c->data);
    c->flag &= (uint8_t)~0x08u;
    card_written(c);
    return true;
}

uint64_t rl_ps1_card_writes(const rl_ps1 *m, uint32_t slot) { return slot > 1 ? 0 : m->sio.card[slot].dirty; }

void rl_ps1_set_sio_trace(rl_ps1 *m, void (*trace)(void *user, uint8_t out, uint8_t in, uint32_t ack), void *user)
{
    m->sio.trace = trace;
    m->sio.trace_user = user;
}

void rl_ps1_card_format(uint8_t *data)
{
    /* coverage: ps1/modes sio.card.format */
    memset(data, 0, RL_PS1_CARD_SIZE);
    for (uint32_t f = 0; f < 64; f++) {
        uint8_t *b = data + f * 128u;
        if (f == 0 || f == 63) {
            b[0] = 'M';
            b[1] = 'C';
        } else if (f < 16) {
            b[0] = 0xA0;
            b[8] = b[9] = 0xFF;
        } else if (f < 36) {
            memset(b, 0xFF, 4);
            b[8] = b[9] = 0xFF;
        } else {
            continue; /* Unused frames 36 to 62 remain zero on a blank card. */
        }
        uint8_t x = 0;
        for (uint32_t i = 0; i < 127; i++)
            x ^= b[i];
        b[127] = x;
    }
}
