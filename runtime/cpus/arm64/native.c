/**
 * @file native.c
 * @brief Native execution of A64 guest code on an arm64 host: the host entry,
 * the per-thread slot the island stubs find the context through, and the trap
 * sites of the patch table (relift/arm64/native.h, native_aarch64.S).
 */
#include "arm64.h"

#include <relift/arm64/native.h>

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__) && defined(__aarch64__)
#include <asm/sigcontext.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/ucontext.h>
#include <unistd.h>
#endif

/** @brief Per host thread: the context the guest runs on and the innermost entry frame. Offsets match native_aarch64.S. */
#define MAX_NATIVE_BANKS 32
typedef struct rl_native_thread {
    rl_ctx *c;
    uint64_t frame;
    uint64_t host_x18;
    uint64_t host_fpcr;
    uint64_t leave;
    /** @brief Nonzero while the thread runs guest code (set by rl_arm64_native_load_lo, cleared by traps). */
    uint32_t in_guest;
    /** @brief Nonzero while a full resume (rl_arm64_native_sigresume) waits for its signal. */
    uint32_t restore;
    /** @brief Host thread id, the kick signal's target. */
    int32_t tid;
    /** @brief Nonzero when the preempted guest stopped at an arbitrary instruction and needs every register back. */
    uint32_t full;
    /** @brief Next thread in the registry the kick searches. */
    struct rl_native_thread *next;
#if defined(__ANDROID__)
    void *tp;
#endif
    /** @brief Per-bank and total entry counts for this thread when RELIFT_NATIVE_TRAPS is set. */
    uint64_t banks[MAX_NATIVE_BANKS], entries;
    int fault_syscall;
} rl_native_thread;

/** @brief rl_native_thread.leave of a guest the preemption took out of guest code; its state is in the context. */
#define LEAVE_PREEMPTED ((uint64_t)-2)
#define LEAVE_SYSCALL ((uint64_t)-3)

_Static_assert(offsetof(rl_native_thread, c) == 0, "nt c");
_Static_assert(offsetof(rl_native_thread, frame) == 8, "nt frame");
_Static_assert(offsetof(rl_native_thread, host_x18) == 16, "nt host_x18");
_Static_assert(offsetof(rl_native_thread, host_fpcr) == 24, "nt host_fpcr");
_Static_assert(offsetof(rl_native_thread, leave) == 32, "nt leave");
_Static_assert(offsetof(rl_native_thread, in_guest) == 40, "nt in_guest");

/** @brief Offset from the host thread pointer to this thread's rl_native_thread pointer; read by the trap entry. */
__attribute__((visibility("hidden"))) int64_t rl_arm64_native_tp_off;

/** @brief Nonzero keeps the full barrier at guest entry (RELIFT_NATIVE_FENCE=dmb); read by rl_arm64_native_load_lo. */
__attribute__((visibility("hidden"))) uint8_t rl_arm64_native_fence_dmb;

static uint64_t *g_site_hits;
static uint32_t g_site_hits_n;
static rl_arm64_native_site *g_sites;
static uint32_t g_nsites;
static uint64_t g_exit;

#if defined(__aarch64__) && defined(__linux__)
static rl_arm64_native_hook *g_hooks;
static uint32_t g_nhooks;
static struct {
    uint64_t base;
    const rl_fn_entry *entries;
    uint32_t count;
} g_banks[MAX_NATIVE_BANKS];
static uint32_t g_nbanks;
#endif

#if defined(__aarch64__) && defined(__linux__)
#define NATIVE_HOST 1
uint64_t rl_arm64_native_run(rl_ctx *c, rl_native_thread *nt, uint64_t target);
uint64_t rl_arm64_native_trap_site(rl_ctx *c, uint64_t ret, rl_native_thread *nt);
void rl_arm64_native_trap(void);
void rl_arm64_native_mod_return(void);
void rl_arm64_native_load_lo(void);
void rl_arm64_native_load_hi(void);
void rl_arm64_native_leave(void);
void rl_arm64_native_sigresume(void);
void rl_arm64_native_sigresume_hi(void);
#else
#define NATIVE_HOST 0
#endif

