/**
 * @file mem.c
 * @brief The memories of the Saturn's SH-2 address space and their decode:
 * work RAM low and high, backup RAM on odd bytes, sound RAM, VDP1 VRAM and
 * frame buffer, VDP2 VRAM and color RAM with their mirrors, the BIOS window
 * (high-level BIOS: reads a fixed 0) and the width rules of the memories;
 * creating and freeing the machine and its untimed accesses.
 *
 * Fresh C from the SCU manual's memory map (ST-097-R5 section 1.2) and the
 * VDP1 and VDP2 manuals' VRAM chapters.
 */
#include "saturn_int.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

static const uint32_t region_size[RL_SATURN_REGIONS] = {
    [RL_SATURN_WRAM_L] = RL_SATURN_WRAM_SIZE,
    [RL_SATURN_WRAM_H] = RL_SATURN_WRAM_SIZE,
    [RL_SATURN_BACKUP] = RL_SATURN_BACKUP_SIZE,
    [RL_SATURN_SOUND_RAM] = RL_SATURN_SOUND_RAM_SIZE,
    [RL_SATURN_VDP1_VRAM] = RL_SATURN_VDP1_VRAM_SIZE,
    [RL_SATURN_VDP1_FB] = RL_SATURN_VDP1_FB_SIZE,
    [RL_SATURN_VDP2_VRAM] = RL_SATURN_VDP2_VRAM_SIZE,
    [RL_SATURN_VDP2_CRAM] = RL_SATURN_VDP2_CRAM_SIZE,
};

/** @brief A plain memory window: physical range, region and the mask of its mirror. */
typedef struct mem_window {
    uint32_t lo, hi;
    rl_saturn_region_id r;
    bool no_byte_write;
} mem_window;

static const mem_window windows[] = {
    {0x00200000u, 0x002FFFFFu, RL_SATURN_WRAM_L, false},
    {0x05A00000u, 0x05AFFFFFu, RL_SATURN_SOUND_RAM, false},
    {0x05C00000u, 0x05C7FFFFu, RL_SATURN_VDP1_VRAM, false},
    {0x05C80000u, 0x05CFFFFFu, RL_SATURN_VDP1_FB, false},
    {0x05E00000u, 0x05EFFFFFu, RL_SATURN_VDP2_VRAM, false},
    {0x05F00000u, 0x05F7FFFFu, RL_SATURN_VDP2_CRAM, true},
    {0x06000000u, 0x07FFFFFFu, RL_SATURN_WRAM_H, false},
};

static const mem_window *window_of(uint32_t p)
{
    for (size_t i = 0; i < sizeof windows / sizeof windows[0]; i++)
        if (p >= windows[i].lo && p <= windows[i].hi)
            return &windows[i];
    return NULL;
}

bool sat_is_mem(uint32_t p) { return window_of(p) != NULL; }

uint8_t *sat_mem_at(rl_saturn *m, uint32_t p, uint32_t size, bool write)
{
    const mem_window *w = window_of(p);
    if (!w)
        return NULL;
    if (write && size == 1 && w->no_byte_write) {
        m->width_drops++;
        return NULL;
    }
    uint32_t mask = region_size[w->r] - 1u;
    return &m->region[w->r][(p - w->lo) & mask & ~(size - 1u)];
}

uint8_t *rl_saturn_region(rl_saturn *m, rl_saturn_region_id r) { return r < RL_SATURN_REGIONS ? m->region[r] : NULL; }

static bool is_backup(uint32_t p) { return p >= 0x00180000u && p <= 0x001FFFFFu; }

/** @brief Backup RAM sits on odd bytes: even bytes read 0xFF and drop writes. */
static uint32_t backup_read(const rl_saturn *m, uint32_t p, uint32_t size)
{
    uint32_t v = 0;
    p &= ~(size - 1u);
    for (uint32_t i = 0; i < size; i++) {
        uint32_t a = p + i;
        uint8_t b = a & 1u ? m->region[RL_SATURN_BACKUP][(a >> 1) & (RL_SATURN_BACKUP_SIZE - 1u)] : 0xFFu;
        v = v << 8 | b;
    }
    return v;
}

static void backup_write(rl_saturn *m, uint32_t p, uint32_t size, uint32_t v)
{
    p &= ~(size - 1u);
    for (uint32_t i = 0; i < size; i++) {
        uint32_t a = p + i;
        if (a & 1u)
            m->region[RL_SATURN_BACKUP][(a >> 1) & (RL_SATURN_BACKUP_SIZE - 1u)] = (uint8_t)(v >> (8u * (size - 1u - i)));
    }
}

