/**
 * @file mem.c
 * @brief The PlayStation physical memory map and segment translation (ps1.h).
 */
#include "ps1_int.h"

#include <stdlib.h>
#include <string.h>


/** @brief The reset values of the memory control registers at 0x1F801000 to 0x1F801020 (psx-spx). */
/* coverage: ps1/registers 0x1F801000 0x1F801004 */
static const uint32_t mc1_reset[9] = {
    0x1F000000u, 0x1F802000u, 0x0013243Fu, 0x00003022u, 0x0013243Fu,
    0x200931E1u, 0x00020843u, 0x00070777u, 0x00031125u,
};

/* coverage: ps1/modes cpu.segments */
rl_ps1_xlat rl_ps1_translate(uint32_t vaddr, bool user, uint32_t *paddr)
{
    if (vaddr < 0x80000000u) {
        if (vaddr >= 0x20000000u)
            return RL_PS1_XLAT_BUS;
        *paddr = vaddr;
        return RL_PS1_XLAT_OK;
    }
    if (user)
        return RL_PS1_XLAT_ADDRESS;
    if (vaddr < 0xA0000000u) {
        *paddr = vaddr & 0x1FFFFFFFu;
        return RL_PS1_XLAT_OK;
    }
    if (vaddr < 0xC0000000u) {
        uint32_t p = vaddr & 0x1FFFFFFFu;
        /* coverage: ps1/registers 0x1F800000 */
        if (p >= RL_PS1_SCRATCH_BASE && p < RL_PS1_SCRATCH_BASE + RL_PS1_SCRATCH_SIZE)
            return RL_PS1_XLAT_BUS;
        *paddr = p;
        return RL_PS1_XLAT_OK;
    }
    /* coverage: ps1/registers 0xFFFE0130 */
    if (vaddr >= RL_PS1_CACHE_CTRL && vaddr - RL_PS1_CACHE_CTRL < 4u) {
        *paddr = vaddr;
        return RL_PS1_XLAT_OK;
    }
    return RL_PS1_XLAT_BUS;
}

rl_ps1 *rl_ps1_create(void)
{
    rl_ps1 *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    memset(m->bios, 0xFF, sizeof m->bios);
    /* The first word of the reset vector (lui t0,0x13), the one thing of a console BIOS the ps1-tests cpu/io-access-bitwidth capture shows; the rest stays unmapped-ones until a BIOS is set. */
    static const uint8_t reset[4] = {0x13, 0x00, 0x08, 0x3C};
    memcpy(m->bios, reset, sizeof reset);
    memcpy(m->mc1, mc1_reset, sizeof m->mc1);
    rl_ps1_icache_flush(m);
    ps1_timers_reset(m);
    ps1_dma_reset(m);
    ps1_gpu_reset(m);
    ps1_gpu_attach(m);
    ps1_cdrom_reset(m);
    ps1_cdrom_attach(m);
    ps1_spu_reset(m);
    ps1_spu_attach(m);
    ps1_sio_reset(m);
    ps1_mdec_reset(m);
    ps1_mdec_attach(m);
    m->ram_size = 0x00000B88u;
    return m;
}

void rl_ps1_destroy(rl_ps1 *m)
{
    if (m && m->s) {
        rl_event *ev[] = {&m->timer_event[0], &m->timer_event[1], &m->timer_event[2], &m->cd.event, &m->spu.event, &m->vblank_event};
        for (size_t i = 0; i < sizeof ev / sizeof ev[0]; i++)
            if (rl_event_queued(ev[i]))
                rl_sched_cancel(m->s, ev[i]);
        for (size_t i = 0; i < 7; i++)
            if (rl_event_queued(&m->dma_event[i]))
                rl_sched_cancel(m->s, &m->dma_event[i]);
    }
    free(m);
}

uint8_t *rl_ps1_ram(rl_ps1 *m)
{
    return m->ram;
}

uint8_t *rl_ps1_scratch(rl_ps1 *m)
{
    return m->scratch;
}

