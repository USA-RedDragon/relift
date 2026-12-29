/**
 * @file sdmmc.c
 * @brief The DSi's SD/MMC host controller on the ARM7 (0x04004800 to 0x040049FF, open while SCFG_EXT7 bit 18 is set)
 * and the two memory cards behind it: the SD card slot (port 0) and the onboard eMMC (port 1), each backed by the one
 * storage interface (blockdev.c, fatdir.c). The host runs a command at a write of SD_CMD and shows its response after
 * the command's bits went over the bus at the selected SD clock (CMDRESPEND), or CMDTIMEOUT when no card answers;
 * data moves one block at a time through the 16-bit FIFO or the 32-bit FIFO (RXRDY and TXRQ, the DATA32 flags and NDMA
 * start mode 08h), single or multiple blocks with the automatic stop after SD_DATA16_BLK_COUNT blocks, DATAEND after
 * the last. Every IRQ_STATUS flag not masked raises IF2 bit 8 on its edge, as the DATA32 flags do.
 *
 * The cards answer the SD and MMC commands GBATEK lists for the DSi (CMD0, 1, 2, 3, 6, 7, 8, 9, 10, 12, 13, 16, 17,
 * 18, 24, 25, 55 and ACMD6, 13, 22, 23, 41, 42, 51) with their own synthetic registers: CID, CSD, OCR, RCA, SCR, the SD
 * status and the EXT_CSD are relift's values, not a real card's. An SD card of up to 2 GiB is an SDSC card with byte
 * addresses and a version 1 CSD; a larger one is an SDHC card with block addresses. The eMMC uses byte addresses up to
 * 2 GiB, as the console's does.
 *
 * Fresh C from GBATEK ("DSi SD/MMC Protocol and I/O Ports" and the protocol chapters after it).
 */
#include "nds_int.h"

#include <stdio.h>
#include <string.h>

enum {
    IRQ_RESPEND = 1u << 0,
    IRQ_DATAEND = 1u << 2,
    IRQ_REMOVE = 1u << 3,
    IRQ_INSERT = 1u << 4,
    IRQ_REMOVE_A = 1u << 8,
    IRQ_INSERT_A = 1u << 9,
    IRQ_DATATIMEOUT = 1u << 19,
    IRQ_RXOVERFLOW = 1u << 20,
    IRQ_TXUNDERRUN = 1u << 21,
    IRQ_CMDTIMEOUT = 1u << 22,
    IRQ_RXRDY = 1u << 24,
    IRQ_TXRQ = 1u << 25,
    IRQ_ILA = 1u << 31,
    IRQ_FLAGS = 0x8B7F031Du,
    ERR_ALWAYS = 0x2000u,
    ERR_NCR = 0x10000u,
    ERR_NRCS = 0x100000u,
    ERR_NWCS = 0x200000u,
    CSR_OUT_OF_RANGE = 1u << 31,
    CSR_ADDRESS = 1u << 30,
    CSR_BLOCK_LEN = 1u << 29,
    CSR_WP = 1u << 26,
    CSR_ILLEGAL = 1u << 22,
    CSR_ERROR = 1u << 19,
    CSR_SD_CLEAR_ON_REPORT = CSR_OUT_OF_RANGE | CSR_ADDRESS | CSR_BLOCK_LEN | CSR_WP | CSR_ERROR,
    CSR_SD_R6_REPORTED = 0x00C81FFFu,
    CSR_READY = 1u << 8,
    CSR_SWITCH_ERROR = 1u << 7,
    CSR_APP = 1u << 5,
    SD_RCA = 0x0001,
    CMD_SDCLK = 104,
    TIMEOUT_SDCLK = 0x30 + 0x290,
    CMD_RESPONSE_MASK = 0x700,
    CMD_RESPONSE_NONE = 0x300,
    CMD_RESPONSE_48 = 0x400,
    CMD_READ_DATA = 0x1800,
    MMC_OCR_VOLTAGE = 0x00FF8080u,
    MMC_EXT_BUS_WIDTH = 183,
    MMC_EXT_HS_TIMING = 185,
    MMC_EXT_POWER_CLASS = 187,
};

enum { ST_IDLE, ST_READY, ST_IDENT, ST_STBY, ST_TRAN, ST_DATA, ST_RCV, ST_PRG, ST_DIS };

enum { R_NONE, R_TIMEOUT, R_32, R_32_BUSY, R_136 };

static nds_sdmmc *sd(rl_nds *m) { return &m->dd.sd; }

static bool data32(const nds_sdmmc *s) { return (s->data_ctl & 2) && (s->data32_irq & 2); }

/** @brief Ticks per SD clock (HCLK is half the bus tick), 0 while the clock pin is off or frozen. */
static uint64_t sdclk(const nds_sdmmc *s, bool any)
{
    unsigned div = s->clk & 0xFF;
    if (div & (div - 1))
        return any ? 1024 : 0;
    if (!(s->clk & 0x100) && !any)
        return 0;
    return 2u * (div ? 4u * div : 2u);
}

static uint64_t block_ticks(const nds_sdmmc *s, uint32_t len)
{
    unsigned lines = (s->option & 0x8000) ? 1 : 4;
    return ((uint64_t)len * 8 / lines + 16 + 2 + 8) * sdclk(s, true);
}

/** @brief Raises IF2 bit 8 on a rising edge of the unmasked IRQ_STATUS flags or of an enabled DATA32 flag. */
static void irq_update(rl_nds *m, uint64_t t)
{
    nds_sdmmc *s = sd(m);
    bool line = (s->irq_stat & ~s->irq_mask & IRQ_FLAGS) != 0;
    bool rx = data32(s) && s->full && s->reading && s->pos == 0;
    bool tx = data32(s) && !s->full && s->pos == 0;
    bool fire = (line && !s->line) || (rx && !s->rx32 && (s->data32_irq & 0x800)) || (tx && !s->tx32 && (s->data32_irq & 0x1000));
    s->line = line;
    s->rx32 = rx;
    s->tx32 = tx;
    if (fire)
        nds_irq2_set(m, NDS_IE2_SDMMC, t);
}

static void flag(rl_nds *m, uint32_t bits, uint64_t t)
{
    sd(m)->irq_stat |= bits;
    irq_update(m, t);
}

/** @brief Starts the NDMA channels of start mode 08h when the FIFO32 holds a block to read or wants one written. */
static void ndma_check(rl_nds *m, uint64_t t)
{
    nds_sdmmc *s = sd(m);
    if (!s->active || !data32(s) || s->pos)
        return;
    if (s->reading ? s->full : !s->full)
        nds_ndma_start(m, RL_NDS_ARM7, NDS_NDMA_SDMMC, t);
}

