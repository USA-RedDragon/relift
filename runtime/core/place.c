/**
 * @file place.c
 * @brief The render thread's core and priority (place.h).
 */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "place.h"
#include "core.h"

#if defined(__linux__)
#include <relift/settings.h>
#endif
#if defined(__ANDROID__)
#include "hostlib.h"
#include <dlfcn.h>
#endif

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#endif
#if defined(__linux__)
#include <dirent.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <pthread/qos.h>
#endif

#define WORDS (RL_PLACE_CPUS / 64)

static bool has(const uint64_t *b, unsigned i) { return i < RL_PLACE_CPUS && (b[i / 64] >> (i % 64)) & 1; }
static void put(uint64_t *b, unsigned i)
{
    if (i < RL_PLACE_CPUS)
        b[i / 64] |= 1ull << (i % 64);
}

int rl_place_pick(const rl_place_core *cores, int n)
{
    uint32_t most = 0;
    for (int i = 0; i < n; i++)
        if (cores[i].allowed && cores[i].n && cores[i].capacity > most)
            most = cores[i].capacity;
    int big = 0, best = -1;
    unsigned best_cpu = 0;
    for (int i = 0; i < n; i++) {
        const rl_place_core *c = &cores[i];
        if (!c->allowed || !c->n || (uint64_t)c->capacity * 4 < (uint64_t)most * 3)
            continue;
        big++;
        unsigned top = 0;
        for (int k = 0; k < c->n; k++)
            if (c->cpu[k] > top)
                top = c->cpu[k];
        if (best < 0 || c->capacity > cores[best].capacity || (c->capacity == cores[best].capacity && top > best_cpu)) {
            best = i;
            best_cpu = top;
        }
    }
    return big >= 4 ? best : -1;
}

unsigned rl_place_role_arms(uint32_t choice)
{
    static const unsigned arms[] = {0, RL_PLACE_AFFINITY, RL_PLACE_UCLAMP, RL_PLACE_HINT,
                                   RL_PLACE_AFFINITY | RL_PLACE_UCLAMP | RL_PLACE_HINT};
    return choice < sizeof arms / sizeof *arms ? arms[choice] : 0;
}

static bool core_in_mask(const rl_place_core *c, const uint64_t *allowed)
{
    for (int k = 0; k < c->n; k++)
        if (has(allowed, c->cpu[k]))
            return true;
    return false;
}

uint32_t rl_place_role_plan(const rl_place_core *cores, int n, const uint64_t *allowed, uint64_t *fast)
{
    memset(fast, 0, WORDS * sizeof *fast);
    uint32_t top = 0, slow = 0;
    for (int i = 0; i < n; i++)
        if (cores[i].capacity > top && core_in_mask(&cores[i], allowed))
            top = cores[i].capacity;
    for (int i = 0; i < n; i++) {
        const rl_place_core *c = &cores[i];
        if (c->capacity && (uint64_t)c->capacity * 4 < (uint64_t)top * 3 &&
            c->capacity > slow && core_in_mask(c, allowed))
            slow = c->capacity;
    }
    if (!slow)
        return 0;
    for (int i = 0; i < n; i++)
        if ((uint64_t)cores[i].capacity * 4 >= (uint64_t)top * 3)
            for (int k = 0; k < cores[i].n; k++)
                if (has(allowed, cores[i].cpu[k]))
                    put(fast, cores[i].cpu[k]);
    uint64_t floor = (uint64_t)slow + slow / 4 + 1;
    return floor < 1024 ? (uint32_t)floor : 1024;
}

bool rl_place_clamp_unavailable(int error)
{
    return error == ENOSYS || error == EOPNOTSUPP || error == EINVAL || error == EPERM || error == EACCES;
}

bool rl_place_parse_list(const char *s, uint64_t *bits)
{
    memset(bits, 0, WORDS * sizeof *bits);
    bool any = false;
    while (*s && *s != '\n') {
        char *end;
        long a = strtol(s, &end, 10), b = a;
        if (end == s || a < 0)
            return false;
        s = end;
        if (*s == '-') {
            b = strtol(++s, &end, 10);
            if (end == s || b < a)
                return false;
            s = end;
        }
        for (long i = a; i <= b && i < RL_PLACE_CPUS; i++)
            put(bits, (unsigned)i), any = true;
        if (*s == ',')
            s++;
        else if (*s && *s != '\n')
            return false;
    }
    return any;
}

/** @brief The first line of root/rel, or false. */
static bool read_line(const char *root, const char *rel, char *buf, size_t size)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", root, rel);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    bool ok = fgets(buf, (int)size, f) != NULL;
    fclose(f);
    return ok;
}