/* coverage: ps1/modes bios.rom */
void rl_ps1_set_bios(rl_ps1 *m, const uint8_t *bytes, size_t len)
{
    if (len > RL_PS1_BIOS_SIZE)
        len = RL_PS1_BIOS_SIZE;
    memcpy(m->bios, bytes, len);
}

void rl_ps1_set_expansion_rom(rl_ps1 *m, const uint8_t *data, size_t size)
{
    m->exp1_rom = data;
    m->exp1_size = data ? size : 0;
}

void rl_ps1_set_io(rl_ps1 *m, const rl_ps1_io *io)
{
    m->io = io ? *io : (rl_ps1_io){0};
}

/* coverage: ps1/modes cpu.icache */
void rl_ps1_set_isolated(rl_ps1 *m, bool isolated)
{
    m->isolated = isolated;
}

void rl_ps1_icache_flush(rl_ps1 *m)
{
    for (uint32_t i = 0; i < 1024; i++)
        m->icache_tv[i] = 2; /* Low bit 1 never occurs in an aligned address. */
}

uint32_t rl_ps1_icache_fetch(rl_ps1 *m, uint32_t addr)
{
    /* Mednafen ReadInstruction: uncached access, direct-map hit or fill
     * from the addressed word through the end of the 16-byte line. */
    if (addr >= 0xA0000000u || !(m->cache_ctrl & 0x800u))
        return 4;
    if (m->icache_tv[(addr & 0xFFCu) >> 2] == addr)
        return 0;
    uint32_t *line = &m->icache_tv[(addr & 0xFF0u) >> 2];
    uint32_t first = (addr & 0xCu) >> 2;
    for (uint32_t i = 0; i < 4; i++)
        line[i] = (addr & ~0xFu) | (i << 2) | (i < first ? 2u : 0u);
    return 3u + (4u - first);
}

uint32_t rl_ps1_cache_control(const rl_ps1 *m)
{
    return m->cache_ctrl;
}

const rl_ps1_stats *rl_ps1_get_stats(const rl_ps1 *m)
{
    return &m->stats;
}

/** @brief Brings the CPU's interrupt line (IP2) to (I_STAT & I_MASK) != 0. */
static void irq_update(rl_ps1 *m)
{
    if (!m->s)
        return;
    if (m->i_stat & m->i_mask)
        /* coverage: ps1/modes cop0.irq */
        rl_sched_raise(m->s, RL_PS1_LINE_IRQ);
    else
        rl_sched_lower(m->s, RL_PS1_LINE_IRQ);
}

void rl_ps1_attach(rl_ps1 *m, rl_sched *s, rl_sched_cpu *k)
{
    m->s = s;
    m->k = k;
    ps1_vblank_attach(m);
    irq_update(m);
}

void rl_ps1_set_now(rl_ps1 *m, uint64_t now)
{
    m->now = now;
}

uint64_t ps1_now(const rl_ps1 *m)
{
    return m->k ? rl_sched_now(m->k) : m->now;
}

void rl_ps1_irq_raise(rl_ps1 *m, uint32_t bits)
{
    m->i_stat |= bits & RL_PS1_IRQ_ALL;
    irq_update(m);
}

bool rl_ps1_irq_line(const rl_ps1 *m)
{
    return (m->i_stat & m->i_mask) != 0;
}

uint32_t rl_ps1_irq_stat(const rl_ps1 *m)
{
    return m->i_stat;
}

static uint32_t get_le(const uint8_t *p, uint32_t size)
{
    uint32_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint32_t)p[i] << (8 * i);
    return v;
}

