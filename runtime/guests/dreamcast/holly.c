/**
 * @file holly.c
 * @brief Holly's system bus block and the PVR register file (dc.h): the
 * normal, external and error interrupt status registers, the level 2, 4
 * and 6 masks that drive the SH-4's IRL input, register storage for the
 * rest of the SB block and the PVR, and the SPG line counter that raises
 * the vertical and horizontal blank interrupts.
 *
 * Facts: KallistiOS kernel/arch/dreamcast/include/dc/asic.h and pvr_regs.h
 * (BSD-3) for the addresses and bits; the SPG timing fields and the PVR
 * ID and revision values are read from flycast's pvr_regs (facts only).
 * ISTNRM bit 30 and 31 read 1 while ISTEXT or ISTERR has a bit set. The
 * level 6, 4 and 2 masks drive IRL 9, 11 and 13 (dc.h). The SPG counts
 * lines of SPG_LOAD.hcount + 1 pixel clocks, at 27 MHz when FB_R_CTRL bit
 * 23 is set and 13.5 MHz otherwise, over SPG_LOAD.vcount + 1 lines; a
 * line's blank interrupts fire at its start. A DMA start register written
 * with bit 0 set, STARTRENDER and TA_LIST_INIT stop as unimplemented.
 */
#include "dc_int.h"

enum {
    SB_IML2EXT = 0x005F6914u,
    SB_IML2ERR = 0x005F6918u,
    SB_IML4EXT = 0x005F6924u,
    SB_IML4ERR = 0x005F6928u,
    SB_IML6EXT = 0x005F6934u,
    SB_IML6ERR = 0x005F6938u,
    PVR_STARTRENDER = 0x005F8014u,
    PVR_TA_LIST_INIT = 0x005F8144u,
    PVR_ID_VALUE = 0x17FD11DBu,
    PVR_REVISION_VALUE = 0x00000011u,
    PCLK_HZ = 27000000u,
};

static const uint32_t dma_starts[] = {
    0x005F6808u, 0x005F6820u, 0x005F6C18u, 0x005F7418u, 0x005F7818u,
    0x005F7838u, 0x005F7858u, 0x005F7878u, 0x005F7C18u,
};

static uint32_t *sb(rl_dc *m, uint32_t addr) { return &m->sb[(addr - RL_DC_SB_BASE) / 4u]; }
static uint32_t sbv(const rl_dc *m, uint32_t addr) { return m->sb[(addr - RL_DC_SB_BASE) / 4u]; }
static uint32_t *pvr(rl_dc *m, uint32_t addr) { return &m->pvr[(addr - RL_DC_PVR_BASE) / 4u]; }
static uint32_t pvrv(const rl_dc *m, uint32_t addr) { return m->pvr[(addr - RL_DC_PVR_BASE) / 4u]; }

static uint32_t nrm(const rl_dc *m)
{
    return m->istnrm | (m->istext ? 1u << 30 : 0) | (m->isterr ? 1u << 31 : 0);
}

static bool level(const rl_dc *m, uint32_t nrm_mask, uint32_t ext_mask, uint32_t err_mask)
{
    return (m->istnrm & sbv(m, nrm_mask)) || (m->istext & sbv(m, ext_mask)) || (m->isterr & sbv(m, err_mask));
}

/// coverage: dreamcast/registers 0x005F6900 0x005F6904 0x005F6908 0x005F6910 0x005F6914 0x005F6918 0x005F6920 0x005F6924 0x005F6928 0x005F6930 0x005F6934 0x005F6938 0x005F8000 0x005F8004 0x005F80C8 0x005F80CC 0x005F80D8 0x005F810C
uint32_t rl_dc_irl(const rl_dc *m)
{
    if (level(m, RL_DC_SB_IML6NRM, SB_IML6EXT, SB_IML6ERR))
        return 9;
    if (level(m, RL_DC_SB_IML4NRM, SB_IML4EXT, SB_IML4ERR))
        return 11;
    if (level(m, RL_DC_SB_IML2NRM, SB_IML2EXT, SB_IML2ERR))
        return 13;
    return 15;
}

