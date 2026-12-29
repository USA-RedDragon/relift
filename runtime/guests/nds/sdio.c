/** @file sdio.c
 * @brief Offline SDIO enumeration and synthetic AR6002 boot/control replies. No firmware execution or network backend.
 */
#include "nds_int.h"

#include <string.h>

enum { CMD = 0, ARG = 1, STOP = 2, RESP = 3, STATUS = 7, MASK = 8, CLOCK = 9, DATA_CTL = 0x36, FIFO_CTL = 0x40 };
enum { END_CMD = 1, END_DATA = 4, TIMED_OUT = 1u << 22, RX = 1u << 24, TX = 1u << 25 };
enum { CARD_IRQ = 0x34 / 4, CARD_MASK = 0x38 / 4, FIFO_COUNT = 0x108 / 4 };
enum { CARD_ENABLE = 1, CARD_PENDING = 1u << 16, CARD_BLOCK = 1u << 26 };
enum { MAIL_DATA = 1, MAIL_ERROR = 0x80, MAIL_TX_OVERFLOW = 1, MAIL_RX_UNDERFLOW = 2 };

static const uint32_t irq_mask_bits = 0x8B7F031Du;

static void reset_card(rl_nds *m)
{
    nds_sdio *s = &m->dd.sdio;
    if (m->wifi_reset)
        m->wifi_reset(m->wifi_user);
    memset(s->cia, 0, sizeof s->cia);
    s->cia[0] = 0x11;
    s->cia[7] = 0x80;
    s->cia[8] = 0x17;
    s->cia[10] = 0x10;
    s->cia[0x12] = 3;
    s->cia[0x10A] = 0x11;
    s->cia[0x110] = 128;
    s->selected = false;
    s->mail_written = s->mail_read = s->mail_left = s->mail_last = 0;
    memset(s->radio_count, 0, sizeof s->radio_count);
    s->radio_count[4] = 1;
    s->radio_count_mask = s->radio_services = 0;
    s->radio_booted = s->radio_wmi = false;
    s->radio_error = s->radio_mask = s->radio_error_mask = 0;
    s->remaining = 0;
    s->host[STATUS] &= ~(RX | TX);
}

void nds_sdio_reset(rl_nds *m)
{
    nds_sdio *s = &m->dd.sdio;
    memset(s, 0, sizeof *s);
    reset_card(m);
    s->host[MASK] = irq_mask_bits;
    s->host[0xE0 / 4] = 0x90007;
    s->host[CARD_MASK] = 0xC007;
}

static uint8_t count_status(const nds_sdio *s)
{
    uint8_t bits = 0;
    for (unsigned i = 0; i < sizeof s->radio_count; ++i)
        if (s->radio_count[i])
            bits |= (uint8_t)(1u << i);
    return bits;
}

static uint8_t radio_status(const nds_sdio *s)
{
    return (s->mail_left ? MAIL_DATA : 0) | (s->radio_error & s->radio_error_mask ? MAIL_ERROR : 0) |
           (count_status(s) & s->radio_count_mask ? 0x10 : 0);
}

static uint8_t radio_pending(const nds_sdio *s) { return (radio_status(s) & s->radio_mask) ? 2 : 0; }

static bool clock_running(const nds_sdio *s)
{
    unsigned div = s->host[CLOCK] & 0xFF;
    return (s->host[CLOCK] & 0x100) && !(div & (div - 1));
}

static void interrupt(rl_nds *m, uint64_t now, bool block_gap)
{
    nds_sdio *s = &m->dd.sdio;
    bool irq = (s->host[STATUS] & ~s->host[MASK]) != 0;
    if (irq && !s->irq)
        nds_irq2_set(m, 1u << 10, now);
    s->irq = irq;
    bool data_irq = !s->remaining || (s->cia[7] & 3) != 2 || (block_gap && (s->cia[8] & 0x20));
    if ((m->dd.i2c.reg[0x30] & 16) && (s->cia[3] & s->cia[4] & radio_pending(s)) && (s->cia[4] & 1) &&
        clock_running(s) && data_irq && !(s->host[CMD] & CARD_BLOCK) && (s->host[CARD_IRQ] & CARD_ENABLE))
        s->host[CARD_IRQ] |= CARD_PENDING;
    bool card = (s->host[CARD_IRQ] & CARD_PENDING) && !(s->host[CARD_MASK] & 1);
    if (card && !s->card_irq)
        nds_irq2_set(m, 1u << 11, now);
    s->card_irq = card;
}