void nds_sdmmc_poke(rl_nds *m, uint64_t t) { ndma_check(m, t); }

static void post(rl_nds *m, rl_event *e, uint64_t *at, uint64_t when)
{
    *at = when;
    if (!(m->dsi.clk7 & 1)) {
        *at -= nds_now(m, RL_NDS_ARM7);
        return;
    }
    if (m->sched)
        rl_sched_post(m->sched, e, when);
}

/** @brief SCFG_CLK7 bit 0 stops SD clocks. While stopped, deadlines count remaining ticks instead of absolute time. */
void nds_sdmmc_clock(rl_nds *m, bool run, uint64_t now)
{
    nds_sdmmc *s = sd(m);
    uint64_t *at[] = {&s->cmd_at, &s->data_at};
    rl_event *ev[] = {&s->ev_cmd, &s->ev_data};
    for (unsigned i = 0; i < 2; i++) {
        if (*at[i] == NDS_NEVER)
            continue;
        if (run) {
            *at[i] += now;
            if (m->sched)
                rl_sched_post(m->sched, ev[i], *at[i]);
        } else {
            *at[i] = *at[i] > now ? *at[i] - now : 0;
            if (m->sched)
                rl_sched_cancel(m->sched, ev[i]);
        }
    }
}

static void cancel(rl_nds *m, rl_event *e, uint64_t *at)
{
    *at = NDS_NEVER;
    if (m->sched)
        rl_sched_cancel(m->sched, e);
}

static void put_bits(uint8_t reg[16], unsigned lo, unsigned width, uint32_t v)
{
    for (unsigned i = 0; i < width; i++) {
        unsigned bit = lo + i, byte = 15 - bit / 8;
        if (v >> i & 1)
            reg[byte] |= (uint8_t)(1u << (bit % 8));
        else
            reg[byte] &= (uint8_t)~(1u << (bit % 8));
    }
}

static void put_text(uint8_t reg[16], unsigned hi, const char *t)
{
    for (unsigned i = 0; t[i]; i++)
        put_bits(reg, hi - 7 - 8 * i, 8, (uint8_t)t[i]);
}

static uint64_t sectors(const nds_sdcard *c) { return c->dev ? c->dev->sectors : 0; }

static unsigned card_csd_block_shift(const nds_sdcard *c) { return (sectors(c) >> 9) > 4096 ? 10 : 9; }

static bool sdsc(const nds_sdcard *c) { return !c->mmc && !c->block; }

/**
 * @brief The card's CID: relift's own identity, not a real card's. SD: manufacturer 00h, OEM "RL", product "RLSD1",
 * revision 1.0, serial 1, made 2026-12. MMC: manufacturer 00h, BGA, OEM 00h, product "RELIFT", revision 1.0, serial 1.
 */
static void cid(const nds_sdcard *c, uint8_t r[16])
{
    memset(r, 0, 16);
    if (c->mmc) {
        put_bits(r, 112, 2, 1);
        put_text(r, 103, "RELIFT");
        put_bits(r, 48, 8, 0x10);
        put_bits(r, 16, 32, 1);
        put_bits(r, 8, 8, 0x10);
    } else {
        put_text(r, 119, "RL");
        put_text(r, 103, "RLSD1");
        put_bits(r, 56, 8, 0x10);
        put_bits(r, 24, 32, 1);
        put_bits(r, 8, 12, (26u << 4) | 12u);
    }
    put_bits(r, 0, 1, 1);
}

/**
 * @brief The card's CSD for its size: an SDSC or MMC card gives C_SIZE, C_SIZE_MULT and READ_BL_LEN (the size rounded
 * down to what they can say), an SDHC card the version 2.0 C_SIZE in 512 KiB units.
 */
static void csd(const nds_sdcard *c, uint8_t r[16])
{
    memset(r, 0, 16);
    uint64_t n = sectors(c);
    put_bits(r, 112, 8, 0x0E);
    put_bits(r, 96, 8, 0x32);
    put_bits(r, 84, 12, c->mmc ? 0x0F5 : 0x5B5);
    put_bits(r, 80, 4, 9);
    put_bits(r, 46, 1, 1);
    put_bits(r, 39, 7, 0x7F);
    put_bits(r, 26, 3, 2);
    put_bits(r, 22, 4, 9);
    if (!c->mmc && c->block) {
        put_bits(r, 126, 2, 1);
        put_bits(r, 48, 22, (uint32_t)(n / 1024 ? n / 1024 - 1 : 0));
    } else {
        if (c->mmc) {
            put_bits(r, 126, 2, 2);
            put_bits(r, 122, 4, 4);
        } else {
            put_bits(r, 79, 1, 1);
        }
        unsigned bl = card_csd_block_shift(c), mult = 7;
        uint64_t blocks = n >> (bl - 9);
        for (mult = 0; mult < 7 && (blocks >> (mult + 2)) > 4096; mult++)
            ;
        uint64_t cs = blocks >> (mult + 2);
        if (cs > 4096)
            cs = 4096;
        put_bits(r, 80, 4, bl);
        put_bits(r, 22, 4, bl);
        put_bits(r, 62, 12, (uint32_t)(cs ? cs - 1 : 0));
        put_bits(r, 47, 3, mult);
        if (c->block)
            put_bits(r, 62, 12, 0xFFF);
    }
    put_bits(r, 0, 1, 1);
}

static uint32_t ocr(const nds_sdcard *c)
{
    uint32_t v = c->mmc ? MMC_OCR_VOLTAGE : 0x00FF8000u;
    if (c->block)
        v |= 0x40000000u;
    return c->ready ? v | 0x80000000u : v;
}

static uint32_t csr_report(nds_sdcard *c, uint32_t reported)
{
    uint32_t v = c->errors | (uint32_t)c->state << 9 | (c->state == ST_TRAN || c->state == ST_RCV ? CSR_READY : 0) | (c->app ? CSR_APP : 0);
    uint32_t clear_on_report = CSR_SD_CLEAR_ON_REPORT | (c->mmc ? CSR_SWITCH_ERROR : 0u);
    c->errors &= ~(reported & clear_on_report);
    return v;
}

static uint32_t csr(nds_sdcard *c) { return csr_report(c, UINT32_MAX); }

