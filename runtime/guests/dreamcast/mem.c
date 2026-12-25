/**
 * @file mem.c
 * @brief The SH-4 address decode and the Dreamcast's physical map (dc.h).
 *
 * Virtual: P1 (0x80000000) and P2 (0xA0000000) drop the top three bits; P0/U0
 * (below 0x80000000) and P3 (0xC0000000) do too while MMUCR.AT is 0 (SH7750
 * manual 3.3); P4 (0xE0000000 and up) holds the store queues (0xE0000000 to
 * 0xE3FFFFFF), the cache and TLB arrays (0xF0000000 to 0xF7FFFFFF) and the
 * on-chip registers (0xFF000000 and up). With CCR.ORA and CCR.OCE set,
 * 0x7C000000 to 0x7FFFFFFF of P0 is the operand cache RAM (manual 4.3.6).
 *
 * Physical areas: area 0 holds the boot ROM, flash, Holly, AICA and wave RAM
 * and repeats at 0x02000000 (Holly decodes 25 address bits there; inferred
 * from flycast's map, facts only); wave RAM repeats every 2 MiB up to
 * 0x00FFFFFF (same source). Area 1 is video RAM: bit 24 picks the 32-bit
 * path, bits 22:0 the byte; bits 23 and 25 are not decoded (same source). Area 3 is main RAM,
 * repeating every 16 MiB. Area 4 is the TA FIFO, the YUV converter and the
 * direct texture path (LMMODE0 picks its 64- or 32-bit path), repeating at
 * 0x12000000 with LMMODE1. Areas 2, 5 and 6 have no device fitted.
 */
#include "dc_int.h"

#include <relift/finish.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void default_stop(void *user, const char *kind, const char *msg)
{
    (void)user;
    rl_stop(kind, "%s", msg);
}

void dc_stop(rl_dc *m, const char *kind, const char *fmt, ...)
{
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    m->stop(m->stop_user, kind, msg);
}

rl_dc *rl_dc_create(rl_dc_cable cable)
{
    rl_dc *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    m->ram = calloc(1, RL_DC_RAM_SIZE);
    m->vram = calloc(1, RL_DC_VRAM_SIZE);
    m->wave = calloc(1, RL_DC_WAVE_SIZE);
    m->flash = calloc(1, RL_DC_FLASH_SIZE);
    m->bios = calloc(1, RL_DC_BIOS_SIZE);
    if (!m->ram || !m->vram || !m->wave || !m->flash || !m->bios) {
        rl_dc_destroy(m);
        return NULL;
    }
    m->cable = cable;
    m->stop = default_stop;
    dc_onchip_reset(m);
    dc_intc_reset(m);
    dc_tmu_reset(m);
    dc_scif_reset(m);
    dc_holly_reset(m);
    return m;
}

void rl_dc_destroy(rl_dc *m)
{
    if (!m)
        return;
    if (m->s) {
        for (uint32_t i = 0; i < 3; i++)
            rl_sched_cancel(m->s, &m->tmu[i].ev);
        rl_sched_cancel(m->s, &m->line_ev);
    }
    free(m->ram);
    free(m->vram);
    free(m->wave);
    free(m->flash);
    free(m->bios);
    free(m->tx_log);
    free(m);
}

void rl_dc_set_stop(rl_dc *m, rl_dc_stop_fn *fn, void *user)
{
    m->stop = fn ? fn : default_stop;
    m->stop_user = fn ? user : NULL;
}

void rl_dc_set_bios(rl_dc *m, const uint8_t *image, size_t size)
{
    memset(m->bios, 0, RL_DC_BIOS_SIZE);
    m->has_bios = image != NULL;
    if (image)
        memcpy(m->bios, image, size < RL_DC_BIOS_SIZE ? size : RL_DC_BIOS_SIZE);
}

void rl_dc_set_ta_sink(rl_dc *m, rl_dc_ta_sink *fn, void *user)
{
    m->ta_sink = fn;
    m->ta_user = user;
}

void rl_dc_attach(rl_dc *m, rl_sched *s, rl_sched_cpu *k)
{
    m->s = s;
    m->k = k;
    dc_tmu_attach(m);
    dc_spg_start(m);
    dc_intc_update(m);
}

uint64_t dc_now(const rl_dc *m) { return m->k ? rl_sched_now(m->k) : 0; }

