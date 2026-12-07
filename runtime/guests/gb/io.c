/**
 * @file io.c
 * @brief The I/O registers as scheduler devices: the range table, the
 * stand-in device for a slot nobody supplies, and attaching to a scheduler.
 */
#include "gb_int.h"

const rl_gb_io_range rl_gb_io_ranges[] = {
    /* coverage: gb/registers 0xFF00 */
    /* coverage: gb/modes irq.joypad input.joypad */
    {0xFF00, 0xFF00, RL_GB_SLOT_JOYPAD},
    /* coverage: gb/registers 0xFF01 0xFF02 */
    /* coverage: gb/modes serial.internal serial.fast irq.serial */
    {0xFF01, 0xFF02, RL_GB_SLOT_SERIAL},
    /* coverage: gb/registers 0xFF04 0xFF05 0xFF06 0xFF07 */
    /* coverage: gb/modes timer.div irq.timer */
    {0xFF04, 0xFF07, RL_GB_SLOT_TIMER},
    /* coverage: gb/registers 0xFF0F */
    /* coverage: gb/modes irq.vblank */
    {0xFF0F, 0xFF0F, RL_GB_SLOT_SYSTEM},
    /* coverage: gb/registers 0xFF10 0xFF11 0xFF12 0xFF13 0xFF14 0xFF16 0xFF17 0xFF18 0xFF19 0xFF1A */
    /* coverage: gb/registers 0xFF1B 0xFF1C 0xFF1D 0xFF1E 0xFF20 0xFF21 0xFF22 0xFF23 0xFF24 0xFF25 */
    /* coverage: gb/registers 0xFF26 */
    /* coverage: gb/modes apu.ch1 apu.ch2 apu.ch3 apu.ch4 apu.frame apu.power */
    {0xFF10, 0xFF26, RL_GB_SLOT_APU},
    /* coverage: gb/registers 0xFF30 0xFF31 0xFF32 0xFF33 0xFF34 0xFF35 0xFF36 0xFF37 0xFF38 0xFF39 */
    /* coverage: gb/registers 0xFF3A 0xFF3B 0xFF3C 0xFF3D 0xFF3E 0xFF3F */
    {0xFF30, 0xFF3F, RL_GB_SLOT_APU},
    /* coverage: gb/registers 0xFF40 0xFF41 0xFF42 0xFF43 0xFF44 0xFF45 */
    /* coverage: gb/modes ppu.mode0 ppu.mode1 ppu.mode2 ppu.mode3 ppu.lcdoff ppu.window irq.stat */
    {0xFF40, 0xFF45, RL_GB_SLOT_PPU},
    /* coverage: gb/registers 0xFF46 */
    /* coverage: gb/modes dma.oam */
    {0xFF46, 0xFF46, RL_GB_SLOT_DMA},
    /* coverage: gb/registers 0xFF47 0xFF48 0xFF49 0xFF4A 0xFF4B */
    /* coverage: gb/modes ppu.dmgpal */
    {0xFF47, 0xFF4B, RL_GB_SLOT_PPU},
    /* coverage: gb/registers 0xFF4C 0xFF4D */
    /* coverage: gb/modes ppu.cgbdmg */
    {0xFF4C, 0xFF4D, RL_GB_SLOT_SYSTEM},
    /* coverage: gb/registers 0xFF50 */
    {0xFF50, 0xFF50, RL_GB_SLOT_SYSTEM},
    /* coverage: gb/registers 0xFF51 0xFF52 0xFF53 0xFF54 0xFF55 */
    /* coverage: gb/modes dma.gdma dma.hdma */
    {0xFF51, 0xFF55, RL_GB_SLOT_DMA},
    /* coverage: gb/registers 0xFF56 */
    {0xFF56, 0xFF56, RL_GB_SLOT_SYSTEM},
    /* coverage: gb/registers 0xFF68 0xFF69 0xFF6A 0xFF6B 0xFF6C */
    /* coverage: gb/modes ppu.cgbpal ppu.opri */
    {0xFF68, 0xFF6C, RL_GB_SLOT_PPU},
    /* coverage: gb/registers 0xFF72 0xFF73 0xFF74 0xFF75 */
    {0xFF72, 0xFF75, RL_GB_SLOT_SYSTEM},
    /* coverage: gb/registers 0xFF76 0xFF77 */
    /* coverage: gb/modes apu.pcm */
    {0xFF76, 0xFF77, RL_GB_SLOT_APU},
    /* coverage: gb/registers 0xFFFF */
    {0xFFFF, 0xFFFF, RL_GB_SLOT_SYSTEM},
    {0, 0, RL_GB_SLOT_JOYPAD},
};

static const char *const slot_names[RL_GB_SLOTS] = {"joypad", "serial", "timer", "apu", "ppu", "dma", "system"};

static uint64_t stub_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)size;
    (void)now;
    return ((gb_stub *)d->opaque)->regs[addr & 0xFFu];
}

static void stub_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    (void)size;
    (void)now;
    ((gb_stub *)d->opaque)->regs[addr & 0xFFu] = (uint8_t)value;
}

int rl_gb_attach(rl_gb *g, rl_sched *s, rl_device *const devs[RL_GB_SLOTS])
{
    if (!s || g->sched)
        return -1;
    for (unsigned i = 0; i < RL_GB_SLOTS; i++) {
        rl_device *d = devs ? devs[i] : NULL;
        if (!d) {
            d = &g->stub[i].dev;
            d->name = slot_names[i];
            d->opaque = &g->stub[i];
            d->line = RL_LINE_NONE;
            d->read = stub_read;
            d->write = stub_write;
        }
        if (rl_sched_add_device(s, d) != 0)
            return -1;
        g->dev[i] = d;
    }
    for (const rl_gb_io_range *r = rl_gb_io_ranges; r->hi; r++)
        if (rl_sched_map(s, r->lo, (uint64_t)r->hi - r->lo + 1, g->dev[r->slot], 0) != 0)
            return -1;
    g->sched = s;
    gb_seed_stubs(g);
    return 0;
}

rl_device *rl_gb_device(rl_gb *g, rl_gb_slot slot) { return g->sched && (unsigned)slot < RL_GB_SLOTS ? g->dev[slot] : NULL; }