int rl_place_read_sysfs(const char *root, const uint64_t *allowed, rl_place_core *out, int max)
{
    char line[1024], rel[160];
    uint64_t present[WORDS], sib[WORDS], fast[WORDS];
    if (!read_line(root, "devices/system/cpu/possible", line, sizeof line) || !rl_place_parse_list(line, present))
        return 0;
    bool hybrid = read_line(root, "devices/cpu_core/cpus", line, sizeof line) && rl_place_parse_list(line, fast);
    int n = 0;
    for (unsigned i = 0; i < RL_PLACE_CPUS && n < max; i++) {
        if (!has(present, i))
            continue;
        snprintf(rel, sizeof rel, "devices/system/cpu/cpu%u/topology/core_cpus_list", i);
        if (!read_line(root, rel, line, sizeof line)) {
            snprintf(rel, sizeof rel, "devices/system/cpu/cpu%u/topology/thread_siblings_list", i);
            if (!read_line(root, rel, line, sizeof line))
                continue; /* offline */
        }
        if (!rl_place_parse_list(line, sib))
            continue;
        unsigned first = RL_PLACE_CPUS;
        for (unsigned k = 0; k < RL_PLACE_CPUS && first == RL_PLACE_CPUS; k++)
            if (has(sib, k))
                first = k;
        if (first != i)
            continue; /* listed with its core's first logical processor */
        rl_place_core *c = &out[n];
        memset(c, 0, sizeof *c);
        c->allowed = true;
        for (unsigned k = 0; k < RL_PLACE_CPUS; k++)
            if (has(sib, k)) {
                if (c->n < RL_PLACE_SIBLINGS)
                    c->cpu[c->n++] = (uint16_t)k;
                if (!has(allowed, k))
                    c->allowed = false;
            }
        c->capacity = 1024;
        snprintf(rel, sizeof rel, "devices/system/cpu/cpu%u/cpu_capacity", i);
        if (hybrid)
            c->capacity = has(fast, i) ? 1024 : 512;
        else if (read_line(root, rel, line, sizeof line) && atoi(line) > 0)
            c->capacity = (uint32_t)atoi(line);
        n++;
    }
    return n;
}

/* ---- the process's placement ---------------------------------------------------------------------------- */

#define MAX_CORES 512
#define MAX_GUESTS 512

static struct {
    atomic_int state; /* 0 not read, 1 reading, 2 read */
    int reserved;     /* core index, -1 for none */
    rl_place_core cores[MAX_CORES];
    int ncores;
    uint64_t allowed[WORDS], keep[WORDS], big[WORDS];
#if defined(__linux__)
    atomic_uint arms;
    uint64_t fast[WORDS];
    uint32_t floor;
#endif
    atomic_int on; /* what guest threads starting now get */
#if defined(_WIN32)
    rl_place_core gcores[MAX_CORES];
    int ngcores;
    uint64_t gallowed[WORDS], gavoid[WORDS];
#endif
} P = { .on = 1, .reserved = -1 };

static _Thread_local bool t_placed, t_render;

static void describe(char *buf, size_t size, const uint64_t *bits)
{
    size_t at = 0;
    buf[0] = 0;
    for (unsigned i = 0; i < RL_PLACE_CPUS && at + 8 < size; i++)
        if (has(bits, i))
            at += (size_t)snprintf(buf + at, size - at, "%s%u", at ? "," : "", i);
}

#if defined(_WIN32)
/**
 * @brief Whether the process may run on all of processor group g's processors: g is one of its groups
 * (GetProcessGroupAffinity; every group by default from Windows 11 and Server 2022), and its affinity in its own group
 * is the whole group, so a user's restriction there is never widened into other groups.
 */
static bool group_allowed(WORD g)
{
    static int whole = -1;
    if (whole < 0) {
        DWORD_PTR proc = 0, sys = 0;
        whole = GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys) && proc == sys;
    }
    if (!whole)
        return false;
    USHORT groups[64], count = 64;
    if (!GetProcessGroupAffinity(GetCurrentProcess(), &count, groups))
        return false;
    for (USHORT i = 0; i < count; i++)
        if (groups[i] == g)
            return true;
    return false;
}
#endif

