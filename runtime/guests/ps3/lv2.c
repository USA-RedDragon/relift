/**
 * @file lv2.c
 * @brief The LV2 system calls (ps3-guest.md section 3): `sc` with the
 * number in r11, the arguments in r3 to r10 and the result in r3, through
 * the PowerPC layer's trap hook. The calls here are the ones
 * guests/ps3/guest/tests/ps3/lv2-syscalls.md marks modelled; any other
 * stops the program with its number. sys_spu_thread_group_start starts each
 * SPU thread on a host thread of its own (spu_thread.c), and
 * sys_spu_thread_group_join waits for them.
 */
#include "ps3.h"
#include "ppc.h"
#include "rsx.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define GROUPS 4u

typedef struct spu_thread {
    uint32_t id;
    uint32_t image;
    uint64_t args[4];
    uint32_t status;
    bool exited;
} spu_thread;

typedef struct spu_group {
    uint32_t id;
    uint32_t count;
    spu_thread t[RL_PS3_SPU_MAX];
    uint32_t cause;
    uint32_t status;
    bool running;
    bool joinable;
} spu_group;

static spu_group g_groups[GROUPS];
static pthread_mutex_t g_heap_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_heap = RL_PS3_USER_BASE;
static uint64_t g_taken;
static _Atomic bool g_exited;
static _Atomic int g_status;

void rl_ps3_exit(int status)
{
    g_status = status;
    g_exited = true;
}

bool rl_ps3_exited(int *status)
{
    if (status)
        *status = g_status;
    return g_exited;
}

static uint32_t next_id(void) { return rl_ps3_new_id(); }

uint32_t rl_ps3_memory_allocate(uint64_t size, uint64_t flags, uint32_t *addr)
{
    uint64_t align = (flags & 0x400u) ? 0x100000u : 0x10000u;
    uint64_t n = (size + align - 1) & ~(align - 1);
    if (!size || n < size)
        return RL_PS3_EINVAL;
    pthread_mutex_lock(&g_heap_lock);
    uint64_t at = ((uint64_t)g_heap + align - 1) & ~(align - 1);
    uint64_t end = at + n;
    uint32_t r = RL_PS3_OK;
    if (end + g_taken > (uint64_t)RL_PS3_USER_BASE + RL_PS3_USER_MEMORY || rl_ps3_reserved(at, n) || rl_ps3_loaded(at, n) ||
        !rl_ps3_map(at, n))
        r = RL_PS3_ENOMEM;
    else
        g_heap = (uint32_t)end;
    pthread_mutex_unlock(&g_heap_lock);
    if (r == RL_PS3_OK)
        *addr = (uint32_t)at;
    return r;
}

void rl_ps3_user_memory(uint32_t *total, uint32_t *available)
{
    pthread_mutex_lock(&g_heap_lock);
    *total = RL_PS3_USER_MEMORY;
    *available = (uint32_t)(RL_PS3_USER_MEMORY - (g_heap - RL_PS3_USER_BASE) - g_taken);
    pthread_mutex_unlock(&g_heap_lock);
}

bool rl_ps3_memory_take(uint64_t size)
{
    pthread_mutex_lock(&g_heap_lock);
    bool ok = (g_heap - RL_PS3_USER_BASE) + g_taken + size <= RL_PS3_USER_MEMORY;
    if (ok)
        g_taken += size;
    pthread_mutex_unlock(&g_heap_lock);
    return ok;
}

void rl_ps3_memory_give(uint64_t size)
{
    pthread_mutex_lock(&g_heap_lock);
    g_taken -= size < g_taken ? size : g_taken;
    pthread_mutex_unlock(&g_heap_lock);
}

void rl_ps3_memory_reset(void)
{
    pthread_mutex_lock(&g_heap_lock);
    g_heap = RL_PS3_USER_BASE;
    g_taken = 0;
    pthread_mutex_unlock(&g_heap_lock);
    rl_ps3_mmapper_reset();
}

static spu_group *group(uint32_t id)
{
    for (unsigned i = 0; i < GROUPS; i++)
        if (g_groups[i].id && g_groups[i].id == id)
            return &g_groups[i];
    return NULL;
}

/** @brief A guest string of at most n - 1 bytes into out; false when it does not end in time. */
static bool cstr(uint32_t a, char *out, size_t n)
{
    const uint8_t *mem = rl_ps3_mem();
    for (size_t i = 0; i < n; i++) {
        out[i] = (char)mem[(uint32_t)(a + i)];
        if (!out[i])
            return true;
    }
    return false;
}