/** @brief A 32-bit response: the older ones move up (GBATEK: bits 127-32 hold older responses). */
static void resp32(nds_sdmmc *s, uint32_t v)
{
    s->rkind = R_32;
    s->rval[0] = v;
}

static void resp136(nds_sdmmc *s, const uint8_t r[16])
{
    s->rkind = R_136;
    for (unsigned w = 0; w < 4; w++) {
        uint32_t v = 0;
        for (unsigned b = 0; b < 4; b++) {
            int at = 14 - (int)(w * 4 + b);
            v |= (uint32_t)(at >= 0 ? r[at] : 0) << (8 * b);
        }
        s->rval[w] = v;
    }
}

static bool addressed(const nds_sdcard *c, uint32_t arg) { return c->rca && (arg >> 16) == c->rca; }

/** @brief Sets up a data transfer of the command just run. */
static void data_begin(nds_sdmmc *s, unsigned card, bool reading, uint32_t blocks, uint64_t addr)
{
    s->active = true;
    s->reading = reading;
    s->xcard = (uint8_t)card;
    s->left = blocks;
    s->addr = addr;
    s->last = false;
    s->regdata = false;
    s->len = s->blklen16 ? s->blklen16 : 0x200;
    if (reading || !data32(s)) {
        s->full = false;
        s->pos = 0;
    }
}

static void reg_data(nds_sdmmc *s, unsigned card, const uint8_t *data, uint32_t n)
{
    data_begin(s, card, true, 1, 0);
    s->regdata = true;
    memset(s->buf, 0, sizeof s->buf);
    memcpy(s->buf, data, n < sizeof s->buf ? n : sizeof s->buf);
}

static bool in_range(const nds_sdcard *c, uint64_t addr, uint32_t len)
{
    uint64_t bytes = sectors(c) * 512u;
    return c->block ? addr < sectors(c) : addr + len <= bytes;
}

static uint32_t sdsc_access_error(const nds_sdcard *c, uint64_t addr, uint32_t len, bool reading)
{
    if (!in_range(c, addr, len))
        return CSR_OUT_OF_RANGE;
    if (!reading)
        return len != 512 ? CSR_BLOCK_LEN : addr % 512 != 0 ? CSR_ADDRESS : 0;
    unsigned size = 1u << card_csd_block_shift(c);
    return addr % size + len > size ? CSR_ADDRESS : 0;
}

/** @brief The SD card's switch function status (CMD6, 64 bytes): 100 mA, group 1 with default and high speed. */
static void switch_status(uint32_t arg, uint8_t out[64])
{
    memset(out, 0, 64);
    out[1] = 0x64;
    out[12] = 0x80;
    out[13] = 0x03;
    unsigned fn = arg & 0xF;
    out[16] = (uint8_t)(fn == 0xF ? 0 : fn > 1 ? 0xF : fn);
}

static bool mmc_switch(nds_sdcard *c, uint32_t arg)
{
    if (arg & 0xFC0000F8u)
        return false;
    unsigned mode = arg >> 24, at = (arg >> 16) & 0xFF, value = (arg >> 8) & 0xFF;
    if (mode == 0)
        return (arg & 7) == 0;
    if (at == MMC_EXT_BUS_WIDTH && mode == 3 && value <= 1) {
        c->width = value ? 4 : 1;
        return true;
    }
    if (at == MMC_EXT_POWER_CLASS)
        return value == 0;
    if (at != MMC_EXT_HS_TIMING || value > 1)
        return false;
    unsigned hs = c->ext_hs;
    c->ext_hs = (uint8_t)(mode == 1 ? hs | value : mode == 2 ? hs & ~value : value);
    return true;
}

static void mmc_ext_csd(const nds_sdcard *c, uint8_t reg[512])
{
    memset(reg, 0, 512);
    reg[MMC_EXT_HS_TIMING] = c->ext_hs;
    reg[192] = 2;
    reg[194] = 2;
    reg[196] = 1;
    uint64_t count = sectors(c);
    if (count > UINT32_MAX)
        count = UINT32_MAX;
    for (unsigned i = 0; i < 4; ++i)
        reg[212 + i] = (uint8_t)(count >> (8 * i));
    reg[504] = 1;
}

static void cancel_transfer(rl_nds *m, unsigned n)
{
    nds_sdmmc *s = sd(m);
    if (!s->active || s->xcard != n)
        return;
    s->active = false;
    s->full = false;
    s->pos = 0;
    cancel(m, &s->ev_data, &s->data_at);
}

