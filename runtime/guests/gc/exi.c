/**
 * @file exi.c
 * @brief EXI: three channels of CSR, MAR, LENGTH, CR and DATA at
 * 0xCC006800 + 0x14 * channel (YAGCD). An immediate transfer moves TLEN + 1
 * bytes of DATA from its high byte down and finishes at once here (TSTART
 * reads back clear). Device 1 on channel 0 is the IPL chip: the first
 * transfer after it is selected is its command word (bit 31 set for a
 * write, then the address); writes to the debug UART's address go to the
 * machine's UART.
 */
#include "gc_int.h"

#include <errno.h>
#include <string.h>
#include <sys/stat.h>

enum { SECTOR = 8192, MBIT = 128 * 1024 };

/* The SDK's two 16-bit sums over `len` bytes of `p`, stored big-endian at `out`. */
static void card_sum(const uint8_t *p, size_t len, uint8_t *out)
{
    uint16_t c1 = 0, c2 = 0;
    for (size_t i = 0; i < len; i += 2) {
        uint16_t v = (uint16_t)(p[i] << 8 | p[i + 1]);
        c1 = (uint16_t)(c1 + v);
        c2 = (uint16_t)(c2 + (uint16_t)(v ^ 0xffff));
    }
    if (c1 == 0xffff)
        c1 = 0;
    if (c2 == 0xffff)
        c2 = 0;
    out[0] = (uint8_t)(c1 >> 8), out[1] = (uint8_t)c1, out[2] = (uint8_t)(c2 >> 8), out[3] = (uint8_t)c2;
}

/* A freshly formatted 4 Mbit card, as Dolphin makes a new one: header, two directories and two allocation tables in
 * blocks 0 to 4, every later block free. */
static void card_format(uint8_t *c, size_t size)
{
    memset(c, 0xff, size);
    memset(c, 0, 0x14 + 12); /* serial, format time, SRAM bias and language, unknown */
    c[0x20] = c[0x21] = 0;   /* device 0 */
    c[0x22] = 0, c[0x23] = (uint8_t)(size / MBIT); /* size in Mbit */
    c[0x24] = c[0x25] = 0;   /* ANSI */
    card_sum(c, 0x1fc, c + 0x1fc);
    for (int b = 1; b <= 2; b++) {
        uint8_t *d = c + b * SECTOR;
        d[0x1ffa] = 0, d[0x1ffb] = (uint8_t)(b - 1);
        card_sum(d, 0x1ffc, d + 0x1ffc);
    }
    uint32_t blocks = (uint32_t)(size / SECTOR);
    for (int b = 3; b <= 4; b++) {
        uint8_t *t = c + b * SECTOR;
        memset(t, 0, SECTOR);
        t[4] = 0, t[5] = (uint8_t)(b - 3);
        t[6] = (uint8_t)((blocks - 5) >> 8), t[7] = (uint8_t)(blocks - 5);
        t[8] = 0, t[9] = 4;
        card_sum(t + 4, 0x1ffc, t);
    }
}

bool rl_gc_mount_card(rl_gc *m, const char *path)
{
    if (!path || m->card.file)
        return false;
    FILE *f = fopen(path, "r+b");
    if (!f) {
        f = fopen(path, "w+bx");
        if (!f)
            return false;
        uint8_t blank[4 * MBIT];
        card_format(blank, sizeof blank);
        if (fwrite(blank, 1, sizeof blank, f) != sizeof blank) {
            fclose(f);
            return false;
        }
    }
    long size = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    if (size < 4 * MBIT || size > 128 * MBIT || (size & (size - 1))) {
        fclose(f);
        return false;
    }
    uint8_t header[20];
    if (fseek(f, 0, SEEK_SET) || fread(header, 1, sizeof header, f) != sizeof header) {
        fclose(f);
        return false;
    }
    m->card.file = f;
    m->card.size = (uint32_t)size;
    /* The IPL leaves the unlocked card's flash ID in extended SRAM. CARD
     * verifies the serial by adding a stream seeded by the format time to
     * that ID. Undo the addition for a card formatted on another system. */
    uint64_t seed = 0;
    for (unsigned i = 12; i < sizeof header; ++i)
        seed = (seed << 8) | header[i];
    unsigned sum = 0;
    for (unsigned i = 0; i < 12; ++i) {
        uint64_t mask = (seed * 1103515245 + 12345) >> 16;
        seed = ((mask * 1103515245 + 12345) >> 16) & 0x7fff;
        m->sram[20 + i] = (uint8_t)(header[i] - mask);
        sum += m->sram[20 + i];
    }
    m->sram[58] = (uint8_t)~sum;
    m->exi.ch[0].csr |= 0x1000;
    return true;
}