static void read_topology(void)
{
    int n = 0;
#if defined(__linux__)
    cpu_set_t s;
    CPU_ZERO(&s);
    if (sched_getaffinity(0, sizeof s, &s) == 0)
        for (unsigned i = 0; i < RL_PLACE_CPUS && i < CPU_SETSIZE; i++)
            if (CPU_ISSET(i, &s))
                put(P.allowed, i);
    n = rl_place_read_sysfs("/sys", P.allowed, P.cores, MAX_CORES);
    unsigned requested = rl_place_role_arms(rl_setting_enum(RL_PLACE_KEY));
    unsigned supported = RL_PLACE_AFFINITY | RL_PLACE_UCLAMP;
#if defined(__ANDROID__)
    supported |= RL_PLACE_HINT;
#endif
    unsigned arms = requested & supported;
    if (arms & (RL_PLACE_AFFINITY | RL_PLACE_UCLAMP)) {
        P.floor = rl_place_role_plan(P.cores, n, P.allowed, P.fast);
        if (!P.floor)
            arms &= ~(RL_PLACE_AFFINITY | RL_PLACE_UCLAMP);
        else if ((arms & RL_PLACE_AFFINITY) && sched_setaffinity(0, sizeof s, &s) != 0)
            arms &= ~RL_PLACE_AFFINITY;
    }
    atomic_store(&P.arms, arms);
    if (requested)
        rl_log(RL_LOG_INFO, "place", "CPU role placement: requested 0x%x, available 0x%x%s", requested, arms,
               arms & RL_PLACE_AFFINITY ? "" : "; keeping the default render affinity");
#elif defined(_WIN32)
    DWORD_PTR proc = 0, sys = 0;
    GROUP_AFFINITY ga;
    WORD group = GetThreadGroupAffinity(GetCurrentThread(), &ga) ? ga.Group : 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys) && proc)
        P.allowed[0] = (uint64_t)proc;
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len);
    char *buf = len ? malloc(len) : NULL;
    if (buf && P.allowed[0] &&
        GetLogicalProcessorInformationEx(RelationProcessorCore, (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)buf, &len))
        for (DWORD at = 0; at < len && n < MAX_CORES;) {
            const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e = (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(buf + at);
            if (!e->Size)
                break;
            if (e->Processor.GroupCount && P.ngcores < MAX_CORES) {
                WORD g = e->Processor.GroupMask[0].Group;
                uint64_t m = (uint64_t)e->Processor.GroupMask[0].Mask;
                rl_place_core *c = &P.gcores[P.ngcores++];
                memset(c, 0, sizeof *c);
                c->allowed = g == group ? (m & ~P.allowed[0]) == 0 : group_allowed(g);
                c->capacity = 512u + 256u * e->Processor.EfficiencyClass;
                for (unsigned k = 0; k < 64 && g < WORDS; k++)
                    if (m >> k & 1 && c->n < RL_PLACE_SIBLINGS)
                        c->cpu[c->n++] = (uint16_t)(g * 64u + k);
                if (c->allowed && g < WORDS)
                    P.gallowed[g] |= m;
            }
            if (e->Processor.GroupCount && e->Processor.GroupMask[0].Group == group) {
                uint64_t m = (uint64_t)e->Processor.GroupMask[0].Mask;
                rl_place_core *c = &P.cores[n++];
                memset(c, 0, sizeof *c);
                c->allowed = (m & ~P.allowed[0]) == 0;
                /* EfficiencyClass is higher the faster the core; every core of a CPU of one kind is 0. */
                c->capacity = 512u + 256u * e->Processor.EfficiencyClass;
                for (unsigned k = 0; k < 64; k++)
                    if (m >> k & 1 && c->n < RL_PLACE_SIBLINGS)
                        c->cpu[c->n++] = (uint16_t)k;
            }
            at += e->Size;
        }
    free(buf);
#endif
    P.ncores = n;
    P.reserved = rl_place_pick(P.cores, n);
    if (P.reserved >= 0) {
        uint32_t most = P.cores[P.reserved].capacity;
        for (int i = 0; i < n; i++)
            if (P.cores[i].allowed && (uint64_t)P.cores[i].capacity * 4 >= (uint64_t)most * 3)
                for (int k = 0; k < P.cores[i].n; k++)
                    put(P.big, P.cores[i].cpu[k]);
        for (int k = 0; k < P.cores[P.reserved].n; k++)
            put(P.keep, P.cores[P.reserved].cpu[k]);
#if defined(_WIN32)
        GROUP_AFFINITY cur;
        WORD own = GetThreadGroupAffinity(GetCurrentThread(), &cur) ? cur.Group : 0;
        if (own < WORDS)
            P.gavoid[own] = P.keep[0];
#endif
        char a[256], b[64];
        describe(a, sizeof a, P.allowed);
        describe(b, sizeof b, P.keep);
        rl_log(RL_LOG_INFO, "place", "the render thread's core: logical processors %s (capacity %u), kept from the game's "
               "threads (%d cores, logical processors %s)", b, most, n, a);
    } else {
        rl_log(RL_LOG_INFO, "place", "no core kept for the render thread (%d cores read; fewer than 4 of the big kind, or "
               "no topology on this host): it only gets its priority", n);
    }
}

static void ensure_topology(void)
{
    int s = atomic_load(&P.state);
    if (s == 2)
        return;
    int zero = 0;
    if (atomic_compare_exchange_strong(&P.state, &zero, 1)) {
        read_topology();
        atomic_store(&P.state, 2);
        return;
    }
    while (atomic_load(&P.state) != 2)
        ;
}

#if defined(__linux__)
static int self_tid(void) { return (int)syscall(SYS_gettid); }

/**
 * @brief Guest threads' ids and their run-queue wait at the last report. No lock: a forked child inherits a mutex
 * another thread held at the fork and its first thread then waits on it forever (a guest's signal thread did).
 * A slot is claimed by n, its wait is written, and its tid is published last (0 until then).
 */
static struct {
    _Atomic int tid[MAX_GUESTS];
    uint64_t last[MAX_GUESTS];
    atomic_int n;
} G;

/** @brief ns tid has waited runnable on a run queue (schedstat's second field); false when it is gone. */
static bool run_wait(int tid, uint64_t *ns)
{
    char path[64], line[128];
    snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", tid);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    unsigned long long run = 0, wait = 0;
    bool ok = fgets(line, sizeof line, f) && sscanf(line, "%llu %llu", &run, &wait) == 2;
    fclose(f);
    *ns = wait;
    return ok;
}

static void to_set(const uint64_t *bits, cpu_set_t *s)
{
    CPU_ZERO(s);
    for (unsigned i = 0; i < RL_PLACE_CPUS && i < CPU_SETSIZE; i++)
        if (has(bits, i))
            CPU_SET(i, s);
}

static bool apply_clamp(uint32_t floor)
{
#if defined(SYS_sched_setattr)
    struct {
        uint32_t size, policy;
        uint64_t flags;
        int32_t nice;
        uint32_t priority;
        uint64_t runtime, deadline, period;
        uint32_t util_min, util_max;
    } attr = {.size = sizeof attr, .flags = 0x08 | 0x10 | 0x20, .util_min = floor};
    int rc;
    do {
        rc = (int)syscall(SYS_sched_setattr, 0, &attr, 0);
    } while (rc < 0 && errno == EINTR);
    return rc < 0 && rl_place_clamp_unavailable(errno);
#else
    (void)floor;
    return true;
#endif
}

#if defined(__ANDROID__)
typedef struct APerformanceHintManager APerformanceHintManager;
typedef struct APerformanceHintSession APerformanceHintSession;

