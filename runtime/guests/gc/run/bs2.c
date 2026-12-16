/**
 * @file bs2.c
 * @brief IPL HLE: call the lifted disc apploader, not a host DOL/FST parser.
 */
#include "gcmain.h"
#include "gc_int.h"
#include "ppc.h"
#include <stdio.h>
#include <string.h>

#define LOADER 0x81200000u
#define REPORT 0x81300000u

static uint32_t word(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void store(uint8_t *p, uint32_t v)
{
    for (int i = 3; i >= 0; --i, v >>= 8)
        p[i] = (uint8_t)v;
}

static bool invoke(rl_ctx *c, uint8_t *mem, uint32_t pc, uint32_t args, uint32_t size)
{
    if ((pc & 3) || pc < LOADER || pc - LOADER >= size)
        return false;
    c->lr = 0;
    c->r[3] = args;
    c->r[4] = args + 4;
    c->r[5] = args + 8;
    return rl_call_guest(c, mem, pc) == RL_OK;
}

bool rl_gc_bs2(rl_gc *m, rl_ctx *c, uint8_t *mem, uint32_t *entry)
{
    uint8_t h[32], *ram = rl_gc_mem1(m);
    memset(ram, 0, RL_GC_MEM1_SIZE);
    bool wii = m->model == RL_GC_WII;
    if (!rl_gc_disc_read(m, 0, ram, 32) || (wii ? word(ram + 24) != 0x5d1c9ea3 : word(ram + 28) != 0xc2339f3d) ||
        !rl_gc_disc_read(m, 0x2440, h, sizeof h))
        return false;
    uint32_t code = word(h + 20);
    uint64_t size = (uint64_t)code + word(h + 24);
    if (!code || size > REPORT - LOADER || !rl_gc_disc_read(m, 0x2460, ram + 0x1200000, (uint32_t)size))
        return false;
    /* GameCube BS2 register values and low-memory layout (YAGCD ch. 4,
     * Dolphin Boot_BS2Emu). Country is the disc's region, not host locale. */
    bool pal = strchr("PDFISXUY", ram[3]) != NULL;
    c->r[1] = wii ? 0x816ffff0 : pal ? 0x815edca8 : 0x81566550;
    c->r[2] = pal ? 0x814b5b20 : 0x81465cc0;
    c->r[13] = pal ? 0x814b4fc0 : 0x81465320;
    store(ram + 0x20, 0x0d15ea5e);
    store(ram + 0x24, 1);
    store(ram + 0x28, RL_GC_MEM1_SIZE);
    store(ram + 0x2c, 1);
    store(ram + 0xcc, pal);
    store(ram + 0xd0, 0x01000000);
    store(ram + 0xf0, RL_GC_MEM1_SIZE);
    rl_gc_boot_globals(m);
    store(ram + 0x300, 0x4c000064);
    store(ram + 0x800, 0x4c000064);
    store(ram + 0xc00, 0x4c000064);
    uint64_t ticks = m->rtc_base * rl_gc_ticks(m, RL_GC_TB_HZ);
    store(ram + 0x30d8, (uint32_t)(ticks >> 32));
    store(ram + 0x30dc, (uint32_t)ticks);
    if (ram[8])
        m->di.audio_config = 0x10 | (ram[9] ? ram[9] & 15 : 10);
    uint32_t table = wii ? 0x4000 : 0x3100;
    if (!invoke(c, mem, word(h + 16), RL_GC_MEM1_CACHED + table, code))
        return false;
    /* The first section can overwrite the callback table. */
    uint32_t init = word(ram + table), main_fn = word(ram + table + 4), close_fn = word(ram + table + 8);
    uint8_t *args = ram + 0x1300000;
    store(args, 0x4e800020); /* optional report callback: blr */
    if (!invoke(c, mem, init, REPORT, code))
        return false;
    for (unsigned i = 0; i < 65536; i++) {
        if (!invoke(c, mem, main_fn, REPORT + 4, code))
            return false;
        if (!c->r[3]) {
            if (!invoke(c, mem, close_fn, 0, code))
                return false;
            *entry = (uint32_t)c->r[3];
            if ((*entry & 3) || !*entry || !rl_gc_ram(m, *entry, 4))
                return false;
            fprintf(stderr, "relift-gc: apploader completed %u reads, FST %#x, entry %#x\n", i, word(ram + 0x38), *entry);
            return true;
        }
        uint32_t len = word(args + 8);
        uint8_t *dest = rl_gc_ram(m, word(args + 4), len);
        uint64_t offset = (uint64_t)word(args + 12) << (wii ? 2 : 0);
        if (!dest || offset > m->di.size || !rl_gc_disc_read(m, offset, dest, len))
            return false;
    }
    return false;
}