/** @brief The SPU thread of id: its group and index; NULL when there is none. */
static spu_group *spu_thread_of(uint32_t id, unsigned *index)
{
    for (unsigned i = 0; i < GROUPS; i++)
        for (unsigned j = 0; g_groups[i].id && j < g_groups[i].count; j++)
            if (g_groups[i].t[j].id == id) {
                *index = j;
                return &g_groups[i];
            }
    return NULL;
}

static uint64_t group_start(rl_ctx *c, spu_group *g)
{
    if (g->running)
        return RL_PS3_EBUSY;
    for (uint32_t i = 0; i < g->count; i++) {
        char why[256];
        g->t[i].exited = false;
        if (!rl_ps3_spu_start(i, g->t[i].image, g->t[i].args, why, sizeof why))
            return (uint64_t)rl_guest_fatal(c, "ps3", "SPU thread 0x%x of group 0x%x: %s", g->t[i].id, g->id, why);
    }
    g->running = true;
    g->joinable = false;
    return RL_PS3_OK;
}

/** @brief Waits for every thread of the running group g; the join cause and status per LV2 (PSL1GHT sys/spu.h). */
static uint64_t group_join(rl_ctx *c, spu_group *g)
{
    uint32_t cause = 2, status = 0;
    for (uint32_t i = 0; i < g->count; i++) {
        uint32_t stop = 0, st = 0;
        char why[256];
        if (!rl_ps3_spu_join(i, &stop, &st, why, sizeof why))
            return (uint64_t)rl_guest_fatal(c, "ps3", "SPU thread 0x%x of group 0x%x: %s", g->t[i].id, g->id, why);
        if (stop == RL_PS3_SPU_STOP_GROUP_EXIT) {
            cause = 1;
            status = st;
        } else {
            g->t[i].status = st;
            g->t[i].exited = true;
            if (cause == 2)
                status = st;
        }
    }
    g->running = false;
    g->cause = cause;
    g->status = status;
    g->joinable = true;
    return RL_PS3_OK;
}

