/**
 * @file native.c
 * @brief Native execution of A64 guest code on an arm64 host: the host entry,
 * the per-thread slot the island stubs find the context through, and the trap
 * sites of the patch table (relift/arm64/native.h, native_aarch64.S).
 */
#include "arm64.h"

#include <relift/arm64/native.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/** @brief Per host thread: the context the guest runs on and the innermost entry frame. Offsets match native_aarch64.S. */
typedef struct rl_native_thread {
    rl_ctx *c;
    uint64_t frame;
    uint64_t host_x18;
    uint64_t host_fpcr;
    uint64_t leave;
} rl_native_thread;

_Static_assert(offsetof(rl_native_thread, c) == 0, "nt c");
_Static_assert(offsetof(rl_native_thread, frame) == 8, "nt frame");
_Static_assert(offsetof(rl_native_thread, host_x18) == 16, "nt host_x18");
_Static_assert(offsetof(rl_native_thread, host_fpcr) == 24, "nt host_fpcr");
_Static_assert(offsetof(rl_native_thread, leave) == 32, "nt leave");

/** @brief Offset from the host thread pointer to this thread's rl_native_thread pointer; read by the trap entry. */
__attribute__((visibility("hidden"))) int64_t rl_arm64_native_tp_off;

static rl_arm64_native_site *g_sites;
static uint32_t g_nsites;
static uint64_t g_exit;

#if defined(__aarch64__) && !defined(_WIN32)
#define NATIVE_HOST 1
uint64_t rl_arm64_native_run(rl_ctx *c, rl_native_thread *nt, uint64_t target);
uint64_t rl_arm64_native_trap_site(rl_ctx *c, uint64_t ret, rl_native_thread *nt);
void rl_arm64_native_trap(void);
#else
#define NATIVE_HOST 0
#endif

#if NATIVE_HOST && defined(__APPLE__)
static pthread_key_t g_key;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

static void key_init(void)
{
    if (pthread_key_create(&g_key, free) == 0)
        rl_arm64_native_tp_off = (int64_t)g_key * 8;
}

static rl_native_thread *thread_nt(void)
{
    pthread_once(&g_once, key_init);
    rl_native_thread *nt = pthread_getspecific(g_key);
    if (!nt) {
        nt = calloc(1, sizeof *nt);
        if (nt)
            pthread_setspecific(g_key, nt);
    }
    return nt;
}

static int64_t tp_off(void)
{
    pthread_once(&g_once, key_init);
    return rl_arm64_native_tp_off;
}
#elif NATIVE_HOST
static __thread rl_native_thread *t_nt __attribute__((tls_model("initial-exec")));

static rl_native_thread *thread_nt(void)
{
    if (!t_nt)
        t_nt = calloc(1, sizeof *t_nt);
    return t_nt;
}

static int64_t tp_off(void)
{
    rl_arm64_native_tp_off = (int64_t)((char *)&t_nt - (char *)__builtin_thread_pointer());
    return rl_arm64_native_tp_off;
}
#endif

int rl_arm64_native_host(void) { return NATIVE_HOST; }

static int by_ret(const void *a, const void *b)
{
    uint64_t x = ((const rl_arm64_native_site *)a)->ret, y = ((const rl_arm64_native_site *)b)->ret;
    return x < y ? -1 : x > y;
}

int rl_arm64_native_add_sites(const rl_arm64_native_site *sites, uint32_t count, uint64_t base)
{
    if (!NATIVE_HOST)
        return -1;
    rl_arm64_native_site *n = realloc(g_sites, ((size_t)g_nsites + count) * sizeof *n);
    if (!n)
        return -1;
    for (uint32_t i = 0; i < count; i++) {
        n[g_nsites + i] = sites[i];
        n[g_nsites + i].pc += base;
        n[g_nsites + i].ret += base;
    }
    g_sites = n;
    g_nsites += count;
    qsort(g_sites, g_nsites, sizeof *g_sites, by_ret);
    return 0;
}

