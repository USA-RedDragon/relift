/**
 * @file scfg.c
 * @brief The DSi mode of the machine: the SCFG registers of both CPUs, the main RAM limit they select, the
 * new shared WRAM (WRAM-A, B and C) with its slot registers MBK1 to MBK9 and the two address maps' windows onto it.
 *
 * Fresh C from GBATEK ("DSi Control Registers (SCFG)", "DSi New Shared WRAM", "DSi I/O Map"). The DS mode answers
 * every address here with zero and ignores writes.
 */
#include "nds_int.h"

/**
 * Reset values when the machine runs a DSi title (GBATEK "DSi Control Registers (SCFG)"): SCFG_EXT9 8307F100h (DSi
 * firmware, DSi cartridges and DSiware), SCFG_EXT7 93FFFB06h (DSi firmware), SCFG_A9ROM 01h (DSi ROM mapped, lower
 * 32 KiB only: the value that tells a DSi in DSi mode), SCFG_CLK 0084h. The launcher's ARM7 side is not given by
 * GBATEK: SCFG_ROM bit 8 is set like the ARM9's bit 0, SCFG_CLK7 has every clock running (0187h), and the card
 * interface reports an inserted cartridge that is powered on (state 2), the second slot ejected. The delays are the
 * firmware's 1988h and 264Ch.
 */
enum {
    EXT9_DEFAULT = 0x8307F100u,
    EXT7_DEFAULT = 0x93FFFB06u,
    ROM_DEFAULT = 0x0101u,
    CLK9_DEFAULT = 0x0004u,
    CLK7_DEFAULT = 0x0187u,
    MC_DEFAULT = 0x0018u,
    INSERT_DELAY = 0x1988u,
    PWROFF_DELAY = 0x264Cu,
};

enum {
    ROM_BITS = 0x00010703u,
    CLK9_BITS = 0x0107u,
    CLK7_BITS = 0x0187u,
    JTAG_BITS = 0x0103u,
    EXT9_BITS = 0x8007F19Fu,
    EXT7_BITS = 0x93FF0F07u,
    EXT7_FROM9 = 0x0000F080u,
    EXT_MIRROR = 0x03000000u,
    MC_BITS = 0x800Cu,
    MBK6_BITS = 0x1FF03FF0u,
    MBK78_BITS = 0x1FF83FF8u,
    MBK9_BITS = 0x00FFFF0Fu,
    EXT_SCFG = 0x80000000u,
    EXT_WRAM = 0x02000000u,
    EXT_IRQ = 0x00000100u,
};

/** @brief Offsets of the new shared WRAM banks in rl_nds.nwram: WRAM-A, then B, then C. */
enum { NW_A = 0, NW_B = 0x40000, NW_C = 0x80000 };

/** @brief The main RAM limit field (SCFG_EXT9 bits 14 and 15) and the address mask it gives. */
static void apply_ram(rl_nds *m)
{
    unsigned mode = (m->dsi.ext9 >> 14) & 3;
    m->main_mask = m->dsi.on && mode >= 2 ? RL_NDS_DSI_MAIN_SIZE - 1 : RL_NDS_MAIN_SIZE - 1;
}

/**
 * @brief Puts the ARM9's clock at the rate SCFG_CLK bit 0 selects, in DSi mode: 67 MHz, one cycle a tick, or 134 MHz,
 * two cycles a tick (rl_sched_set_rate shift 1). The switch takes effect at the write, with no delay: GBATEK asks the
 * program to make it from the instruction TCM and wait 8 cycles before other memory, and gives no cost of its own.
 * Lifted code charges its core cycles (internal cycles, TCM, cache hits) in cycles and the bus in ticks
 * (nds_charge), so a cycle cost that was lifted at 67 MHz takes half the time at 134 MHz without a rebuild.
 *
 * coverage: nds/dsi scfg.clk.arm9
 */