#if NATIVE_HOST
#if defined(__ANDROID__)
/* Bionic rejects initial-exec TLS in dlopened libraries, and dynamic TLS can
 * allocate in a signal handler. The kick registry is append-only: publish the
 * immutable TP and link together, and always take the newest match (TP reuse).
 * Assembly performs the same acquire lookup without touching the host ABI. */
_Static_assert(offsetof(rl_native_thread, next) == 56, "nt next");
_Static_assert(offsetof(rl_native_thread, tp) == 64, "nt tp");
__attribute__((visibility("hidden"))) rl_native_thread *rl_arm64_native_threads;
#define g_threads rl_arm64_native_threads

static rl_native_thread *current_nt(void)
{
    void *tp = __builtin_thread_pointer();
    for (rl_native_thread *nt = __atomic_load_n(&g_threads, __ATOMIC_ACQUIRE); nt; nt = nt->next)
        if (nt->tp == tp)
            return nt;
    return NULL;
}

/** @brief Bionic's TLS_SLOT_APP, the slot an application may use: the nt pointer of the thread lives at tp + 2 * 8. */
#define ANDROID_TLS_SLOT 2

static int tls_slot_off(void)
{
    static int off = -1;
    if (off < 0) {
        const char *e = getenv("RELIFT_NATIVE_TLS");
        off = e && !strcmp(e, "off") ? 0 : ANDROID_TLS_SLOT * 8;
    }
    return off;
}

static int known_nt(const void *v)
{
    for (const rl_native_thread *nt = __atomic_load_n(&g_threads, __ATOMIC_ACQUIRE); nt; nt = nt->next)
        if (nt == v)
            return 1;
    return 0;
}

/** @brief The thread-register stubs read the context through this slot (tp_off); 0 keeps their trap. */
static int64_t tp_off(void) { return tls_slot_off(); }
#else
static __thread rl_native_thread *t_nt __attribute__((tls_model("initial-exec")));
static rl_native_thread *g_threads;

static rl_native_thread *current_nt(void) { return t_nt; }

static int64_t tp_off(void)
{
    rl_arm64_native_tp_off = (int64_t)((char *)&t_nt - (char *)__builtin_thread_pointer());
    return rl_arm64_native_tp_off;
}
#endif

