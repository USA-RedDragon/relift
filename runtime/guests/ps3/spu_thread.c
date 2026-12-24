/**
 * @file spu_thread.c
 * @brief SPU threads (ps3-guest.md section 5.3): the lifted unit of an SPU
 * image found by the hash of its bytes, the image loaded into the thread's
 * local store mirror in the guest window (RL_PS3_SPU_LS_BASE plus
 * RL_PS3_SPU_LS_STRIDE per thread index), and the thread run on a host
 * thread of its own until it stops. A channel read or write that cannot
 * complete (an empty inbound mailbox, a full outbound one, a signal not yet
 * written) parks the host thread on one lock and condition that every PPU
 * side write (mailbox, signal) and every SPU channel write wakes; the
 * condition is checked under that lock, so no wake is lost. DMA reaches the
 * guest window through the SPU layer's default effective address map, and
 * line reservations go through resv.c, shared with the PPU's lwarx and
 * stwcx.
 */
#include "ps3.h"
#include "spu.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#define UNITS 16u

static struct {
    uint64_t hash;
    const rl_unit *unit;
} g_units[UNITS];
static unsigned g_nunits;

typedef struct slot {
    rl_ctx ctx;
    rl_fn disp[RL_SPU_LS_SIZE >> RL_SPU_CODE_SHIFT];
    rl_spu_ops ops;
    struct rl_thread *host;
    uint32_t entry;
    bool busy;
    bool done;
    bool stopped;
    uint32_t stop;
    uint32_t status;
    char why[192];
    uint32_t gens[RL_PS3_LINE / 16u];
    uint8_t seen[RL_PS3_LINE];
} slot;

static slot g_slots[RL_PS3_SPU_MAX];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;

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

static slot *slot_of(rl_ctx *c) { return (slot *)(void *)c; }

static int on_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint32_t insn)
{
    (void)mem;
    slot *s = slot_of(c);
    if (code & RL_SPU_TRAP_STOP) {
        s->stop = code & 0x3FFFu;
        s->stopped = true;
        if (s->stop != RL_PS3_SPU_STOP_THREAD_EXIT && s->stop != RL_PS3_SPU_STOP_GROUP_EXIT)
            snprintf(s->why, sizeof s->why, "SPU stop 0x%x at local store 0x%05" PRIx64 " is not modelled", s->stop, pc);
    } else if (code == 0) {
        snprintf(s->why, sizeof s->why, "missed code: SPU transfer to local store 0x%05" PRIx64, c->pc);
    } else {
        snprintf(s->why, sizeof s->why, "SPU guard 0x%x (word 0x%08x) at local store 0x%05" PRIx64, code, insn, pc);
    }
    c->pend.kind = RL_PEND_UNWIND;
    c->pend.sp = RL_SP_NONE;
    return RL_PENDING;
}