/** @brief AR6002 common and function-1 CIS register values, from GBATEK's SDIO Function 0 Register Summary. */
static uint8_t cis(unsigned addr)
{
    static const uint8_t common[] = {
        1, 3, 0xD9, 1, 0xFF, 0x20, 4, 0x71, 2, 0, 2, 0x21, 2, 12, 0, 0x22, 4, 0, 0, 8, 0x32,
        0x1A, 5, 1, 1, 0, 2, 7, 0x1B, 8, 0xC1, 0x41, 0x30, 0x30, 0xFF, 0xFF, 0x32, 0, 0x14, 0,
    };
    static const uint8_t function[] = {
        0x20, 4, 0x71, 2, 0, 2, 0x21, 2, 12, 0, 0x22, 0x2A, 1, 1, 0x11,
        [0x19] = 8, [0x1C] = 0xFF, [0x1D] = 0x80, [0x22] = 1, [0x23] = 0x0A,
        [0x2F] = 1, [0x31] = 1, [0x33] = 1, [0x35] = 1,
        0x80, 1, 6, 0x81, 1, 7, 0x82, 1, 0xDF, 0xFF, 1,
    };
    unsigned n = addr & 255;
    if (addr & 256)
        return n < sizeof function ? function[n] : 0;
    if (n < sizeof common)
        return common[n];
    return n <= 0x44 ? 0xFF : 0;
}

static unsigned radio_window(unsigned addr)
{
    if (addr < 0x100)
        return 0x100;
    if (addr >= 0x600 && addr < 0x800)
        return 0x800;
    if (addr >= 0x800 && addr < 0x1000)
        return 0x1000;
    if (addr >= 0x2800 && addr < 0x4000)
        return 0x4000;
    if (addr >= 0x400 && addr < 0x428)
        return 0x428;
    if (addr >= 0x440 && addr < 0x460)
        return 0x460;
    return 0;
}

static unsigned radio_u16(const uint8_t *v) { return (unsigned)v[0] | (unsigned)v[1] << 8; }

static void radio_frame(nds_sdio *s, uint8_t endpoint, const uint8_t *body, unsigned size, bool credit)
{
    unsigned trailer = credit ? 4u : 0u;
    unsigned frame = (6 + size + trailer + 127) & ~127u;
    if (frame > sizeof s->mail_rx - s->mail_left) {
        s->radio_error |= MAIL_TX_OVERFLOW;
        return;
    }
    memmove(s->mail_rx, s->mail_rx + s->mail_read, s->mail_left);
    s->mail_read = 0;
    uint8_t *p = s->mail_rx + s->mail_left;
    memset(p, 0, frame);
    p[0] = endpoint;
    p[1] = credit ? 2 : 0;
    p[2] = (uint8_t)(size + trailer);
    p[3] = (uint8_t)((size + trailer) >> 8);
    p[4] = (uint8_t)trailer;
    memcpy(p + 6, body, size);
    if (credit) {
        p[6 + size] = 1;
        p[7 + size] = 2;
        p[8 + size] = endpoint;
        p[9 + size] = 1;
    }
    s->mail_left = (uint16_t)(s->mail_left + frame);
}

void rl_nds_dsi_wifi_set_link(rl_nds *m, rl_nds_wifi_send_fn *send, rl_nds_wifi_reset_fn *reset, void *user)
{
    m->wifi_send = send;
    m->wifi_reset = reset;
    m->wifi_user = user;
}