void nds_scfg_clock(rl_nds *m)
{
    uint8_t fast = m->dsi.on && (m->dsi.clk9 & 1u);
    if (fast == m->dsi.fast9)
        return;
    m->dsi.fast9 = fast;
    if (m->cpu[RL_NDS_ARM9])
        rl_sched_set_rate(m->cpu[RL_NDS_ARM9], 1, fast);
}

/**
 * @brief Boot values of the DSi control registers, or the ARM7 ports a DSi title keeps in DS mode.
 * coverage: nds/dsi modes.dsmode.visible
 */
void nds_scfg_reset(rl_nds *m)
{
    if (m->sched)
        rl_sched_cancel(m->sched, &m->slot1_insert);
    bool on = m->dsi.on, ntr = m->dsi.ntr;
    uint8_t fast = m->dsi.fast9;
    m->dsi = (nds_dsi){.on = on, .ntr = ntr, .fast9 = fast};
    if (on) {
        m->dsi.ext9 = EXT9_DEFAULT & EXT9_BITS;
        m->dsi.ext7 = EXT7_DEFAULT & EXT7_BITS;
        m->dsi.rom = ROM_DEFAULT;
        m->dsi.clk9 = CLK9_DEFAULT;
        m->dsi.clk7 = CLK7_DEFAULT;
        m->dsi.mc = MC_DEFAULT;
        m->dsi.insert_delay = INSERT_DELAY;
        m->dsi.pwroff_delay = PWROFF_DELAY;
    } else if (ntr) {
        m->dsi.ext7 = NDS_EXT7_SNDEX | NDS_EXT7_GPIO;
    }
    apply_ram(m);
    nds_scfg_clock(m);
}

void rl_nds_set_dsi(rl_nds *m, bool on)
{
    m->dsi.on = on;
    m->dsi.ntr = false;
    nds_scfg_reset(m);
    nds_irq_reset(m);
}

bool rl_nds_is_dsi(const rl_nds *m) { return m->dsi.on; }

void rl_nds_dsi_set_ext(rl_nds *m, uint32_t ext9, uint32_t ext7)
{
    if (!m->dsi.on)
        return;
    m->dsi.ext9 = ext9 & EXT9_BITS;
    m->dsi.ext7 = ext7 & EXT7_BITS;
    apply_ram(m);
}

static uint32_t merge(uint32_t old, uint32_t v, uint32_t mask, uint32_t writable)
{
    mask &= writable;
    return (old & ~mask) | (v & mask);
}

/** @brief SCFG_EXT9 as the ARM9 reads it: bits 24 and 25 show what the ARM7 set. */
static uint32_t ext9_value(const rl_nds *m) { return m->dsi.ext9 | (m->dsi.ext7 & EXT_MIRROR); }

/** @brief SCFG_EXT7 as the ARM7 reads it: bits 7 and 12 to 15 show what the ARM9 set. */
static uint32_t ext7_value(const rl_nds *m) { return m->dsi.ext7 | (m->dsi.ext9 & EXT7_FROM9); }

/** @brief The bit that gates the SCFG and MBK window for cpu (SCFG_EXT9 or SCFG_EXT7 bit 31). */
static bool open_for(const rl_nds *m, unsigned cpu)
{
    return ((cpu == RL_NDS_ARM9 ? m->dsi.ext9 : m->dsi.ext7) & EXT_SCFG) != 0;
}

static unsigned slot_base(unsigned reg) { return reg == 0 ? 0 : 4 * reg; }

/**
 * @brief GBATEK SCFG_MC: a request for power off lasts SCFG_CARD_PWROFF_DELAY units of 1024 ticks.
 * coverage: nds/dsi scfg.mc.power cartridge.slot.power
 */
static uint16_t mc_value(const rl_nds *m, unsigned cpu)
{
    uint16_t mc = m->dsi.mc;
    if ((mc & 12u) == 12u && nds_now(m, cpu) >= m->dsi.mc_off_at)
        mc &= (uint16_t)~12u;
    return mc;
}