static int on_wait(rl_ctx *c, unsigned ca)
{
    pthread_mutex_lock(&g_lock);
    while (!rl_spu_rchcnt(c, ca))
        pthread_cond_wait(&g_cond, &g_lock);
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static void wake_all(void)
{
    pthread_mutex_lock(&g_lock);
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
}

static void on_wrote(rl_ctx *c, unsigned ca)
{
    (void)c;
    (void)ca;
    wake_all();
}

static uint64_t resv_version(void *user, uint64_t line)
{
    slot *s = user;
    rl_ps3_resv_snapshot(line, s->gens);
    const uint8_t *m = rl_ps3_mem() + (uint32_t)line;
    for (unsigned i = 0; i < RL_PS3_LINE; i += 8) {
        uint64_t v = __atomic_load_n((const uint64_t *)(const void *)(m + i), __ATOMIC_RELAXED);
        memcpy(s->seen + i, &v, 8);
    }
    return 0;
}

static bool resv_commit(void *user, uint64_t line, uint64_t ver, uint8_t *dst, const uint8_t *src)
{
    slot *s = user;
    (void)ver;
    return rl_ps3_resv_commit(line, s->gens, s->seen, dst, src);
}

static void resv_touch(void *user, uint64_t ea, uint64_t size)
{
    (void)user;
    rl_ps3_resv_touch(ea, size);
}

static const rl_spu_resv_ops g_resv = {resv_version, resv_commit, resv_touch};

static void fill(slot *s, const rl_unit *u)
{
    memset(s->disp, 0, sizeof s->disp);
    for (uint32_t i = 0; i < u->fn_count; i++) {
        const rl_fn_entry *e = &u->fns[i];
        uint64_t lo = e->guest_addr, hi = e->flags & RL_FN_RANGE ? lo + e->guest_size : lo + 4;
        for (uint64_t a = lo; a < hi && a < RL_SPU_LS_SIZE; a += 4)
            if (!s->disp[a >> 2] || !(e->flags & RL_FN_RANGE))
                s->disp[a >> 2] = e->fn;
    }
}

static uint8_t *ls_of(unsigned index) { return rl_ps3_mem() + RL_PS3_SPU_LS_BASE + (uint64_t)index * RL_PS3_SPU_LS_STRIDE; }

static void body(struct rl_thread *t)
{
    slot *s = t->guest;
    rl_ctx *c = &s->ctx;
    uint64_t rc = rl_lookup(c, s->entry)(c, c->ls);
    if (!s->stopped && !s->why[0])
        snprintf(s->why, sizeof s->why, "the SPU thread returned from its entry (%" PRIu64 ") without a stop", rc);
    pthread_mutex_lock(&g_lock);
    s->done = true;
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
}

bool rl_ps3_spu_start(unsigned index, uint32_t image, const uint64_t args[4], char *why, size_t n)
{
    uint8_t *mem = rl_ps3_mem();
    size_t size = rl_ps3_spu_elf_size(image);
    if (!size || index >= RL_PS3_SPU_MAX) {
        snprintf(why, n, "the SPU image at 0x%08x is not an SPU ELF", image);
        return false;
    }
    slot *s = &g_slots[index];
    if (s->busy) {
        snprintf(why, n, "SPU thread index %u is in use by a group that has not been joined", index);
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
    uint8_t *ls = ls_of(index);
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
    memset(s, 0, sizeof *s);
    s->entry = be32(b + 24);
    fill(s, unit);
    s->ops = (rl_spu_ops){.wait = on_wait, .wrote = on_wrote, .resv = &g_resv, .resv_user = s, .trap = on_trap};
    rl_ctx *c = &s->ctx;
    c->time.budget = INT64_MAX;
    rl_spu_set_ls(c, ls);
    rl_spu_set_main(c, mem, UINT64_C(1) << 32);
    rl_spu_set_ops(c, &s->ops, NULL);
    c->disp_table = s->disp;
    c->disp_lo = 0;
    c->disp_count = sizeof s->disp / sizeof s->disp[0];
    for (unsigned i = 0; i < 4; i++)
        c->r[3 + i] = (rl_u128)args[i] << 64;
    c->r[1] = (rl_u128)(RL_SPU_LS_SIZE - 0x10u) << 96;
    c->pc = s->entry;
    s->host = rl_thread_alloc();
    if (!s->host) {
        snprintf(why, n, "no host thread object for SPU thread index %u", index);
        return false;
    }
    s->host->guest = s;
    s->busy = true;
    if (rl_thread_spawn(s->host, body) != 0) {
        rl_thread_free(s->host);
        s->busy = false;
        snprintf(why, n, "no host thread for SPU thread index %u", index);
        return false;
    }
    return true;
}

bool rl_ps3_spu_join(unsigned index, uint32_t *stop, uint32_t *status, char *why, size_t n)
{
    slot *s = &g_slots[index];
    if (index >= RL_PS3_SPU_MAX || !s->busy) {
        snprintf(why, n, "SPU thread index %u is not running", index);
        return false;
    }
    pthread_mutex_lock(&g_lock);
    while (!s->done)
        pthread_cond_wait(&g_cond, &g_lock);
    pthread_mutex_unlock(&g_lock);
    rl_thread_join(s->host);
    rl_thread_free(s->host);
    s->host = NULL;
    s->busy = false;
    if (!s->stopped || s->why[0]) {
        snprintf(why, n, "%s", s->why);
        return false;
    }
    *stop = s->stop;
    uint32_t v = 0;
    *status = rl_spu_out_mbox_read(&s->ctx, &v) ? v : 0;
    return true;
}

bool rl_ps3_spu_run(uint32_t image, const uint64_t args[4], unsigned index, uint32_t *stop, uint32_t *status, char *why,
                    size_t n)
{
    return rl_ps3_spu_start(index, image, args, why, n) && rl_ps3_spu_join(index, stop, status, why, n);
}

bool rl_ps3_spu_write_mb(unsigned index, uint32_t v)
{
    if (index >= RL_PS3_SPU_MAX || !g_slots[index].busy)
        return false;
    slot *s = &g_slots[index];
    pthread_mutex_lock(&g_lock);
    while (!s->done && !rl_spu_in_mbox_write(&s->ctx, v))
        pthread_cond_wait(&g_cond, &g_lock);
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
    return true;
}

bool rl_ps3_spu_write_signal(unsigned index, unsigned which, uint32_t v)
{
    if (index >= RL_PS3_SPU_MAX || !g_slots[index].busy || which > 1)
        return false;
    pthread_mutex_lock(&g_lock);
    rl_spu_signal_write(&g_slots[index].ctx, which, v);
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
    return true;
}

static bool ls_ok(unsigned index, uint32_t addr, unsigned size)
{
    return index < RL_PS3_SPU_MAX && (size == 1 || size == 2 || size == 4 || size == 8) && !(addr & (size - 1)) &&
           (uint64_t)addr + size <= RL_SPU_LS_SIZE;
}

bool rl_ps3_spu_ls_read(unsigned index, uint32_t addr, unsigned size, uint64_t *v)
{
    if (!ls_ok(index, addr, size))
        return false;
    const uint8_t *p = ls_of(index) + addr;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint64_t x = 0;
    for (unsigned i = 0; i < size; i++)
        x = x << 8 | __atomic_load_n(p + i, __ATOMIC_RELAXED);
    *v = x;
    return true;
}

bool rl_ps3_spu_ls_write(unsigned index, uint32_t addr, unsigned size, uint64_t v)
{
    if (!ls_ok(index, addr, size))
        return false;
    uint8_t *p = ls_of(index) + addr;
    for (unsigned i = 0; i < size; i++)
        __atomic_store_n(p + i, (uint8_t)(v >> 8 * (size - 1 - i)), __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return true;
}