#define HINT_THREADS 16
static struct {
    pthread_mutex_t lock;
    APerformanceHintManager *(*manager)(void);
    APerformanceHintSession *(*create)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
    void (*close)(APerformanceHintSession *);
    int (*report)(APerformanceHintSession *, int64_t);
    APerformanceHintSession *session;
    struct {
        int32_t tid;
        uint64_t last;
    } thread[MAX_GUESTS];
    int32_t tids[HINT_THREADS];
    uint64_t last[HINT_THREADS];
    unsigned count, frames;
    uint64_t target;
    bool tried, dirty;
} H = {.lock = PTHREAD_MUTEX_INITIALIZER};
static _Thread_local int hint_slot = -1;

static bool hint_symbols(void)
{
    if (!H.tried) {
        H.tried = true;
        const char *const names[] = { "libandroid.so", NULL };
        void *lib = rl_hostlib_open(names);
        if (lib) {
            H.manager = (__typeof__(H.manager))rl_hostlib_sym(lib, "APerformanceHint_getManager");
            H.create = (__typeof__(H.create))rl_hostlib_sym(lib, "APerformanceHint_createSession");
            H.close = (__typeof__(H.close))rl_hostlib_sym(lib, "APerformanceHint_closeSession");
            H.report = (__typeof__(H.report))rl_hostlib_sym(lib, "APerformanceHint_reportActualWorkDuration");
        }
        if (!H.manager || !H.create || !H.close || !H.report) {
            if (lib)
                dlclose(lib);
            H.manager = NULL;
            atomic_fetch_and(&P.arms, ~RL_PLACE_HINT);
            rl_log(RL_LOG_INFO, "place", "Android performance hints are unavailable");
        }
    }
    return H.manager != NULL;
}

static void hint_enter(void)
{
    pthread_mutex_lock(&H.lock);
    for (int i = 0; i < MAX_GUESTS; i++)
        if (!H.thread[i].tid) {
            H.thread[i].tid = self_tid();
            H.thread[i].last = 0;
            H.dirty = true;
            hint_slot = i;
            break;
        }
    pthread_mutex_unlock(&H.lock);
}

static bool thread_cpu_ns(int32_t tid, uint64_t *ns)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", tid);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    unsigned long long v = 0;
    bool ok = fscanf(f, "%llu", &v) == 1;
    fclose(f);
    *ns = v;
    return ok;
}

static void hint_close(void)
{
    if (H.session)
        H.close(H.session);
    H.session = NULL;
    H.count = 0;
}

static void hint_refresh(uint64_t target)
{
    hint_close();
    H.frames = 0;
    H.dirty = false;
    H.target = target;
    APerformanceHintManager *manager = H.manager();
    if (!manager)
        return;
    unsigned count = 0;
    uint64_t rank[HINT_THREADS] = {0};
    for (int i = 0; i < MAX_GUESTS; i++) {
        uint64_t now;
        if (!H.thread[i].tid || !thread_cpu_ns(H.thread[i].tid, &now))
            continue;
        uint64_t last = H.thread[i].last;
        uint64_t work = now >= last ? now - last : 0;
        H.thread[i].last = now;
        unsigned at = count;
        while (at && work > rank[at - 1]) {
            if (at < HINT_THREADS) {
                H.tids[at] = H.tids[at - 1];
                H.last[at] = H.last[at - 1];
                rank[at] = rank[at - 1];
            }
            at--;
        }
        if (at < HINT_THREADS) {
            H.tids[at] = H.thread[i].tid;
            H.last[at] = now;
            rank[at] = work;
            if (count < HINT_THREADS)
                count++;
        }
    }
    while (count) {
        H.session = H.create(manager, H.tids, count, (int64_t)target);
        if (H.session) {
            H.count = count;
            break;
        }
        count--;
    }
}
#endif

void rl_place_role_enter(rl_place_role role)
{
    static _Thread_local bool entered;
    if (entered)
        return;
    if (role == RL_PLACE_PRESENT && atomic_load(&P.state) != 2 && !rl_setting_enum(RL_PLACE_KEY))
        return;
    ensure_topology();
    entered = true;
    unsigned arms = atomic_load(&P.arms);
    if (arms & RL_PLACE_AFFINITY) {
        cpu_set_t fast, current;
        to_set(P.fast, &fast);
        if (sched_getaffinity(0, sizeof current, &current) == 0) {
            CPU_AND(&fast, &fast, &current);
            if (CPU_COUNT(&fast) && !CPU_EQUAL(&fast, &current) && sched_setaffinity(0, sizeof fast, &fast) != 0) {
                static atomic_bool warned;
                if (!atomic_exchange(&warned, true))
                    rl_log(RL_LOG_WARN, "place", "CPU role affinity refused; leaving the thread's mask unchanged");
            }
        }
    }
    if ((arms & RL_PLACE_UCLAMP) && apply_clamp(P.floor) &&
        (atomic_fetch_and(&P.arms, ~RL_PLACE_UCLAMP) & RL_PLACE_UCLAMP))
        rl_log(RL_LOG_WARN, "place", "CPU utilization clamps are unavailable; keeping the other placement arms");
#if defined(__ANDROID__)
    if (arms & RL_PLACE_HINT)
        hint_enter();
#endif
}

#if defined(__ANDROID__)
void rl_place_role_leave(void)
{
    if (hint_slot >= 0) {
        pthread_mutex_lock(&H.lock);
        int32_t tid = H.thread[hint_slot].tid;
        H.thread[hint_slot].tid = 0;
        hint_slot = -1;
        H.dirty = true;
        for (unsigned i = 0; i < H.count; i++)
            if (H.tids[i] == tid) {
                hint_close();
                break;
            }
        pthread_mutex_unlock(&H.lock);
    }
}