bool rl_nds_dsi_wifi_receive(rl_nds *m, const uint8_t *frame, size_t size, uint64_t now)
{
    nds_sdio *s = &m->dd.sdio;
    if (!m->wifi_send || !s->radio_wmi || size < RL_NDS_WIFI_FRAME_MIN || size > RL_NDS_WIFI_FRAME_MAX ||
        (frame[1] & 3) || !(m->dd.i2c.reg[0x30] & 16) ||
        ((size + 6 + 127) & ~(size_t)127) > sizeof s->mail_rx - s->mail_left)
        return false;
    for (uint8_t endpoint = 2; endpoint <= 5; ++endpoint) {
        if (!(s->radio_services & (1u << endpoint)))
            continue;
        radio_frame(s, endpoint, frame, (unsigned)size, false);
        interrupt(m, now, false);
        return true;
    }
    return false;
}

/**
 * @brief Synthetic AR6002 command subset, from GBATEK BMI, MBOX headers, command summary and WMI events;
 * HTC wire fields cross-checked against the public Calico AR6K headers. No guest firmware upload or execution.
 * coverage: nds/dsi wifi.mbox wifi.htc wifi.bmi wifi.firmware wifi.wmi.ready wifi.wmi.scan wifi.wmi.misc wifi.mac
 * coverage: nds/dsi wifi.net.host
 */
static bool radio_message(rl_nds *m)
{
    nds_sdio *s = &m->dd.sdio;
    const uint8_t *p = s->mail_tx;
    unsigned size = s->mail_written;
    if (!s->radio_booted) {
        if (size != 4 || p[1] || p[2] || p[3] || s->mail_left)
            return false;
        if (p[0] == 8) {
            static const uint8_t info[] = {0xFF, 0xFF, 0xFF, 0xFF, 12, 0, 0, 0, 0x88, 1, 0, 0x20, 2, 0, 0, 0};
            memcpy(s->mail_rx, info, sizeof info);
            s->mail_read = 0;
            s->mail_left = sizeof info;
            s->radio_count[4] = 1;
            return true;
        }
        if (p[0] != 1)
            return false;
        static const uint8_t ready[] = {1, 0, 8, 0, 128, 0, 6, 0};
        s->radio_booted = true;
        s->radio_count[4] = 0;
        radio_frame(s, 0, ready, sizeof ready, false);
        return true;
    }
    if (size < 8 || (p[1] & ~1u))
        return false;
    unsigned payload = radio_u16(p + 2);
    if (payload < 2 || payload > size - 6)
        return false;
    unsigned endpoint = p[0], cmd = radio_u16(p + 6);
    bool credit = (p[1] & 1) != 0;
    if (!endpoint && !s->radio_wmi) {
        if (cmd == 2 && payload >= 8 && payload == 8u + p[12]) {
            unsigned service = radio_u16(p + 8);
            uint8_t assigned = service >= 0x100 && service <= 0x104 ? (uint8_t)(service - 0xFF) : 0;
            uint8_t response[] = {3, 0, p[8], p[9], assigned ? 0 : 1, assigned, 122, 0, 0, 0};
            if (assigned)
                s->radio_services |= (uint8_t)(1u << assigned);
            radio_frame(s, 0, response, sizeof response, credit);
            return true;
        }
        if (cmd == 4 && payload == 2 && (s->radio_services & 2)) {
            uint8_t ready[] = {1, 0x10, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0};
            if (!m->spi.fw)
                return false;
            memcpy(ready + 2, m->spi.fw + 0x36, 6);
            s->radio_wmi = true;
            radio_frame(s, 1, ready, sizeof ready, false);
            return true;
        }
        return false;
    }
    if (s->radio_wmi && endpoint >= 2 && endpoint <= 5 && (s->radio_services & (1u << endpoint)) &&
        m->wifi_send && payload >= RL_NDS_WIFI_FRAME_MIN && payload <= RL_NDS_WIFI_FRAME_MAX && !(p[7] & 3)) {
        m->wifi_send(m->wifi_user, p + 6, payload);
        if (credit)
            radio_frame(s, (uint8_t)endpoint, p + 6, 0, true);
        return true;
    }
    if (endpoint != 1 || !s->radio_wmi)
        return false;
    if (cmd == 0x0E && payload == 2) {
        static const uint8_t channels[] = {0x0E, 0, 0, 1, 0x6C, 9};
        radio_frame(s, 1, channels, sizeof channels, credit);
        return true;
    }
    if (cmd == 7 && payload >= 20 && payload == 20u + 2u * p[25]) {
        static const uint8_t complete[] = {0x0A, 0x10, 0, 0, 0, 0};
        radio_frame(s, 1, complete, sizeof complete, credit);
        return true;
    }
    if (cmd == 0x002E && payload == 14 && radio_u16(p + 8) == 0x2008 && !p[10] && !p[11]) {
        uint8_t echo[14] = {0x10, 0x10, 0x07, 0x30, 0, 0};
        memcpy(echo + 6, p + 12, 8);
        radio_frame(s, 1, echo, sizeof echo, credit);
        return true;
    }
    return false;
}