static rl_native_thread *thread_nt(void)
{
    rl_native_thread *nt = current_nt();
#if defined(__ANDROID__)
    /* Bionic caches the TID. Keep checking for TP reuse without a system call per guest entry. */
    int32_t tid = (int32_t)gettid();
    if (nt && nt->tid != tid)
        nt = NULL;
#endif
    if (!nt) {
        nt = calloc(1, sizeof *nt);
        if (!nt)
            return NULL;
#if defined(__ANDROID__)
        nt->tp = __builtin_thread_pointer();
        nt->tid = tid;
#elif defined(__linux__)
        nt->tid = (int32_t)syscall(SYS_gettid);
#endif
        nt->next = __atomic_load_n(&g_threads, __ATOMIC_ACQUIRE);
        while (!__atomic_compare_exchange_n(&g_threads, &nt->next, nt, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            ;
#if !defined(__ANDROID__)
        t_nt = nt;
#endif
    }
#if defined(__ANDROID__)
    if (tls_slot_off() &&
        rl_arm64_native_tls_claim((void **)__builtin_thread_pointer() + ANDROID_TLS_SLOT, nt, known_nt)) {
        rl_log(RL_LOG_ERROR, "native",
               "this thread's TLS_SLOT_APP holds a value that is not the runtime's; the thread-register stubs read it "
               "as theirs. RELIFT_NATIVE_TLS=off keeps their trap");
        return NULL;
    }
#endif
    return nt;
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
    free(g_site_hits);
    g_site_hits = calloc(g_nsites, sizeof *g_site_hits);
    g_site_hits_n = g_site_hits ? g_nsites : 0;
    return 0;
}

int rl_arm64_native_set_hooks(const rl_arm64_native_hook *hooks, uint32_t count)
{
#if NATIVE_HOST
    rl_arm64_native_hook *n = count ? malloc((size_t)count * sizeof *n) : NULL;
    if (count && !n)
        return -1;
    if (count)
        memcpy(n, hooks, (size_t)count * sizeof *n);
    free(g_hooks);
    g_hooks = n;
    g_nhooks = count;
#else
    (void)hooks;
    (void)count;
#endif
    return 0;
}

const void *rl_arm64_native_bank(uint64_t base, const rl_fn_entry *entries, uint32_t count)
{
#if NATIVE_HOST
    extern const uint8_t rl_arm64_native_bank_image[];
    if (!entries || !count || count > 1024 || g_nbanks >= sizeof g_banks / sizeof g_banks[0] ||
        rl_arm64_native_add_code(base, base + RL_NATIVE_BANK_SIZE) != 0)
        return NULL;
    g_banks[g_nbanks].base = base;
    g_banks[g_nbanks].entries = entries;
    g_banks[g_nbanks++].count = count;
    return rl_arm64_native_bank_image;
#else
    (void)base;
    (void)entries;
    (void)count;
    return NULL;
#endif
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
    const char *fence = getenv("RELIFT_NATIVE_FENCE");
    rl_arm64_native_fence_dmb = fence && !strcmp(fence, "dmb");
    s->trap = (uint64_t)(uintptr_t)rl_arm64_native_trap;
    s->tp_off = tp_off();
    return 0;
#else
    memset(s, 0, sizeof *s);
    return -1;
#endif
}

int rl_arm64_native_tls_claim(void **slot, void *nt, int (*known)(const void *value))
{
    void *cur = *slot;
    if (cur && cur != nt && !(known && known(cur)))
        return -1;
    *slot = nt;
    return 0;
}

#define ENTRY_SLOTS 512
static struct {
    uint64_t pc, ra, n;
} g_entry[ENTRY_SLOTS];

__attribute__((unused)) static int traps_logging(void)
{
    static int on = -1;
    int value = __atomic_load_n(&on, __ATOMIC_RELAXED);
    if (value < 0) {
        value = getenv("RELIFT_NATIVE_TRAPS") != NULL;
        __atomic_store_n(&on, value, __ATOMIC_RELAXED);
    }
    return value;
}

uint64_t rl_arm64_native_entry_hits(uint64_t pc)
{
    uint64_t n = 0;
    for (int i = 0; i < ENTRY_SLOTS; i++)
        if (__atomic_load_n(&g_entry[i].pc, __ATOMIC_RELAXED) == pc)
            n += __atomic_load_n(&g_entry[i].n, __ATOMIC_RELAXED);
    return n;
}

void rl_arm64_native_note_entry(uint64_t pc, uint64_t ra)
{
    if (!pc || pc == UINT64_MAX)
        return;
    uint64_t h = (pc * 0x9E3779B97F4A7C15ull ^ ra) >> 40;
    for (int k = 0; k < 16; k++) {
        int i = (int)((h + (uint64_t)k) % ENTRY_SLOTS);
        uint64_t cur = __atomic_load_n(&g_entry[i].pc, __ATOMIC_RELAXED);
        if (!cur) {
            if (__atomic_compare_exchange_n(&g_entry[i].pc, &cur, UINT64_MAX, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
                g_entry[i].ra = ra;
                __atomic_store_n(&g_entry[i].pc, pc, __ATOMIC_RELEASE);
            }
        }
        if (__atomic_load_n(&g_entry[i].pc, __ATOMIC_ACQUIRE) == pc && g_entry[i].ra == ra) {
            __atomic_add_fetch(&g_entry[i].n, 1, __ATOMIC_RELAXED);
            return;
        }
    }
}

static uint64_t g_trap_counts[16];

uint64_t rl_arm64_native_site_hits(uint64_t pc)
{
    uint64_t n = 0;
    for (uint32_t i = 0; i < g_site_hits_n; i++)
        if (g_sites[i].pc == pc)
            n += __atomic_load_n(&g_site_hits[i], __ATOMIC_RELAXED);
    return n;
}

uint64_t rl_arm64_native_trap_count(uint32_t kind)
{
    return kind < 16 ? __atomic_load_n(&g_trap_counts[kind], __ATOMIC_RELAXED) : 0;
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
/** @brief Counts one trap of kind; every 2^20th logs the counts, whose differences between two lines are rates. */
static void count_trap(uint32_t kind)
{
    uint64_t n = __atomic_add_fetch(&g_trap_counts[kind & 15], 1, __ATOMIC_RELAXED);
    if (kind == RL_NATIVE_THREAD_REGISTER && !(n & 0xfffff))
        rl_log(RL_LOG_INFO, "native", "traps so far: svc %llu, tpidr %llu, counter %llu, entry %llu, other %llu",
               (unsigned long long)rl_arm64_native_trap_count(RL_NATIVE_SVC), (unsigned long long)n,
               (unsigned long long)(rl_arm64_native_trap_count(RL_NATIVE_CNTPCT) +
                                    rl_arm64_native_trap_count(RL_NATIVE_CNTFRQ)),
               (unsigned long long)rl_arm64_native_trap_count(RL_NATIVE_ENTRY),
               (unsigned long long)(rl_arm64_native_trap_count(RL_NATIVE_CTR) +
                                    rl_arm64_native_trap_count(RL_NATIVE_UNDEF)));
}

uint64_t rl_arm64_native_trap_site(rl_ctx *c, uint64_t ret, rl_native_thread *nt)
{
    const rl_arm64_native_site *s = find(ret);
    if (!s) {
        for (uint32_t i = 0; i < g_nbanks; ++i) {
            uint64_t off = ret - g_banks[i].base - 4096;
            if (off % 8 || off / 8 >= g_banks[i].count)
                continue;
            const rl_fn_entry *e = &g_banks[i].entries[off / 8];
            count_trap(RL_NATIVE_BANK);
            if (traps_logging() && !(++nt->banks[i] & 0x3ffff))
                rl_log(RL_LOG_INFO, "native", "thread %d bank 0x%llx (%u slots): guest->bank %llu, host->guest %llu",
                       nt->tid, (unsigned long long)g_banks[i].base, g_banks[i].count,
                       (unsigned long long)nt->banks[i], (unsigned long long)nt->entries);
            c->pc = e->guest_addr;
            uint64_t r = e->fn(c, rl_mem_base());
            if (r == RL_PENDING) {
                nt->leave = RL_PENDING;
                return 0;
            }
            c->x[30] = r;
            return g_banks[i].base + 0x300c; /* bank_return */
        }
        rl_guest_fatal(c, "native", "trap from 0x%llx, which is no stub of the patch table", (unsigned long long)ret);
        nt->leave = RL_PENDING;
        return 0;
    }
    count_trap(s->kind);
    if (g_site_hits) {
        __atomic_add_fetch(&g_site_hits[s - g_sites], 1, __ATOMIC_RELAXED);
        static uint64_t total;
        if (traps_logging() && !(__atomic_add_fetch(&total, 1, __ATOMIC_RELAXED) & 0xfffff)) {
            for (int k = 0; k < 10; k++) {
                uint32_t best = 0;
                uint64_t bn = 0;
                for (uint32_t i = 0; i < g_site_hits_n; i++) {
                    uint64_t h = __atomic_load_n(&g_site_hits[i], __ATOMIC_RELAXED);
                    if (h > bn) {
                        bn = h;
                        best = i;
                    }
                }
                if (!bn)
                    break;
                rl_log(RL_LOG_INFO, "native", "trap site 0x%llx kind %u hits %llu", (unsigned long long)g_sites[best].pc,
                       g_sites[best].kind, (unsigned long long)bn);
                (void)__atomic_exchange_n(&g_site_hits[best], 0, __ATOMIC_RELAXED);
            }
            for (int k = 0; k < 8; k++) {
                int best = -1;
                uint64_t bn = 0;
                for (int i = 0; i < ENTRY_SLOTS; i++) {
                    uint64_t hits = __atomic_load_n(&g_entry[i].n, __ATOMIC_RELAXED);
                    if (hits > bn) {
                        bn = hits;
                        best = i;
                    }
                }
                if (best < 0)
                    break;
                rl_log(RL_LOG_INFO, "native", "host->guest entry at 0x%llx called from 0x%llx: %llu",
                       (unsigned long long)__atomic_load_n(&g_entry[best].pc, __ATOMIC_ACQUIRE), (unsigned long long)g_entry[best].ra,
                       (unsigned long long)bn);
                (void)__atomic_exchange_n(&g_entry[best].n, 0, __ATOMIC_RELAXED);
            }
        }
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
    case RL_NATIVE_THREAD_REGISTER: {
        uint32_t reg = s->arg & 31;
        switch (s->arg & ~31u) {
        case 0xd53bd040: set_x(c, reg, rl_mrs_tpidr_el0(c)); break;
        case 0xd53bd060: set_x(c, reg, rl_mrs_tpidrro_el0(c)); break;
        case 0xd51bd040: rl_msr_tpidr_el0(c, reg == 31 ? 0 : c->x[reg]); break;
        default:
            rl_undefined(c, rl_mem_base(), s->pc, s->arg);
            nt->leave = RL_PENDING;
            return 0;
        }
        return s->ret;
    }
    case RL_NATIVE_ENTRY: {
        if (s->arg >= g_nhooks || !g_hooks[s->arg].fn) {
            rl_guest_fatal(c, "native", "entry hook %u at 0x%llx is not in the host call table (%u entries)", s->arg,
                           (unsigned long long)s->pc, g_nhooks);
            nt->leave = RL_PENDING;
            return 0;
        }
        const rl_arm64_native_hook *h = &g_hooks[s->arg];
        c->pc = s->pc;
        uint64_t r = h->fn(c, rl_mem_base(), h->user);
        if (h->action == RL_NATIVE_MOD && r)
            return (uint64_t)(uintptr_t)rl_arm64_native_mod_return;
        if (h->action == RL_NATIVE_REPLACE)
            c->x[0] = r;
        return s->ret;
    }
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

#if !NATIVE_HOST
uint64_t rl_arm64_native_trap_site(rl_ctx *c, uint64_t ret, rl_native_thread *nt);

/** @brief No trap entry without native execution: the tests that drive it skip on these hosts. */
uint64_t rl_arm64_native_trap_site(rl_ctx *c, uint64_t ret, rl_native_thread *nt)
{
    (void)c, (void)ret, (void)nt;
    return 0;
}
#endif

#if NATIVE_HOST && defined(__linux__)
#define NATIVE_PREEMPT 1
#define KICK_SIGNAL SIGURG

static struct {
    uint64_t lo, hi;
} g_code[64];
static uint32_t g_ncode;

static bool in_guest_code(uint64_t pc)
{
    for (uint32_t i = 0; i < g_ncode; i++)
        if (pc >= g_code[i].lo && pc < g_code[i].hi)
            return true;
    return false;
}

static struct fpsimd_context *fpsimd_of(mcontext_t *mc)
{
    for (size_t at = 0; at + sizeof(struct _aarch64_ctx) <= sizeof mc->__reserved;) {
        struct _aarch64_ctx *h = (struct _aarch64_ctx *)(void *)(mc->__reserved + at);
        if (h->magic == FPSIMD_MAGIC)
            return (struct fpsimd_context *)h;
        if (!h->magic || !h->size)
            return NULL;
        at += h->size;
    }
    return NULL;
}

/** @brief The interrupted guest's registers into its context. */
static void save_guest(rl_ctx *c, mcontext_t *mc)
{
    memcpy(c->x, mc->regs, sizeof c->x);
    c->sp = mc->sp;
    c->pc = mc->pc;
    for (int i = 0; i < 4; i++)
        c->nzcv[i] = (uint8_t)((mc->pstate >> (31 - i)) & 1);
    struct fpsimd_context *f = fpsimd_of(mc);
    if (f) {
        memcpy(c->v, f->vregs, sizeof c->v);
        c->fpcr = f->fpcr;
        c->fpsr = f->fpsr;
    }
}

/** @brief The context into the interrupted state, so the return from the signal resumes the guest. */
static void load_guest(const rl_ctx *c, mcontext_t *mc)
{
    memcpy(mc->regs, c->x, sizeof c->x);
    mc->sp = c->sp;
    mc->pc = c->pc;
    uint64_t n = 0;
    for (int i = 0; i < 4; i++)
        n |= (uint64_t)(c->nzcv[i] & 1) << (31 - i);
    mc->pstate = (mc->pstate & ~0xF0000000ull) | n;
    struct fpsimd_context *f = fpsimd_of(mc);
    if (f) {
        memcpy(f->vregs, c->v, sizeof f->vregs);
        f->fpcr = c->fpcr;
        f->fpsr = c->fpsr;
    }
}

/**
 * @brief The kick signal. In guest code: the guest's state goes to its context and the thread leaves the host entry
 * (rl_arm64_native_leave) as preempted. Between load_lo and load_hi the state is already in the context. At
 * rl_arm64_native_sigresume it loads a preempted guest back. In host code it does nothing: the trap's return checks
 * the budget.
 */
static void on_kick(int sig, siginfo_t *si, void *uv)
{
    (void)sig;
    (void)si;
    rl_native_thread *nt = current_nt();
    mcontext_t *mc = &((ucontext_t *)uv)->uc_mcontext;
    if (!nt || !nt->c)
        return;
    rl_ctx *c = nt->c;
    uint64_t pc = mc->pc;
    if (nt->restore && pc >= (uint64_t)(uintptr_t)rl_arm64_native_sigresume &&
        pc < (uint64_t)(uintptr_t)rl_arm64_native_sigresume_hi) {
        nt->restore = 0;
        load_guest(c, mc);
        return;
    }
    if (!__atomic_load_n(&nt->in_guest, __ATOMIC_ACQUIRE))
        return;
    if (pc >= (uint64_t)(uintptr_t)rl_arm64_native_load_lo && pc < (uint64_t)(uintptr_t)rl_arm64_native_load_hi) {
        if (!nt->restore) {
            c->pc = mc->regs[16];
            c->sp = mc->sp;
            nt->full = 0;
        }
    } else if (in_guest_code(pc)) {
        save_guest(c, mc);
        nt->full = 1;
    } else {
        return;
    }
    __atomic_store_n(&nt->in_guest, 0, __ATOMIC_RELEASE);
    nt->leave = LEAVE_PREEMPTED;
    mc->pc = (uint64_t)(uintptr_t)rl_arm64_native_leave;
    mc->sp = nt->frame;
    mc->regs[19] = (uint64_t)(uintptr_t)nt;
    mc->regs[18] = nt->host_x18;
}

/** @brief rl_preempt_request's kick: sends the signal to the host thread running c's guest code natively, if any. */
static void kick(rl_ctx *c)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (rl_native_thread *nt = __atomic_load_n(&g_threads, __ATOMIC_ACQUIRE); nt; nt = nt->next)
        if (__atomic_load_n(&nt->c, __ATOMIC_ACQUIRE) == c && __atomic_load_n(&nt->in_guest, __ATOMIC_ACQUIRE))
            syscall(SYS_tgkill, getpid(), nt->tid, KICK_SIGNAL);
}

static pthread_once_t g_kick_once = PTHREAD_ONCE_INIT;

static void kick_init(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_kick;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    if (sigaction(KICK_SIGNAL, &sa, NULL) == 0)
        rl_set_preempt_kick(kick);
}
#else
#define NATIVE_PREEMPT 0
#endif

#if NATIVE_PREEMPT
static struct sigaction g_old_sys;
static pthread_mutex_t g_guard_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_guard_handler;

/**
 * @brief SIGSYS: a host system call made from guest code (an SVC the patch table missed). It never reaches the host
 * kernel; the guest stops with a fatal error naming the call and the instruction. Other SIGSYS go to the earlier
 * handler.
 */
static void on_sys(int sig, siginfo_t *si, void *uv)
{
    rl_native_thread *nt = current_nt();
    mcontext_t *mc = &((ucontext_t *)uv)->uc_mcontext;
    uint64_t at = mc->pc - 4;
    if (si->si_code != SYS_SECCOMP || !nt || !__atomic_load_n(&nt->in_guest, __ATOMIC_ACQUIRE) ||
        !nt->c || !in_guest_code(at)) {
        if (g_old_sys.sa_handler == SIG_IGN)
            return;
        if (g_old_sys.sa_handler == SIG_DFL) {
            signal(SIGSYS, SIG_DFL);
            raise(SIGSYS);
        } else if (g_old_sys.sa_flags & SA_SIGINFO) {
            g_old_sys.sa_sigaction(sig, si, uv);
        } else {
            g_old_sys.sa_handler(sig);
        }
        return;
    }
    __asm__ volatile("mov x18, %0" ::"r"(nt->host_x18));
    rl_ctx *c = nt->c;
    save_guest(c, mc);
    c->pc = at;
    __atomic_store_n(&nt->in_guest, 0, __ATOMIC_RELEASE);
    nt->fault_syscall = si->si_syscall;
    nt->leave = LEAVE_SYSCALL;
    mc->pc = (uint64_t)(uintptr_t)rl_arm64_native_leave;
    mc->sp = nt->frame;
    mc->regs[19] = (uint64_t)(uintptr_t)nt;
    mc->regs[18] = nt->host_x18;
}

static int guard_install(uint64_t lo, uint64_t hi)
{
    bool install_handler = !g_guard_handler;
    if (install_handler) {
        struct sigaction sa = {.sa_sigaction = on_sys, .sa_flags = SA_SIGINFO | SA_ONSTACK};
        sigemptyset(&sa.sa_mask);
        sigaddset(&sa.sa_mask, KICK_SIGNAL);
        if (sigaction(SIGSYS, NULL, &g_old_sys) != 0 || sigaction(SIGSYS, &sa, NULL) != 0)
            return -1;
        g_guard_handler = true;
    }
    const uint32_t ip = offsetof(struct seccomp_data, instruction_pointer);
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, ip + 4),
        BPF_JUMP(BPF_JMP | BPF_JGT | BPF_K, (uint32_t)(lo >> 32), 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)(lo >> 32), 0, 8),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, ip),
        BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, (uint32_t)lo, 0, 6),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, ip + 4),
        BPF_JUMP(BPF_JMP | BPF_JGT | BPF_K, (uint32_t)(hi >> 32), 4, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)(hi >> 32), 0, 2),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, ip),
        BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, (uint32_t)hi, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog prog = { (unsigned short)(sizeof f / sizeof f[0]), f };
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 &&
        syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &prog) == 0)
        return 0;
    if (install_handler && sigaction(SIGSYS, &g_old_sys, NULL) == 0)
        g_guard_handler = false;
    return -1;
}