bool rl_place_hint_enabled(void)
{
    return (atomic_load(&P.arms) & RL_PLACE_HINT) != 0;
}

void rl_place_frame(uint64_t target_ns)
{
    if (!rl_place_hint_enabled() || !target_ns || target_ns > INT64_MAX)
        return;
    pthread_mutex_lock(&H.lock);
    if (hint_symbols()) {
        if (H.dirty || H.target != target_ns || ++H.frames >= 120)
            hint_refresh(target_ns);
        uint64_t work = 0;
        for (unsigned i = 0; i < H.count; i++) {
            uint64_t now;
            if (thread_cpu_ns(H.tids[i], &now)) {
                if (now >= H.last[i] && now - H.last[i] > work)
                    work = now - H.last[i];
                H.last[i] = now;
            }
        }
        if (H.session && work && work <= INT64_MAX && H.report(H.session, (int64_t)work) != 0)
            hint_close();
    }
    pthread_mutex_unlock(&H.lock);
}
#endif

/** @brief Every thread of the process but the caller: with on, off the kept core when it may run elsewhere; else back to
 * the whole mask when it had exactly the mask without the kept core. Returns how many moved. */
static int sweep(bool on)
{
    int self = self_tid(), moved = 0;
    DIR *d = opendir("/proc/self/task");
    if (!d)
        return 0;
    cpu_set_t keep, all, rest;
    to_set(P.keep, &keep);
    to_set(P.allowed, &all);
    CPU_XOR(&rest, &all, &keep);
    CPU_AND(&rest, &rest, &all);
    for (struct dirent *e; (e = readdir(d));) {
        int tid = atoi(e->d_name);
        if (tid <= 0 || tid == self)
            continue;
        cpu_set_t m, x;
        if (sched_getaffinity(tid, sizeof m, &m) != 0)
            continue;
        if (on) {
            CPU_AND(&x, &m, &keep);
            if (!CPU_COUNT(&x))
                continue;
            CPU_XOR(&x, &m, &x); /* m without the kept core; only the kept core (inherited from this thread): the rest */
            if (!CPU_COUNT(&x))
                x = rest;
            if (CPU_COUNT(&x) && sched_setaffinity(tid, sizeof x, &x) == 0)
                moved++;
        } else if (CPU_EQUAL(&m, &rest) && sched_setaffinity(tid, sizeof all, &all) == 0) {
            moved++;
        }
    }
    closedir(d);
    return moved;
}

/** @brief Threads of the process, the caller excepted, whose mask breaks the arm: on, any that may run on the kept core;
 * off, any held to the mask without it. An A/B arm is pure only when this is 0 at its reports. */
static int impure(bool on)
{
    int self = self_tid(), bad = 0;
    DIR *d = opendir("/proc/self/task");
    if (!d)
        return 0;
    cpu_set_t keep, all, rest;
    to_set(P.keep, &keep);
    to_set(P.allowed, &all);
    CPU_XOR(&rest, &all, &keep);
    CPU_AND(&rest, &rest, &all);
    for (struct dirent *e; (e = readdir(d));) {
        int tid = atoi(e->d_name);
        if (tid <= 0 || tid == self)
            continue;
        cpu_set_t m, x;
        if (sched_getaffinity(tid, sizeof m, &m) != 0)
            continue;
        CPU_AND(&x, &m, &keep);
        if (on ? CPU_COUNT(&x) != 0 : CPU_EQUAL(&m, &rest))
            bad++;
    }
    closedir(d);
    return bad;
}
#endif

int rl_place_core_plan(const rl_place_core *cores, int n, const uint64_t *allowed, const uint64_t *avoid,
                       int guest_cores, uint64_t *sets)
{
    if (guest_cores <= 0)
        return 0;
    memset(sets, 0, sizeof(uint64_t) * WORDS * (size_t)guest_cores);
    if (guest_cores < 2)
        return 0;
    int order[MAX_CORES], m = 0;
    for (int i = 0; i < n && m < MAX_CORES; i++) {
        const rl_place_core *c = &cores[i];
        bool ok = c->allowed && c->n;
        for (int k = 0; ok && k < c->n; k++)
            ok = has(allowed, c->cpu[k]) && !(avoid && has(avoid, c->cpu[k]));
        if (!ok)
            continue;
        int at = m++;
        while (at > 0 && cores[order[at - 1]].capacity < c->capacity) {
            order[at] = order[at - 1];
            at--;
        }
        order[at] = i;
    }
    if (m < guest_cores)
        return 0;
    for (int j = 0; j < m; j++) {
        const rl_place_core *c = &cores[order[j]];
        for (int k = 0; k < c->n; k++)
            put(sets + (size_t)(j % guest_cores) * WORDS, c->cpu[k]);
    }
    return guest_cores;
}

bool rl_place_core_group(const uint64_t *set, uint16_t *group, uint64_t *mask)
{
    int best = -1, most = 0;
    for (int w = 0; w < WORDS; w++) {
        int k = __builtin_popcountll(set[w]);
        if (k > most) {
            most = k;
            best = w;
        }
    }
    *group = best < 0 ? 0 : (uint16_t)best;
    *mask = best < 0 ? 0 : set[best];
    return best >= 0;
}