uint64_t rl_dc_now(const rl_dc *m) { return dc_now(m); }

bool dc_size_ok(uint32_t size, uint8_t mask)
{
    switch (size) {
    case 1:
        return mask & 1u;
    case 2:
        return mask & 2u;
    case 4:
        return mask & 4u;
    case 8:
        return mask & 8u;
    default:
        return false;
    }
}

uint8_t *rl_dc_ram(rl_dc *m) { return m->ram; }
uint8_t *rl_dc_vram(rl_dc *m) { return m->vram; }
uint8_t *rl_dc_wave(rl_dc *m) { return m->wave; }
uint8_t *rl_dc_flash(rl_dc *m) { return m->flash; }

uint32_t rl_dc_vram32_offset(uint32_t off)
{
    uint32_t bank = off >> 22 & 1u;
    uint32_t w = off & 0x3FFFFFu;
    return (w & ~3u) << 1 | bank << 2 | (w & 3u);
}

static uint64_t ld(const uint8_t *p, uint32_t off, uint32_t size)
{
    switch (size) {
    case 1:
        return rl_ld8(p, off);
    case 2:
        return rl_ld16(p, off);
    case 4:
        return rl_ld32(p, off);
    default:
        return rl_ld64(p, off);
    }
}

static void st(uint8_t *p, uint32_t off, uint32_t size, uint64_t v)
{
    switch (size) {
    case 1:
        rl_st8(p, off, (uint8_t)v);
        break;
    case 2:
        rl_st16(p, off, (uint16_t)v);
        break;
    case 4:
        rl_st32(p, off, (uint32_t)v);
        break;
    default:
        rl_st64(p, off, v);
        break;
    }
}

/** @brief A 32-bit path access: each longword lands in one bank, so a quadword is two longwords. */
static uint64_t vram32_read(rl_dc *m, uint32_t off, uint32_t size)
{
    if (size == 8)
        return vram32_read(m, off, 4) | vram32_read(m, off + 4, 4) << 32;
    return ld(m->vram, rl_dc_vram32_offset(off & (RL_DC_VRAM_SIZE - 1u)), size);
}

static void vram32_write(rl_dc *m, uint32_t off, uint32_t size, uint64_t v)
{
    if (size == 8) {
        vram32_write(m, off, 4, v & 0xFFFFFFFFu);
        vram32_write(m, off + 4, 4, v >> 32);
        return;
    }
    st(m->vram, rl_dc_vram32_offset(off & (RL_DC_VRAM_SIZE - 1u)), size, v);
}

static const char *what(bool write) { return write ? "write" : "read"; }

static void unmapped(rl_dc *m, uint32_t pa, uint32_t size, bool write, const char *where)
{
    dc_stop(m, "dreamcast-unmapped", "%u-byte %s at physical 0x%08X: %s", size, what(write), pa, where);
}

static void unimplemented(rl_dc *m, uint32_t pa, uint32_t size, bool write, const char *where)
{
    dc_stop(m, "dreamcast-unimplemented", "%u-byte %s at physical 0x%08X: %s", size, what(write), pa, where);
}