void rl_dc_holly_raise(rl_dc *m, uint32_t bits)
{
    m->istnrm |= bits & RL_DC_NRM_ALL;
    dc_intc_update(m);
}

void rl_dc_holly_error(rl_dc *m, uint32_t bits)
{
    m->isterr |= bits;
    dc_intc_update(m);
}

void rl_dc_holly_ext(rl_dc *m, uint32_t ext)
{
    m->istext = ext & RL_DC_EXT_ALL;
    dc_intc_update(m);
}

uint64_t rl_dc_vblanks(const rl_dc *m) { return m->vblanks; }

static bool word_only(rl_dc *m, uint32_t addr, uint32_t size, bool write)
{
    if (size == 4)
        return true;
    dc_stop(m, "dreamcast-bad-size", "%u-byte %s of Holly register 0x%08X, which takes longwords", size,
            write ? "write" : "read", addr);
    return false;
}

uint64_t dc_sb_read(rl_dc *m, uint32_t addr, uint32_t size)
{
    if (!word_only(m, addr, size, false))
        return 0;
    switch (addr) {
    case RL_DC_SB_ISTNRM:
        return nrm(m);
    case RL_DC_SB_ISTEXT:
        return m->istext;
    case RL_DC_SB_ISTERR:
        return m->isterr;
    default:
        return sbv(m, addr & ~3u);
    }
}

void dc_sb_write(rl_dc *m, uint32_t addr, uint32_t size, uint64_t v64)
{
    if (!word_only(m, addr, size, true))
        return;
    uint32_t v = (uint32_t)v64;
    switch (addr) {
    case RL_DC_SB_ISTNRM:
        m->istnrm &= ~(v & RL_DC_NRM_ALL);
        dc_intc_update(m);
        return;
    case RL_DC_SB_ISTEXT:
        return;
    case RL_DC_SB_ISTERR:
        m->isterr &= ~v;
        dc_intc_update(m);
        return;
    case RL_DC_SB_IML2NRM:
    case RL_DC_SB_IML4NRM:
    case RL_DC_SB_IML6NRM:
        *sb(m, addr) = v & RL_DC_NRM_ALL;
        dc_intc_update(m);
        return;
    case SB_IML2EXT:
    case SB_IML4EXT:
    case SB_IML6EXT:
        *sb(m, addr) = v & RL_DC_EXT_ALL;
        dc_intc_update(m);
        return;
    case SB_IML2ERR:
    case SB_IML4ERR:
    case SB_IML6ERR:
        *sb(m, addr) = v;
        dc_intc_update(m);
        return;
    default:
        break;
    }
    for (uint32_t i = 0; i < sizeof dma_starts / sizeof dma_starts[0]; i++)
        if (addr == dma_starts[i] && (v & 1u)) {
            dc_stop(m, "dreamcast-unimplemented", "Holly DMA started by a write of 1 to 0x%08X", addr);
            return;
        }
    *sb(m, addr & ~3u) = v;
}

static uint32_t spg_status(const rl_dc *m)
{
    uint32_t vb = pvrv(m, RL_DC_SPG_VBLANK);
    uint32_t start = vb & 0x3FFu, end = vb >> 16 & 0x3FFu;
    bool blank = m->line >= start || m->line < end;
    return m->line | (m->field & 1u) << 10 | (uint32_t)blank << 11;
}

uint64_t dc_pvr_read(rl_dc *m, uint32_t addr, uint32_t size)
{
    if (!word_only(m, addr, size, false))
        return 0;
    switch (addr) {
    case RL_DC_PVR_ID:
        return PVR_ID_VALUE;
    case RL_DC_PVR_REVISION:
        return PVR_REVISION_VALUE;
    case RL_DC_SPG_STATUS:
        return spg_status(m);
    default:
        return pvrv(m, addr & ~3u);
    }
}

