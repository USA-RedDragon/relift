/**
 * @file spu_thread.c
 * @brief SPU threads (ps3-guest.md section 5.3): the lifted unit of an SPU
 * image found by the hash of its bytes, the image loaded into the thread's
 * local store mirror in the guest window, and the thread run on the calling
 * host thread until it stops. DMA reaches the guest window through the SPU
 * layer's default effective address map. Groups run synchronously at their
 * start; host threads per group come with the scheduler (stage 5).
 */
#include "ps3.h"
#include "spu.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define UNITS 16u

static struct {
    uint64_t hash;
    const rl_unit *unit;
} g_units[UNITS];
static unsigned g_nunits;

static rl_ctx g_ctx;
static rl_fn g_disp[RL_SPU_LS_SIZE >> RL_SPU_CODE_SHIFT];

static struct {
    uint32_t stop;
    bool stopped;
    char why[192];
} g_run;

uint64_t rl_ps3_spu_hash(const uint8_t *bytes, size_t n)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; i++)
        h = (h ^ bytes[i]) * 0x100000001B3ull;
    return h;
}

bool rl_ps3_spu_add_unit(const rl_unit *unit)
{
    uint64_t hash = 0;
    if (!unit || !unit->name || g_nunits == UNITS || sscanf(unit->name, "spu_%16" SCNx64, &hash) != 1)
        return false;
    g_units[g_nunits].hash = hash;
    g_units[g_nunits].unit = unit;
    g_nunits++;
    return true;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }

static size_t max_sz(size_t a, size_t b) { return a > b ? a : b; }

size_t rl_ps3_spu_elf_size(uint32_t image)
{
    const uint8_t *b = rl_ps3_mem() + image;
    if (memcmp(b, "\x7f" "ELF\x01\x02\x01", 7) != 0 || be16(b + 18) != 23)
        return 0;
    size_t phoff = be32(b + 28), shoff = be32(b + 32);
    size_t phentsize = be16(b + 42), phnum = be16(b + 44), shentsize = be16(b + 46), shnum = be16(b + 48);
    if (phoff > 0x1000000u || shoff > 0x1000000u)
        return 0;
    size_t size = max_sz(phoff + phentsize * phnum, shoff + shentsize * shnum);
    for (size_t i = 0; i < phnum; i++) {
        const uint8_t *p = b + phoff + i * phentsize;
        if (be32(p) == 1)
            size = max_sz(size, (size_t)be32(p + 4) + be32(p + 16));
    }
    return size > 0x1000000u ? 0 : size;
}

static int on_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint32_t insn)
{
    (void)mem;
    if (code & RL_SPU_TRAP_STOP) {
        g_run.stop = code & 0x3FFFu;
        g_run.stopped = true;
    } else if (code == 0) {
        snprintf(g_run.why, sizeof g_run.why, "missed code: SPU transfer to local store 0x%05" PRIx64, c->pc);
    } else {
        snprintf(g_run.why, sizeof g_run.why, "SPU guard 0x%x (word 0x%08x) at local store 0x%05" PRIx64, code, insn,
                 pc);
    }
    c->pend.kind = RL_PEND_UNWIND;
    c->pend.sp = RL_SP_NONE;
    return RL_PENDING;
}

static const rl_spu_ops g_ops = {.trap = on_trap};

static void fill(const rl_unit *u)
{
    memset(g_disp, 0, sizeof g_disp);
    for (uint32_t i = 0; i < u->fn_count; i++) {
        const rl_fn_entry *e = &u->fns[i];
        uint64_t lo = e->guest_addr, hi = e->flags & RL_FN_RANGE ? lo + e->guest_size : lo + 4;
        for (uint64_t a = lo; a < hi && a < RL_SPU_LS_SIZE; a += 4)
            if (!g_disp[a >> 2] || !(e->flags & RL_FN_RANGE))
                g_disp[a >> 2] = e->fn;
    }
}

bool rl_ps3_spu_run(uint32_t image, const uint64_t args[4], unsigned index, uint32_t *stop, uint32_t *status, char *why,
                    size_t n)
{
    uint8_t *mem = rl_ps3_mem();
    size_t size = rl_ps3_spu_elf_size(image);
    if (!size || index >= RL_PS3_SPU_MAX) {
        snprintf(why, n, "the SPU image at 0x%08x is not an SPU ELF", image);
        return false;
    }
    uint64_t hash = rl_ps3_spu_hash(mem + image, size);
    const rl_unit *unit = NULL;
    for (unsigned i = 0; i < g_nunits; i++)
        if (g_units[i].hash == hash)
            unit = g_units[i].unit;
    if (!unit) {
        snprintf(why, n, "missed code: no lifted unit for the SPU image at 0x%08x (hash %016" PRIx64 ")", image, hash);
        return false;
    }
    const uint8_t *b = mem + image;
    uint8_t *ls = mem + RL_PS3_SPU_LS_BASE + (uint64_t)index * RL_PS3_SPU_LS_STRIDE;
    memset(ls, 0, RL_SPU_LS_SIZE);
    uint32_t phoff = be32(b + 28), phentsize = be16(b + 42), phnum = be16(b + 44);
    for (uint32_t i = 0; i < phnum; i++) {
        const uint8_t *p = b + phoff + i * phentsize;
        uint32_t off = be32(p + 4), va = be32(p + 8), fsz = be32(p + 16);
        if (be32(p) != 1)
            continue;
        if ((uint64_t)va + fsz > RL_SPU_LS_SIZE || (uint64_t)off + fsz > size) {
            snprintf(why, n, "SPU segment %u does not fit the local store", i);
            return false;
        }
        memcpy(ls + va, b + off, fsz);
    }
    uint32_t entry = be32(b + 24);
    fill(unit);
    rl_ctx *c = &g_ctx;
    memset(c, 0, sizeof *c);
    c->time.budget = INT64_MAX;
    rl_spu_set_ls(c, ls);
    rl_spu_set_main(c, mem, UINT64_C(1) << 32);
    rl_spu_set_ops(c, &g_ops, NULL);
    c->disp_table = g_disp;
    c->disp_lo = 0;
    c->disp_count = sizeof g_disp / sizeof g_disp[0];
    for (unsigned i = 0; i < 4; i++)
        c->r[3 + i] = (rl_u128)args[i] << 64;
    c->r[1] = (rl_u128)(RL_SPU_LS_SIZE - 0x10u) << 96;
    memset(&g_run, 0, sizeof g_run);
    c->pc = entry;
    uint64_t rc = rl_lookup(c, entry)(c, ls);
    if (!g_run.stopped) {
        if (g_run.why[0])
            snprintf(why, n, "%s", g_run.why);
        else
            snprintf(why, n, "the SPU thread returned from its entry (%" PRIu64 ") without a stop", rc);
        return false;
    }
    *stop = g_run.stop;
    uint32_t v = 0;
    *status = rl_spu_out_mbox_read(c, &v) ? v : 0;
    return true;
}
