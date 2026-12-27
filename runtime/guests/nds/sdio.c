/** @file sdio.c
 * @brief Offline SDIO enumeration, based on GBATEK DSi SDIO Wifi Init, SDIO Commands, Atheros Wifi SDIO Function 0
 * Register Summary and SD_CARD_PORT_SELECT. No network backend or access point. Function 1 exposes its CIS window only.
 */
#include "nds_int.h"

#include <string.h>

enum { CMD = 0, ARG = 1, STOP = 2, RESP = 3, STATUS = 7, MASK = 8, CLOCK = 9, DATA_CTL = 0x36, FIFO_CTL = 0x40 };
enum { END_CMD = 1, END_DATA = 4, TIMED_OUT = 1u << 22, RX = 1u << 24, TX = 1u << 25 };

static void reset_card(nds_sdio *s)
{
    memset(s->cia, 0, sizeof s->cia);
    s->cia[0] = 0x11;
    s->cia[7] = 0x80;
    s->cia[8] = 0x17;
    s->cia[10] = 0x10;
    s->cia[0x12] = 3;
    s->cia[0x10A] = 0x11;
    s->cia[0x110] = 128;
    s->selected = false;
    s->remaining = 0;
    s->host[STATUS] &= ~(RX | TX);
}

void nds_sdio_reset(rl_nds *m)
{
    nds_sdio *s = &m->dd.sdio;
    memset(s, 0, sizeof *s);
    reset_card(s);
    s->host[MASK] = 0x8B7F031D;
    s->host[0xE0 / 4] = 0x90007;
}

static void interrupt(rl_nds *m, uint64_t now)
{
    nds_sdio *s = &m->dd.sdio;
    bool irq = (s->host[STATUS] & ~s->host[MASK]) != 0;
    if (irq && !s->irq)
        nds_irq2_set(m, 1u << 10, now);
    s->irq = irq;
}

/** @brief Minimal card-information tuples for the common area and the radio function. */
static uint8_t cis(unsigned addr)
{
    static const uint8_t device[] = {1, 3, 0xD9, 1, 0xFF};
    static const uint8_t id[] = {0x20, 4, 0x71, 2, 0, 2, 0x21, 2, 12, 0};
    static const uint8_t common[] = {0x22, 4, 0, 0, 8, 0x32};
    static const uint8_t radio[44] = {0x22, 42, 1, 1, 0x11, [15] = 8, [18] = 0xFF, [19] = 0x80};
    unsigned n = addr & 255;
    if (!(addr & 256)) {
        if (n < sizeof device)
            return device[n];
        n -= sizeof device;
    }
    if (n < sizeof id)
        return id[n];
    n -= sizeof id;
    if (addr & 256)
        return n < sizeof radio ? radio[n] : 0xFF;
    return n < sizeof common ? common[n] : 0xFF;
}

/**
 * coverage: nds/dsi wifi.sdio.cccr wifi.sdio.fbr wifi.sdio.cis
 */
static uint8_t card_byte(nds_sdio *s, bool fn, unsigned a, bool wr, uint8_t v)
{
    if (fn)
        return cis(a);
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
                reset_card(s);
        } else if (a == 7 || a == 0x10 || a == 0x11 || a == 0x110 || a == 0x111)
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
    if (!(m->dd.i2c.reg[0x30] & 16) || !(s->host[CLOCK] & 0x100))
        goto timeout;
    switch (cmd) {
    case 0:
        reset_card(s);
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
        response = 0x1000;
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
        if (fn && (wr || addr < 0x600 || addr >= 0x800 || (increment && length > 0x800 - addr))) {
            nds_stop(m, "DSi SDIO: unsupported offline radio function 1 register or mailbox");
            response |= 0x800;
            break;
        }
        if (cmd == 52) {
            if (wr && !fn && addr == 6 && (arg & 7) == 1 && s->remaining && s->function)
                end_data(s);
            uint8_t value = card_byte(s, fn != 0, addr, wr, (uint8_t)arg);
            response |= wr && !(arg & (1u << 27)) ? arg & 255 : value;
        } else {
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
        out |= (uint32_t)card_byte(s, s->function, addr, wr, (uint8_t)(v >> (8 * i))) << (8 * i);
        addr += s->increment;
        if (!s->remaining)
            return out;
    }
    if (!peek) {
        s->address = addr;
        s->remaining -= n;
        if (!s->remaining) {
            if (wide(s) && s->host[0x42] > 1)
                --s->host[0x42];
            bool more = s->infinite && (!s->blocks_left || --s->blocks_left);
            unsigned end = s->function ? 0x800 : 0x20000;
            if (more && (!s->increment || s->block_size <= end - addr)) {
                s->remaining = s->block_size;
                nds_sdio_poke(m, now);
            } else {
                end_data(s);
                interrupt(m, now);
            }
        }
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
    else if (i == 56 && (mask & 1) && !(v & 1))
        nds_sdio_reset(m);
    else if (i <= 2 || i == MASK || i == CLOCK || i == 10 || i == DATA_CTL || (i >= FIFO_CTL && i <= 66))
        s->host[i] = (s->host[i] & ~mask) | (v & mask);
    if (i == STOP && (mask & v & 1) && s->remaining) {
        end_data(s);
        s->host[STOP] &= ~1u;
    }
    if (i == CMD && (mask & 255))
        command(m, now);
    interrupt(m, now);
}
