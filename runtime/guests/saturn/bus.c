/**
 * @file bus.c
 * @brief The Saturn's devices on the scheduler and the SH-2 bus: the SMPC,
 * SCU and VDP2 register devices, the plain register storage (VDP1, SCSP,
 * CD block, the A-bus cartridge window) with SINIT and MINIT, and one device
 * for both SH7604s' on-chip ranges, which serves the CPU named by the range's
 * key or, at the bare addresses lifted code uses, the CPU holding the run.
 * Every device range is mapped at its physical and its cache-through
 * (0x20000000) address. Accesses by one SH-2 to anything the other can see
 * are ordered first (rl_sched_order), as runtime/guests/nds orders its two
 * ARMs.
 *
 * Width rules (SCU, VDP1 and VDP2 manuals): VDP1, VDP2 and SCU registers drop
 * byte writes, color RAM drops byte writes, the SMPC and backup RAM answer
 * odd bytes only; every drop is counted.
 */
#include "saturn_int.h"


/** @brief Device ranges of the bus. */
enum {
    R_SMPC,
    R_SCU,
    R_VDP2,
    R_MISC,
    R_NONE,
};

static unsigned range_of(uint32_t p)
{
    if (p >= 0x00100000u && p <= 0x0017FFFFu)
        return R_SMPC;
    if (p >= 0x05FE0000u && p <= 0x05FEFFFFu)
        return R_SCU;
    if (p >= 0x05F80000u && p <= 0x05FBFFFFu)
        return R_VDP2;
    if ((p >= 0x01000000u && p <= 0x059FFFFFu) || (p >= 0x05B00000u && p <= 0x05BFFFFFu) ||
        (p >= 0x05D00000u && p <= 0x05D7FFFFu))
        return R_MISC;
    return R_NONE;
}

static uint32_t misc_read(rl_saturn *m, uint32_t p, uint32_t size)
{
    if (p >= 0x05B00000u && p <= 0x05BFFFFFu)
        return sat_get(&m->scsp_regs[p & 0xFFFu & ~(size - 1u)], size);
    if (p >= 0x05D00000u && p <= 0x05D7FFFFu)
        return sat_get(&m->vdp1_regs[p & 0x1Fu & ~(size - 1u)], size);
    if (p >= 0x05890000u && p <= 0x0589FFFFu)
        return sat_get(&m->cd_regs[p & 0x3Fu & ~(size - 1u)], size);
    if (p >= 0x01000000u && p <= 0x01FFFFFFu)
        return 0;
    return size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFFu : 0xFFu;
}

static void misc_write(rl_saturn *m, uint32_t p, uint32_t size, uint32_t v, uint64_t now)
{
    if (p >= 0x01000000u && p <= 0x017FFFFFu) {
        sat_frt_capture(m, RL_SATURN_SLAVE, now);
        return;
    }
    if (p >= 0x01800000u && p <= 0x01FFFFFFu) {
        sat_frt_capture(m, RL_SATURN_MASTER, now);
        return;
    }
    if (p >= 0x05B00000u && p <= 0x05BFFFFFu) {
        sat_put(&m->scsp_regs[p & 0xFFFu & ~(size - 1u)], size, v);
        return;
    }
    if (p >= 0x05D00000u && p <= 0x05D7FFFFu) {
        if (size == 1) {
            m->width_drops++;
            return;
        }
        sat_put(&m->vdp1_regs[p & 0x1Fu & ~(size - 1u)], size, v);
        return;
    }
    if (p >= 0x05890000u && p <= 0x0589FFFFu)
        sat_put(&m->cd_regs[p & 0x3Fu & ~(size - 1u)], size, v);
}

static uint32_t smpc_read(rl_saturn *m, uint32_t p, uint32_t size, uint64_t now)
{
    uint32_t v = 0;
    p &= ~(size - 1u);
    for (uint32_t i = 0; i < size; i++) {
        uint32_t a = p + i;
        v = v << 8 | (a & 1u ? sat_smpc_read(m, (a & 0x7Fu) >> 1, now) : 0xFFu);
    }
    return v;
}