static uint8_t radio_byte(rl_nds *m, unsigned addr, bool wr, uint8_t value, bool peek, unsigned index)
{
    nds_sdio *s = &m->dd.sdio;
    if (addr >= 0x600 && addr < 0x800)
        return cis(addr);
    if (addr >= 0x420 && addr < 0x428) {
        uint8_t *count = &s->radio_count[addr - 0x420];
        if (wr && !peek)
            *count = value;
        return *count;
    }
    if (addr >= 0x440 && addr < 0x460) {
        if (addr & 3)
            return 0;
        uint8_t *count = &s->radio_count[(addr - 0x440) / 4];
        uint8_t credit = *count;
        if (!peek && credit)
            --*count;
        return wr ? 0 : credit;
    }
    if (addr >= 0x400 && addr < 0x420) {
        switch (addr) {
        case 0x400:
            return radio_status(s);
        case 0x402:
            if (wr)
                s->radio_error &= (uint8_t)~value;
            return s->radio_error;
        case 0x403:
            return count_status(s);
        case 0x405:
            return s->mail_left >= 4;
        case 0x408: case 0x409: case 0x40A: case 0x40B:
            return addr - 0x408 < s->mail_left ? s->mail_rx[s->mail_read + addr - 0x408] : 0;
        case 0x418:
            if (wr)
                s->radio_mask = value;
            return s->radio_mask;
        case 0x41A:
            if (wr)
                s->radio_error_mask = value & 7;
            return s->radio_error_mask;
        case 0x41B:
            if (wr)
                s->radio_count_mask = value;
            return s->radio_count_mask;
        default:
            return 0;
        }
    }
    if (!wr) {
        if (peek)
            return index < s->mail_left ? s->mail_rx[s->mail_read + index] : s->mail_last;
        if (s->mail_left) {
            --s->mail_left;
            s->mail_last = s->mail_rx[s->mail_read++];
        } else {
            s->radio_error |= MAIL_RX_UNDERFLOW;
        }
        return s->mail_last;
    }
    if (s->mail_written < sizeof s->mail_tx)
        s->mail_tx[s->mail_written++] = value;
    else
        s->radio_error |= MAIL_TX_OVERFLOW;
    if (addr + 1 == radio_window(addr)) {
        if (!(s->radio_error & MAIL_TX_OVERFLOW) && !radio_message(m))
            nds_stop(m, "DSi SDIO: unsupported offline radio mailbox request");
        s->mail_written = 0;
    }
    return value;
}

/**
 * coverage: nds/dsi wifi.sdio.cccr wifi.sdio.fbr wifi.sdio.cis
 */
static uint8_t card_byte(rl_nds *m, bool fn, unsigned a, bool wr, uint8_t v, bool peek, unsigned index)
{
    nds_sdio *s = &m->dd.sdio;
    if (fn)
        return radio_byte(m, a, wr, v, peek, index);
    if (a == 5)
        return radio_pending(s);
    if (a >= 0x1000 && a < 0x3000)
        return cis(a);
    if (a >= sizeof s->cia)
        return 0;
    if (wr) {
        if (a == 2)
            s->cia[2] = s->cia[3] = v & 2;
        else if (a == 4)
            s->cia[4] = v & 3;
        else if (a == 6) {
            if (v & 8)
                reset_card(m);
        } else if (a == 7)
            s->cia[a] = v & 0x83;
        else if (a == 8)
            s->cia[a] = 0x17 | (v & 0x20);
        else if (a == 0x12)
            s->cia[a] = 1 | (v & 2);
        else if (a == 0x10 || a == 0x11 || a == 0x110 || a == 0x111)
            s->cia[a] = v;
    }
    return s->cia[a];
}