/** @brief Whether every logical processor of core c lies in mask word w. */
static bool core_in_word(const rl_place_core *c, int w)
{
    for (int k = 0; k < c->n; k++)
        if (c->cpu[k] / 64 != w)
            return false;
    return c->n > 0;
}

int rl_place_core_plan_grouped(const rl_place_core *cores, int n, const uint64_t *allowed, const uint64_t *avoid,
                               int guest_cores, uint64_t *sets)
{
    int best = -1, most = 0;
    for (int w = 0; w < WORDS; w++) {
        int k = 0;
        for (int i = 0; i < n; i++)
            k += cores[i].allowed && core_in_word(&cores[i], w);
        if (k > most) {
            most = k;
            best = w;
        }
    }
    if (best < 0 || most < guest_cores)
        return rl_place_core_plan(cores, 0, allowed, avoid, guest_cores, sets);
    rl_place_core *in = malloc(sizeof *in * (size_t)most);
    if (!in)
        return rl_place_core_plan(cores, 0, allowed, avoid, guest_cores, sets);
    int m = 0;
    for (int i = 0; i < n && m < most; i++)
        if (cores[i].allowed && core_in_word(&cores[i], best))
            in[m++] = cores[i];
    int got = rl_place_core_plan(in, m, allowed, avoid, guest_cores, sets);
    free(in);
    return got;
}

#define MAX_GUEST_CORES 8

static struct {
    atomic_int state;
    int ncores;
    atomic_int refused;
    bool batch;
    atomic_int batch_refused;
    uint64_t sets[MAX_GUEST_CORES][WORDS];
} C;

static _Thread_local int t_core = -1;

static void make_core_plan(int ncores)
{
    ensure_topology();
    bool roles = false;
#if defined(__linux__)
    roles = (atomic_load(&P.arms) & RL_PLACE_AFFINITY) != 0;
#endif
    int got = 0;
#if defined(_WIN32)
    if (!roles && ncores <= MAX_GUEST_CORES)
        got = rl_place_core_plan_grouped(P.gcores, P.ngcores, P.gallowed, P.reserved >= 0 ? P.gavoid : NULL, ncores,
                                         &C.sets[0][0]);
#else
    if (!roles && ncores <= MAX_GUEST_CORES)
        got = rl_place_core_plan(P.cores, P.ncores, P.allowed, P.reserved >= 0 ? P.keep : NULL, ncores, &C.sets[0][0]);
#endif
    C.ncores = got;
    if (got) {
        char line[512];
        int at = 0;
        for (int i = 0; i < got && at < (int)sizeof line - 80; i++) {
            char b[160];
            describe(b, sizeof b, C.sets[i]);
            at += snprintf(line + at, sizeof line - (size_t)at, "%s%d: %s", i ? "; " : "", i, b);
        }
        rl_log(RL_LOG_INFO, "place", "each emulated core runs on its own host CPUs (logical processors per core: %s)", line);
    } else {
        C.batch = !roles && P.ncores > 0;
        rl_log(RL_LOG_INFO, "place", "emulated cores share the host's CPUs: %s%s", roles ? "cpu.placement sets the guest threads' affinity" :
               P.ncores ? "fewer whole cores the process may run on (beside the render thread's) than emulated cores" :
               "no CPU topology on this host", C.batch ? "; guest threads in the normal policy run as SCHED_BATCH" : "");
    }
}

static bool core_plan(int ncores)
{
    int s = atomic_load(&C.state);
    if (s != 2) {
        int zero = 0;
        if (atomic_compare_exchange_strong(&C.state, &zero, 1)) {
            make_core_plan(ncores);
            atomic_store(&C.state, 2);
        } else {
            while (atomic_load(&C.state) != 2)
                ;
        }
    }
    return C.ncores && C.ncores == ncores;
}

bool rl_place_guest_core_set(int core, int ncores, uint64_t *set)
{
    memset(set, 0, sizeof(uint64_t) * WORDS);
    if (core < 0 || !core_plan(ncores) || core >= C.ncores)
        return false;
    memcpy(set, C.sets[core], sizeof(uint64_t) * WORDS);
    return true;
}

#if defined(__APPLE__)
/** @brief The holder's own QoS class, kept from its raise until a restore succeeds. */
static _Thread_local struct {
    bool raised;
    qos_class_t was;
    int was_rel;
} t_qos;
#endif

#if defined(RL_CHECKS)
static atomic_int g_qos_fail;

void rl_place_test_fail_qos(int n) { atomic_store(&g_qos_fail, n); }

/** @brief Tests only: whether the next QoS change fails as if the host refused it (one armed failure each). */
static bool qos_fail_injected(void)
{
    int n = atomic_load(&g_qos_fail);
    while (n > 0)
        if (atomic_compare_exchange_weak(&g_qos_fail, &n, n - 1))
            return true;
    return false;
}
#else
static bool qos_fail_injected(void) { return false; }
#endif

/**
 * @brief On Apple hosts, puts the calling thread in the user-interactive QoS class (hold) or back in its own. A raise
 * that fails leaves the thread unraised with no saved class; a restore that fails keeps it raised with its class saved,
 * so the next release tries again. Each case is logged once per process.
 */