static void smpc_write(rl_saturn *m, uint32_t p, uint32_t size, uint32_t v, uint64_t now)
{
    p &= ~(size - 1u);
    for (uint32_t i = 0; i < size; i++) {
        uint32_t a = p + i;
        if (a & 1u)
            sat_smpc_write(m, (a & 0x7Fu) >> 1, (uint8_t)(v >> (8u * (size - 1u - i))), now);
    }
}

static uint32_t dev_access(rl_saturn *m, uint32_t p, uint32_t size, uint32_t v, bool write, uint64_t now)
{
    switch (range_of(p)) {
    case R_SMPC:
        if (write)
            smpc_write(m, p, size, v, now);
        return write ? 0 : smpc_read(m, p, size, now);
    case R_SCU:
        if (write)
            sat_scu_write(m, p & 0xFFu, size, v, now);
        return write ? 0 : sat_scu_read(m, p & 0xFFu, size, now);
    case R_VDP2:
        if (write)
            sat_vdp2_write(m, p & 0x1FFu, size, v, now);
        return write ? 0 : sat_vdp2_read(m, p & 0x1FFu, size, now);
    case R_MISC:
        if (write)
            misc_write(m, p, size, v, now);
        return write ? 0 : misc_read(m, p, size);
    default:
        return 0;
    }
}

static uint64_t d_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    rl_saturn *m = ((sat_dev *)d->opaque)->m;
    return dev_access(m, sat_phys((uint32_t)addr), size, 0, false, now);
}

static void d_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    rl_saturn *m = ((sat_dev *)d->opaque)->m;
    (void)dev_access(m, sat_phys((uint32_t)addr), size, (uint32_t)value, true, now);
}

static unsigned onchip_cpu(rl_saturn *m, uint64_t addr)
{
    uint64_t key = addr >> 32;
    if (key)
        return (unsigned)(key - 1u) & 1u;
    rl_sched_cpu *k = rl_sched_current(m->sched);
    return k == m->cpu[RL_SATURN_SLAVE] ? RL_SATURN_SLAVE : RL_SATURN_MASTER;
}

static uint64_t onchip_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    rl_saturn *m = ((sat_dev *)d->opaque)->m;
    return rl_sh7604_read(&m->sh[onchip_cpu(m, addr)], addr & 0xFFFFFFFFu, size, now);
}

static void onchip_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    rl_saturn *m = ((sat_dev *)d->opaque)->m;
    rl_sh7604_write(&m->sh[onchip_cpu(m, addr)], addr & 0xFFFFFFFFu, size, value, now);
}

uint32_t sat_bus_read(rl_saturn *m, uint32_t p, uint32_t size, uint64_t now)
{
    uint32_t v = 0;
    if (sat_mem_access(m, p, size, &v, false))
        return v;
    return dev_access(m, p, size, 0, false, now);
}

void sat_bus_write(rl_saturn *m, uint32_t p, uint32_t size, uint32_t v, uint64_t now)
{
    if (sat_mem_access(m, p, size, &v, true))
        return;
    (void)dev_access(m, p, size, v, true, now);
}

void sat_order(rl_saturn *m, unsigned cpu)
{
    if (!m->ordered || cpu > 1)
        return;
    rl_sched_cpu *self = m->cpu[cpu], *other = m->cpu[cpu ^ 1u];
    if (!self || !other || rl_sched_order_free(other, self))
        return;
    rl_sched_order(self);
}