static bool wide(const nds_sdio *s) { return (s->host[DATA_CTL] & s->host[FIFO_CTL] & 2) != 0; }

void nds_sdio_poke(rl_nds *m, uint64_t now)
{
    const nds_sdio *s = &m->dd.sdio;
    if ((m->dsi.ext7 & (1u << 19)) && s->remaining && wide(s))
        nds_ndma_start(m, RL_NDS_ARM7, 9, now);
}

static void end_data(nds_sdio *s)
{
    s->remaining = 0;
    s->host[STATUS] = (s->host[STATUS] & ~(RX | TX)) | END_DATA;
}

/**
 * coverage: nds/dsi wifi.sdio.cmd5 wifi.sdio.cmd52 wifi.sdio.cmd53 wifi.sdio.enable wifi.sdio.irq wifi.sdio.ndma
 * coverage: nds/dsi ndma.start.arm7.sdio
 */
static void command(rl_nds *m, uint64_t now)
{
    nds_sdio *s = &m->dd.sdio;
    unsigned cmd = s->host[CMD] & 63, arg = s->host[ARG];
    unsigned fn = arg >> 28 & 7, addr = arg >> 9 & 0x1FFFF;
    bool wr = (arg >> 31) != 0;
    uint32_t response = 0;
    if (!(m->dd.i2c.reg[0x30] & 16) || !clock_running(s))
        goto timeout;
    switch (cmd) {
    case 0:
        reset_card(m);
        break;
    case 5:
        response = 0x10FF0000u | (arg & 0xFF0000 ? 0x80000000u : 0);
        break;
    case 3:
        response = 1u << 16;
        break;
    case 7:
        s->selected = (arg >> 16) == 1;
        break;
    case 52:
    case 53: {
        if (!s->selected)
            goto timeout;
        const uint32_t r5_command = 1u << 12, r5_transfer = 2u << 12;
        response = s->remaining ? r5_transfer : r5_command;
        if (fn > 1 || (fn && !(s->cia[3] & 2))) {
            response |= 0x200;
            break;
        }
        bool increment = (arg & (1u << 26)) != 0;
        unsigned length = 1, block_size = 0;
        bool infinite = false;
        if (cmd == 53) {
            length = arg & 511;
            if (arg & (1u << 27)) {
                unsigned b = 16 + fn * 256;
                block_size = (unsigned)s->cia[b] | (unsigned)s->cia[b + 1] << 8;
                infinite = length == 0;
                length = block_size * (infinite ? 1 : length);
            } else if (!length)
                length = 512;
        }
        if (!length || (increment && length > 0x20000 - addr)) {
            response |= 0x100;
            break;
        }
        unsigned end = radio_window(addr);
        if (fn && (!end || (wr && addr >= 0x600 && addr < 0x800) || (increment && length > end - addr))) {
            nds_stop(m, "DSi SDIO: unsupported offline radio function 1 register or mailbox");
            response |= 0x800;
            break;
        }
        if (cmd == 52) {
            if (wr && !fn && addr == 6 && (arg & 7) == 1 && s->remaining && s->function)
                end_data(s);
            uint8_t value = card_byte(m, fn != 0, addr, wr, (uint8_t)arg, false, 0);
            response |= wr && !(arg & (1u << 27)) ? arg & 255 : value;
        } else {
            response = r5_transfer;
            s->remaining = length;
            s->infinite = infinite;
            s->block_size = block_size;
            s->blocks_left = (s->host[STOP] & 0x100) ? s->host[STOP] >> 16 : 0;
            s->write = wr;
            s->address = addr;
            s->increment = increment;
            s->function = fn != 0;
            s->host[STATUS] |= wr ? TX : RX;
            nds_sdio_poke(m, now);
        }
        break;
    }
    default:
        goto timeout;
    }
    s->host[RESP] = response;
    s->host[STATUS] |= END_CMD;
    return;
timeout:
    s->host[STATUS] |= TIMED_OUT;
}