/** @brief Runs command idx (an ACMD after APP_CMD) on card n; sets the response and the data transfer. */
static void dispatch_card_cmd(rl_nds *m, unsigned n, unsigned idx, uint32_t arg)
{
    nds_sdmmc *s = sd(m);
    nds_sdcard *c = &s->card[n];
    bool app = c->app && !c->mmc;
    c->app = false;
    s->rkind = R_TIMEOUT;
    if (s->active && s->card[s->xcard].state == ST_TRAN)
        cancel_transfer(m, s->xcard);
    uint8_t reg[512];
    if (app) {
        switch (idx) {
        case 6:
            if (c->state != ST_TRAN)
                break;
            resp32(s, csr(c) | CSR_APP);
            c->width = (arg & 3) == 2 ? 4 : 1;
            return;
        case 13:
        case 22:
        case 51:
            if (c->state != ST_TRAN)
                break;
            resp32(s, csr(c) | CSR_APP);
            memset(reg, 0, sizeof reg);
            if (idx == 13) {
                reg[0] = c->width == 4 ? 0x80 : 0;
                reg_data(s, n, reg, 64);
            } else if (idx == 22) {
                reg[0] = (uint8_t)(c->written >> 24);
                reg[1] = (uint8_t)(c->written >> 16);
                reg[2] = (uint8_t)(c->written >> 8);
                reg[3] = (uint8_t)c->written;
                reg_data(s, n, reg, 4);
            } else {
                reg[0] = 0x02;
                reg[1] = (uint8_t)((c->block ? 0x30 : 0x20) | 0x05);
                reg[2] = c->block ? 0x80 : 0;
                reg_data(s, n, reg, 8);
            }
            return;
        case 23:
        case 42:
            if (c->state != ST_TRAN)
                break;
            resp32(s, csr(c) | CSR_APP);
            return;
        case 41:
            if (c->state != ST_IDLE && c->state != ST_READY)
                break;
            if (arg & 0x00FF8000u) {
                c->ready = true;
                c->state = ST_READY;
            }
            s->rkind = R_32;
            s->rval[0] = ocr(c);
            return;
        default:
            break;
        }
        c->errors |= CSR_ILLEGAL;
        return;
    }
    switch (idx) {
    case 0:
        if (c->mmc && (arg == 0xF0F0F0F0u || arg == 0xFFFFFFFAu))
            break;
        cancel_transfer(m, n);
        c->state = ST_IDLE;
        c->rca = 0;
        c->ready = false;
        c->width = 1;
        c->blocklen = 512;
        c->mmc_blocks = 0;
        c->ext_hs = 0;
        c->errors = 0;
        s->rkind = R_NONE;
        return;
    case 1:
        if (!c->mmc || (c->state != ST_IDLE && c->state != ST_READY))
            break;
        if (arg & MMC_OCR_VOLTAGE) {
            c->ready = true;
            c->state = ST_READY;
        }
        s->rkind = R_32;
        s->rval[0] = ocr(c);
        return;
    case 2:
        if (c->state != ST_READY)
            break;
        c->state = ST_IDENT;
        cid(c, reg);
        resp136(s, reg);
        return;
    case 3:
        if (c->state != ST_IDENT && c->state != ST_STBY)
            break;
        if (c->mmc) {
            resp32(s, csr(c));
            c->rca = (uint16_t)(arg >> 16);
        } else {
            uint32_t v = csr_report(c, CSR_SD_R6_REPORTED);
            c->rca = SD_RCA;
            resp32(s, (uint32_t)c->rca << 16 | ((v >> 8) & 0x8000) | ((v >> 8) & 0x4000) | ((v >> 6) & 0x2000) | (v & 0x1FFF));
        }
        c->state = ST_STBY;
        return;
    case 6:
        if (c->state != ST_TRAN)
            break;
        resp32(s, csr(c));
        if (c->mmc) {
            s->rkind = R_32_BUSY;
            if (!mmc_switch(c, arg))
                c->errors |= CSR_SWITCH_ERROR;
        } else {
            switch_status(arg, reg);
            reg_data(s, n, reg, 64);
        }
        return;
    case 7:
        if (addressed(c, arg)) {
            if (c->state != ST_STBY && c->state != ST_DIS)
                break;
            resp32(s, csr(c));
            s->rkind = R_32_BUSY;
            c->state = c->state == ST_DIS ? ST_PRG : ST_TRAN;
            return;
        }
        if (c->state == ST_TRAN || c->state == ST_DATA) {
            cancel_transfer(m, n);
            c->state = ST_STBY;
        } else if (c->state == ST_PRG) {
            c->state = ST_DIS;
        } else {
            return;
        }
        c->errors &= ~(uint32_t)CSR_ILLEGAL;
        return;
    case 8:
        if (c->mmc) {
            if (c->state != ST_TRAN)
                break;
            resp32(s, csr(c));
            mmc_ext_csd(c, reg);
            reg_data(s, n, reg, 512);
            return;
        }
        if (c->state != ST_IDLE || ((arg >> 8) & 0xF) != 1)
            break;
        resp32(s, arg & 0xFFF);
        return;
    case 9:
    case 10:
        if (!addressed(c, arg))
            return;
        if (c->state != ST_STBY)
            break;
        if (idx == 9)
            csd(c, reg);
        else
            cid(c, reg);
        resp136(s, reg);
        return;
    case 12:
        if (c->state != ST_DATA && c->state != ST_RCV && c->state != ST_TRAN)
            break;
        resp32(s, csr(c));
        c->state = ST_TRAN;
        cancel_transfer(m, n);
        return;
    case 13:
        if (!addressed(c, arg))
            return;
        if (c->state < ST_STBY || c->state > ST_DIS)
            break;
        resp32(s, csr(c));
        return;
    case 16:
        if (c->state != ST_TRAN)
            break;
        if (!arg || arg > 512)
            c->errors |= CSR_BLOCK_LEN;
        else
            c->blocklen = arg;
        resp32(s, csr(c));
        return;
    case 23:
        if (!c->mmc || c->state != ST_TRAN)
            break;
        c->mmc_blocks = (uint16_t)arg;
        resp32(s, csr(c));
        return;
    case 17:
    case 18:
    case 24:
    case 25: {
        if (c->state != ST_TRAN)
            break;
        bool rd = idx < 24, multi = idx == 18 || idx == 25;
        uint32_t len = s->blklen16 ? s->blklen16 : 0x200;
        uint32_t access_error;
        if (sdsc(c)) {
            len = c->blocklen;
            access_error = sdsc_access_error(c, arg, len, rd);
        } else {
            access_error = in_range(c, arg, len) ? 0 : CSR_OUT_OF_RANGE;
        }
        if (!access_error && !rd && c->dev->readonly)
            access_error = CSR_WP;
        c->errors |= access_error;
        uint32_t errs = c->mmc ? c->errors : access_error;
        resp32(s, csr(c));
        if (errs & (CSR_OUT_OF_RANGE | CSR_ADDRESS | CSR_BLOCK_LEN | CSR_WP))
            return;
        c->state = rd ? ST_DATA : ST_RCV;
        if (!rd)
            c->written = 0;
        uint32_t blocks = multi ? 0 : 1;
        if (multi && (s->stop & 0x100))
            blocks = s->blkcnt16 ? s->blkcnt16 : 0x10000u;
        if (multi && c->mmc_blocks) {
            if (!blocks || c->mmc_blocks < blocks)
                blocks = c->mmc_blocks;
            c->mmc_blocks = 0;
        }
        data_begin(s, n, rd, blocks, arg);
        s->len = len;
        return;
    }
    case 55:
        if (c->mmc || (c->rca && !addressed(c, arg)))
            break;
        c->app = true;
        resp32(s, csr(c));
        c->app = true;
        return;
    default:
        break;
    }
    c->errors |= CSR_ILLEGAL;
    s->rkind = R_TIMEOUT;
}

static void run_cmd(rl_nds *m, unsigned n, unsigned idx, uint32_t arg)
{
    nds_sdmmc *s = sd(m);
    dispatch_card_cmd(m, n, idx, arg);
    if (s->rkind != R_TIMEOUT)
        s->card[n].errors &= ~(uint32_t)CSR_ILLEGAL;
}