static void holder_qos(bool hold)
{
#if defined(__APPLE__)
    static atomic_int warned;
    if (t_qos.raised == hold)
        return;
    if (hold) {
        qos_class_t was = QOS_CLASS_UNSPECIFIED;
        int rel = 0;
        if (pthread_get_qos_class_np(pthread_self(), &was, &rel) != 0 || qos_fail_injected() ||
            pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0) != 0) {
            if (!atomic_exchange(&warned, 1))
                rl_log(RL_LOG_WARN, "place", "the host refused the user-interactive class for a guest core's thread");
            return;
        }
        t_qos.was = was;
        t_qos.was_rel = rel;
        t_qos.raised = true;
        return;
    }
    qos_class_t back = t_qos.was == QOS_CLASS_UNSPECIFIED ? QOS_CLASS_DEFAULT : t_qos.was;
    if (qos_fail_injected() || pthread_set_qos_class_self_np(back, t_qos.was_rel) != 0) {
        if (!atomic_exchange(&warned, 1))
            rl_log(RL_LOG_WARN, "place", "the host refused to put a guest thread back in its own QoS class");
        return;
    }
    t_qos.raised = false;
#else
    (void)hold;
    (void)qos_fail_injected;
#endif
}

void rl_place_guest_core_release(void) { holder_qos(false); }

#if defined(__linux__)
int rl_place_batch_policy(int current) { return current == SCHED_OTHER ? SCHED_BATCH : current; }
#endif

/**
 * @brief Emulated cores sharing host CPUs: on Linux and Android a guest thread in the normal policy (SCHED_OTHER)
 * becomes SCHED_BATCH, once per thread. The fair class does not preempt the running thread on the wakeup of a batch
 * task, so this reduces how often a guest thread loses its CPU to the thread it just woke; it is a policy, not a
 * guarantee. Any other policy (one the process chose: idle, real-time, deadline) stays. Not where cpu.placement owns
 * the guest threads (it sets their utilization clamp) or no topology was read.
 */
static void share_cpus(void)
{
#if defined(__linux__)
    static _Thread_local bool done;
    if (done || !C.batch)
        return;
    done = true;
    int cur = sched_getscheduler(0);
    if (cur < 0 || rl_place_batch_policy(cur) == cur)
        return;
    struct sched_param sp = { 0 };
    if (sched_setscheduler(0, rl_place_batch_policy(cur), &sp) != 0 && !atomic_exchange(&C.batch_refused, 1))
        rl_log(RL_LOG_WARN, "place", "the host refused the batch policy for guest threads that share CPUs");
#endif
}

void rl_place_guest_core(int core, int ncores)
{
    if (core >= 0)
        holder_qos(true);
    if (core == t_core || core < 0)
        return;
    t_core = core;
    if (!core_plan(ncores)) {
        share_cpus();
        return;
    }
    if (core >= C.ncores || atomic_load(&C.refused))
        return;
    bool ok = true;
#if defined(__linux__)
    cpu_set_t s;
    to_set(C.sets[core], &s);
    ok = sched_setaffinity(0, sizeof s, &s) == 0;
#elif defined(_WIN32)
    GROUP_AFFINITY ga;
    memset(&ga, 0, sizeof ga);
    uint64_t mask = 0;
    ok = rl_place_core_group(C.sets[core], &ga.Group, &mask) && mask;
    ga.Mask = (KAFFINITY)mask;
    ok = ok && SetThreadGroupAffinity(GetCurrentThread(), &ga, NULL) != 0;
#endif
    if (!ok && !atomic_exchange(&C.refused, 1))
        rl_log(RL_LOG_WARN, "place", "the host refused to keep a guest thread to its emulated core's CPUs: they share them");
}

void rl_place_compile_thread(void)
{
#if defined(__linux__)
    ensure_topology();
    if (P.reserved < 0 || !atomic_load(&P.on))
        return;
    cpu_set_t inherited, keep, all, rest;
    to_set(P.keep, &keep);
    if (sched_getaffinity(0, sizeof inherited, &inherited) != 0 || !CPU_EQUAL(&inherited, &keep))
        return;
    to_set(P.allowed, &all);
    CPU_XOR(&rest, &all, &keep);
    CPU_AND(&rest, &rest, &all);
    if (CPU_COUNT(&rest))
        sched_setaffinity(0, sizeof rest, &rest);
#endif
}

void rl_place_guest_thread(void)
{
    if (t_placed || t_render)
        return;
    t_placed = true;
    ensure_topology();
#if defined(__linux__)
    int slot = atomic_fetch_add(&G.n, 1);
    if (slot < MAX_GUESTS) {
        int tid = self_tid();
        run_wait(tid, &G.last[slot]);
        atomic_store(&G.tid[slot], tid);
    }
    rl_place_role_enter(RL_PLACE_GUEST);
    if (P.reserved < 0 || !atomic_load(&P.on) || (atomic_load(&P.arms) & RL_PLACE_AFFINITY))
        return;
    cpu_set_t m, keep, x;
    if (sched_getaffinity(0, sizeof m, &m) != 0)
        return;
    to_set(P.keep, &keep);
    CPU_AND(&x, &m, &keep);
    CPU_XOR(&x, &m, &x);
    if (CPU_COUNT(&x) && !CPU_EQUAL(&x, &m))
        sched_setaffinity(0, sizeof x, &x);
#elif defined(_WIN32)
    if (P.reserved >= 0 && atomic_load(&P.on) && (P.allowed[0] & ~P.keep[0]))
        SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)(P.allowed[0] & ~P.keep[0]));
#endif
}

/** @brief The render thread's own state: what is applied (-1 none yet), its nice before, the report's last numbers. */
static struct {
    int applied;
    int nice0;
    uint64_t presents_at, sweep_at, render_wait;
    int moved;
} R = { .applied = -1 };