static uint32_t fifo(rl_nds *m, bool wr, uint32_t v, bool peek, uint64_t now)
{
    nds_sdio *s = &m->dd.sdio;
    if (!s->remaining || wr != s->write)
        return 0;
    unsigned n = wide(s) ? 4 : 2;
    if (n > s->remaining)
        n = s->remaining;
    unsigned addr = s->address;
    uint32_t out = 0;
    for (unsigned i = 0; i < n; i++) {
        out |= (uint32_t)card_byte(m, s->function, addr, wr, (uint8_t)(v >> (8 * i)), peek, i) << (8 * i);
        addr += s->increment;
        if (!s->remaining)
            return out;
    }
    if (!peek) {
        s->address = addr;
        unsigned before = s->remaining;
        s->remaining -= n;
        bool block_gap = s->block_size && s->remaining &&
                         (before - 1) / s->block_size != (s->remaining - 1) / s->block_size;
        if (!s->remaining) {
            if (wide(s) && s->host[FIFO_COUNT] > 1)
                --s->host[FIFO_COUNT];
            bool more = s->infinite && (!s->blocks_left || --s->blocks_left);
            unsigned end = s->function ? radio_window(addr - s->increment) : 0x20000;
            if (more && (!s->increment || s->block_size <= end - addr)) {
                s->remaining = s->block_size;
                block_gap = true;
                nds_sdio_poke(m, now);
            } else {
                end_data(s);
            }
        }
        interrupt(m, now, block_gap);
    }
    return out;
}

/**
 * coverage: nds/registers arm7:0x04004A00 arm7:0x04004A02
 * coverage: nds/dsi wifi.sdio.host wifi.sdio.portselect
 */
uint32_t nds_sdio_read(rl_nds *m, uint32_t off, bool peek, uint64_t now)
{
    nds_sdio *s = &m->dd.sdio;
    unsigned i = (off & 511) >> 2;
    if (i == CMD)
        return 0x1000000 | (s->host[CMD] & 0xFFFFF);
    if (i == STATUS)
        return s->host[i] | 0x20800000 | (m->dd.i2c.reg[0x30] & 16 ? 0x20 : 0);
    if (i == 12 || i == 67)
        return (i == 67) == wide(s) ? fifo(m, false, 0, peek, now) : 0;
    if (i == FIFO_CTL && wide(s) && s->remaining && !s->write)
        return s->host[i] | 0x300;
    return s->host[i];
}

void nds_sdio_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now)
{
    nds_sdio *s = &m->dd.sdio;
    unsigned i = (off & 511) >> 2;
    if (i == 12 || i == 67) {
        if ((i == 67) == wide(s))
            fifo(m, true, v, false, now);
        return;
    }
    if (i == STATUS)
        s->host[i] &= ~mask | v;
    else if (i == CARD_IRQ) {
        s->host[i] &= ~(mask & CARD_ENABLE) & ~(mask & CARD_PENDING & ~v);
        s->host[i] |= mask & v & CARD_ENABLE;
    } else if (i == CARD_MASK) {
        s->host[i] = (s->host[i] & ~mask) | (v & mask & 0xC007);
    } else if (i == MASK) {
        s->host[i] = (s->host[i] & ~mask) | (v & mask & irq_mask_bits);
    } else if (i == 56 && (mask & 1) && !(v & 1))
        nds_sdio_reset(m);
    else if (i == CLOCK)
        s->host[i] = (s->host[i] & ~mask) | (v & mask & 0xFFFF07FFu);
    else if (i <= 2 || i == 10 || i == DATA_CTL || (i >= FIFO_CTL && i <= 66))
        s->host[i] = (s->host[i] & ~mask) | (v & mask);
    if (i == STOP && (mask & v & 1) && s->remaining) {
        end_data(s);
        s->host[STOP] &= ~1u;
    }
    if (i == CMD && (mask & 255))
        command(m, now);
    interrupt(m, now, false);
}