uint32_t rl_saturn_read(rl_saturn *m, unsigned cpu, uint32_t addr, uint32_t size)
{
    uint32_t p = sat_phys(addr);
    if (p == UINT32_MAX) {
        if (!m->sched || cpu > 1)
            return 0;
        return (uint32_t)rl_sched_read(m->cpu[cpu], sat_key(cpu) | addr, size);
    }
    sat_order(m, cpu);
    uint32_t v = 0;
    if (sat_mem_access(m, p, size, &v, false))
        return v;
    if (range_of(p) == R_NONE)
        return 0;
    if (m->sched && cpu < RL_SATURN_CPUS && m->cpu[cpu])
        return (uint32_t)rl_sched_read(m->cpu[cpu], p, size);
    return dev_access(m, p, size, 0, false, sat_now(m, cpu));
}

void rl_saturn_write(rl_saturn *m, unsigned cpu, uint32_t addr, uint32_t size, uint32_t value)
{
    uint32_t p = sat_phys(addr);
    if (p == UINT32_MAX) {
        if (m->sched && cpu < 2)
            rl_sched_write(m->cpu[cpu], sat_key(cpu) | addr, size, value);
        return;
    }
    sat_order(m, cpu);
    if (sat_mem_access(m, p, size, &value, true) || range_of(p) == R_NONE)
        return;
    if (m->sched && cpu < RL_SATURN_CPUS && m->cpu[cpu])
        rl_sched_write(m->cpu[cpu], p, size, value);
    else
        (void)dev_access(m, p, size, value, true, sat_now(m, cpu));
}

static int add(rl_saturn *m, sat_dev *d, const char *name, rl_device_read *rd, rl_device_write *wr)
{
    d->m = m;
    d->dev = (rl_device){.name = name, .read = rd, .write = wr, .opaque = d, .line = RL_LINE_NONE};
    return rl_sched_add_device(m->sched, &d->dev);
}

/** @brief Maps physical range [lo, lo + size) and its cache-through mirror to d. */
static int map2(rl_saturn *m, uint32_t lo, uint32_t size, sat_dev *d, uint64_t obs)
{
    if (rl_sched_map(m->sched, lo, size, &d->dev, obs) != 0)
        return -1;
    return rl_sched_map(m->sched, 0x20000000u | lo, size, &d->dev, obs);
}

int sat_bus_attach(rl_saturn *m)
{
    if (add(m, &m->d_smpc, "saturn-smpc", d_read, d_write) || add(m, &m->d_scu, "saturn-scu", d_read, d_write) ||
        add(m, &m->d_vdp2, "saturn-vdp2", d_read, d_write) || add(m, &m->d_misc, "saturn-regs", d_read, d_write) ||
        add(m, &m->d_onchip, "saturn-onchip", onchip_read, onchip_write))
        return -1;
    uint64_t chips = rl_device_bit(&m->sh[0].dev) | rl_device_bit(&m->sh[1].dev);
    if (map2(m, 0x00100000u, 0x80000u, &m->d_smpc, 0) || map2(m, 0x01000000u, 0x04A00000u, &m->d_misc, chips) ||
        map2(m, 0x05B00000u, 0x100000u, &m->d_misc, 0) || map2(m, 0x05D00000u, 0x80000u, &m->d_misc, 0) ||
        map2(m, 0x05F80000u, 0x40000u, &m->d_vdp2, 0) || map2(m, 0x05FE0000u, 0x10000u, &m->d_scu, 0))
        return -1;
    static const uint64_t onchip[4][2] = {
        {RL_SH7604_REGS, RL_SH7604_REGS_SIZE},
        {RL_SH7604_PURGE, RL_SH7604_REGION_SIZE},
        {RL_SH7604_ADDRESS_ARRAY, RL_SH7604_REGION_SIZE},
        {RL_SH7604_DATA_ARRAY, RL_SH7604_REGION_SIZE},
    };
    for (unsigned key = 0; key < 3; key++)
        for (unsigned i = 0; i < 4; i++) {
            uint64_t base = key ? sat_key(key - 1u) : 0;
            if (rl_sched_map(m->sched, base | onchip[i][0], onchip[i][1], &m->d_onchip.dev, chips) != 0)
                return -1;
        }
    return 0;
}