static void put_le(uint8_t *p, uint32_t size, uint32_t v)
{
    for (uint32_t i = 0; i < size; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/** @brief The word register at paddr (a 4-byte aligned address of a table of words) read as size bytes at paddr's byte lane. */
static uint32_t reg_read(uint32_t word, uint32_t paddr, uint32_t size)
{
    uint32_t shift = 8 * (paddr & 3u);
    uint32_t v = word >> shift;
    return size == 4 ? v : v & ((1u << (8 * size)) - 1u);
}

static uint32_t reg_write(uint32_t word, uint32_t paddr, uint32_t size, uint32_t value)
{
    if (size == 4)
        return value;
    uint32_t shift = 8 * (paddr & 3u);
    uint32_t mask = ((1u << (8 * size)) - 1u) << shift;
    return (word & ~mask) | ((value << shift) & mask);
}

bool rl_ps1_read(rl_ps1 *m, uint32_t paddr, uint32_t size, uint32_t *value)
{
    if (paddr >= RL_PS1_CACHE_CTRL && paddr - RL_PS1_CACHE_CTRL < 4u) {
        *value = reg_read(m->cache_ctrl, paddr, size);
        return true;
    }
    if (m->isolated) {
        *value = 0;
        return paddr < 0x20000000u;
    }
    /* coverage: ps1/registers 0x00000000 */
    if (paddr < RL_PS1_RAM_WINDOW) {
        *value = get_le(m->ram + (paddr & (RL_PS1_RAM_SIZE - 1u)), size);
        return true;
    }
    /* coverage: ps1/registers 0x1F000000 0x1F000084 */
    /* Expansion region 3 (1FA00000h up to the BIOS): nothing answers, so reads give all ones (psx-spx "Memory Map"; the ps1-tests io-access-bitwidth log reads FFh in the top bytes) and writes are dropped. */
    if (paddr >= 0x1FA00000u && paddr < RL_PS1_BIOS_BASE) {
        *value = size == 4 ? 0xFFFFFFFFu : (1u << (8 * size)) - 1u;
        return true;
    }
    if (paddr >= RL_PS1_EXP1_BASE && paddr < RL_PS1_EXP1_END) {
        uint32_t off = paddr - RL_PS1_EXP1_BASE;
        size_t end = (size_t)off + size;
        if (end <= m->exp1_size && end <= RL_PS1_EXP1_END - RL_PS1_EXP1_BASE)
            *value = get_le(m->exp1_rom + off, size);
        else
            *value = size == 4 ? 0xFFFFFFFFu : (1u << (8 * size)) - 1u;
        return true;
    }
    if (paddr >= RL_PS1_SCRATCH_BASE && paddr < RL_PS1_SCRATCH_BASE + RL_PS1_SCRATCH_SIZE) {
        *value = get_le(m->scratch + (paddr - RL_PS1_SCRATCH_BASE), size);
        return true;
    }
    if (paddr >= RL_PS1_IO_BASE && paddr < RL_PS1_EXP2_END) {
        if (paddr >= RL_PS1_MC1_FIRST && paddr < RL_PS1_MC1_FIRST + 4u * 9u) {
            *value = reg_read(m->mc1[(paddr - RL_PS1_MC1_FIRST) >> 2], paddr, size);
            return true;
        }
        /* coverage: ps1/registers 0x1F801060 */
        if (paddr >= RL_PS1_RAM_SIZE_REG && paddr < RL_PS1_RAM_SIZE_REG + 4u) {
            *value = reg_read(m->ram_size, paddr, size);
            return true;
        }
        if (paddr >= RL_PS1_TIMER_BASE && paddr < RL_PS1_TIMER_BASE + 0x30u)
            return ps1_timers_read(m, paddr, size, value);
        if (paddr >= RL_PS1_DMA_BASE && paddr < RL_PS1_DMA_BASE + 0x78u) {
            uint32_t w = 0;
            ps1_dma_read(m, paddr & ~3u, &w);
            *value = reg_read(w, paddr, size);
            return true;
        }
        if (paddr >= RL_PS1_SPU_BASE && paddr < RL_PS1_SPU_END) {
            uint32_t w = ps1_spu_read16(m, paddr & ~1u);
            if (size == 4)
                w |= (uint32_t)ps1_spu_read16(m, (paddr & ~1u) + 2u) << 16;
            else if (size == 1)
                w = (w >> (8u * (paddr & 1u))) & 0xFFu;
            *value = w;
            return true;
        }
        if (paddr >= 0x1F801040u && paddr < 0x1F801060u) {
            *value = ps1_sio_read(m, paddr, size);
            return true;
        }
        if (paddr >= 0x1F801820u && paddr < 0x1F801828u) {
            *value = reg_read(ps1_mdec_read(m, paddr & ~3u), paddr, size);
            return true;
        }
        if (paddr >= RL_PS1_CDROM && paddr < RL_PS1_CDROM + 4u) {
            uint32_t w = 0;
            for (uint32_t i = 0; i < size; i++)
                w |= (uint32_t)ps1_cdrom_read(m, paddr) << (8u * i);
            *value = w;
            return true;
        }
        if (paddr >= RL_PS1_GP0 && paddr < RL_PS1_GP0 + 8u) {
            uint32_t w = paddr < RL_PS1_GP1 ? rl_ps1_gpuread(m) : rl_ps1_gpustat(m);
            *value = reg_read(w, paddr, size);
            return true;
        }
        /* coverage: ps1/registers 0x1F801070 */
        if (paddr >= RL_PS1_I_STAT && paddr < RL_PS1_I_STAT + 4u) {
            *value = reg_read(m->i_stat, paddr, size);
            return true;
        }
        /* coverage: ps1/registers 0x1F801074 */
        if (paddr >= RL_PS1_I_MASK && paddr < RL_PS1_I_MASK + 4u) {
            *value = reg_read(m->i_mask, paddr, size);
            return true;
        }
        if (m->io.read) {
            *value = m->io.read(m->io.user, paddr, size);
        } else {
            m->stats.io_unhandled++;
            *value = 0;
        }
        return true;
    }
    /* coverage: ps1/registers 0x1FC00000 */
    if (paddr >= RL_PS1_BIOS_BASE && paddr < RL_PS1_BIOS_END) {
        *value = get_le(m->bios + (paddr - RL_PS1_BIOS_BASE), size);
        return true;
    }
    return false;
}

bool rl_ps1_write(rl_ps1 *m, uint32_t paddr, uint32_t size, uint32_t value)
{
    if (paddr >= RL_PS1_CACHE_CTRL && paddr - RL_PS1_CACHE_CTRL < 4u) {
        m->cache_ctrl = reg_write(m->cache_ctrl, paddr, size, value);
        return true;
    }
    if (m->isolated) {
        m->stats.isolated_stores++;
        return paddr < 0x20000000u;
    }
    if (paddr < RL_PS1_RAM_WINDOW) {
        put_le(m->ram + (paddr & (RL_PS1_RAM_SIZE - 1u)), size, value);
        return true;
    }
    if ((paddr >= RL_PS1_EXP1_BASE && paddr < RL_PS1_EXP1_END) || (paddr >= 0x1FA00000u && paddr < RL_PS1_BIOS_BASE))
        return true;
    if (paddr >= RL_PS1_SCRATCH_BASE && paddr < RL_PS1_SCRATCH_BASE + RL_PS1_SCRATCH_SIZE) {
        put_le(m->scratch + (paddr - RL_PS1_SCRATCH_BASE), size, value);
        return true;
    }
    if (paddr >= RL_PS1_IO_BASE && paddr < RL_PS1_EXP2_END) {
        if (paddr >= RL_PS1_MC1_FIRST && paddr < RL_PS1_MC1_FIRST + 4u * 9u) {
            uint32_t *w = &m->mc1[(paddr - RL_PS1_MC1_FIRST) >> 2];
            *w = reg_write(*w, paddr, size, value);
            return true;
        }
        if (paddr >= RL_PS1_RAM_SIZE_REG && paddr < RL_PS1_RAM_SIZE_REG + 4u) {
            m->ram_size = reg_write(m->ram_size, paddr, size, value);
            return true;
        }
        if (paddr >= RL_PS1_TIMER_BASE && paddr < RL_PS1_TIMER_BASE + 0x30u)
            return ps1_timers_write(m, paddr, size, value);
        if (paddr >= RL_PS1_DMA_BASE && paddr < RL_PS1_DMA_BASE + 0x78u) {
            uint32_t w = 0;
            ps1_dma_read(m, paddr & ~3u, &w);
            return ps1_dma_write(m, paddr & ~3u, reg_write(w, paddr, size, value));
        }
        if (paddr >= RL_PS1_SPU_BASE && paddr < RL_PS1_SPU_END) {
            if (size == 1 && (paddr & 1u))
                return true;
            ps1_spu_write16(m, paddr & ~1u, (uint16_t)value);
            if (size == 4)
                ps1_spu_write16(m, (paddr & ~1u) + 2u, (uint16_t)(value >> 16));
            return true;
        }
        if (paddr >= 0x1F801040u && paddr < 0x1F801060u) {
            ps1_sio_write(m, paddr, size, value);
            return true;
        }
        if (paddr >= 0x1F801820u && paddr < 0x1F801828u) {
            ps1_mdec_write(m, paddr & ~3u, value);
            return true;
        }
        if (paddr >= RL_PS1_CDROM && paddr < RL_PS1_CDROM + 4u) {
            for (uint32_t i = 0; i < size; i++)
                ps1_cdrom_write(m, paddr, (uint8_t)(value >> (8u * i)));
            return true;
        }
        if (paddr == RL_PS1_GP0 && size == 4) {
            rl_ps1_gp0(m, value);
            return true;
        }
        if (paddr == RL_PS1_GP1 && size == 4) {
            rl_ps1_gp1(m, value);
            return true;
        }
        if (paddr >= RL_PS1_I_STAT && paddr < RL_PS1_I_STAT + 4u) {
            m->i_stat &= reg_write(0xFFFFFFFFu, paddr, size, value);
            irq_update(m);
            return true;
        }
        if (paddr >= RL_PS1_I_MASK && paddr < RL_PS1_I_MASK + 4u) {
            m->i_mask = reg_write(m->i_mask, paddr, size, value) & RL_PS1_IRQ_ALL;
            irq_update(m);
            return true;
        }
        /* coverage: ps1/registers 0x1F802041 */
        if (m->io.write)
            m->io.write(m->io.user, paddr, size, value);
        else
            m->stats.io_unhandled++;
        return true;
    }
    if (paddr >= RL_PS1_BIOS_BASE && paddr < RL_PS1_BIOS_END) {
        m->stats.rom_stores++;
        return true;
    }
    return false;
}

/* coverage: ps1/registers 0x1F801008 0x1F80100C 0x1F801010 0x1F801014 0x1F801018 0x1F80101C 0x1F801020 */
/* coverage: ps1/modes cpu.timing */
uint32_t rl_ps1_access_cycles(uint32_t paddr, uint32_t size)
{
    uint32_t k = size == 4 ? 2u : size == 2 ? 1u : 0u;
    if (paddr == RL_PS1_CACHE_CTRL)
        return k ? 2u : 1u;
    if (paddr < RL_PS1_RAM_WINDOW)
        return 5;
    if (paddr >= RL_PS1_SCRATCH_BASE && paddr < RL_PS1_SCRATCH_BASE + RL_PS1_SCRATCH_SIZE)
        return 1;
    if ((paddr >= RL_PS1_BIOS_BASE && paddr < RL_PS1_BIOS_END) || (paddr >= RL_PS1_EXP1_BASE && paddr < RL_PS1_EXP1_END)) {
        static const uint32_t t[3] = {7, 13, 25};
        return t[k];
    }
    /* coverage: ps1/registers 0x1F802000 */
    if (paddr >= RL_PS1_EXP2_BASE && paddr < RL_PS1_EXP2_END) {
        static const uint32_t t[3] = {11, 26, 56};
        return t[k];
    }
    if (paddr >= 0x1F801800u && paddr < 0x1F801810u) {
        static const uint32_t t[3] = {8, 14, 26};
        return t[k];
    }
    if (paddr >= 0x1F801C00u && paddr < 0x1F802000u) {
        static const uint32_t t[3] = {18, 18, 39};
        return t[k];
    }
    return 3;
}
