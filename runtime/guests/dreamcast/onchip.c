/**
 * @file onchip.c
 * @brief The SH-4's on-chip register space (P4 0xFF000000 and up) and the
 * cache and TLB arrays (0xF0000000 to 0xF7FFFFFF): the CCN, BSC, DMAC, CPG,
 * WDT and RTC registers as stored registers with their write masks and
 * access sizes, and the dispatch to the INTC, TMU and SCIF (dc.h).
 *
 * Reset values, write masks and sizes: SH7750 manual appendix A and the
 * module sections (CCN 3 and 4, BSC 13, DMAC 14, CPG 10, WDT 10.4, RTC 11).
 * FRQCR's reset is the value that gives the clocks dc.h states (Iphi = CKIO
 * x 1 at 200 MHz, Bphi / 2, Pphi / 4, both PLLs and CKO on); the boot ROM
 * sets it, so with HLE in place of the ROM this is inferred from those
 * clocks. A register the table lacks, and the SH7750R-only VERSION, PRR and
 * IPRD, stop as unmapped; the UBC, SCI and H-UDI stop as unimplemented.
 */
#include "dc_int.h"

enum {
    K_PLAIN,
    K_RO,
    K_KEY_A5,
    K_KEY_A4,
    K_WDT_CNT,
    K_WDT_CSR,
    K_PDTRA,
    K_DMA_CHCR,
    K_DMAOR,
};

enum {
    S8 = 1u,
    S16 = 2u,
    S32 = 4u,
};

/// coverage: dreamcast/registers 0xFF000000 0xFF000004 0xFF000008 0xFF00000C 0xFF000010 0xFF000014 0xFF000018 0xFF00001C 0xFF000020 0xFF000024 0xFF000028 0xFF000034 0xFF000038 0xFF00003C 0xFF80002C 0xFF800030
static const dc_reg regs[] = {
    { 0xFF000000u, 0, 0xFFFFFCFFu, S32, K_PLAIN },
    { 0xFF000004u, 0, 0x1FFFFDFFu, S32, K_PLAIN },
    { 0xFF000008u, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFF00000Cu, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFF000014u, 0, 0xFFu, S8, K_PLAIN },
    { 0xFF000018u, 0, 0xFFu, S8, K_PLAIN },
    { 0xFF000020u, 0, 0x3FCu, S32, K_PLAIN },
    { 0xFF000024u, 0, 0xFFFu, S32, K_PLAIN },
    { 0xFF000028u, 0, 0xFFFu, S32, K_PLAIN },
    { 0xFF000034u, 0, 0xFu, S32, K_PLAIN },
    { 0xFF000038u, 0, 0x1Cu, S32, K_PLAIN },
    { 0xFF00003Cu, 0, 0x1Cu, S32, K_PLAIN },
    { 0xFF800000u, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFF800004u, 0x3FFCu, 0xFFFFu, S16, K_PLAIN },
    { 0xFF800008u, 0x77777777u, 0x77777777u, S32, K_PLAIN },
    { 0xFF80000Cu, 0xFFFEEFFFu, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFF800010u, 0x07777777u, 0x07777777u, S32, K_PLAIN },
    { 0xFF800014u, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFF800018u, 0, 0xFFFFu, S16, K_PLAIN },
    { 0xFF80001Cu, 0, 0xFFu, S16, K_KEY_A5 },
    { 0xFF800020u, 0, 0xFFu, S16, K_KEY_A5 },
    { 0xFF800024u, 0, 0xFFu, S16, K_KEY_A5 },
    { 0xFF800028u, 0, 0x3FFu, S16, K_KEY_A4 },
    { 0xFF80002Cu, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFF800030u, 0, 0xFFFFu, S16, K_PDTRA },
    { 0xFF800040u, 0, 0xFFu, S32, K_PLAIN },
    { 0xFF800044u, 0, 0xFu, S16, K_PLAIN },
    { 0xFF800048u, 0, 0xFFFFu, S16, K_PLAIN },
    { 0xFFA00000u, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFFA00004u, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFFA00008u, 0, 0x00FFFFFFu, S32, K_PLAIN },
    { 0xFFA0000Cu, 0, 0xF00FF3F7u, S32, K_DMA_CHCR },
    { 0xFFA00010u, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFFA00014u, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFFA00018u, 0, 0x00FFFFFFu, S32, K_PLAIN },
    { 0xFFA0001Cu, 0, 0xF00FF3F7u, S32, K_DMA_CHCR },
    { 0xFFA00020u, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFFA00024u, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFFA00028u, 0, 0x00FFFFFFu, S32, K_PLAIN },
    { 0xFFA0002Cu, 0, 0xF00FF3F7u, S32, K_DMA_CHCR },
    { 0xFFA00030u, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFFA00034u, 0, 0xFFFFFFFFu, S32, K_PLAIN },
    { 0xFFA00038u, 0, 0x00FFFFFFu, S32, K_PLAIN },
    { 0xFFA0003Cu, 0, 0xF00FF3F7u, S32, K_DMA_CHCR },
    { 0xFFA00040u, 0, 0x00008307u, S32, K_DMAOR },
    { 0xFFC00000u, 0x0E0Au, 0x0FFFu, S16, K_PLAIN },
    { 0xFFC00004u, 0, 0xFFu, S8, K_PLAIN },
    { 0xFFC00008u, 0, 0xFFu, S8 | S16, K_WDT_CNT },
    { 0xFFC0000Cu, 0, 0xFFu, S8 | S16, K_WDT_CSR },
    { 0xFFC00010u, 0, 0x83u, S8, K_PLAIN },
    { 0xFFC80000u, 0, 0, S8, K_RO },
    { 0xFFC80004u, 0, 0x7Fu, S8, K_PLAIN },
    { 0xFFC80008u, 0, 0x7Fu, S8, K_PLAIN },
    { 0xFFC8000Cu, 0, 0x3Fu, S8, K_PLAIN },
    { 0xFFC80010u, 0, 0x07u, S8, K_PLAIN },
    { 0xFFC80014u, 0, 0x3Fu, S8, K_PLAIN },
    { 0xFFC80018u, 0, 0x1Fu, S8, K_PLAIN },
    { 0xFFC8001Cu, 0, 0xFFFFu, S16, K_PLAIN },
    { 0xFFC80020u, 0, 0xFFu, S8, K_PLAIN },
    { 0xFFC80024u, 0, 0xFFu, S8, K_PLAIN },
    { 0xFFC80028u, 0, 0xBFu, S8, K_PLAIN },
    { 0xFFC8002Cu, 0, 0x87u, S8, K_PLAIN },
    { 0xFFC80030u, 0, 0xBFu, S8, K_PLAIN },
    { 0xFFC80034u, 0, 0x9Fu, S8, K_PLAIN },
    { 0xFFC80038u, 0, 0x99u, S8, K_PLAIN },
    { 0xFFC8003Cu, 0x09u, 0xFFu, S8, K_PLAIN },
};