void rl_arm64_native_set_exit(uint64_t addr) { g_exit = addr; }

#if NATIVE_HOST
/** @brief The guest layer's system call handler (rl_arm64_native_set_svc). */
static int (*g_svc)(rl_ctx *c, uint8_t *mem, uint32_t imm);

void rl_arm64_native_set_svc(int (*svc)(rl_ctx *c, uint8_t *mem, uint32_t imm)) { g_svc = svc; }
#else
void rl_arm64_native_set_svc(int (*svc)(rl_ctx *c, uint8_t *mem, uint32_t imm)) { (void)svc; }
#endif

int rl_arm64_native_slots_fill(rl_arm64_native_slots *s)
{
#if NATIVE_HOST
    s->trap = (uint64_t)(uintptr_t)rl_arm64_native_trap;
    s->tp_off = tp_off();
    return 0;
#else
    memset(s, 0, sizeof *s);
    return -1;
#endif
}

#if NATIVE_HOST
static const rl_arm64_native_site *find(uint64_t ret)
{
    uint32_t lo = 0, hi = g_nsites;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (g_sites[mid].ret < ret)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < g_nsites && g_sites[lo].ret == ret ? &g_sites[lo] : NULL;
}

static void set_x(rl_ctx *c, uint32_t r, uint64_t v)
{
    if (r < 31)
        c->x[r] = v;
}

/**
 * @brief Called by rl_arm64_native_trap on the host stack with every guest register in c. Returns the stub label to
 * resume the guest through, or 0 to end the host entry with nt->leave.
 */
uint64_t rl_arm64_native_trap_site(rl_ctx *c, uint64_t ret, rl_native_thread *nt)
{
    const rl_arm64_native_site *s = find(ret);
    if (!s) {
        rl_guest_fatal(c, "native", "trap from 0x%llx, which is no stub of the patch table", (unsigned long long)ret);
        nt->leave = RL_PENDING;
        return 0;
    }
    switch (s->kind) {
    case RL_NATIVE_SVC:
        c->pc = s->pc;
        if (!g_svc) {
            rl_guest_fatal(c, "native", "system call at 0x%llx with no guest handler", (unsigned long long)s->pc);
            nt->leave = RL_PENDING;
            return 0;
        }
        if (g_svc(c, rl_mem_base(), s->arg) != RL_OK) {
            nt->leave = RL_PENDING;
            return 0;
        }
        return s->ret;
    case RL_NATIVE_CNTPCT:
        set_x(c, s->arg, rl_mrs_cntpct(c));
        return s->ret;
    case RL_NATIVE_CNTFRQ:
        set_x(c, s->arg, rl_mrs_cntfrq());
        return s->ret;
    case RL_NATIVE_CTR:
        set_x(c, s->arg, RL_CTR_EL0);
        return s->ret;
    case RL_NATIVE_EXIT:
        nt->leave = c->entry_ra;
        return 0;
    default:
        rl_undefined(c, rl_mem_base(), s->pc, s->arg);
        nt->leave = RL_PENDING;
        return 0;
    }
}
#endif

uint64_t rl_arm64_native_enter(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
#if NATIVE_HOST
    rl_native_thread *nt = thread_nt();
    if (!nt)
        return (uint64_t)rl_guest_fatal(c, "native", "out of memory for the native thread state");
    rl_ctx *outer = nt->c;
    nt->c = c;
    if (c->entry_set && c->x[30] == c->entry_ra && g_exit)
        c->x[30] = g_exit;
    c->fpcr &= RL_FPCR_GUEST;
    uint64_t r = rl_arm64_native_run(c, nt, c->pc);
    nt->c = outer;
    return r;
#else
    (void)g_exit;
    return (uint64_t)rl_guest_fatal(c, "native", "this host cannot run A64 code natively");
#endif
}