int rl_arm64_native_guard(uint64_t lo, uint64_t hi)
{
    if (pthread_mutex_lock(&g_guard_lock) != 0)
        return -1;
    int rc = guard_install(lo, hi);
    pthread_mutex_unlock(&g_guard_lock);
    return rc;
}
#else
int rl_arm64_native_guard(uint64_t lo, uint64_t hi)
{
    (void)lo;
    (void)hi;
    return -1;
}
#endif

int rl_arm64_native_add_code(uint64_t lo, uint64_t hi)
{
#if NATIVE_PREEMPT
    if (g_ncode >= sizeof g_code / sizeof g_code[0])
        return -1;
    g_code[g_ncode].lo = lo;
    g_code[g_ncode].hi = hi;
    g_ncode++;
    pthread_once(&g_kick_once, kick_init);
    return 0;
#else
    (void)lo;
    (void)hi;
    return NATIVE_HOST ? 0 : -1;
#endif
}

uint64_t rl_arm64_native_enter(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
#if NATIVE_HOST
    rl_native_thread *nt = thread_nt();
    if (!nt)
        return (uint64_t)rl_guest_fatal(c, "native", "out of memory for the native thread state");
    rl_ctx *outer = nt->c;
    if (traps_logging()) {
        nt->entries++;
        rl_arm64_native_note_entry(c->pc, c->x[30]);
    }
    __atomic_store_n(&nt->c, c, __ATOMIC_RELEASE);
    if (c->entry_set && c->x[30] == c->entry_ra && g_exit)
        c->x[30] = g_exit;
    c->fpcr &= RL_FPCR_GUEST;
    uint64_t target = c->pc, r, resume = 0;
    for (;;) {
        r = rl_arm64_native_run(c, nt, target);
        if (r != LEAVE_PREEMPTED)
            break;
        if (nt->restore) {
            nt->restore = 0;
            c->pc = resume;
        }
        rl_preempt(c);
        if (c->pend.kind) {
            r = RL_PENDING;
            break;
        }
        target = c->pc;
#if NATIVE_PREEMPT
        if (nt->full) {
            resume = c->pc;
            nt->restore = 1;
            target = (uint64_t)(uintptr_t)rl_arm64_native_sigresume;
        }
#endif
    }
    __atomic_store_n(&nt->c, outer, __ATOMIC_RELEASE);
    if (r == LEAVE_SYSCALL)
        return (uint64_t)rl_guest_fatal(
            c, "native", "host system call %d from guest code at 0x%llx: an SVC outside the patch table",
            nt->fault_syscall, (unsigned long long)c->pc);
    return r;
#else
    (void)g_exit;
    return (uint64_t)rl_guest_fatal(c, "native", "this host cannot run A64 code natively");
#endif
}