#define NREGS (sizeof regs / sizeof regs[0])

/** @brief CCR bits a write keeps: IIX, ICE, OIX, ORA, CB, WT, OCE (ICI and OCI read 0). */
#define CCR_MASK 0x81A7u
/** @brief MMUCR bits a write keeps: LRUI, URB, URC, SQMD, SV, AT (TI reads 0). */
#define MMUCR_MASK 0xFCFCFF01u

static int reg_index(uint32_t addr)
{
    for (uint32_t i = 0; i < NREGS; i++)
        if (regs[i].addr == addr)
            return (int)i;
    return -1;
}

uint32_t dc_reg_peek(const rl_dc *m, uint32_t addr)
{
    int i = reg_index(addr);
    return i < 0 ? 0 : m->onchip[i];
}

void dc_reg_poke(rl_dc *m, uint32_t addr, uint32_t v)
{
    int i = reg_index(addr);
    if (i >= 0)
        m->onchip[i] = v & regs[i].wmask;
}

void dc_onchip_reset(rl_dc *m)
{
    for (uint32_t i = 0; i < NREGS; i++)
        m->onchip[i] = regs[i].reset;
    m->ccr = 0;
    m->mmucr = 0;
}

static void tlb_invalidate(rl_dc *m)
{
    for (uint32_t i = 0; i < 64; i++) {
        m->utlb_addr[i] &= ~0x100u;
        m->utlb_data1[i] &= ~0x100u;
    }
    for (uint32_t i = 0; i < 4; i++) {
        m->itlb_addr[i] &= ~0x100u;
        m->itlb_data1[i] &= ~0x100u;
    }
}

static uint32_t pdtra_read(const rl_dc *m, uint32_t latch)
{
    uint32_t pctra = dc_reg_peek(m, RL_DC_PCTRA);
    uint32_t v = 0;
    for (uint32_t pin = 0; pin < 16; pin++) {
        uint32_t bit = 1u << pin;
        if (pctra >> (2u * pin) & 1u)
            v |= latch & bit;
        else if (pin == 8 || pin == 9)
            v |= ((uint32_t)m->cable >> (pin - 8u) & 1u) << pin;
    }
    return v;
}