/** @brief Publishes the next block in the FIFO only if the backend supplied it. */
static bool read_block(rl_nds *m)
{
    nds_sdmmc *s = sd(m);
    nds_sdcard *c = &s->card[s->xcard];
    s->emmc_block = false;
    if (!s->regdata) {
        if (sdsc(c)) {
            uint32_t error = sdsc_access_error(c, s->addr, s->len, true);
            if (error) {
                c->errors |= error;
                return false;
            }
        }
        uint8_t sec[1024];
        uint64_t byte = c->block ? s->addr * 512u : s->addr;
        uint64_t lba = byte / 512u;
        uint32_t skip = (uint32_t)(byte % 512u), count = (skip + s->len + 511u) / 512u;
        if (!c->dev || c->dev->read(c->dev, lba, count, sec) != 0) {
            c->errors |= CSR_ERROR;
            return false;
        }
        s->emmc_block = s->xcard == 1 && lba < c->dev->sectors && count <= c->dev->sectors - lba;
        memcpy(s->buf, sec + skip, s->len);
        s->addr += c->block ? (s->len + 511u) / 512u : s->len;
    }
    s->full = true;
    s->pos = 0;
    return true;
}

/** @brief Writes the FIFO's block; a failed backend write does not advance the data address. */
static bool write_block(rl_nds *m, uint64_t t)
{
    nds_sdmmc *s = sd(m);
    nds_sdcard *c = &s->card[s->xcard];
    uint8_t sec[1024];
    uint64_t byte = c->block ? s->addr * 512u : s->addr;
    uint64_t lba = byte / 512u;
    uint32_t skip = (uint32_t)(byte % 512u), count = (skip + s->len + 511u) / 512u;
    bool ok = c->dev && !c->dev->readonly && in_range(c, s->addr, s->len);
    uint32_t error = ok ? CSR_ERROR : c->dev && c->dev->readonly ? CSR_WP : CSR_ADDRESS;
    if (ok && (skip || s->len % 512u))
        ok = c->dev->read(c->dev, lba, count, sec) == 0;
    if (ok) {
        memcpy(sec + skip, s->buf, s->len);
        ok = c->dev->write(c->dev, lba, count, sec) == 0;
    }
    if (!ok) {
        c->errors |= error;
        return false;
    }
    c->written++;
    c->unflushed = true;
    c->wrote_at = t;
    s->addr += c->block ? (s->len + 511u) / 512u : s->len;
    return true;
}

/** @brief The end of the transfer's last block: the card leaves its data state (the automatic stop) and DATAEND rises. */
static void transfer_done(rl_nds *m, uint64_t t)
{
    nds_sdmmc *s = sd(m);
    s->card[s->xcard].state = ST_TRAN;
    flag(m, IRQ_DATAEND, t);
}

static void data_fire(rl_sched *sch, rl_event *e, uint64_t when)
{
    (void)sch;
    rl_nds *m = e->opaque;
    nds_sdmmc *s = sd(m);
    s->data_at = NDS_NEVER;
    if (s->read_timeout) {
        s->read_timeout = false;
        s->err |= ERR_NRCS;
        flag(m, IRQ_DATATIMEOUT, when);
        return;
    }
    if (!s->active)
        return;
    if (s->reading) {
        if (!read_block(m)) {
            s->active = false;
            s->card[s->xcard].state = ST_TRAN;
            s->err |= ERR_NRCS;
            flag(m, IRQ_DATATIMEOUT, when);
            return;
        }
        if (s->left && --s->left == 0)
            s->last = true;
        s->irq_stat |= IRQ_RXRDY;
        if (s->last)
            transfer_done(m, when);
        irq_update(m, when);
        ndma_check(m, when);
        return;
    }
    bool ok = write_block(m, when);
    s->full = false;
    s->pos = 0;
    if (!ok) {
        s->active = false;
        s->card[s->xcard].state = ST_TRAN;
        s->err |= ERR_NWCS;
        flag(m, IRQ_DATATIMEOUT, when);
        return;
    }
    if (data32(s) && s->blkcnt32 > 1)
        s->blkcnt32--;
    if (s->left && --s->left == 0) {
        s->active = false;
        transfer_done(m, when);
        return;
    }
    flag(m, IRQ_TXRQ, when);
    ndma_check(m, when);
}

static void cmd_fire(rl_sched *sch, rl_event *e, uint64_t when)
{
    (void)sch;
    rl_nds *m = e->opaque;
    nds_sdmmc *s = sd(m);
    s->cmd_at = NDS_NEVER;
    if (s->timeout) {
        s->timeout = false;
        s->err |= ERR_NCR;
        flag(m, IRQ_CMDTIMEOUT, when);
        return;
    }
    if (s->rkind == R_32 || s->rkind == R_32_BUSY) {
        for (unsigned w = 3; w > 0; w--)
            s->rval[w] = (uint32_t)s->resp[2 * w - 2] | (uint32_t)s->resp[2 * w - 1] << 16;
    }
    if (s->rkind != R_NONE)
        for (unsigned w = 0; w < 4; w++) {
            s->resp[2 * w] = (uint16_t)s->rval[w];
            s->resp[2 * w + 1] = (uint16_t)(s->rval[w] >> 16);
        }
    s->irq_stat |= IRQ_RESPEND;
    if (s->active && s->reading) {
        post(m, &s->ev_data, &s->data_at, when + block_ticks(s, s->len));
    } else if (s->active) {
        if (s->full && s->pos >= s->len)
            post(m, &s->ev_data, &s->data_at, when + block_ticks(s, s->len));
        else
            s->irq_stat |= IRQ_TXRQ;
        ndma_check(m, when);
    } else if (s->rkind == R_32 && (s->cmd & (CMD_RESPONSE_MASK | CMD_READ_DATA)) == (CMD_RESPONSE_48 | CMD_READ_DATA)) {
        unsigned rto = (s->option >> 4) & 0xF;
        uint64_t clocks = rto == 15 ? 0x100u : 0x2000u << rto;
        s->read_timeout = true;
        s->xcard = s->cmdcard;
        post(m, &s->ev_data, &s->data_at, when + clocks * sdclk(s, true));
    }
    irq_update(m, when);
}

void nds_sdmmc_attach(rl_nds *m)
{
    nds_sdmmc *s = sd(m);
    s->ev_cmd = (rl_event){.fire = cmd_fire, .opaque = m};
    s->ev_data = (rl_event){.fire = data_fire, .opaque = m};
}

static void card_reset(nds_sdcard *c, bool mmc)
{
    rl_nds_blockdev *dev = c->dev;
    bool unflushed = c->unflushed;
    uint64_t at = c->wrote_at;
    memset(c, 0, sizeof *c);
    c->dev = dev;
    c->unflushed = unflushed;
    c->wrote_at = at;
    c->mmc = mmc;
    c->block = dev && dev->sectors > 0x400000u;
    c->blocklen = 512;
    c->width = 1;
}