static void mc_write(rl_nds *m, uint32_t v, uint32_t mask)
{
    nds_dsi *d = &m->dsi;
    uint16_t old = mc_value(m, RL_NDS_ARM7);
    d->mc = (uint16_t)merge(old, v, mask, MC_BITS);
    if (!((d->mc ^ old) & 12u))
        return;
    uint64_t now = nds_now(m, RL_NDS_ARM7);
    if ((d->mc & 12u) == 12u)
        d->mc_off_at = now + (uint64_t)d->pwroff_delay * 1024;
    if ((d->mc & 12u) != 8u)
        nds_cart_assert_reset(m, now);
}

/** @brief MBK1 to MBK5 (reg 0 to 4) as one word of four bank bytes: A0-A3, B0-B3, B4-B7, C0-C3, C4-C7. */
static uint32_t slot_word(const rl_nds *m, unsigned reg)
{
    const uint8_t *s = &m->dsi.slot[slot_base(reg)];
    return (uint32_t)s[0] | (uint32_t)s[1] << 8 | (uint32_t)s[2] << 16 | (uint32_t)s[3] << 24;
}

/**
 * coverage: nds/dsi scfg.a9rom.upper scfg.a9rom.nds scfg.a7rom.upper scfg.a7rom.nds scfg.rom.consoleid scfg.rom.setonce
 * coverage: nds/dsi scfg.a9rom.detect scfg.clk.dsp scfg.clk.cam scfg.clk.wram scfg.clk.camext scfg.clk7.sd scfg.clk7.misc
 * coverage: nds/dsi scfg.clk7.wram scfg.clk7.tsc scfg.rst.dsp scfg.jtag scfg.ext9.dma scfg.ext9.geometry scfg.ext9.render
 * coverage: nds/dsi scfg.ext9.2d scfg.ext9.divider scfg.ext9.card scfg.ext9.irq scfg.ext9.lcd scfg.ext9.vram
 * coverage: nds/dsi scfg.ext9.ramlimit scfg.ext9.access.ndma scfg.ext9.access.cam scfg.ext9.access.dsp scfg.ext9.slot2
 * coverage: nds/dsi scfg.ext9.wram scfg.ext9.access.scfg scfg.ext9.default scfg.ext7.dma scfg.ext7.sounddma scfg.ext7.sound
 * coverage: nds/dsi scfg.ext7.card scfg.ext7.irq scfg.ext7.spi scfg.ext7.sounddma2 scfg.ext7.unknown scfg.ext7.lcd
 * coverage: nds/dsi scfg.ext7.vram scfg.ext7.ramlimit scfg.ext7.access.ndma scfg.ext7.access.aes scfg.ext7.access.sdmmc
 * coverage: nds/dsi scfg.ext7.access.sdio scfg.ext7.access.mic scfg.ext7.access.sndex scfg.ext7.access.i2c
 * coverage: nds/dsi scfg.ext7.access.gpio scfg.ext7.slot2 scfg.ext7.access.wram scfg.ext7.access.scfg scfg.ext7.default
 * coverage: nds/dsi scfg.mc.insertdelay scfg.mc.pwroffdelay scfg.wl scfg.op scfg.access.unavailable scfg.enablebits
 * coverage: nds/registers arm9:0x04004000 arm9:0x04004004 arm9:0x04004006 arm9:0x04004008 arm9:0x04004010
 * coverage: nds/registers arm7:0x04004000 arm7:0x04004004 arm7:0x04004006 arm7:0x04004008 arm7:0x04004010
 * coverage: nds/registers arm7:0x04004012 arm7:0x04004014 arm7:0x04004020 arm7:0x04004024
 * coverage: nds/registers arm7:0x04004040 arm7:0x04004044 arm7:0x04004048 arm7:0x0400404C arm7:0x04004050
 * coverage: nds/registers arm7:0x04004054 arm7:0x04004058 arm7:0x0400405C arm7:0x04004060
 * coverage: nds/dsi nwram.mbk1 nwram.mbk2 nwram.mbk3 nwram.mbk4 nwram.mbk5 nwram.mbk6 nwram.mbk7 nwram.mbk8 nwram.mbk9
 */