static void bad_size(rl_dc *m, uint32_t addr, uint32_t size, bool write)
{
    dc_stop(m, "dreamcast-bad-size", "%u-byte %s of on-chip register 0x%08X, which takes another size", size,
            write ? "write" : "read", addr);
}

static uint64_t reg_read(rl_dc *m, int i, uint32_t addr, uint32_t size)
{
    const dc_reg *r = &regs[i];
    if (!dc_size_ok(size, r->sizes)) {
        bad_size(m, addr, size, false);
        return 0;
    }
    if (r->kind == K_PDTRA)
        return pdtra_read(m, m->onchip[i]);
    return m->onchip[i];
}

static void reg_write(rl_dc *m, int i, uint32_t addr, uint32_t size, uint32_t v)
{
    const dc_reg *r = &regs[i];
    switch (r->kind) {
    case K_RO:
        return;
    case K_KEY_A5:
        if (size != 2) {
            bad_size(m, addr, size, true);
            return;
        }
        if ((v >> 8 & 0xFFu) != 0xA5u)
            return;
        m->onchip[i] = v & r->wmask;
        return;
    case K_KEY_A4:
        if (size != 2) {
            bad_size(m, addr, size, true);
            return;
        }
        if ((v >> 10 & 0x3Fu) != 0x29u)
            return;
        m->onchip[i] = v & r->wmask;
        return;
    case K_WDT_CNT:
    case K_WDT_CSR:
        if (size != 2) {
            bad_size(m, addr, size, true);
            return;
        }
        if ((v >> 8 & 0xFFu) != (r->kind == K_WDT_CNT ? 0x5Au : 0xA5u))
            return;
        m->onchip[i] = v & r->wmask;
        if (r->kind == K_WDT_CSR && (v & 0x80u))
            dc_stop(m, "dreamcast-unimplemented", "watchdog timer started (WTCSR.TME): the WDT does not count yet");
        return;
    default:
        break;
    }
    if (!dc_size_ok(size, r->sizes)) {
        bad_size(m, addr, size, true);
        return;
    }
    m->onchip[i] = v & r->wmask;
    if (r->kind == K_DMA_CHCR || r->kind == K_DMAOR) {
        uint32_t dmaor = dc_reg_peek(m, RL_DC_DMAOR);
        for (uint32_t ch = 0; ch < 4; ch++) {
            uint32_t chcr = dc_reg_peek(m, 0xFFA0000Cu + 16u * ch);
            if ((dmaor & 1u) && (chcr & 1u) && !(ch == 2 && (dmaor & 0x8000u)))
                dc_stop(m, "dreamcast-unimplemented", "DMAC channel %u started by CHCR%u.DE: DMAC transfers", ch, ch);
        }
    }
}

static uint64_t ccn_special(rl_dc *m, uint32_t addr, uint32_t size, bool write, uint64_t v, bool *done)
{
    *done = true;
    if (addr == RL_DC_CCR) {
        if (size != 4) {
            bad_size(m, addr, size, write);
            return 0;
        }
        if (!write)
            return m->ccr;
        m->ccr = (uint32_t)v & CCR_MASK;
        if (v & (1u << 11))
            for (uint32_t i = 0; i < 256; i++)
                m->ic_addr[i] &= ~1u;
        if (v & (1u << 3))
            for (uint32_t i = 0; i < 512; i++)
                m->oc_addr[i] &= ~3u;
        return 0;
    }
    if (addr == RL_DC_MMUCR) {
        if (size != 4) {
            bad_size(m, addr, size, write);
            return 0;
        }
        if (!write)
            return m->mmucr;
        m->mmucr = (uint32_t)v & MMUCR_MASK;
        if (v & 4u)
            tlb_invalidate(m);
        return 0;
    }
    *done = false;
    return 0;
}