/** @brief The registers the soft reset (SD_SOFT_RESET bit 0 cleared) puts back, and the transfer it aborts. */
static void soft_reset(rl_nds *m)
{
    nds_sdmmc *s = sd(m);
    s->stop = 0;
    memset(s->resp, 0, sizeof s->resp);
    s->irq_stat = 0;
    s->line = false;
    s->err = ERR_ALWAYS;
    s->clk &= (uint16_t)~0x500u;
    s->option = 0x40EE;
    s->card_irq_stat = 0;
    s->pos = 0;
    s->full = s->full && s->reading && !data32(s);
    s->rx32 = false;
    s->tx32 = data32(s);
    s->active = false;
    s->timeout = false;
    s->read_timeout = false;
    cancel(m, &s->ev_cmd, &s->cmd_at);
    cancel(m, &s->ev_data, &s->data_at);
}

/**
 * @brief Power-on state. GBATEK gives the soft reset's values and the mask with every IRQ off (8B7F031Dh); the rest is
 * relift's: the controller out of reset, the SD port selected, the clock at HCLK/2 and off, 512-byte blocks.
 */
void nds_sdmmc_reset(rl_nds *m)
{
    nds_sdmmc *s = sd(m);
    rl_event a = s->ev_cmd, b = s->ev_data;
    nds_sdcard keep[2] = {s->card[0], s->card[1]};
    if (m->sched) {
        rl_sched_cancel(m->sched, &s->ev_cmd);
        rl_sched_cancel(m->sched, &s->ev_data);
    }
    memset(s, 0, sizeof *s);
    s->ev_cmd = a;
    s->ev_data = b;
    s->card[0] = keep[0];
    s->card[1] = keep[1];
    card_reset(&s->card[0], false);
    card_reset(&s->card[1], true);
    s->cmd_at = s->data_at = NDS_NEVER;
    s->soft = 1;
    s->option = 0x40EE;
    s->irq_mask = IRQ_FLAGS;
    s->card_irq_mask = 0xC007;
    s->err = ERR_ALWAYS;
    s->blklen16 = s->blklen32 = 0x200;
    s->ext_irq_mask = 0x00240024u;
    if (s->card[0].dev)
        s->irq_stat = IRQ_INSERT | IRQ_INSERT_A;
}

bool nds_sdmmc_on_emmc(const rl_nds *m) { return (m->dd.sd.port & 1) && m->dd.sd.card[1].dev; }

/** @brief The static status bits: the SD slot's card and its write protect switch, DATA0, command busy and ready. */
static uint32_t status(const nds_sdmmc *s)
{
    const nds_sdcard *c = &s->card[0];
    uint32_t v = s->irq_stat & IRQ_FLAGS;
    if (c->dev)
        v |= 1u << 5;
    if (c->dev && !c->dev->readonly)
        v |= 1u << 7;
    v |= 1u << 10;
    bool busy = s->xcard == (s->port & 1) && s->active && !s->reading && s->data_at != NDS_NEVER;
    if (!busy)
        v |= 1u << 23;
    v |= s->cmd_at == NDS_NEVER ? 1u << 29 : 1u << 30;
    return v;
}

static void consumed(rl_nds *m, uint64_t t)
{
    nds_sdmmc *s = sd(m);
    s->full = false;
    s->pos = 0;
    if (data32(s) && s->blkcnt32 > 1)
        s->blkcnt32--;
    if (s->last || !s->active) {
        s->active = false;
    } else {
        post(m, &s->ev_data, &s->data_at, t + block_ticks(s, s->len));
    }
    irq_update(m, t);
}

static uint32_t fifo_read(rl_nds *m, unsigned bytes, bool peek, uint64_t t)
{
    nds_sdmmc *s = sd(m);
    if (!s->full || !s->reading) {
        if (!peek)
            flag(m, IRQ_TXUNDERRUN, t);
        return 0;
    }
    uint32_t v = 0;
    for (unsigned i = 0; i < bytes && s->pos + i < s->len; i++)
        v |= (uint32_t)s->buf[s->pos + i] << (8 * i);
    if (peek)
        return v;
    s->fifo_word = bytes == 4 && s->pos + bytes <= s->len && s->emmc_block && !s->regdata && nds_sdmmc_on_emmc(m);
    s->pos += bytes;
    if (s->pos >= s->len)
        consumed(m, t);
    else
        irq_update(m, t);
    return v;
}

static void fifo_write(rl_nds *m, unsigned bytes, uint32_t v, uint64_t t)
{
    nds_sdmmc *s = sd(m);
    if (s->full || (s->active && s->reading)) {
        flag(m, IRQ_RXOVERFLOW, t);
        return;
    }
    if (!s->active)
        s->len = s->blklen16 ? s->blklen16 : 0x200;
    for (unsigned i = 0; i < bytes && s->pos < s->len; i++)
        s->buf[s->pos++] = (uint8_t)(v >> (8 * i));
    if (s->pos >= s->len) {
        s->full = true;
        if (s->active && s->cmd_at == NDS_NEVER)
            post(m, &s->ev_data, &s->data_at, t + block_ticks(s, s->len));
    }
    irq_update(m, t);
}