uint32_t rl_saturn_load(const rl_saturn *m, uint32_t addr, uint32_t size)
{
    uint32_t p = sat_phys(addr);
    if (p == UINT32_MAX)
        return 0;
    if (is_backup(p))
        return backup_read(m, p, size);
    uint8_t *q = sat_mem_at((rl_saturn *)m, p, size, false);
    return q ? sat_get(q, size) : 0;
}

void rl_saturn_store(rl_saturn *m, uint32_t addr, uint32_t size, uint32_t value)
{
    uint32_t p = sat_phys(addr);
    if (p == UINT32_MAX)
        return;
    if (is_backup(p)) {
        backup_write(m, p, size, value);
        return;
    }
    uint8_t *q = sat_mem_at(m, p, size, true);
    if (q)
        sat_put(q, size, value);
}

/** @brief Memory reads and writes of the bus: true when p is memory, the BIOS window or backup RAM. */
bool sat_mem_access(rl_saturn *m, uint32_t p, uint32_t size, uint32_t *v, bool write)
{
    if (p < 0x00100000u) {
        if (!write)
            *v = 0;
        return true;
    }
    if (is_backup(p)) {
        if (write)
            backup_write(m, p, size, *v);
        else
            *v = backup_read(m, p, size);
        return true;
    }
    if (!window_of(p))
        return false;
    uint8_t *q = sat_mem_at(m, p, size, write);
    if (write) {
        if (q)
            sat_put(q, size, *v);
    } else {
        *v = q ? sat_get(q, size) : 0;
    }
    return true;
}

uint32_t rl_saturn_hz(const rl_saturn *m)
{
    bool d352 = m->smpc.dotsel352;
    if (m->cfg.pal)
        return d352 ? RL_SATURN_HZ_PAL_352 : RL_SATURN_HZ_PAL_320;
    return d352 ? RL_SATURN_HZ_NTSC_352 : RL_SATURN_HZ_NTSC_320;
}

uint64_t sat_us(const rl_saturn *m, uint64_t us) { return (us * rl_saturn_hz(m) + 999999u) / 1000000u; }

uint64_t sat_now(const rl_saturn *m, unsigned cpu)
{
    if (cpu < RL_SATURN_CPUS && m->cpu[cpu])
        return rl_sched_now(m->cpu[cpu]);
    return m->sched ? rl_sched_time(m->sched) : 0;
}

static int64_t host_now(void *opaque)
{
    (void)opaque;
    return (int64_t)time(NULL);
}

rl_saturn *rl_saturn_create(const rl_saturn_config *cfg)
{
    rl_saturn *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    if (cfg)
        m->cfg = *cfg;
    if (!m->cfg.area)
        m->cfg.area = 4;
    if (!m->cfg.pads)
        m->cfg.pads = 3;
    for (unsigned r = 0; r < RL_SATURN_REGIONS; r++) {
        m->region[r] = calloc(1, region_size[r]);
        if (!m->region[r]) {
            rl_saturn_destroy(m);
            return NULL;
        }
    }
    for (unsigned i = 0; i < 2; i++)
        m->sc[i] = (sat_cpu){.m = m, .id = i};
    m->stack_slave = RL_SATURN_STACK_SLAVE;
    sat_smpc_reset(m);
    m->smpc.rtc_base = m->cfg.rtc_epoch ? m->cfg.rtc_epoch : (m->cfg.rtc_now ? m->cfg.rtc_now : host_now)(m->cfg.opaque);
    sat_scu_reset(m);
    sat_vdp2_reset(m);
    return m;
}

void rl_saturn_destroy(rl_saturn *m)
{
    if (!m)
        return;
    if (m->sched)
        rl_saturn_stop(m);
    for (unsigned r = 0; r < RL_SATURN_REGIONS; r++)
        free(m->region[r]);
    free(m);
}

bool rl_saturn_slave_on(const rl_saturn *m) { return m->slave_on; }

rl_sched_cpu *rl_saturn_cpu(const rl_saturn *m, unsigned cpu) { return cpu < RL_SATURN_CPUS ? m->cpu[cpu] : NULL; }

struct rl_sh7604 *rl_saturn_sh7604(rl_saturn *m, unsigned cpu) { return cpu < 2 ? &m->sh[cpu] : NULL; }