void dc_pvr_write(rl_dc *m, uint32_t addr, uint32_t size, uint64_t v64)
{
    if (!word_only(m, addr, size, true))
        return;
    uint32_t v = (uint32_t)v64;
    switch (addr) {
    case RL_DC_PVR_ID:
    case RL_DC_PVR_REVISION:
    case RL_DC_SPG_STATUS:
        return;
    case PVR_STARTRENDER:
        dc_stop(m, "dreamcast-unimplemented", "STARTRENDER: the PowerVR2 renderer");
        return;
    case PVR_TA_LIST_INIT:
        if (v & 0x80000000u) {
            dc_stop(m, "dreamcast-unimplemented", "TA_LIST_INIT: the tile accelerator");
            return;
        }
        break;
    default:
        break;
    }
    *pvr(m, addr & ~3u) = v;
    if (addr == RL_DC_SPG_LOAD || addr == RL_DC_FB_R_CTRL)
        dc_spg_start(m);
}

static uint64_t line_ticks(rl_dc *m)
{
    uint64_t sum = m->line_num + m->line_frac;
    m->line_frac = sum % m->line_den;
    return sum / m->line_den;
}

static bool hblank_hit(const rl_dc *m)
{
    uint32_t h = pvrv(m, RL_DC_SPG_HBLANK_INT);
    uint32_t comp = h & 0x3FFu;
    switch (h >> 12 & 3u) {
    case 0:
        return m->line == comp;
    case 1:
        return comp && m->line % comp == 0;
    default:
        return true;
    }
}

static void line_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    rl_dc *m = e->opaque;
    uint32_t vcount = pvrv(m, RL_DC_SPG_LOAD) >> 16 & 0x3FFu;
    m->line_tick = when;
    if (m->line >= vcount) {
        m->line = 0;
        if (pvrv(m, RL_DC_SPG_CONTROL) & 0x10u)
            m->field ^= 1u;
    } else {
        m->line++;
    }
    uint32_t vi = pvrv(m, RL_DC_SPG_VBLANK_INT);
    uint32_t bits = 0;
    if (m->line == (vi & 0x3FFu)) {
        bits |= RL_DC_NRM_VBLANK_IN;
        m->vblanks++;
    }
    if (m->line == (vi >> 16 & 0x3FFu))
        bits |= RL_DC_NRM_VBLANK_OUT;
    if (hblank_hit(m))
        bits |= RL_DC_NRM_HBLANK;
    if (bits)
        rl_dc_holly_raise(m, bits);
    m->next_line_tick = when + line_ticks(m);
    rl_sched_post(s, &m->line_ev, m->next_line_tick);
}

void dc_spg_start(rl_dc *m)
{
    uint32_t load = pvrv(m, RL_DC_SPG_LOAD);
    if (!m->s || !load) {
        if (m->s)
            rl_sched_cancel(m->s, &m->line_ev);
        m->spg_running = false;
        return;
    }
    uint64_t pixels = (uint64_t)(load & 0x3FFu) + 1u;
    uint64_t div = (pvrv(m, RL_DC_FB_R_CTRL) & 0x00800000u) ? 1u : 2u;
    m->line_num = pixels * RL_DC_CPU_HZ * div;
    m->line_den = PCLK_HZ;
    m->line_frac = 0;
    uint64_t now = dc_now(m);
    m->line_tick = now;
    m->spg_running = true;
    m->next_line_tick = now + line_ticks(m);
    rl_sched_post(m->s, &m->line_ev, m->next_line_tick);
}

void dc_holly_reset(rl_dc *m)
{
    for (uint32_t i = 0; i < DC_SB_WORDS; i++)
        m->sb[i] = 0;
    for (uint32_t i = 0; i < DC_PVR_WORDS; i++)
        m->pvr[i] = 0;
    m->istnrm = m->istext = m->isterr = 0;
    m->line = 0;
    m->field = 0;
    m->vblanks = 0;
    m->spg_running = false;
    m->line_ev.fire = line_fire;
    m->line_ev.opaque = m;
}