uint32_t nds_scfg_read(rl_nds *m, unsigned cpu, uint32_t off)
{
    if (!m->dsi.on || !open_for(m, cpu))
        return 0;
    if (off >= 0x4040 && off < 0x4054)
        return slot_word(m, (off - 0x4040) / 4);
    if (off >= 0x4054 && off < 0x4060)
        return m->dsi.win[cpu][(off - 0x4054) / 4];
    if (off == 0x4060)
        return m->dsi.mbk9;
    const nds_dsi *d = &m->dsi;
    if (cpu == RL_NDS_ARM9) {
        switch (off) {
        case 0x4000:
            return d->rom & 3;
        case 0x4004:
            return (uint32_t)(d->clk9 | (d->clk7 & 0x80)) | (uint32_t)d->rst << 16;
        case 0x4008:
            return ext9_value(m);
        case 0x4010:
            return mc_value(m, cpu);
        default:
            return 0;
        }
    }
    switch (off) {
    case 0x4000:
        return d->rom;
    case 0x4004:
        return d->clk7 | (uint32_t)d->jtag << 16;
    case 0x4008:
        return ext7_value(m);
    case 0x4010:
        return mc_value(m, cpu) | (uint32_t)d->insert_delay << 16;
    case 0x4014:
        return d->pwroff_delay;
    case 0x4020:
        return d->wl;
    case 0x4024:
        return d->op;
    default:
        return 0;
    }
}

/** @brief A write of the bytes of mask to the slot bytes of MBK1 to MBK5 (reg 0 to 4) that MBK9 leaves writable. */
static void slot_write(rl_nds *m, unsigned reg, uint32_t v, uint32_t mask)
{
    for (unsigned i = 0; i < 4; i++) {
        if (!(mask >> (8 * i) & 0xFF))
            continue;
        unsigned bank = slot_base(reg) + i;
        if (m->dsi.mbk9 >> (bank < 4 ? bank : bank + 4) & 1)
            continue;
        uint8_t b = (uint8_t)(v >> (8 * i));
        m->dsi.slot[bank] = b & (bank < 4 ? 0x8D : 0x9F);
    }
}

void nds_scfg_write(rl_nds *m, unsigned cpu, uint32_t off, uint32_t v, uint32_t mask)
{
    nds_dsi *d = &m->dsi;
    if (!d->on || !open_for(m, cpu))
        return;
    if (off >= 0x4040 && off < 0x4054) {
        if (cpu == RL_NDS_ARM9)
            slot_write(m, (off - 0x4040) / 4, v, mask);
        return;
    }
    if (off >= 0x4054 && off < 0x4060) {
        unsigned i = (off - 0x4054) / 4;
        d->win[cpu][i] = merge(d->win[cpu][i], v, mask, i == 0 ? MBK6_BITS : MBK78_BITS);
        return;
    }
    if (off == 0x4060) {
        if (cpu == RL_NDS_ARM7)
            d->mbk9 = merge(d->mbk9, v, mask, MBK9_BITS);
        return;
    }
    if (cpu == RL_NDS_ARM9) {
        switch (off) {
        case 0x4004:
            d->clk9 = (uint16_t)merge(d->clk9, v, mask & 0xFFFF, CLK9_BITS & ~0x80u);
            d->rst = (uint16_t)merge(d->rst, v >> 16, mask >> 16, 1);
            nds_scfg_clock(m);
            break;
        case 0x4008:
            d->ext9 = merge(d->ext9, v, mask, EXT9_BITS);
            apply_ram(m);
            break;
        default:
            break;
        }
        return;
    }
    switch (off) {
    case 0x4000:
        d->rom |= v & mask & ROM_BITS;
        break;
    case 0x4004:
        if ((d->clk7 ^ v) & mask & 1)
            nds_sdmmc_clock(m, (v & 1) != 0, nds_now(m, cpu));
        d->clk7 = (uint16_t)merge(d->clk7, v, mask & 0xFFFF, CLK7_BITS);
        d->jtag = (uint16_t)merge(d->jtag, v >> 16, mask >> 16, JTAG_BITS);
        break;
    case 0x4008:
        d->ext7 = merge(d->ext7, v, mask, EXT7_BITS);
        break;
    case 0x4010:
        mc_write(m, v, mask);
        d->insert_delay = (uint16_t)merge(d->insert_delay, v >> 16, mask >> 16, 0xFFFF);
        break;
    case 0x4014:
        d->pwroff_delay = (uint16_t)merge(d->pwroff_delay, v, mask & 0xFFFF, 0xFFFF);
        break;
    case 0x4020:
        d->wl = (uint16_t)merge(d->wl, v, mask & 0xFFFF, 1);
        break;
    default:
        break;
    }
}