static uint32_t read16(rl_nds *m, uint32_t a, bool peek, uint64_t t)
{
    nds_sdmmc *s = sd(m);
    switch (a) {
    case 0x800:
        return s->cmd;
    case 0x802:
        return 0x200u | (s->port & 0xF);
    case 0x804:
        return s->param & 0xFFFF;
    case 0x806:
        return s->param >> 16;
    case 0x808:
        return s->stop & 0x101;
    case 0x80A:
        return s->blkcnt16;
    case 0x81C:
        return status(s) & 0xFFFF;
    case 0x81E:
        return status(s) >> 16;
    case 0x820:
        return s->irq_mask & 0xFFFF;
    case 0x822:
        return s->irq_mask >> 16;
    case 0x824:
        return s->clk & 0x7FF;
    case 0x826:
        return s->blklen16;
    case 0x828:
        return s->option | 0x4000u;
    case 0x82C:
        return s->err & 0xFFFF;
    case 0x82E:
        return s->err >> 16;
    case 0x830:
        return !s->soft || data32(s) ? 0 : fifo_read(m, 2, peek, t);
    case 0x834:
        return s->card_irq_ctl & 0x305;
    case 0x836:
        return s->card_irq_stat;
    case 0x838:
        return s->card_irq_mask & 0xC007;
    case 0x840:
        return 0x3F;
    case 0x842:
        return 0x2A;
    case 0x8B2:
        return 0xFFFF;
    case 0x8BA:
        return 0x0200;
    case 0x8D8:
        return 0x1010u | (s->data_ctl & 0x22);
    case 0x8E0:
        return 6u | (s->soft & 1);
    case 0x8E2:
        return 0x0009;
    case 0x8F2:
        return s->unk_f2 & 3;
    case 0x8F4:
        return s->unk_f4 & 0x770;
    case 0x8F6:
        return s->card[1].dev && s->card[1].dev->readonly;
    case 0x8F8:
        return s->card[1].dev ? 4 : 0;
    case 0x8FA:
        return 4;
    case 0x8FC:
        return (s->ext_irq_mask & 0xFF) | 0x24;
    case 0x8FE:
        return ((s->ext_irq_mask >> 16) & 0xFF) | 0x24;
    case 0x900: {
        bool full = data32(s) && s->full && s->pos == 0;
        bool empty = !s->full && s->pos == 0;
        return (s->data32_irq & 0x1802u) | (full ? 0x100u : 0) | (data32(s) && !empty ? 0x200u : 0);
    }
    case 0x904:
        return s->blklen32 & 0x3FF;
    case 0x908:
        return s->blkcnt32;
    default:
        if (a >= 0x80C && a < 0x81C)
            return s->resp[(a - 0x80C) / 2];
        return 0;
    }
}

static void write16(rl_nds *m, uint32_t a, uint16_t v, uint16_t mask, uint64_t t)
{
    nds_sdmmc *s = sd(m);
    uint16_t old = (uint16_t)read16(m, a, true, t);
    uint16_t w = (uint16_t)((old & ~mask) | (v & mask));
    switch (a) {
    case 0x800: {
        if (!(s->soft & 1))
            return;
        unsigned idx = w & 0x3F;
        unsigned response = w & CMD_RESPONSE_MASK;
        bool invalid_data = (w & 0x800) && response && (response == CMD_RESPONSE_NONE || idx == 12);
        if (s->cmd_at != NDS_NEVER || invalid_data) {
            flag(m, IRQ_ILA, t);
            return;
        }
        if (response == 0x100 || response == 0x200) {
            nds_stop(m, response == 0x100 ? "DSi SD/MMC: unsupported SD_CMD response encoding 1"
                                         : "DSi SD/MMC: unsupported SD_CMD response encoding 2");
            return;
        }
        if (s->read_timeout) {
            cancel(m, &s->ev_data, &s->data_at);
            s->read_timeout = false;
        }
        s->cmd = w;
        s->err = ERR_ALWAYS;
        unsigned n = s->port & 1;
        s->cmdcard = (uint8_t)n;
        nds_sdcard *c = &s->card[n];
        uint64_t clk = sdclk(s, false);
        if (!c->dev || !clk) {
            s->timeout = true;
            post(m, &s->ev_cmd, &s->cmd_at, t + (uint64_t)TIMEOUT_SDCLK * sdclk(s, true));
            return;
        }
        run_cmd(m, n, idx, s->param);
        if (response == CMD_RESPONSE_NONE) {
            s->rkind = R_NONE;
        } else if (response >= CMD_RESPONSE_48 && s->rkind == R_NONE) {
            s->rkind = R_TIMEOUT;
        }
        s->timeout = s->rkind == R_TIMEOUT;
        uint64_t len = s->timeout ? TIMEOUT_SDCLK : s->rkind == R_NONE ? 0x30 : s->rkind == R_136 ? CMD_SDCLK + 88 : CMD_SDCLK;
        post(m, &s->ev_cmd, &s->cmd_at, t + len * clk);
        return;
    }
    case 0x802:
        s->port = w & 0xF;
        return;
    case 0x804:
        s->param = (s->param & 0xFFFF0000u) | w;
        return;
    case 0x806:
        s->param = (s->param & 0xFFFFu) | (uint32_t)w << 16;
        return;
    case 0x808:
        if (s->soft)
            s->stop = w & 0x101;
        return;
    case 0x80A:
        s->blkcnt16 = w;
        return;
    case 0x81C:
    case 0x81E: {
        uint32_t sh = a == 0x81E ? 16 : 0;
        uint32_t ack = (uint32_t)(uint16_t)~v & mask;
        s->irq_stat &= ~(ack << sh);
        irq_update(m, t);
        return;
    }
    case 0x820:
        s->irq_mask = (s->irq_mask & 0xFFFF0000u) | (w & (IRQ_FLAGS & 0xFFFF));
        irq_update(m, t);
        return;
    case 0x822:
        s->irq_mask = (s->irq_mask & 0xFFFFu) | (uint32_t)(w & (IRQ_FLAGS >> 16)) << 16;
        irq_update(m, t);
        return;
    case 0x824:
        s->clk = w & (s->soft ? 0x7FF : 0x2FF);
        return;
    case 0x826:
        s->blklen16 = w & 0x3FF;
        if (s->blklen16 > 0x200)
            s->blklen16 = 0x200;
        return;
    case 0x828:
        if (s->soft)
            s->option = w & 0x80FF;
        return;
    case 0x830:
        if (!data32(s))
            fifo_write(m, 2, v, t);
        return;
    case 0x834:
        s->card_irq_ctl = w & 0x305;
        return;
    case 0x836:
        s->card_irq_stat &= (uint16_t)(v | ~mask);
        return;
    case 0x838:
        s->card_irq_mask = w & 0xC007;
        return;
    case 0x8D8:
        s->data_ctl = w & 0x22;
        irq_update(m, t);
        return;
    case 0x8E0:
        s->soft = w & 1;
        if (!(w & 1))
            soft_reset(m);
        return;
    case 0x8F2:
        s->unk_f2 = w & 3;
        return;
    case 0x8F4:
        s->unk_f4 = w & 0x770;
        return;
    case 0x8FC:
        s->ext_irq_mask = (s->ext_irq_mask & 0xFFFF0000u) | (w & 0xDB);
        return;
    case 0x8FE:
        s->ext_irq_mask = (s->ext_irq_mask & 0xFFFFu) | (uint32_t)(w & 0xDB) << 16;
        return;
    case 0x900:
        if (w & 0x400) {
            s->full = false;
            s->pos = 0;
        }
        s->data32_irq = w & 0x1802;
        irq_update(m, t);
        return;
    case 0x904:
        s->blklen32 = w & 0x3FF;
        return;
    case 0x908:
        s->blkcnt32 = w;
        return;
    default:
        return;
    }
}