static uint64_t onchip(rl_dc *m, uint32_t addr, uint32_t size, bool write, uint64_t v)
{
    if (size == 8) {
        dc_stop(m, "dreamcast-bad-size", "quadword %s of on-chip register 0x%08X", write ? "write" : "read", addr);
        return 0;
    }
    bool done;
    uint64_t r = ccn_special(m, addr, size, write, v, &done);
    if (done)
        return r;
    if (addr >= RL_DC_ICR && addr <= RL_DC_IPRC) {
        if (size != 2) {
            bad_size(m, addr, size, write);
            return 0;
        }
        if (write) {
            dc_intc_write(m, addr, (uint32_t)v);
            return 0;
        }
        return dc_intc_read(m, addr);
    }
    uint8_t ts = dc_tmu_sizes(addr);
    if (ts) {
        if (!dc_size_ok(size, ts)) {
            bad_size(m, addr, size, write);
            return 0;
        }
        if (write) {
            dc_tmu_write(m, addr, (uint32_t)v);
            return 0;
        }
        return dc_tmu_read(m, addr);
    }
    uint8_t ss = dc_scif_sizes(addr);
    if (ss) {
        if (!dc_size_ok(size, ss)) {
            bad_size(m, addr, size, write);
            return 0;
        }
        if (write) {
            dc_scif_write(m, addr, (uint32_t)v);
            return 0;
        }
        return dc_scif_read(m, addr);
    }
    int i = reg_index(addr);
    if (i >= 0) {
        if (write) {
            reg_write(m, i, addr, size, (uint32_t)v);
            return 0;
        }
        return reg_read(m, i, addr, size);
    }
    if ((addr >= 0xFF200000u && addr < 0xFF300000u) || (addr >= 0xFFE00000u && addr < 0xFFE80000u)
        || addr >= 0xFFF00000u) {
        dc_stop(m, "dreamcast-unimplemented", "%u-byte %s of on-chip register 0x%08X: UBC, SCI and H-UDI", size,
                write ? "write" : "read", addr);
        return 0;
    }
    if ((addr & 0xFFF80000u) == 0xFF900000u) {
        if (write)
            return 0;
        dc_stop(m, "dreamcast-unmapped", "%u-byte read of SDRAM mode register area 0x%08X", size, addr);
        return 0;
    }
    dc_stop(m, "dreamcast-unmapped", "%u-byte %s of on-chip address 0x%08X: no register", size, write ? "write" : "read",
            addr);
    return 0;
}

uint64_t dc_onchip_read(rl_dc *m, uint32_t addr, uint32_t size) { return onchip(m, addr, size, false, 0); }

void dc_onchip_write(rl_dc *m, uint32_t addr, uint32_t size, uint64_t v) { (void)onchip(m, addr, size, true, v); }

static uint32_t *array_cell(rl_dc *m, uint32_t addr, uint32_t *mask)
{
    switch (addr >> 24 & 0xFu) {
    case 0:
        *mask = 0xFFFFFC01u;
        return &m->ic_addr[addr >> 5 & 0xFFu];
    case 1:
        *mask = 0xFFFFFFFFu;
        return &m->ic_data[addr >> 5 & 0xFFu][addr >> 2 & 7u];
    case 2:
        *mask = 0xFFFFFDFFu;
        return &m->itlb_addr[addr >> 8 & 3u];
    case 3:
        if (addr & 0x00800000u) {
            *mask = 0xFu;
            return &m->itlb_data2[addr >> 8 & 3u];
        }
        *mask = 0x1FFFFDDAu;
        return &m->itlb_data1[addr >> 8 & 3u];
    case 4:
        *mask = 0xFFFFFC03u;
        return &m->oc_addr[addr >> 5 & 0x1FFu];
    case 5:
        *mask = 0xFFFFFFFFu;
        return &m->oc_data[addr >> 5 & 0x1FFu][addr >> 2 & 7u];
    case 6:
        *mask = 0xFFFFFFFFu;
        return &m->utlb_addr[addr >> 8 & 0x3Fu];
    default:
        if (addr & 0x00800000u) {
            *mask = 0xFu;
            return &m->utlb_data2[addr >> 8 & 0x3Fu];
        }
        *mask = 0x1FFFFDFFu;
        return &m->utlb_data1[addr >> 8 & 0x3Fu];
    }
}

static bool associative(uint32_t addr)
{
    uint32_t a = addr >> 24 & 0xFu;
    return (a == 0 || a == 4 || a == 6) && (addr & 0x80u);
}

uint64_t dc_array_read(rl_dc *m, uint32_t addr, uint32_t size)
{
    if (size != 4) {
        bad_size(m, addr, size, false);
        return 0;
    }
    uint32_t mask;
    uint32_t v = *array_cell(m, addr, &mask);
    return v;
}

void dc_array_write(rl_dc *m, uint32_t addr, uint32_t size, uint64_t v)
{
    if (size != 4) {
        bad_size(m, addr, size, true);
        return;
    }
    if (associative(addr)) {
        dc_stop(m, "dreamcast-unimplemented", "associative write to cache or TLB array address 0x%08X", addr);
        return;
    }
    uint32_t mask;
    uint32_t *cell = array_cell(m, addr, &mask);
    *cell = (uint32_t)v & mask;
}