static uint64_t area0(rl_dc *m, uint32_t pa, uint32_t size, bool write, uint64_t v)
{
    uint32_t a = pa & 0x01FFFFFFu;
    if (a < RL_DC_FLASH_BASE) {
        if (!m->has_bios) {
            dc_stop(m, "dreamcast-bios", "%u-byte %s at 0x%08X with no boot ROM image installed", size, what(write), pa);
            return 0;
        }
        if (!write)
            return ld(m->bios, a, size);
        return 0;
    }
    if (a < RL_DC_FLASH_BASE + RL_DC_FLASH_SIZE) {
        if (!write)
            return ld(m->flash, a - RL_DC_FLASH_BASE, size);
        unimplemented(m, pa, size, write, "flash program and erase sequences");
        return 0;
    }
    if (a >= RL_DC_GDROM_BASE && a < RL_DC_GDROM_BASE + 0x400u) {
        unimplemented(m, pa, size, write, "GD-ROM ATA registers");
        return 0;
    }
    if (a >= RL_DC_SB_BASE && a < RL_DC_PVR_BASE) {
        if (size == 8) {
            unmapped(m, pa, size, write, "quadword access to a Holly SB register");
            return 0;
        }
        if (write) {
            dc_sb_write(m, a, size, v);
            return 0;
        }
        return dc_sb_read(m, a, size);
    }
    if (a >= RL_DC_PVR_BASE && a < RL_DC_PVR_END) {
        if (size == 8) {
            unmapped(m, pa, size, write, "quadword access to a PVR register");
            return 0;
        }
        if (write) {
            dc_pvr_write(m, a, size, v);
            return 0;
        }
        return dc_pvr_read(m, a, size);
    }
    if (a >= RL_DC_AICA_BASE && a < RL_DC_AICA_BASE + 0x8000u) {
        unimplemented(m, pa, size, write, "AICA registers");
        return 0;
    }
    if (a >= RL_DC_AICA_RTC && a < RL_DC_AICA_RTC + 0xCu) {
        unimplemented(m, pa, size, write, "AICA real-time clock");
        return 0;
    }
    if (a >= RL_DC_WAVE_BASE && a < 0x01000000u) {
        uint32_t off = (a - RL_DC_WAVE_BASE) & (RL_DC_WAVE_SIZE - 1u);
        if (write)
            st(m->wave, off, size, v);
        return write ? 0 : ld(m->wave, off, size);
    }
    unmapped(m, pa, size, write, "area 0 (no device: modem, expansion or a gap)");
    return 0;
}

static uint64_t area4(rl_dc *m, uint32_t pa, uint32_t size, bool write, uint64_t v)
{
    uint32_t a = pa & 0x01FFFFFFu;
    if (!write) {
        unmapped(m, pa, size, write, "area 4 is write-only");
        return 0;
    }
    if (a >= 0x01000000u) {
        uint32_t lm = (pa & 0x02000000u) ? m->sb[(RL_DC_SB_LMMODE1 - RL_DC_SB_BASE) / 4] : m->sb[(RL_DC_SB_LMMODE0 - RL_DC_SB_BASE) / 4];
        uint32_t off = a & (RL_DC_VRAM_SIZE - 1u);
        if (lm & 1u)
            vram32_write(m, off, size, v);
        else
            st(m->vram, off, size, v);
        return 0;
    }
    if (!m->ta_sink) {
        unimplemented(m, pa, size, write, a < 0x00800000u ? "TA FIFO with no TA attached" : "YUV converter with no TA attached");
        return 0;
    }
    m->ta_sink(m->ta_user, RL_DC_TA_FIFO + a, size, v);
    return 0;
}

static uint64_t physical(rl_dc *m, uint32_t pa, uint32_t size, bool write, uint64_t v, bool translated)
{
    switch (pa >> 26) {
    case 0:
        return area0(m, pa, size, write, v);
    case 1: {
        uint32_t off = pa & (RL_DC_VRAM_SIZE - 1u);
        if (pa & 0x01000000u) {
            if (write)
                vram32_write(m, off, size, v);
            return write ? 0 : vram32_read(m, off, size);
        }
        if (write)
            st(m->vram, off, size, v);
        return write ? 0 : ld(m->vram, off, size);
    }
    case 3: {
        uint32_t off = pa & (RL_DC_RAM_SIZE - 1u);
        if (write)
            st(m->ram, off, size, v);
        return write ? 0 : ld(m->ram, off, size);
    }
    case 4:
        return area4(m, pa, size, write, v);
    case 7:
        if (translated && pa >= 0x1F000000u) {
            if (write) {
                dc_onchip_write(m, pa | 0xE0000000u, size, v);
                return 0;
            }
            return dc_onchip_read(m, pa | 0xE0000000u, size);
        }
        unmapped(m, pa, size, write, "area 7 is reserved");
        return 0;
    default:
        unmapped(m, pa, size, write, "area with no device fitted");
        return 0;
    }
}

static uint32_t ccr(const rl_dc *m) { return m->ccr; }
static uint32_t mmucr(const rl_dc *m) { return m->mmucr; }

static uint32_t ocram_offset(const rl_dc *m, uint32_t addr)
{
    uint32_t half = (ccr(m) & (1u << 7)) ? addr >> 25 & 1u : addr >> 12 & 1u;
    return half << 12 | (addr & 0xFFFu);
}