bool rl_gc_mount_default_card(rl_gc *m, const char *dir)
{
    char id[7] = {0}, path[4096];
    if (!dir || !*dir || !rl_gc_disc_read(m, 0, id, 6))
        return false;
    for (int i = 0; i < 6; i++)
        if (id[i] <= ' ' || id[i] >= 0x7f || id[i] == '/' || id[i] == '\\')
            return false;
#ifdef _WIN32
    if (mkdir(dir) && errno != EEXIST)
#else
    if (mkdir(dir, 0777) && errno != EEXIST)
#endif
        return false;
    if (snprintf(path, sizeof path, "%s/%s.card.raw", dir, id) >= (int)sizeof path)
        return false;
    return rl_gc_mount_card(m, path);
}

static void card_done(rl_gc *m)
{
    if (m->card.cmd == 0xf1 && m->card.pos >= 3) {
        uint8_t erased[SECTOR];
        memset(erased, 0xff, sizeof erased);
        FILE *f = m->card.file;
        if (fseek(f, (long)(m->card.address & ~(SECTOR - 1u)), SEEK_SET) ||
            fwrite(erased, 1, SECTOR, f) != SECTOR || fflush(f))
            m->card.errors |= 0x10;
    } else if (!m->card.programmed) {
        return;
    }
    if (m->card.irq)
        m->exi.ch[0].csr |= 2;
}

/* The kernel does not retry read/write on pages waiting for a GPU copy
 * or protected for texture stamps. Fault on the user-space copy instead,
 * as for disc DMA. */
static bool card_dma(FILE *f, uint8_t *ram, uint32_t len, bool write)
{
    uint8_t buf[16384];
    while (len) {
        size_t n = len < sizeof buf ? len : sizeof buf;
        if (write) {
            memcpy(buf, ram, n);
            if (fwrite(buf, 1, n, f) != n)
                return false;
        } else {
            size_t got = fread(buf, 1, n, f);
            memcpy(ram, buf, got);
            if (got != n)
                return false;
        }
        ram += n;
        len -= (uint32_t)n;
    }
    return true;
}

static uint8_t card_byte(rl_gc *m, uint8_t b)
{
    uint32_t pos = m->card.pos++;
    if (!pos) {
        m->card.cmd = b;
        if (b == 0x89)
            m->card.errors = 0;
        return 0xff;
    }
    switch (m->card.cmd) {
    case 0: /* EXI device ID: one dummy byte then capacity in Mbit. */
        return pos == 1 ? 0x80 : (uint8_t)((m->card.size / MBIT) >> (24 - 8 * ((pos - 2) & 3)));
    case 0x81: m->card.irq = (b & 1) != 0; break;
    case 0x83: return 0x41 | m->card.errors;
    case 0xf1:
    case 0xf2:
    case 0x52:
        if (pos == 1) m->card.address = (uint32_t)b << 17;
        if (pos == 2) m->card.address |= (uint32_t)b << 9;
        if (pos == 3) m->card.address |= (b & 3u) << 7;
        if (pos == 4) m->card.address |= b & 127u;
        m->card.address &= m->card.size - 1;
        break;
    }
    return 0xff;
}

static void card_transfer(rl_gc *m, uint32_t cr, bool write)
{
    rl_gc_exi_chan *c = &m->exi.ch[0];
    if (!(cr & 2)) {
        unsigned n = ((cr >> 4) & 3) + 1;
        uint32_t reply = 0;
        for (unsigned i = 0; i < n; i++) {
            unsigned shift = 24 - i * 8;
            reply |= (uint32_t)card_byte(m, (uint8_t)(c->data >> shift)) << shift;
        }
        if (!write)
            c->data = reply;
        return;
    }
    int64_t off = rl_gc_mem1_offset(c->mar, c->len);
    uint32_t addr = m->card.address;
    FILE *f = m->card.file;
    if (off < 0 || c->len > m->card.size - addr || fseek(f, (long)addr, SEEK_SET)) {
        m->card.errors |= 8;
        return;
    }
    if (write && m->card.cmd == 0xf2 && m->card.pos >= 5) {
        if (!card_dma(f, m->mem1 + off, c->len, true) || fflush(f))
            m->card.errors |= 8;
        m->card.programmed = true;
    } else if (!write && m->card.cmd == 0x52 && m->card.pos >= 5) {
        if (!card_dma(f, m->mem1 + off, c->len, false))
            m->card.errors |= 8;
    }
}