static void set_render(bool on)
{
#if defined(__linux__)
    int tid = self_tid();
    cpu_set_t s;
    to_set(on && P.reserved >= 0 ? P.keep : P.allowed, &s);
    if (!(atomic_load(&P.arms) & RL_PLACE_AFFINITY) && P.reserved >= 0 && sched_setaffinity(0, sizeof s, &s) != 0)
        rl_log(RL_LOG_WARN, "place", "the render thread could not be kept to its core: it runs where the process may");
    if (R.applied < 0) {
        errno = 0;
        int cur = getpriority(PRIO_PROCESS, (id_t)tid);
        R.nice0 = errno ? 0 : cur;
    }
    int want = R.nice0;
    if (on) {
        /* Above normal within what the process may do: RLIMIT_NICE lets it go to 20 - limit without privileges. */
        struct rlimit rl;
        int floor = R.nice0;
        if (getrlimit(RLIMIT_NICE, &rl) == 0)
            floor = rl.rlim_cur == RLIM_INFINITY || rl.rlim_cur >= 40 ? -20 : 20 - (int)rl.rlim_cur;
        want = R.nice0 - 5 < floor ? floor : R.nice0 - 5;
        if (want > R.nice0)
            want = R.nice0;
    }
    bool got = setpriority(PRIO_PROCESS, (id_t)tid, want) == 0;
    if (on)
        rl_log(RL_LOG_INFO, "place", "the render thread: nice %d%s (was %d)", got ? want : R.nice0,
               want == R.nice0 ? ", the process may not raise it" : got ? "" : ", refused", R.nice0);
#elif defined(_WIN32)
    HANDLE h = GetCurrentThread();
    if (P.reserved >= 0) {
        /* Its ideal processor is the kept core, and it may go to the other big cores when another program's thread takes
           it (Longshot measured a thread kept to one core alone waiting 30-40 ms behind a higher-priority service). */
        uint64_t m = on ? (P.keep[0] | (P.big[0] & P.allowed[0])) : P.allowed[0];
        SetThreadAffinityMask(h, (DWORD_PTR)m);
        if (on)
            for (unsigned k = 0; k < 64; k++)
                if (P.keep[0] >> k & 1) {
                    SetThreadIdealProcessor(h, k);
                    break;
                }
    }
    SetThreadPriority(h, on ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_NORMAL);
#elif defined(__APPLE__)
    /* No affinity on Apple's systems: the user-interactive class keeps it on the performance cores, ahead of default work. */
    pthread_set_qos_class_self_np(on ? QOS_CLASS_USER_INTERACTIVE : QOS_CLASS_DEFAULT, 0);
#else
    (void)on;
#endif
}

/** @brief Logs the run-queue wait of the render thread and the guest threads since the last report, per present. */
static void report(uint64_t presents)
{
#if defined(__linux__)
    uint64_t n = presents - R.presents_at, rw = 0, gw = 0, v;
    if (run_wait(self_tid(), &v)) {
        rw = v - R.render_wait;
        R.render_wait = v;
    }
    int alive = 0;
    int gn = atomic_load(&G.n);
    for (int i = 0; i < gn && i < MAX_GUESTS; i++) {
        int tid = atomic_load(&G.tid[i]);
        if (tid && run_wait(tid, &v)) {
            gw += v - G.last[i];
            G.last[i] = v;
            alive++;
        }
    }
    if (n && R.applied >= 0)
        rl_log(RL_LOG_INFO, "place", "placement %s over %llu presents: runnable-not-running per present: render thread %.3f ms, "
               "guest threads %.3f ms (%d of them); %d threads moved; %d threads off the arm's placement now",
               R.applied ? "on" : "off", (unsigned long long)n, (double)rw / 1e6 / (double)n, (double)gw / 1e6 / (double)n,
               alive, R.moved, P.reserved >= 0 && !(atomic_load(&P.arms) & RL_PLACE_AFFINITY) ? impure(R.applied) : 0);
    R.moved = 0;
    R.presents_at = presents;
#else
    (void)presents;
#endif
}

void rl_place_render_tick(bool on, uint64_t presents)
{
    if (!t_render) {
        t_render = true;
        ensure_topology();
        rl_place_role_enter(RL_PLACE_REPLAY);
    }
    if (R.applied != (int)on) {
        report(presents);
        atomic_store(&P.on, on);
        set_render(on);
#if defined(__linux__)
        /* Until a pass moves none: a thread started during a pass inherits its parent's old mask. */
        if (P.reserved >= 0 && !(atomic_load(&P.arms) & RL_PLACE_AFFINITY))
            for (int k, i = 0; i < 8 && (k = sweep(on)) > 0; i++)
                R.moved += k;
#endif
        R.applied = on;
        R.sweep_at = presents;
        return;
    }
#if defined(__linux__)
    /* Threads started since the last pass inherit their parent's mask: the render thread's workers its core, threads a
       guest thread started before an off flip the mask without the core. Put them back now and then, in both arms. */
    if (P.reserved >= 0 && !(atomic_load(&P.arms) & RL_PLACE_AFFINITY) && presents - R.sweep_at >= 60) {
        R.sweep_at = presents;
        R.moved += sweep(on);
    }
#endif
    if (presents - R.presents_at >= 1800)
        report(presents);
}

int rl_place_impure(bool on)
{
    ensure_topology();
#if defined(__linux__)
    return P.reserved >= 0 && !(atomic_load(&P.arms) & RL_PLACE_AFFINITY) ? impure(on) : -1;
#else
    (void)on;
    return -1;
#endif
}