static uint64_t access(rl_dc *m, uint32_t addr, uint32_t size, bool write, uint64_t v)
{
    if (addr & (size - 1u)) {
        dc_stop(m, "dreamcast-address-error", "misaligned %u-byte %s at 0x%08X", size, what(write), addr);
        return 0;
    }
    if (addr >= 0xE0000000u) {
        if (addr < 0xE4000000u) {
            if (!write || size < 4) {
                dc_stop(m, "dreamcast-unmapped", "%u-byte %s of store queue address 0x%08X", size, what(write), addr);
                return 0;
            }
            uint32_t q = addr >> 5 & 1u, i = addr >> 2 & 7u;
            m->sq[q][i] = (uint32_t)v;
            if (size == 8)
                m->sq[q][i + 1u] = (uint32_t)(v >> 32);
            return 0;
        }
        if (addr >= 0xF0000000u && addr < 0xF8000000u) {
            if (write) {
                dc_array_write(m, addr, size, v);
                return 0;
            }
            return dc_array_read(m, addr, size);
        }
        if (addr >= 0xFF000000u) {
            if (write) {
                dc_onchip_write(m, addr, size, v);
                return 0;
            }
            return dc_onchip_read(m, addr, size);
        }
        dc_stop(m, "dreamcast-unmapped", "%u-byte %s at reserved P4 address 0x%08X", size, what(write), addr);
        return 0;
    }
    bool translated = addr < 0x80000000u || addr >= 0xC0000000u;
    if (addr >= 0x7C000000u && addr < 0x80000000u && (ccr(m) & 0x21u) == 0x21u) {
        uint32_t off = ocram_offset(m, addr);
        if (write)
            st(m->ocram, off, size, v);
        return write ? 0 : ld(m->ocram, off, size);
    }
    if (translated && (mmucr(m) & 1u)) {
        dc_stop(m, "dreamcast-unimplemented", "%u-byte %s at 0x%08X with MMUCR.AT set: address translation", size, what(write),
                addr);
        return 0;
    }
    return physical(m, addr & 0x1FFFFFFFu, size, write, v, translated);
}

uint64_t rl_dc_read(rl_dc *m, uint32_t addr, uint32_t size) { return access(m, addr, size, false, 0); }
void rl_dc_write(rl_dc *m, uint32_t addr, uint32_t size, uint64_t value) { (void)access(m, addr, size, true, value); }
uint8_t rl_dc_read8(rl_dc *m, uint32_t addr) { return (uint8_t)access(m, addr, 1, false, 0); }
uint16_t rl_dc_read16(rl_dc *m, uint32_t addr) { return (uint16_t)access(m, addr, 2, false, 0); }
uint32_t rl_dc_read32(rl_dc *m, uint32_t addr) { return (uint32_t)access(m, addr, 4, false, 0); }
uint64_t rl_dc_read64(rl_dc *m, uint32_t addr) { return access(m, addr, 8, false, 0); }
void rl_dc_write8(rl_dc *m, uint32_t addr, uint8_t v) { (void)access(m, addr, 1, true, v); }
void rl_dc_write16(rl_dc *m, uint32_t addr, uint16_t v) { (void)access(m, addr, 2, true, v); }
void rl_dc_write32(rl_dc *m, uint32_t addr, uint32_t v) { (void)access(m, addr, 4, true, v); }
void rl_dc_write64(rl_dc *m, uint32_t addr, uint64_t v) { (void)access(m, addr, 8, true, v); }

void rl_dc_sq_flush(rl_dc *m, uint32_t addr)
{
    if (addr < 0xE0000000u || addr >= 0xE4000000u) {
        dc_stop(m, "dreamcast-unmapped", "store queue flush of 0x%08X outside the store queue area", addr);
        return;
    }
    if (mmucr(m) & 1u) {
        dc_stop(m, "dreamcast-unimplemented", "store queue flush of 0x%08X with MMUCR.AT set: address translation", addr);
        return;
    }
    uint32_t q = addr >> 5 & 1u;
    uint32_t qacr = (uint32_t)dc_reg_peek(m, q ? RL_DC_QACR1 : RL_DC_QACR0);
    uint32_t pa = (addr & 0x03FFFFE0u) | (qacr & 0x1Cu) << 24;
    for (uint32_t i = 0; i < 8; i += 2)
        (void)physical(m, pa + i * 4u, 8, true, (uint64_t)m->sq[q][i] | (uint64_t)m->sq[q][i + 1u] << 32, false);
}