enum {
    CSR = 0x0,
    MAR = 0x4,
    LEN = 0x8,
    CR = 0xC,
    DATA = 0x10,
    CHAN = 0x14,
    CS_MASK = 0x380,
    CS_DEV1 = 0x100,
    TSTART = 1,
    DMA = 2,
};

bool rl_gc_exi_owns(uint32_t a) { return a >= RL_GC_EXI_BASE && a < RL_GC_EXI_BASE + 3 * CHAN; }

uint32_t rl_gc_exi_read(rl_gc *m, uint32_t a)
{
    const rl_gc_exi_chan *c = &m->exi.ch[(a - RL_GC_EXI_BASE) / CHAN];
    switch ((a - RL_GC_EXI_BASE) % CHAN) {
    case CSR:
        return c->csr;
    case MAR:
        return c->mar;
    case LEN:
        return c->len;
    case CR:
        return c->cr;
    default:
        return c->data;
    }
}

static void transfer(rl_gc *m, unsigned ch, uint32_t cr)
{
    rl_gc_exi *x = &m->exi;
    bool ipl = ch == 0 && (x->ch[0].csr & CS_MASK) == CS_DEV1;
    bool write = ((cr >> 2) & 3) == 1;
    if (!ch && m->card.file && (x->ch[0].csr & CS_MASK) == 0x80) {
        card_transfer(m, cr, write);
        return;
    }
    if (ipl && x->ipl_have_cmd && (cr & DMA) && !write && x->ipl_cmd == 0x20000100) {
        int64_t off = rl_gc_mem1_offset(x->ch[0].mar, x->ch[0].len);
        if (off >= 0 && x->ch[0].len <= sizeof m->sram)
            memcpy(m->mem1 + off, m->sram, x->ch[0].len);
        return;
    }
    if (ipl && !(cr & DMA) && !write && x->ipl_have_cmd && (x->ipl_cmd & 0xFFFFFF00u) == RL_GC_IPL_RTC) {
        /* The real-time clock: seconds since 2000-01-01, the machine's RTC base (the guest's time base is its own: it sets it from this once at start). */
        x->ch[0].data = (uint32_t)m->rtc_base;
        return;
    }
    if (!ipl || (cr & DMA) || !write)
        return;
    uint32_t d = x->ch[0].data;
    if (!x->ipl_have_cmd) {
        x->ipl_have_cmd = true;
        x->ipl_cmd = d;
        return;
    }
    if ((x->ipl_cmd & 0x80000000u) && (x->ipl_cmd & 0x7FFFFF00u) == RL_GC_UART_ADDR) {
        unsigned n = ((cr >> 4) & 3) + 1;
        for (unsigned i = 0; i < n; i++)
            rl_gc_uart_put(m, (uint8_t)(d >> (24 - 8 * i)));
    }
}

void rl_gc_exi_write(rl_gc *m, uint32_t a, uint32_t v)
{
    unsigned ch = (a - RL_GC_EXI_BASE) / CHAN;
    rl_gc_exi_chan *c = &m->exi.ch[ch];
    switch ((a - RL_GC_EXI_BASE) % CHAN) {
    case CSR:
        if (ch == 0 && (v & CS_MASK) != (c->csr & CS_MASK)) {
            m->exi.ipl_have_cmd = false;
            if (m->card.file && (c->csr & CS_MASK) == 0x80)
                card_done(m);
            m->card.pos = 0;
            m->card.programmed = false;
        }
        c->csr = (c->csr & 0x080au & ~v) | (v & 0x27f5u);
        if (!ch && m->card.file)
            c->csr |= 0x1000;
        break;
    case MAR:
        c->mar = v;
        break;
    case LEN:
        c->len = v;
        break;
    case CR:
        c->cr = v;
        if (v & TSTART) {
            transfer(m, ch, v);
            c->cr &= ~(uint32_t)TSTART;
            c->csr |= 8;
        }
        break;
    default:
        c->data = v;
        break;
    }
}