/** @brief The system call in r11; gives the value for r3, or sets *stop when the program stops or exits. */
static uint64_t lv2_call(rl_ctx *c, bool *stop)
{
    uint64_t n = c->r[11];
    uint32_t a0 = (uint32_t)c->r[3], a1 = (uint32_t)c->r[4], a2 = (uint32_t)c->r[5], a3 = (uint32_t)c->r[6];
    uint32_t a5 = (uint32_t)c->r[8];
    uint8_t *mem = rl_ps3_mem();
    uint64_t sync = 0;
    switch (n) {
    case 3:
    case 22:
        rl_ps3_exit((int)(uint32_t)c->r[3]);
        *stop = true;
        return RL_PS3_OK;
    case 141:
        rl_sleep_ns(c->r[3] * 1000u);
        return RL_PS3_OK;
    case 145: {
        struct timespec ts;
        if (!timespec_get(&ts, TIME_UTC))
            return RL_PS3_EINVAL;
        rl_ps3_st64(a0, (uint64_t)ts.tv_sec);
        rl_ps3_st64(a1, (uint64_t)ts.tv_nsec);
        return RL_PS3_OK;
    }
    case 169:
        return RL_PS3_OK;
    case 170: {
        for (unsigned i = 0; i < GROUPS; i++)
            if (!g_groups[i].id) {
                memset(&g_groups[i], 0, sizeof g_groups[i]);
                g_groups[i].id = next_id();
                rl_ps3_st32(a0, g_groups[i].id);
                return RL_PS3_OK;
            }
        return RL_PS3_EINVAL;
    }
    case 172: {
        spu_group *g = group(a1);
        if (!g)
            return RL_PS3_ESRCH;
        if (g->count == RL_PS3_SPU_MAX)
            return RL_PS3_EINVAL;
        spu_thread *t = &g->t[g->count++];
        t->id = next_id();
        t->image = rl_ps3_ld32(a3 + 8);
        for (unsigned i = 0; i < 4; i++)
            t->args[i] = rl_ps3_ld64(a5 + 8 * i);
        rl_ps3_st32(a0, t->id);
        return RL_PS3_OK;
    }
    case 171: {
        spu_group *g = group(a0);
        if (!g)
            return RL_PS3_ESRCH;
        if (g->running)
            return RL_PS3_EBUSY;
        memset(g, 0, sizeof *g);
        return RL_PS3_OK;
    }
    case 173: {
        spu_group *g = group(a0);
        if (!g)
            return RL_PS3_ESRCH;
        uint64_t r = group_start(c, g);
        if (r == RL_PENDING && !g->joinable)
            *stop = true;
        return r;
    }
    case 165: {
        unsigned i = 0;
        spu_group *g = spu_thread_of(a0, &i);
        if (!g)
            return RL_PS3_ESRCH;
        if (!g->t[i].exited)
            return RL_PS3_ESTAT;
        rl_ps3_st32(a1, g->t[i].status);
        return RL_PS3_OK;
    }
    case 181:
    case 182: {
        unsigned i = 0;
        uint32_t type = a3;
        spu_group *g = spu_thread_of(a0, &i);
        if (!g || !g->running)
            return RL_PS3_ESRCH;
        if (n == 181)
            return rl_ps3_spu_ls_write(i, a1, type, c->r[5]) ? RL_PS3_OK : RL_PS3_EINVAL;
        uint64_t v = 0;
        if (!rl_ps3_spu_ls_read(i, a1, type, &v))
            return RL_PS3_EINVAL;
        rl_ps3_st64(a2, v);
        return RL_PS3_OK;
    }
    case 184:
    case 190: {
        unsigned i = 0;
        spu_group *g = spu_thread_of(a0, &i);
        if (!g || !g->running)
            return RL_PS3_ESRCH;
        bool ok = n == 190 ? rl_ps3_spu_write_mb(i, a1) : rl_ps3_spu_write_signal(i, a1, a2);
        return ok ? RL_PS3_OK : RL_PS3_EINVAL;
    }
    case 178: {
        spu_group *g = group(a0);
        if (!g || (!g->joinable && !g->running))
            return RL_PS3_ESRCH;
        if (g->running) {
            uint64_t r = group_join(c, g);
            if (r != RL_PS3_OK) {
                *stop = true;
                return r;
            }
        }
        rl_ps3_st32(a1, g->cause);
        rl_ps3_st32(a2, g->status);
        return RL_PS3_OK;
    }
    case 348: {
        uint32_t at = 0;
        uint32_t r = rl_ps3_memory_allocate(a0, a1, &at);
        if (r == RL_PS3_OK)
            rl_ps3_st32(a2, at);
        return r;
    }
    case 352: {
        uint32_t total = 0, available = 0;
        rl_ps3_user_memory(&total, &available);
        rl_ps3_st32(a0, total);
        rl_ps3_st32(a0 + 4, available);
        return RL_PS3_OK;
    }
    case 403:
        fwrite(mem + a1, 1, a2, stderr);
        rl_ps3_st32(a3, a2);
        return RL_PS3_OK;
    case 801: {
        char path[1024];
        uint32_t fd = 0;
        if (!cstr(a0, path, sizeof path))
            return RL_PS3_EINVAL;
        uint32_t r = rl_ps3_fs_open(path, a1, &fd);
        if (r == RL_PS3_OK)
            rl_ps3_st32(a2, fd);
        return r;
    }
    case 803: {
        uint64_t w = 0;
        uint32_t r = rl_ps3_fs_write(a0, mem + a1, c->r[5], &w);
        if (r == RL_PS3_OK)
            rl_ps3_st64(a3, w);
        return r;
    }
    case 804:
        return rl_ps3_fs_close(a0);
    case 809: {
        uint64_t size = 0;
        uint32_t r = rl_ps3_fs_size(a0, &size);
        if (r != RL_PS3_OK)
            return r;
        memset(mem + a1, 0, 52);
        rl_ps3_st32(a1, 0x81B6u);
        rl_ps3_st64(a1 + 36, size);
        rl_ps3_st64(a1 + 44, 4096);
        return RL_PS3_OK;
    }
    case 818: {
        uint64_t pos = 0;
        uint32_t r = rl_ps3_fs_lseek(a0, (int64_t)c->r[4], a2, &pos);
        if (r == RL_PS3_OK)
            rl_ps3_st64(a3, pos);
        return r;
    }
    case 834:
        return RL_PS3_OK;
    default:
        if (rl_ps3_sync_call(c, n, &sync, stop) || rl_ps3_mmapper_call(c, n, &sync) || rl_ps3_rsx_call(c, n, &sync))
            return sync;
        *stop = true;
        return (uint64_t)rl_guest_fatal(c, "ps3", "LV2 system call %" PRIu64 " is not implemented (lr 0x%08x)", n,
                                        (uint32_t)c->lr);
    }
}

int rl_ps3_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint32_t insn)
{
    (void)mem;
    if (code != RL_PPC_TRAP_SC)
        return rl_guest_fatal(c, "ps3", "trap 0x%x (word 0x%08x) at 0x%08x", code, insn, (uint32_t)c->pc);
    bool stop = false;
    uint64_t r = lv2_call(c, &stop);
    if (!stop && !g_exited) {
        c->r[3] = r;
        return RL_OK;
    }
    if (g_exited || rl_ps3_thread_exiting()) {
        c->pend.kind = RL_PEND_UNWIND;
        c->pend.sp = RL_SP_NONE;
    }
    return RL_PENDING;
}