/**
 * @file sysprx.c
 * @brief The imports (ps3-guest.md section 4): the PRX parameter's stub
 * list gives each imported library's FNIDs and stub slots; each import gets
 * a descriptor in the import window (code address, TOC 0) and its slot the
 * descriptor's address, in table order as relift-ps3's Program::load gives
 * them. A call through a stub reaches the import's code address, which no
 * lifted code covers: the PowerPC layer's miss hook answers addresses in
 * the window only, with the import's implementation here by FNID (cellGcmSys
 * and the video-out functions of cellSysutil in gcm.c, cellPad of sys_io in
 * pad.c, the system event callbacks of cellSysutil in sysutil.c), and an FNID with
 * none stops the program with its library and FNID. The RSX callback's code
 * address (rsx.h) is answered the same way.
 */
#include "pad.h"
#include "ps3.h"
#include "ppc.h"
#include "rsx.h"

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

/** @brief sys_spinlock_initialize(lock*): the 32-bit word 0 is free. */
static uint64_t spinlock_init(rl_ctx *c)
{
    __atomic_store_n((uint32_t *)(rl_ps3_mem() + (uint32_t)c->r[3]), 0u, __ATOMIC_RELEASE);
    return RL_PS3_OK;
}

static bool spin_try(uint32_t a)
{
    uint32_t free = 0;
    return __atomic_compare_exchange_n((uint32_t *)(rl_ps3_mem() + a), &free, 0x01000000u, false, __ATOMIC_ACQUIRE,
                                       __ATOMIC_RELAXED);
}

/** @brief sys_spinlock_lock(lock*): spins, yielding the host thread, until the word is free. */
static uint64_t spinlock_lock(rl_ctx *c)
{
    while (!spin_try((uint32_t)c->r[3]))
        rl_host_yield();
    return RL_PS3_OK;
}

/** @brief sys_spinlock_trylock(lock*): CELL_EBUSY when taken. */
static uint64_t spinlock_trylock(rl_ctx *c) { return spin_try((uint32_t)c->r[3]) ? RL_PS3_OK : RL_PS3_EBUSY; }

static uint64_t spinlock_unlock(rl_ctx *c) { return spinlock_init(c); }

static uint64_t mmapper_allocate(rl_ctx *c) { return rl_ps3_hle_mmapper(c, 0); }
static uint64_t mmapper_free(rl_ctx *c) { return rl_ps3_hle_mmapper(c, 1); }
static uint64_t mmapper_map(rl_ctx *c) { return rl_ps3_hle_mmapper(c, 2); }
static uint64_t mmapper_unmap(rl_ctx *c) { return rl_ps3_hle_mmapper(c, 3); }

static uint64_t lwmutex_create(rl_ctx *c) { return rl_ps3_hle_lwmutex(c, 0); }
static uint64_t lwmutex_destroy(rl_ctx *c) { return rl_ps3_hle_lwmutex(c, 1); }
static uint64_t lwmutex_lock(rl_ctx *c) { return rl_ps3_hle_lwmutex(c, 2); }
static uint64_t lwmutex_trylock(rl_ctx *c) { return rl_ps3_hle_lwmutex(c, 3); }
static uint64_t lwmutex_unlock(rl_ctx *c) { return rl_ps3_hle_lwmutex(c, 4); }
static uint64_t lwcond_create(rl_ctx *c) { return rl_ps3_hle_lwcond(c, 0); }
static uint64_t lwcond_destroy(rl_ctx *c) { return rl_ps3_hle_lwcond(c, 1); }
static uint64_t lwcond_wait(rl_ctx *c) { return rl_ps3_hle_lwcond(c, 2); }
static uint64_t lwcond_signal(rl_ctx *c) { return rl_ps3_hle_lwcond(c, 3); }
static uint64_t lwcond_signal_all(rl_ctx *c) { return rl_ps3_hle_lwcond(c, 4); }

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
 * name and relift-ps3-formats' fnid::SUFFIX; PSL1GHT's sprx/liblv2/exports.h lists them). The threads, lightweight
 * mutexes and condition variables are ppu_sync.c's; sys_lwcond_signal_to signals one waiter, whichever it is.
 */
static const struct {
    uint32_t nid;
    const char *name;
    import_fn *fn;
} g_table[] = {
    {0x2f85c0efu, "sys_lwmutex_create", lwmutex_create},
    {0xc3476d0cu, "sys_lwmutex_destroy", lwmutex_destroy},
    {0x1573dc3fu, "sys_lwmutex_lock", lwmutex_lock},
    {0x1bc200f4u, "sys_lwmutex_unlock", lwmutex_unlock},
    {0xaeb78725u, "sys_lwmutex_trylock", lwmutex_trylock},
    {0xda0eb71au, "sys_lwcond_create", lwcond_create},
    {0x1c9a942cu, "sys_lwcond_destroy", lwcond_destroy},
    {0x2a6d9d51u, "sys_lwcond_wait", lwcond_wait},
    {0xef87a695u, "sys_lwcond_signal", lwcond_signal},
    {0x52aadadfu, "sys_lwcond_signal_to", lwcond_signal},
    {0xe9a1bd84u, "sys_lwcond_signal_all", lwcond_signal_all},
    {0xb257540bu, "sys_mmapper_allocate_memory", mmapper_allocate},
    {0x409ad939u, "sys_mmapper_free_memory", mmapper_free},
    {0xdc578057u, "sys_mmapper_map_memory", mmapper_map},
    {0x4643ba6eu, "sys_mmapper_unmap_memory", mmapper_unmap},
    {0x8c2bb498u, "sys_spinlock_initialize", spinlock_init},
    {0xa285139du, "sys_spinlock_lock", spinlock_lock},
    {0x722a0254u, "sys_spinlock_trylock", spinlock_trylock},
    {0x5267cb35u, "sys_spinlock_unlock", spinlock_unlock},
    {0xe6f2c1e7u, "sys_process_exit", process_exit},
    {0x24a1ea07u, "sys_ppu_thread_create", rl_ps3_hle_thread_create},
    {0xaff080a4u, "sys_ppu_thread_exit", rl_ps3_hle_thread_exit},
    {0x350d454eu, "sys_ppu_thread_get_id", rl_ps3_hle_thread_get_id},
    {0x8461e528u, "sys_time_get_system_time", rl_ps3_hle_system_time},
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
    if (im && !fn)
        fn = rl_ps3_gcm_import(im->library, im->nid, NULL);
    if (im && !fn)
        fn = rl_ps3_pad_import(im->library, im->nid, NULL);
    if (im && !fn)
        fn = rl_ps3_sysutil_import(im->library, im->nid, NULL);
    if (!im && c->pc == RL_PS3_RSX_CALLBACK_CODE)
        fn = rl_ps3_rsx_callback;
    if (!fn)
        return (uint64_t)rl_guest_fatal(c, "ps3", "import %s FNID 0x%08x is not implemented (called from lr 0x%08x)",
                                        im ? im->library : "?", im ? im->nid : 0, (uint32_t)c->lr);
    c->r[3] = fn(c);
    if (rl_ps3_exited(NULL) || rl_ps3_thread_exiting()) {
        c->pend.kind = RL_PEND_UNWIND;
        c->pend.sp = RL_SP_NONE;
        return RL_PENDING;
    }
    return c->lr;
}

rl_fn rl_ps3_miss(rl_ctx *c, uint64_t target)
{
    (void)c;
    return rl_ps3_import_at(target) || (target == RL_PS3_RSX_CALLBACK_CODE && rl_ps3_rsx_up()) ? call_import : NULL;
}