void rl_nds_dsi_set_mbk(rl_nds *m, unsigned n, unsigned cpu, uint32_t v)
{
    nds_dsi *d = &m->dsi;
    if (!d->on || n < 1 || n > 9 || cpu > 1)
        return;
    if (n <= 5) {
        for (unsigned i = 0; i < 4; i++) {
            unsigned bank = slot_base(n - 1) + i;
            d->slot[bank] = (uint8_t)(v >> (8 * i)) & (bank < 4 ? 0x8D : 0x9F);
        }
    } else if (n <= 8) {
        d->win[cpu][n - 6] = v & (n == 6 ? MBK6_BITS : MBK78_BITS);
    } else {
        d->mbk9 = v & MBK9_BITS;
    }
}

/** @brief The byte of new shared WRAM that bank of window w (0 A, 1 B, 2 C) gives cpu at addr, when a bank is mapped there. */
static bool bank_byte(rl_nds *m, unsigned cpu, unsigned w, uint32_t addr, uint8_t **p)
{
    static const uint8_t first[3] = {0, 4, 12}, count[3] = {4, 8, 8};
    static const uint32_t base[3] = {NW_A, NW_B, NW_C};
    uint32_t span = w == 0 ? 0x10000u : 0x8000u;
    uint32_t win = m->dsi.win[cpu][w];
    uint32_t start = 0x03000000u + (w == 0 ? (win >> 4 & 0xFF) * 0x10000u : (win >> 3 & 0x1FF) * 0x8000u);
    uint32_t end = 0x03000000u + (w == 0 ? (win >> 20 & 0x1FF) * 0x10000u : (win >> 19 & 0x3FF) * 0x8000u);
    if (addr < start || addr >= end)
        return false;
    static const uint8_t sizes[2][4] = {{0, 0, 1, 3}, {0, 1, 3, 7}};
    unsigned slot = (addr / span) & sizes[w != 0][win >> 12 & 3];
    *p = NULL;
    for (unsigned b = 0; b < count[w]; b++) {
        uint8_t s = m->dsi.slot[first[w] + b];
        unsigned master = w == 0 ? (s & 1) : (s & 3);
        unsigned off = w == 0 ? (s >> 2 & 3) : (s >> 2 & 7);
        if ((s & 0x80) && master == (cpu == RL_NDS_ARM7 ? 1u : 0u) && off == slot) {
            *p = &m->nwram[base[w] + b * span + (addr & (span - 1))];
            break;
        }
    }
    return true;
}

/**
 * coverage: nds/dsi nwram.a nwram.b nwram.c nwram.master.arm9 nwram.master.arm7 nwram.master.dsp nwram.overlap.region
 * coverage: nds/dsi nwram.empty.slot nwram.access.enable memory.wram.7000000
 */
bool nds_nwram_at(rl_nds *m, unsigned cpu, uint32_t addr, uint8_t **p)
{
    if (!m->dsi.on || !(m->dsi.ext7 & EXT_WRAM))
        return false;
    for (unsigned w = 0; w < 3; w++)
        if (bank_byte(m, cpu, w, addr, p))
            return true;
    return false;
}