/**
 * coverage: nds/dsi sdmmc.reg.portselect sdmmc.reg.param sdmmc.reg.stop sdmmc.reg.blkcount16
 * coverage: nds/dsi sdmmc.reg.irqstatus sdmmc.reg.irqmask sdmmc.reg.clk sdmmc.reg.blklen16
 * coverage: nds/dsi sdmmc.reg.option sdmmc.reg.error sdmmc.reg.fifo16 sdmmc.reg.cardirq sdmmc.reg.datactl
 * coverage: nds/dsi sdmmc.reg.reset sdmmc.reg.wrprotect sdmmc.reg.extirq sdmmc.reg.fifo32 sdmmc.reg.irq32
 * coverage: nds/dsi sdmmc.reg.blklen32 sdmmc.reg.blkcount32 sdmmc.reg.fixed sdmmc.irq sdmmc.scfg
 * coverage: nds/registers arm7:0x04004802 arm7:0x04004804 arm7:0x04004808 arm7:0x0400480A
 * coverage: nds/registers arm7:0x0400481C arm7:0x04004820 arm7:0x04004824 arm7:0x04004826
 * coverage: nds/registers arm7:0x04004828 arm7:0x0400482C arm7:0x04004830 arm7:0x04004834 arm7:0x04004836
 * coverage: nds/registers arm7:0x04004838 arm7:0x040048D8 arm7:0x040048E0 arm7:0x040048F6 arm7:0x040048F8
 * coverage: nds/registers arm7:0x040048FC arm7:0x04004900 arm7:0x04004904 arm7:0x04004908 arm7:0x0400490C
 */
uint32_t nds_sdmmc_read(rl_nds *m, uint32_t off, uint64_t now, bool peek)
{
    uint32_t a = off - 0x4000;
    if (a == 0x90C)
        return data32(sd(m)) ? fifo_read(m, 4, peek, now) : 0;
    return read16(m, a, peek, now) | read16(m, a + 2, peek, now) << 16;
}

void nds_sdmmc_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now)
{
    uint32_t a = off - 0x4000;
    if (a == 0x90C) {
        if (data32(sd(m)))
            fifo_write(m, 4, v, now);
        return;
    }
    if (mask & 0xFFFF)
        write16(m, a, (uint16_t)v, (uint16_t)mask, now);
    if (mask >> 16)
        write16(m, a + 2, (uint16_t)(v >> 16), (uint16_t)(mask >> 16), now);
}

/**
 * coverage: nds/dsi sdmmc.cmd.general sdmmc.cmd.read sdmmc.cmd.write sdmmc.cmd.app sdmmc.cmd.special sdmmc.card.sd
 * coverage: nds/dsi sdmmc.card.sdhc sdmmc.card.insert sdmmc.card.writeprotect sdmmc.card.regs sdmmc.emmc
 * coverage: nds/dsi sdmmc.emmc.extcsd sdmmc.ndma
 */
int rl_nds_dsi_attach_storage(rl_nds *m, int slot, rl_nds_blockdev *d)
{
    if (slot != RL_NDS_STORAGE_SD && slot != RL_NDS_STORAGE_EMMC)
        return -1;
    nds_sdmmc *s = sd(m);
    nds_sdcard *c = &s->card[slot];
    if (c->dev == d)
        return 0;
    bool had = c->dev != NULL;
    if (had && s->cmd_at != NDS_NEVER && s->cmdcard == slot) {
        cancel(m, &s->ev_cmd, &s->cmd_at);
        s->timeout = false;
    }
    bool abort_data = had && s->active && s->xcard == slot;
    if (had && s->read_timeout && s->xcard == slot) {
        cancel(m, &s->ev_data, &s->data_at);
        s->read_timeout = false;
    }
    if (abort_data) {
        cancel(m, &s->ev_data, &s->data_at);
        nds_ndma_abort_sdmmc(m);
        s->active = false;
        s->full = false;
        s->pos = 0;
        s->irq_stat &= ~(IRQ_RXRDY | IRQ_TXRQ);
    }
    if (c->dev)
        c->dev->close(c->dev);
    c->dev = d;
    c->unflushed = false;
    card_reset(c, slot == RL_NDS_STORAGE_EMMC);
    if (slot == RL_NDS_STORAGE_SD && m->dsi.on && s->soft && (had || d))
        flag(m, d ? IRQ_INSERT | IRQ_INSERT_A : IRQ_REMOVE | IRQ_REMOVE_A, nds_now(m, RL_NDS_ARM7));
    else if (abort_data)
        irq_update(m, nds_now(m, RL_NDS_ARM7));
    return 0;
}

int rl_nds_dsi_storage_flush(rl_nds *m)
{
    int rc = 0;
    for (unsigned i = 0; i < 2; i++) {
        nds_sdcard *c = &sd(m)->card[i];
        if (!c->dev || !c->unflushed)
            continue;
        if (c->dev->flush(c->dev) == 0)
            c->unflushed = false;
        else
            rc = -1;
    }
    return rc;
}

int rl_nds_dsi_storage_poll(rl_nds *m, uint64_t quiet)
{
    uint64_t now = nds_now(m, RL_NDS_ARM7);
    int rc = 0;
    for (unsigned i = 0; i < 2; i++) {
        nds_sdcard *c = &sd(m)->card[i];
        if (!c->dev || !c->unflushed || now < c->wrote_at || now - c->wrote_at < quiet)
            continue;
        if (c->dev->flush(c->dev) == 0) {
            c->unflushed = false;
            if (rc == 0)
                rc = 1;
        } else {
            c->wrote_at = now;
            rc = -1;
        }
    }
    return rc;
}

void nds_sdmmc_free(rl_nds *m)
{
    for (unsigned i = 0; i < 2; i++) {
        nds_sdcard *c = &sd(m)->card[i];
        if (c->dev)
            c->dev->close(c->dev);
        c->dev = NULL;
    }
}

void nds_stop(rl_nds *m, const char *why)
{
    if (m->stop_why[0])
        return;
    snprintf(m->stop_why, sizeof m->stop_why, "%s", why);
    if (m->stop_fn)
        m->stop_fn(m->stop_user, m->stop_why);
}

void rl_nds_set_stop_hook(rl_nds *m, rl_nds_stop_fn *fn, void *user)
{
    m->stop_fn = fn;
    m->stop_user = user;
}

const char *rl_nds_stop_reason(const rl_nds *m) { return m->stop_why[0] ? m->stop_why : NULL; }
