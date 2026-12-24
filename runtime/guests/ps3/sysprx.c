/**
 * @file sysprx.c
 * @brief The imports (ps3-guest.md section 4): the PRX parameter's stub
 * list gives each imported library's FNIDs and stub slots; each import gets
 * a descriptor in the import window (code address, TOC 0) and its slot the
 * descriptor's address, in table order as relift-ps3's Program::load gives
 * them. A call through a stub reaches the import's code address, which no
 * lifted code covers: the PowerPC layer's miss hook answers addresses in
 * the window only, with the import's implementation here by FNID, and an
 * FNID with none stops the program with its library and FNID.
 */
#include "ps3.h"
#include "ppc.h"

#include <stdlib.h>
#include <string.h>

#define IMPORTS 1024u

static rl_ps3_import g_imports[IMPORTS];
static char g_libs[IMPORTS][64];
static uint32_t g_count;

typedef uint64_t import_fn(rl_ctx *c);

static uint64_t ok(rl_ctx *c)
{
    (void)c;
    return RL_PS3_OK;
}

static uint64_t process_exit(rl_ctx *c)
{
    rl_ps3_exit((int)(uint32_t)c->r[3]);
    return RL_PS3_OK;
}

static uint64_t ppu_thread_get_id(rl_ctx *c)
{
    rl_ps3_st64((uint32_t)c->r[3], 0x01000000u);
    return RL_PS3_OK;
}

/** @brief sys_spu_image_import(image*, source, type): the image block (type, entry, the source as its segments, 0). */
static uint64_t spu_image_import(rl_ctx *c)
{
    uint32_t img = (uint32_t)c->r[3], src = (uint32_t)c->r[4];
    if (!rl_ps3_spu_elf_size(src))
        return RL_PS3_EINVAL;
    rl_ps3_st32(img, 1);
    rl_ps3_st32(img + 4, rl_ps3_ld32(src + 24));
    rl_ps3_st32(img + 8, src);
    rl_ps3_st32(img + 12, 0);
    return RL_PS3_OK;
}

/**
 * @brief The sysPrxForUser functions implemented, by FNID (the first four bytes, little-endian, of the SHA-1 of the
 * name and relift-ps3-formats' fnid::SUFFIX). The lightweight mutexes are free: one PPU thread runs, and SPU groups
 * run to their stop inside sys_spu_thread_group_start.
 */
static const struct {
    uint32_t nid;
    const char *name;
    import_fn *fn;
} g_table[] = {
    {0x2f85c0efu, "sys_lwmutex_create", ok},
    {0xc3476d0cu, "sys_lwmutex_destroy", ok},
    {0x1573dc3fu, "sys_lwmutex_lock", ok},
    {0x1bc200f4u, "sys_lwmutex_unlock", ok},
    {0xaeb78725u, "sys_lwmutex_trylock", ok},
    {0xe6f2c1e7u, "sys_process_exit", process_exit},
    {0x350d454eu, "sys_ppu_thread_get_id", ppu_thread_get_id},
    {0xebe5f72fu, "sys_spu_image_import", spu_image_import},
    {0xe0da8efdu, "sys_spu_image_close", ok},
};

const char *rl_ps3_import_name(uint32_t nid)
{
    for (size_t i = 0; i < sizeof g_table / sizeof g_table[0]; i++)
        if (g_table[i].nid == nid)
            return g_table[i].name;
    return NULL;
}

const rl_ps3_import *rl_ps3_import_at(uint64_t addr)
{
    uint64_t lo = RL_PS3_IMPORT_BASE + 8ull * g_count;
    if (addr < lo || addr >= lo + 4ull * g_count || (addr & 3u))
        return NULL;
    return &g_imports[(addr - lo) / 4];
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

bool rl_ps3_bind_imports(const uint8_t *elf, size_t len)
{
    g_count = 0;
    if (len < 64)
        return false;
    uint64_t phoff = be64(elf + 32);
    uint32_t phnum = (uint32_t)elf[56] << 8 | elf[57];
    uint32_t param = 0;
    for (uint32_t i = 0; i < phnum; i++) {
        uint64_t p = phoff + 56ull * i;
        if (p + 56 > len)
            return false;
        if (be32(elf + p) == 0x60000002u)
            param = (uint32_t)be64(elf + p + 16);
    }
    if (!param)
        return true;
    uint32_t start = rl_ps3_ld32(param + 24), end = rl_ps3_ld32(param + 28);
    uint32_t total = 0;
    for (uint32_t at = start; at < end;) {
        uint32_t size = rl_ps3_mem()[at];
        if (!size)
            return false;
        total += rl_ps3_ld32(at + 4) & 0xFFFFu;
        at += size;
    }
    if (total > IMPORTS || 12ull * total > RL_PS3_IMPORT_SIZE || !rl_ps3_map(RL_PS3_IMPORT_BASE, 12ull * total))
        return false;
    for (uint32_t at = start; at < end; at += rl_ps3_mem()[at]) {
        uint32_t nfunc = rl_ps3_ld32(at + 4) & 0xFFFFu, name = rl_ps3_ld32(at + 16);
        uint32_t nids = rl_ps3_ld32(at + 20), slots = rl_ps3_ld32(at + 24);
        for (uint32_t i = 0; i < nfunc; i++) {
            uint32_t k = g_count++;
            uint32_t desc = RL_PS3_IMPORT_BASE + 8 * k, code = RL_PS3_IMPORT_BASE + 8 * total + 4 * k;
            const uint8_t *s = rl_ps3_mem() + name;
            size_t j = 0;
            while (name && j + 1 < sizeof g_libs[k] && s[j]) {
                g_libs[k][j] = (char)s[j];
                j++;
            }
            g_libs[k][j] = 0;
            g_imports[k] = (rl_ps3_import){.library = g_libs[k], .nid = rl_ps3_ld32(nids + 4 * i), .code = code};
            rl_ps3_st32(desc, code);
            rl_ps3_st32(desc + 4, 0);
            rl_ps3_st32(slots + 4 * i, desc);
        }
    }
    return true;
}

static uint64_t call_import(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const rl_ps3_import *im = rl_ps3_import_at(c->pc);
    import_fn *fn = NULL;
    for (size_t i = 0; im && i < sizeof g_table / sizeof g_table[0]; i++)
        if (g_table[i].nid == im->nid && !strcmp(im->library, "sysPrxForUser"))
            fn = g_table[i].fn;
    if (!fn)
        return (uint64_t)rl_guest_fatal(c, "ps3", "import %s FNID 0x%08x is not implemented (called from lr 0x%08x)",
                                        im ? im->library : "?", im ? im->nid : 0, (uint32_t)c->lr);
    c->r[3] = fn(c);
    if (rl_ps3_exited(NULL)) {
        c->pend.kind = RL_PEND_UNWIND;
        c->pend.sp = RL_SP_NONE;
        return RL_PENDING;
    }
    return c->lr;
}

rl_fn rl_ps3_miss(rl_ctx *c, uint64_t target)
{
    (void)c;
    return rl_ps3_import_at(target) ? call_import : NULL;
}
