#define NVN_COMMIT_LAND
#define NVN_COMMIT_TRACK
#include "nvn_memory.h"
/**
 * @file nvn_watch.c
 * @brief Page write tracking for texture storage (nvn_watch.h).
 *
 * Per host page the layer keeps a write stamp (a global counter's value at the last write seen) and a flag byte, in
 * chunks allocated when a range is first watched, so the fault hook only reads and writes memory that already exists
 * and serializes protection changes with a per-group atomic flag. A watched page is read-only; a fault on it, or on a page
 * of a chunk that was once watched and the guest map still makes writable, is a write to watched memory.
 */
#include <stdatomic.h>
#include "nvn_watch.h"

#include "hos.h"
#include "nvn_priv.h"
#include "nvn_async.h"
#include "owncode.h"

#include <relift/settings.h>

#include <inttypes.h>
#if defined(__linux__) || defined(__ANDROID__) || defined(__APPLE__)
#include <dlfcn.h>
#endif
#if defined(__linux__) || defined(__ANDROID__)
#include <link.h>
#endif
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <sys/mman.h>
#include <sys/uio.h>
#include <unistd.h>
#else
/* The protections move_back takes; away from Linux the watch moves no page, so they are only names. */
#define PROT_READ 1
#define PROT_WRITE 2
#endif

/** @brief Protection calls this file makes, by the layer's threads ([0], nvn_watch_internal) and guest threads ([1]). */
static uint64_t g_prot[2];
static _Thread_local bool t_internal;
#define PROT_LINES 4096u
static uint64_t g_prot_line[PROT_LINES], g_fault_kind[4];
static int count_prot(unsigned line)
{
    if (nvn_vk_range_worker())
        return 0;
    __atomic_add_fetch(&g_prot_line[line < PROT_LINES ? line : PROT_LINES - 1], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_prot[t_internal ? 0 : 1], 1, __ATOMIC_RELAXED);
    return 0;
}
#define rl_vm_host_access(...) (count_prot(__LINE__) + rl_vm_host_access(__VA_ARGS__))
#define rl_vm_host_watch(...) (count_prot(__LINE__) + rl_vm_host_watch(__VA_ARGS__))

#define CHUNK_PAGES 8192u
#define GROUP_PAGES 16u
#define F_EVER 1u
#define F_ON 2u
#define F_MIRROR 4u
#define F_DIRTY 8u
#define F_FRESH 16u
/** @brief A page whose guest CPU writes must be seen one by one (nvn_watch_start_exact): a fault elsewhere in its group leaves it armed. */
#define F_EXACT 32u
/**
 * @brief The page holds a unit with GPU bytes not yet in guest memory (nvn_track_pend_release): it is no access, and
 * the fault hook lands its units before any access goes on. F_ON still says how the page is tracked once landed.
 */
#define F_PEND 64u
/**
 * @brief A page a capture tracks whose writes the collector learns from write marks (nvn_track_add_marks), not from a
 * fault: it is never armed for its tracking, only for a watch that needs faults (F_EXACT, or a texture watch), or as an
 * observer under the marks check (debug.check_marks).
 */
#define F_MARK 128u

/** @brief CPU faults a page remembers (cpu_hist): the writes of the last arming intervals, newest over oldest. */
#define CPU_HIST 4u

/** @brief Pages per stamp group: a chunk keeps the largest stamp and cstamp of each group, so a check skips groups. */
#define STAMP_GROUP 64u

typedef struct chunk {
    uint64_t stamp[CHUNK_PAGES];
    /** @brief Per STAMP_GROUP pages, at least the largest stamp of its pages (raised before a page's). */
    uint64_t gstamp[CHUNK_PAGES / STAMP_GROUP];
    /** @brief Per STAMP_GROUP pages, at least the largest cstamp of its pages (raised before a page's). */
    uint64_t gcstamp[CHUNK_PAGES / STAMP_GROUP];
    /** @brief The stamp of the last write to the page through the CPU (a fault, a release), not counting
     * nvn_watch_touch's GPU writes. */
    uint64_t cstamp[CHUNK_PAGES];
    uint8_t flags[CHUNK_PAGES];
    /** @brief Serializes fault opens and collector rearms at the granularity a fault can open. */
    uint8_t protection[CHUNK_PAGES / GROUP_PAGES];
    /** @brief Per page, the stamp of the last write by the guest CPU that faulted on it (nvn_watch_cpu_after), 0 for none. */
    uint64_t cpu[CHUNK_PAGES];
    uint64_t gcpu[CHUNK_PAGES / STAMP_GROUP];
    /** @brief Per page, the stamps of its last CPU_HIST guest CPU faults and the offsets in the page they hit (cpu_hist_add). */
    uint64_t hstamp[CHUNK_PAGES][CPU_HIST];
    uint32_t hoff[CHUNK_PAGES][CPU_HIST];
    /** @brief Per page, the guest CPU faults ever recorded in hstamp, so the slot the next one takes. */
    uint32_t hcount[CHUNK_PAGES];
    /** @brief Per page, the stamp of the last write by the layer that faulted on it while exactly watched, 0 for none. */
    uint64_t lopen[CHUNK_PAGES];
    /**
     * @brief Per page, its claim (nvn_track_pend_claim): held (1) while the page's pending units are registered,
     * chained or landed, so those never run at once; a fault on a claimed page waits for the claim.
     */
    uint8_t claim[CHUNK_PAGES];
    bool pend_protected[CHUNK_PAGES];
    /** @brief The stamp when the page was last made dirty (nvn_track_dirty_before). */
    uint64_t dstamp[CHUNK_PAGES];
    /**
     * @brief Per page, the take whose collection last copied it (nvn_track_collect_at), 0 for none; stored before the
     * collection clears the page's dirty flag, so a reader never sees the page clean with the take before.
     */
    uint64_t ctake[CHUNK_PAGES];
    /** @brief Set by the fault hook when a mirrored page of the chunk was dirtied; the collector clears it before it scans. */
    uint32_t dirty;
    /** @brief Set once a page of the chunk is tracked by marks (F_MARK): the collector takes the chunk's marks. */
    uint32_t marked;
    /**
     * @brief Under the marks check, per page, the collection (g_hgen) that last took a mark of it, plus one; NULL until
     * the check is on.
     */
    uint32_t *mgen;
    /**
     * @brief The use counts (nvn_track_use_on), NULL until they are on: per page, the faults on it, then from
     * CHUNK_PAGES the times a fault opened it (its group's tracked pages, which the next collect copies).
     */
    uint32_t *use;
    /**
     * @brief The shadows (nvn_track_shadow_set), NULL until one is set in the chunk: per NVN_SHADOW_UNIT of guest
     * memory, the shadow that copies it or NULL.
     */
    nvn_track_shadow **shadow;
    /**
     * @brief Per page, the live host-pointer imports over it (nvn_watch_import), NULL until one covers a page of the
     * chunk. Such a page is never write protected: its watches learn CPU writes from write marks (imp_absorb).
     */
    uint16_t *imp;
} chunk;

/** @brief Host pages a live import covers (nvn_watch_import); 0 keeps every watch on write faults alone. */
static uint64_t g_imp_pages;
/**
 * @brief Imported pages found where write marks cannot see every write (imp_unsafe): shared memory (the runtime writes
 * the time and pl objects through their own views, unmarked) or within RL_DIRTY_STACK_REACH of a guest stack (lifted
 * code sets no mark for a stack store). Each is logged as an error; none should ever be.
 */
static uint64_t g_imp_unsafe;
static void imp_unsafe(uint64_t page, const char *why);
#define STACK_SPANS 256u
static pthread_mutex_t g_stack_mu;
static bool near_stack(const uint64_t (*spans)[2], uint32_t n, uint32_t max, uint64_t p);
static uint16_t imp_of(const chunk *ck, uint32_t i)
{
    uint16_t *imp = __atomic_load_n(&ck->imp, __ATOMIC_ACQUIRE);
    return imp ? __atomic_load_n(&imp[i], __ATOMIC_ACQUIRE) : 0;
}
static int watch_ro(uint64_t addr, uint64_t size);
static bool ready(void);
static void harvest(void);
static void harvest_for_watch(void);
static void imp_absorb(uint64_t lo, uint64_t hi, bool layer);
struct chunk;
static void imp_hit(struct chunk *ck, uint64_t c, uint32_t i, bool layer);

static chunk **g_chunks;
static uint64_t g_nchunks;
static chunk *chunk_for(uint64_t c);
static uint64_t g_stamp;
static uint64_t g_faults, g_starts, g_epoch;

static void raise_max(uint64_t *at, uint64_t v)
{
    uint64_t cur = __atomic_load_n(at, __ATOMIC_ACQUIRE);
    while (cur < v && !__atomic_compare_exchange_n(at, &cur, v, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        ;
}

/** @brief Stores page k's stamp, after its group's. */
static void put_stamp(chunk *ck, uint64_t k, uint64_t stamp)
{
    raise_max(&ck->gstamp[k / STAMP_GROUP], stamp);
    __atomic_store_n(&ck->stamp[k], stamp, __ATOMIC_RELEASE);
}

/** @brief Stores page k's stamp and cstamp (a CPU write), after its group's. */
static void put_cstamp(chunk *ck, uint64_t k, uint64_t stamp)
{
    put_stamp(ck, k, stamp);
    raise_max(&ck->gcstamp[k / STAMP_GROUP], stamp);
    __atomic_store_n(&ck->cstamp[k], stamp, __ATOMIC_RELEASE);
}

/**
 * @brief Whether a page in [first, end) has a stamp (cstamp with cpu) above since, or no chunk; groups whose largest
 * is not above since are passed over whole.
 */
static bool pages_after(uint64_t first, uint64_t end, uint64_t since, bool cpu)
{
    for (uint64_t p = first; p < end;) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (!ck)
            return true;
        uint64_t k = p % CHUNK_PAGES;
        if (__atomic_load_n(cpu ? &ck->gcstamp[k / STAMP_GROUP] : &ck->gstamp[k / STAMP_GROUP], __ATOMIC_ACQUIRE) <= since) {
            p = (p / STAMP_GROUP + 1) * STAMP_GROUP;
            continue;
        }
        if (__atomic_load_n(cpu ? &ck->cstamp[k] : &ck->stamp[k], __ATOMIC_ACQUIRE) > since)
            return true;
        p++;
    }
    return false;
}
/** @brief Fault hooks inside shadow_page now (nvn_track_shadow_set waits for none), and the units they copied. */
static uint64_t g_shadow_busy, g_shadow_copies;
/**
 * @brief Paths inside a raise of a tracked page's protection now (raise_enter): the fault hook's opening, arm,
 * nvn_watch_start, nvn_watch_release, nvn_track_write. Each looks at F_PEND inside, so it never opens a pending page;
 * nvn_track_pend_protect waits for none to be inside after setting F_PEND and before making the page no access.
 */
static uint64_t g_raising;

static void (*fault_window_hook)(int at);

void nvn_track_fault_window_hook(void (*fn)(int at)) { fault_window_hook = fn; }

/**
 * @brief The protection groups this thread holds (protection_lock): one chunk and a range of its groups. A fault
 * taken while they are held (a nested fault: a pending page read by shadow_page lands through land_page) takes them
 * again without waiting, so the thread never waits on itself.
 */
static _Thread_local struct {
    const void *ck;
    uint32_t lo, hi, depth;
} t_prot;
/** @brief Times a path waited for a protection group another thread held (nvn_track_prot_waits). */
static uint64_t g_prot_waits;

uint64_t nvn_track_prot_waits(void) { return __atomic_load_n(&g_prot_waits, __ATOMIC_RELAXED); }

/**
 * @brief Holds the protection groups of pages [first, end) of ck: while held, a page's F_ON and F_DIRTY and its OS
 * protection change together. The rule they keep: a page that is writable without faulting has F_ON clear, or is
 * being written by the holder itself, so no write to it can be missed once F_DIRTY is cleared. Without the groups a
 * fault's open (F_DIRTY set, then made writable) could land after a collector's rearm (made read only, F_DIRTY
 * cleared): the page was then writable with F_DIRTY clear and every later write was lost.
 *
 * Signal safe (atomics and sched_yield only). A holder must not touch guest bytes that may fault on a page of
 * another group, wait for another thread, or take groups out of address order: faults hold one group, the other
 * paths take theirs in ascending order inside one chunk, so no two holders wait on each other. A thread that
 * already holds the range (a nested fault) takes it again without waiting.
 */
typedef struct prot_hold {
    chunk *ck;
    uint32_t lo, hi;
    bool again;
} prot_hold;

static prot_hold protection_lock(chunk *ck, uint32_t first, uint32_t end)
{
    uint32_t lo = first / GROUP_PAGES, hi = (end - 1) / GROUP_PAGES + 1;
    if (t_prot.depth && t_prot.ck == ck && lo >= t_prot.lo && hi <= t_prot.hi)
        return (prot_hold){ ck, lo, hi, true };
    for (uint32_t g = lo; g < hi; g++) {
        if (!__atomic_test_and_set(&ck->protection[g], __ATOMIC_ACQUIRE))
            continue;
        __atomic_add_fetch(&g_prot_waits, 1, __ATOMIC_RELAXED);
        if (fault_window_hook)
            fault_window_hook(NVN_WINDOW_WAIT);
        for (uint32_t spin = 0; __atomic_test_and_set(&ck->protection[g], __ATOMIC_ACQUIRE); spin++)
            if (spin >= 64)
                sched_yield();
    }
    /* the outermost hold is the one a nested fault can find */
    if (!t_prot.depth) {
        t_prot.ck = ck;
        t_prot.lo = lo;
        t_prot.hi = hi;
    }
    t_prot.depth++;
    return (prot_hold){ ck, lo, hi, false };
}

static void protection_unlock(prot_hold h)
{
    if (h.again)
        return;
    for (uint32_t g = h.lo; g < h.hi; g++)
        __atomic_clear(&h.ck->protection[g], __ATOMIC_RELEASE);
    t_prot.depth--;
}
/** @brief The owner's landing (nvn_track_pend_hook), and pages landed in place (no scratch page to move them to). */
static nvn_track_land_fn *g_land;
static uint64_t g_land_inplace;
/**
 * @brief Pages with F_PEND now: the change hook (vm_change_begin) looks no further while it is 0. Raised after
 * F_PEND is set and lowered after it is cleared, so a change that reads 0 after its raise_enter is waited for by
 * the nvn_track_pend_protect of any page made pending meanwhile.
 */
static uint64_t g_pend_pages;
/** @brief Changes of the map that left a pending page pending (a test's forced violation; nvn_track_pend_map_unlanded). */
static uint64_t g_map_unlanded;
/** @brief A test's forced violation (nvn_track_pend_skip_force): arm leaves pending pages pending and arms them. */
static bool g_skip_land;

void nvn_track_pend_skip_force(bool on) { __atomic_store_n(&g_skip_land, on, __ATOMIC_RELEASE); }
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_ready, g_failed;
/** @brief The stamp of the last fault by the guest CPU (nvn_watch_cpu_after answers no at once when it is not newer). */
static uint64_t g_cpu_last;
/** @brief The host device runs on the host CPU (llvmpipe): its writes into imported guest pages fault from host threads. */
static bool g_device_cpu;
/** @brief Exactly watched pages a layer or device write opened (page + 1, 0 for a lost entry), for nvn_watch_rearm_layer_opened. */
#define RING 4096u
static struct {
    uint64_t page[RING];
    uint64_t head, tail;
    bool overflow;
} g_ring;
/** @brief Protection calls nvn_watch_rearm_layer_opened made, for tests. */
static uint64_t g_rearm_calls;

/**
 * @brief The executable segments of the loaded objects, and whether each is the software device's (nvn_watch_objects),
 * in two copies so the fault hook reads one while the other is rewritten.
 */
#define OBJS 256u
static struct objs {
    uintptr_t lo[OBJS], hi[OBJS];
    bool device[OBJS];
    uint32_t n;
} g_objs[2];
static uint32_t g_objs_at;

/** @brief The loaded object host pc lies in: 1 the software device's, 0 another, -1 none (code compiled at run time). */
static int object_of(uintptr_t pc)
{
    const struct objs *o = &g_objs[__atomic_load_n(&g_objs_at, __ATOMIC_ACQUIRE) & 1];
    for (uint32_t i = 0; i < o->n; i++)
        if (pc >= o->lo[i] && pc < o->hi[i])
            return o->device[i];
    return -1;
}

/**
 * @brief Whether a write that faulted (f) is the software device's: its code (lavapipe, gallium, LLVM) or code it
 * compiled at run time, outside every loaded object. Registered native guest code is not the device's. A write in
 * another object is the device's too when its return address (f->host_ret, a leaf function's caller) is the device's
 * code: lavapipe fills buffers with libc's memcpy. Only on a device that runs on the host CPU; an unknown pc is a
 * guest CPU write.
 */
static bool device_write(const rl_fault *f)
{
    if (!f->host_pc || !__atomic_load_n(&g_device_cpu, __ATOMIC_ACQUIRE) || rl_own_code_contains(f->host_pc))
        return false;
    if (object_of(f->host_pc))
        return true;
    return f->host_ret && object_of(f->host_ret) == 1;
}

/** @brief Faults carry return addresses for the marks check's reports and to tell a software device's writes. */
static void want_rets(bool check)
{
    rl_fault_want_rets(check || __atomic_load_n(&g_device_cpu, __ATOMIC_ACQUIRE));
}
/** @brief The use counts are on: chunks made from now on get them, and nvn_track_use_on gave the others theirs. */
static bool g_use;

/**
 * @brief A write to a watched page opens the whole aligned group of GROUP_PAGES pages around it: every page of the
 * group that was watched is stamped as written and made writable again, so a writer that fills a buffer front to back
 * faults once per group and not once per page.
 */
/**
 * @brief The write log: every range a stamp covered (a CPU fault's page group, a release, a GPU write nvn_watch_touch
 * records), in a ring a reader follows with its own cursor (nvn_watch_log_read), so it can visit just the watches
 * those ranges hit. Writers take an entry with one atomic add; the fault hook can write it.
 */
#define LOG_SIZE 4096u
static struct {
    uint64_t lo[LOG_SIZE], hi[LOG_SIZE];
    /** @brief Entry i's position plus one once its range is stored: a reader that finds another value lost it. */
    uint64_t seq[LOG_SIZE];
    uint64_t head;
} wlog;

static void log_range(uint64_t lo, uint64_t hi)
{
    uint64_t at = __atomic_fetch_add(&wlog.head, 1, __ATOMIC_ACQ_REL);
    __atomic_store_n(&wlog.lo[at % LOG_SIZE], lo, __ATOMIC_RELAXED);
    __atomic_store_n(&wlog.hi[at % LOG_SIZE], hi, __ATOMIC_RELAXED);
    __atomic_store_n(&wlog.seq[at % LOG_SIZE], at + 1, __ATOMIC_RELEASE);
}

static int g_uffd_on = -1;
static void uffd_sync(uint64_t lo, uint64_t hi);

static inline __attribute__((always_inline)) void watch_sync(uint64_t lo, uint64_t hi)
{
    if (__atomic_load_n(&g_uffd_on, __ATOMIC_ACQUIRE) == 1 && !NVN_OWNER("kernel watch scan on a range worker"))
        uffd_sync(lo, hi);
}

uint32_t nvn_watch_log_read(uint64_t *cursor, uint64_t *map_gen, uint64_t (*out)[2], uint32_t max)
{
    /* writes to watched imported pages reach the log from their marks */
    watch_sync(0, UINT64_MAX);
    if (g_ready && __atomic_load_n(&g_imp_pages, __ATOMIC_ACQUIRE))
        harvest_for_watch();
    uint64_t head = __atomic_load_n(&wlog.head, __ATOMIC_ACQUIRE);
    uint64_t mg = __atomic_load_n(&NVN_VM_MAP_GEN, __ATOMIC_ACQUIRE);
    bool lost = *map_gen != mg || head - *cursor > LOG_SIZE / 2 || head - *cursor > max;
    *map_gen = mg;
    if (lost) {
        *cursor = head;
        return UINT32_MAX;
    }
    uint32_t n = 0;
    for (; *cursor < head; (*cursor)++, n++) {
        uint32_t k = (uint32_t)(*cursor % LOG_SIZE);
        if (__atomic_load_n(&wlog.seq[k], __ATOMIC_ACQUIRE) != *cursor + 1) {
            *cursor = head;
            return UINT32_MAX;
        }
        out[n][0] = __atomic_load_n(&wlog.lo[k], __ATOMIC_RELAXED);
        out[n][1] = __atomic_load_n(&wlog.hi[k], __ATOMIC_RELAXED);
        if (__atomic_load_n(&wlog.seq[k], __ATOMIC_ACQUIRE) != *cursor + 1) {
            *cursor = head;
            return UINT32_MAX;
        }
    }
    return n;
}

/** @brief A test's choice of group marking (0); a fault marks the page written, see the fault hook. */
static int track_page_on = -1;

static int track_page(void) { return track_page_on != 0; }

void nvn_track_page_force(int on) { track_page_on = on; }

static void raise_enter(void) { __atomic_add_fetch(&g_raising, 1, __ATOMIC_SEQ_CST); }

static void raise_leave(void) { __atomic_sub_fetch(&g_raising, 1, __ATOMIC_SEQ_CST); }

/** @brief Takes the claim of page k of ck, waiting while another thread holds it. Signal safe. */
static void claim_take(chunk *ck, uint32_t k)
{
    for (;;) {
        uint8_t want = 0;
        if (__atomic_compare_exchange_n(&ck->claim[k], &want, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return;
    }
}

static void claim_drop(chunk *ck, uint32_t k) { __atomic_store_n(&ck->claim[k], 0, __ATOMIC_RELEASE); }

/**
 * @brief Scratch pages a landing moves a pending page to (land_page): NSCRATCH host pages of address space reserved
 * with no access, each taken by one landing at a time (a bit of g_scratch_used). A slot whose reservation another
 * mapping took while it was a hole is dropped (g_scratch_dead).
 */
#define NSCRATCH 64u
static uint8_t *g_scratch;
static uint64_t g_scratch_used, g_scratch_dead;

/** @brief A free scratch slot's index, waiting for one while all are taken; -1 without scratch pages. Signal safe. */
static int scratch_take(void)
{
    uint8_t *base = __atomic_load_n(&g_scratch, __ATOMIC_ACQUIRE);
    if (!base)
        return -1;
    for (;;) {
        uint64_t used = __atomic_load_n(&g_scratch_used, __ATOMIC_ACQUIRE) |
                        __atomic_load_n(&g_scratch_dead, __ATOMIC_ACQUIRE);
        if (used == UINT64_MAX)
            return -1;
        int b = __builtin_ctzll(~used);
        if (!(__atomic_fetch_or(&g_scratch_used, 1ull << b, __ATOMIC_ACQ_REL) & 1ull << b))
            return b;
    }
}

static void scratch_put(int b) { __atomic_and_fetch(&g_scratch_used, ~(1ull << b), __ATOMIC_ACQ_REL); }

/** @brief The space's change hook the tracker installs (vm_change_begin, vm_change_end). */
static const rl_vm_change_hook g_vm_hook;

/** @brief Reserves the scratch pages once (Linux and Android; elsewhere there are none). Not signal safe. */
static void scratch_make(void)
{
#if defined(__linux__)
    if (__atomic_load_n(&g_scratch, __ATOMIC_ACQUIRE))
        return;
    pthread_mutex_lock(&g_lock);
    if (!g_scratch && NVN_VM_HOST_PAGE) {
        void *p = mmap(NULL, (size_t)(NSCRATCH * NVN_VM_HOST_PAGE), PROT_NONE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p != MAP_FAILED)
            __atomic_store_n(&g_scratch, (uint8_t *)p, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_lock);
#endif
}

void nvn_track_pend_hook(nvn_track_land_fn *fn)
{
    scratch_make();
    __atomic_store_n(&g_land, fn, __ATOMIC_RELEASE);
    __atomic_store_n(&NVN_VM_CHANGE_HOOK, &g_vm_hook, __ATOMIC_RELEASE);
}

/** @brief The owner's change function (nvn_track_change_hook), run first in vm_change_begin. */
static nvn_track_change_fn *g_change;

void nvn_track_change_hook(nvn_track_change_fn *fn)
{
    __atomic_store_n(&g_change, fn, __ATOMIC_RELEASE);
    __atomic_store_n(&NVN_VM_CHANGE_HOOK, &g_vm_hook, __ATOMIC_RELEASE);
}

#if defined(__linux__)
#ifndef MREMAP_DONTUNMAP
#define MREMAP_DONTUNMAP 4
#endif
/**
 * @brief Keep the guest address reserved throughout a scratch move. Otherwise a concurrent mmap (including a
 * mirror shadow) can take the hole, and restoring the page makes that allocation alias live guest memory.
 * DONTUNMAP leaves the source mapping in place without its pages: protect it first so a reader faults instead
 * of seeing zeros. Even a pending page can land before its protection pass. An unsupported move uses the
 * caller's no-move path.
 */
static uint8_t *to_scratch(const uint8_t *guest, size_t len, uint8_t *slot, int prot)
{
    if (mprotect((void *)(uintptr_t)guest, len, PROT_NONE) != 0)
        return NULL;
    if (mremap((void *)(uintptr_t)guest, len, len, MREMAP_MAYMOVE | MREMAP_FIXED | MREMAP_DONTUNMAP, slot) != slot) {
        if (prot != PROT_NONE)
            mprotect((void *)(uintptr_t)guest, len, prot);
        return NULL;
    }
    if (mprotect(slot, len, PROT_READ | PROT_WRITE) != 0) {
        mprotect(slot, len, prot);
        mremap(slot, len, len, MREMAP_MAYMOVE | MREMAP_FIXED | MREMAP_DONTUNMAP, guest);
        return NULL;
    }
    return slot;
}
#endif
/** @brief Moves aside so far (move_aside, run_aside): each a remap there and back. */
static uint64_t g_moves;

uint64_t nvn_track_moves(void) { return __atomic_load_n(&g_moves, __ATOMIC_RELAXED); }

/** @brief Moves a pending or read-only page into slot b for a signal-safe write. */
static uint8_t *move_aside(uint64_t page, int b, bool pending)
{
#if defined(__linux__)
    __atomic_add_fetch(&g_moves, 1, __ATOMIC_RELAXED);
    uint64_t hp = NVN_VM_HOST_PAGE;
    uint8_t *slot = g_scratch + (uint64_t)b * hp;
    return to_scratch(NVN_VM_BASE + page, (size_t)hp, slot, pending ? PROT_NONE : PROT_READ);
#else
    (void)page;
    (void)b;
    (void)pending;
    return NULL;
#endif
}

/**
 * @brief Gives the page moved aside to slot b protection prot and moves it back to guest address page, then reserves
 * the slot again (a slot another mapping took meanwhile is dropped). False when the page could not go back.
 */
static bool move_back(uint64_t page, int b, int prot)
{
#if defined(__linux__)
    uint64_t hp = NVN_VM_HOST_PAGE;
    uint8_t *slot = g_scratch + (uint64_t)b * hp;
    mprotect(slot, (size_t)hp, prot);
    if (mremap(slot, (size_t)hp, (size_t)hp, MREMAP_MAYMOVE | MREMAP_FIXED, NVN_VM_BASE + page) != NVN_VM_BASE + page)
        return false;
    if (mmap(slot, (size_t)hp, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0) !=
        slot)
        __atomic_or_fetch(&g_scratch_dead, 1ull << b, __ATOMIC_ACQ_REL);
    return true;
#else
    (void)page;
    (void)b;
    (void)prot;
    return false;
#endif
}

/**
 * @brief Lands the pending units of page k of chunk ck (number c), cause for the owner's counts: under the page's
 * claim, the page is moved aside to a scratch page (so no other thread reads its old bytes or writes it unseen), each
 * unit with a pending piece goes through the owner's landing, the page gets its tracking protection again (read only
 * when armed, else read and write) and goes back, and F_PEND is cleared. Without a scratch page the page is opened
 * in place for the landing (counted). Signal safe. False when the page could not be put back.
 */
static bool land_page(chunk *ck, uint64_t c, uint32_t k, int cause)
{
    uint64_t hp = NVN_VM_HOST_PAGE, page = (c * CHUNK_PAGES + k) * hp, per = hp / NVN_SHADOW_UNIT;
    claim_take(ck, k);
    if (!(__atomic_load_n(&ck->flags[k], __ATOMIC_ACQUIRE) & F_PEND)) {
        claim_drop(ck, k);
        return true;
    }
    int b = scratch_take();
    const uint8_t *work = b >= 0 ? move_aside(page, b, true) : NULL;
    if (!work) {
        if (b >= 0)
            scratch_put(b);
        b = -1;
        __atomic_add_fetch(&g_land_inplace, 1, __ATOMIC_RELAXED);
        nvn_vm_host_access(page, hp, true);
        work = NVN_VM_BASE + page;
    }
    nvn_track_shadow **slots = __atomic_load_n(&ck->shadow, __ATOMIC_ACQUIRE);
    nvn_track_land_fn *land = __atomic_load_n(&g_land, __ATOMIC_ACQUIRE);
    for (uint64_t j = 0; slots && land && j < per; j++) {
        nvn_track_shadow *s = __atomic_load_n(&slots[k * per + j], __ATOMIC_ACQUIRE);
        uint64_t a = page + j * NVN_SHADOW_UNIT;
        if (s && s->pend && __atomic_load_n(&s->pend[(a - s->guest) / NVN_SHADOW_UNIT], __ATOMIC_ACQUIRE))
            land(s, (a - s->guest) / NVN_SHADOW_UNIT, work + j * NVN_SHADOW_UNIT, cause);
    }
    /* The page's protection is put back from F_ON as read now, under its group: a collector's rearm (F_ON set, read
     * only) that falls between the read and the put-back would be undone by a read-write one. */
    prot_hold held = protection_lock(ck, k, k + 1);
    bool on = __atomic_load_n(&ck->flags[k], __ATOMIC_ACQUIRE) & F_ON, ok = true;
    if (b >= 0) {
        ok = move_back(page, b, on ? PROT_READ : PROT_READ | PROT_WRITE);
        scratch_put(b);
    } else if (on) {
        watch_ro(page, hp);
    }
    protection_unlock(held);
    if (__atomic_fetch_and(&ck->flags[k], (uint8_t)~F_PEND, __ATOMIC_SEQ_CST) & F_PEND)
        __atomic_sub_fetch(&g_pend_pages, 1, __ATOMIC_SEQ_CST);
    claim_drop(ck, k);
    return ok;
}

/**
 * @brief Drops the pending units of page k of chunk ck (number c), whose host page is about to go away whole (unmapped
 * or mapped over): under the page's claim each pending piece goes to the owner's landing with no destination (counted
 * as dropped, nothing written) and F_PEND is cleared. The page stays no access until the change remaps it, so no
 * access between reads the old bytes. Signal safe.
 */
static void drop_page(chunk *ck, uint64_t c, uint32_t k)
{
    uint64_t hp = NVN_VM_HOST_PAGE, page = (c * CHUNK_PAGES + k) * hp, per = hp / NVN_SHADOW_UNIT;
    claim_take(ck, k);
    if (!(__atomic_load_n(&ck->flags[k], __ATOMIC_ACQUIRE) & F_PEND)) {
        claim_drop(ck, k);
        return;
    }
    nvn_track_shadow **slots = __atomic_load_n(&ck->shadow, __ATOMIC_ACQUIRE);
    nvn_track_land_fn *land = __atomic_load_n(&g_land, __ATOMIC_ACQUIRE);
    for (uint64_t j = 0; slots && land && j < per; j++) {
        nvn_track_shadow *s = __atomic_load_n(&slots[k * per + j], __ATOMIC_ACQUIRE);
        uint64_t a = page + j * NVN_SHADOW_UNIT;
        if (s && s->pend && __atomic_load_n(&s->pend[(a - s->guest) / NVN_SHADOW_UNIT], __ATOMIC_ACQUIRE))
            land(s, (a - s->guest) / NVN_SHADOW_UNIT, NULL, NVN_LAND_MAP);
    }
    if (__atomic_fetch_and(&ck->flags[k], (uint8_t)~F_PEND, __ATOMIC_SEQ_CST) & F_PEND)
        __atomic_sub_fetch(&g_pend_pages, 1, __ATOMIC_SEQ_CST);
    claim_drop(ck, k);
}

/** @brief The chunk of host page p and its index there, NULL when none was made. */
static chunk *page_chunk(uint64_t p, uint32_t *i)
{
    if (!g_ready || p / CHUNK_PAGES >= g_nchunks)
        return NULL;
    *i = (uint32_t)(p % CHUNK_PAGES);
    return __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
}

/** @brief Lands host page p when it is pending (cause as for land_page). */
static void land_if_pending(uint64_t p, int cause)
{
    uint32_t i;
    chunk *ck = page_chunk(p, &i);
    if (ck && (__atomic_load_n(&ck->flags[i], __ATOMIC_SEQ_CST) & F_PEND))
        land_page(ck, p / CHUNK_PAGES, i, cause);
}

void nvn_track_pend_land(uint64_t addr, uint64_t size, int cause)
{
    if (!g_ready || !size)
        return;
    uint64_t hp = NVN_VM_HOST_PAGE;
    for (uint64_t p = addr / hp, end = (addr + size + hp - 1) / hp; p < end; p++)
        land_if_pending(p, cause);
}

bool nvn_track_write_quiet(uint64_t addr, void (*fn)(const uint8_t *at, void *user), void *user)
{
    uint64_t hp = NVN_VM_HOST_PAGE, p = hp ? addr / hp : 0;
    uint32_t k;
    chunk *ck = hp ? page_chunk(p, &k) : NULL;
    if (!ck || !nvn_vm_host_writable(p * hp))
        return false;
    scratch_make();
    claim_take(ck, k);
    uint8_t fl = __atomic_load_n(&ck->flags[k], __ATOMIC_SEQ_CST);
    if (fl & F_PEND) {
        claim_drop(ck, k);
        return false;
    }
    if (!(fl & F_ON)) {
        fn(NVN_VM_BASE + addr, user);
        claim_drop(ck, k);
        return true;
    }
    /* A fault from here on sees F_PEND and waits for the claim (land_page); one that began opening the page before
     * is waited for, after which the page may be open: written in place then, as it is dirty already. */
    __atomic_or_fetch(&ck->flags[k], F_PEND, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&g_raising, __ATOMIC_SEQ_CST))
        ;
    bool ok = true;
    if (!(__atomic_load_n(&ck->flags[k], __ATOMIC_SEQ_CST) & F_ON)) {
        fn(NVN_VM_BASE + addr, user);
    } else {
        int b = scratch_take();
        const uint8_t *work = b >= 0 ? move_aside(p * hp, b, false) : NULL;
        if (!work) {
            if (b >= 0)
                scratch_put(b);
            ok = false;
        } else {
            fn(work + addr % hp, user);
            put_stamp(ck, k, __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL));
            ok = move_back(p * hp, b, PROT_READ);
            scratch_put(b);
        }
    }
    __atomic_and_fetch(&ck->flags[k], (uint8_t)~F_PEND, __ATOMIC_SEQ_CST);
    claim_drop(ck, k);
    return ok;
}

/** @brief Host pages of the run scratch (nvn_track_write_quiet_range moves a run of armed pages there at once). */
#define RUN_SCRATCH 72u
#if defined(__linux__)
static uint8_t *g_run_scratch;
static bool g_run_dead;
#endif
static pthread_mutex_t g_run_mu = PTHREAD_MUTEX_INITIALIZER;

/**
 * @brief Moves the n host pages at guest address page to the run scratch and makes them writable there; NULL when
 * they cannot be moved (they span two mappings, or no scratch). Under g_run_mu.
 */
static uint8_t *run_aside(uint64_t page, uint64_t n)
{
#if defined(__linux__)
    uint64_t hp = NVN_VM_HOST_PAGE, len = n * hp;
    if (g_run_dead || n > RUN_SCRATCH)
        return NULL;
    if (!g_run_scratch) {
        void *p = mmap(NULL, (size_t)(RUN_SCRATCH * hp), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED)
            return NULL;
        g_run_scratch = p;
    }
    __atomic_add_fetch(&g_moves, 1, __ATOMIC_RELAXED);
    return to_scratch(NVN_VM_BASE + page, (size_t)len, g_run_scratch, PROT_READ);
#else
    (void)page;
    (void)n;
    return NULL;
#endif
}

/** @brief Puts the n pages run_aside moved back read only, and reserves the scratch again. Under g_run_mu. */
static bool run_back(uint64_t page, uint64_t n)
{
#if defined(__linux__)
    uint64_t hp = NVN_VM_HOST_PAGE, len = n * hp;
    mprotect(g_run_scratch, (size_t)len, PROT_READ);
    if (mremap(g_run_scratch, (size_t)len, (size_t)len, MREMAP_MAYMOVE | MREMAP_FIXED, NVN_VM_BASE + page) !=
        NVN_VM_BASE + page)
        return false;
    if (mmap(g_run_scratch, (size_t)len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE,
             -1, 0) != g_run_scratch)
        g_run_dead = true;
    return true;
#else
    (void)page;
    (void)n;
    return false;
#endif
}

bool nvn_track_write_quiet_range(uint64_t addr, uint64_t size,
                                 void (*fn)(const uint8_t *dst, uint64_t guest, uint64_t n, void *user), void *user)
{
    uint64_t hp = NVN_VM_HOST_PAGE;
    if (!hp || !size)
        return false;
    uint64_t p0 = addr / hp, p1 = (addr + size + hp - 1) / hp, end = addr + size;
    if (p1 - p0 > RUN_SCRATCH || p0 / CHUNK_PAGES != (p1 - 1) / CHUNK_PAGES)
        return false;
    uint32_t k0;
    chunk *ck = page_chunk(p0, &k0);
    if (!ck)
        return false;
    uint32_t k1 = k0 + (uint32_t)(p1 - p0);
    scratch_make();
    pthread_mutex_lock(&g_run_mu);
    for (uint32_t k = k0; k < k1; k++)
        claim_take(ck, k);
    bool pend = false, on = false;
    for (uint32_t k = k0; k < k1; k++) {
        uint8_t fl = __atomic_load_n(&ck->flags[k], __ATOMIC_SEQ_CST);
        pend |= (fl & F_PEND) || !nvn_vm_host_writable((p0 + (k - k0)) * hp);
        on |= (fl & F_ON) != 0;
    }
    if (pend) {
        for (uint32_t k = k0; k < k1; k++)
            claim_drop(ck, k);
        pthread_mutex_unlock(&g_run_mu);
        return false;
    }
    /* As nvn_track_write_quiet for each page: a fault from here on waits for the claims. */
    if (on) {
        for (uint32_t k = k0; k < k1; k++)
            __atomic_or_fetch(&ck->flags[k], F_PEND, __ATOMIC_SEQ_CST);
        while (__atomic_load_n(&g_raising, __ATOMIC_SEQ_CST))
            ;
    }
    bool ok = true;
    for (uint32_t k = k0; k < k1;) {
        bool armed = __atomic_load_n(&ck->flags[k], __ATOMIC_SEQ_CST) & F_ON;
        uint32_t e = k + 1;
        while (e < k1 && !!(__atomic_load_n(&ck->flags[e], __ATOMIC_SEQ_CST) & F_ON) == armed)
            e++;
        uint64_t page = (p0 + (k - k0)) * hp, lo = page > addr ? page : addr;
        uint64_t hi = (p0 + (e - k0)) * hp < end ? (p0 + (e - k0)) * hp : end;
        const uint8_t *work = armed ? run_aside(page, e - k) : NVN_VM_BASE + page;
        if (work) {
            fn(work + (lo - page), lo, hi - lo, user);
            if (armed) {
                uint64_t stamp = __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL);
                for (uint32_t j = k; j < e; j++)
                    put_stamp(ck, j, stamp);
                ok = run_back(page, e - k) && ok;
            }
        } else {
            /* the run spans two mappings: a page at a time */
            for (uint32_t j = k; j < e && ok; j++) {
                uint64_t pg = (p0 + (j - k0)) * hp, a = pg > lo ? pg : lo, b = pg + hp < hi ? pg + hp : hi;
                int sb = scratch_take();
                uint8_t *w = sb >= 0 ? move_aside(pg, sb, false) : NULL;
                if (!w) {
                    if (sb >= 0)
                        scratch_put(sb);
                    ok = false;
                    break;
                }
                fn(w + (a - pg), a, b - a, user);
                put_stamp(ck, j, __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL));
                ok = move_back(pg, sb, PROT_READ);
                scratch_put(sb);
            }
        }
        k = e;
    }
    for (uint32_t k = k0; k < k1; k++) {
        if (on)
            __atomic_and_fetch(&ck->flags[k], (uint8_t)~F_PEND, __ATOMIC_SEQ_CST);
        claim_drop(ck, k);
    }
    pthread_mutex_unlock(&g_run_mu);
    return ok;
}

bool nvn_track_pend_any(uint64_t addr, uint64_t size)
{
    if (!g_ready || !size)
        return false;
    uint64_t hp = NVN_VM_HOST_PAGE;
    for (uint64_t p = addr / hp, end = (addr + size + hp - 1) / hp; p < end; p++) {
        uint32_t i;
        chunk *ck = page_chunk(p, &i);
        if (ck && (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_PEND))
            return true;
    }
    return false;
}

bool nvn_track_pend_claim(uint64_t addr)
{
    uint32_t i;
    chunk *ck = page_chunk(addr / NVN_VM_HOST_PAGE, &i);
    if (!ck)
        return false;
    claim_take(ck, i);
    return true;
}

void nvn_track_pend_release(uint64_t addr, bool pend)
{
    uint32_t i;
    chunk *ck = page_chunk(addr / NVN_VM_HOST_PAGE, &i);
    if (!ck)
        return;
    if (pend && !(__atomic_fetch_or(&ck->flags[i], F_PEND, __ATOMIC_SEQ_CST) & F_PEND)) {
        ck->pend_protected[i] = false;
        __atomic_add_fetch(&g_pend_pages, 1, __ATOMIC_SEQ_CST);
    }
    claim_drop(ck, i);
}

/**
 * @brief The space's change hook, before a change (rl_vm_change_hook.begin): inside a raise (so a page made pending
 * meanwhile is made no access only after the change), each pending page the range touches lands, but one whose host
 * page the change takes away whole (content not RL_VM_KEEP) has its pieces dropped: the guest can no longer read
 * those bytes, and a page mapped there anew must not take them. A host page the range covers only in part keeps its
 * other bytes, so it lands. One atomic look when no page is pending. Signal safe. The owner's change function runs
 * first, outside the raise: a readback it lands there may make pages pending, which then land here.
 */
static void vm_change_begin(uint64_t addr, uint64_t size, int content)
{
    nvn_untile_note_page_change(addr, size, content);
    nvn_track_change_fn *fn = __atomic_load_n(&g_change, __ATOMIC_ACQUIRE);
    if (fn)
        fn(addr, size, content);
    raise_enter();
    if (!__atomic_load_n(&g_pend_pages, __ATOMIC_SEQ_CST) || !g_ready || !size)
        return;
    if (__atomic_load_n(&g_skip_land, __ATOMIC_ACQUIRE)) {
        if (nvn_track_pend_any(addr, size))
            __atomic_add_fetch(&g_map_unlanded, 1, __ATOMIC_RELAXED);
        return;
    }
    uint64_t hp = NVN_VM_HOST_PAGE;
    for (uint64_t p = addr / hp, end = (addr + size + hp - 1) / hp; p < end; p++) {
        uint32_t i;
        chunk *ck = page_chunk(p, &i);
        if (!ck || !(__atomic_load_n(&ck->flags[i], __ATOMIC_SEQ_CST) & F_PEND))
            continue;
        if (content != RL_VM_KEEP && p * hp >= addr && (p + 1) * hp <= addr + size)
            drop_page(ck, p / CHUNK_PAGES, i);
        else
            land_page(ck, p / CHUNK_PAGES, i, NVN_LAND_MAP);
    }
}

/** @brief The space's change hook, after the change: the raise ends. */
static void vm_change_end(void) { raise_leave(); }

static const rl_vm_change_hook g_vm_hook = { vm_change_begin, vm_change_end };

uint64_t nvn_track_pend_map_unlanded(void) { return __atomic_load_n(&g_map_unlanded, __ATOMIC_RELAXED); }

/** @brief Protection changes nvn_track_pend_protect made (nvn_track_pend_protects; a measurement). */
static uint64_t g_pend_protects;

uint64_t nvn_track_pend_protects(void) { return __atomic_load_n(&g_pend_protects, __ATOMIC_RELAXED); }

void nvn_track_pend_protect(uint64_t addr, uint64_t size)
{
    if (!g_ready || !size)
        return;
    /* F_PEND is set on every page first (nvn_track_pend_release): a raise that starts from here sees it, and one
     * that started before is waited for, so none makes the page accessible after it is made no access. */
    while (__atomic_load_n(&g_raising, __ATOMIC_SEQ_CST))
        ;
    /* One protection change per run of pending pages in a chunk, not per page: each change is a system call with a
     * TLB shootdown, and a readback's pages come in runs. The run's claims are taken in ascending order, as
     * nvn_track_write_quiet_range takes them, and held through its change, as one page's was. */
    uint64_t hp = NVN_VM_HOST_PAGE;
    chunk *rck = NULL;
    uint32_t r0 = 0, rn = 0;
    uint64_t rp = 0;
    bool needs_protection = false;
    for (uint64_t p = addr / hp, end = (addr + size + hp - 1) / hp;; p++) {
        uint32_t i = 0;
        chunk *ck = p < end ? page_chunk(p, &i) : NULL;
        if (ck)
            claim_take(ck, i);
        uint8_t flags = ck ? __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) : 0;
        bool pend = flags & F_PEND;
        if (rn && (!pend || ck != rck || i != r0 + rn)) {
            if (needs_protection) {
                __atomic_add_fetch(&g_pend_protects, 1, __ATOMIC_RELAXED);
                bool ok = nvn_vm_host_access(rp * hp, rn * hp, false) == 0;
                for (uint32_t j = 0; j < rn; j++)
                    rck->pend_protected[r0 + j] = ok || nvn_vm_host_access((rp + j) * hp, hp, false) == 0;
                needs_protection = false;
            }
            for (uint32_t j = 0; j < rn; j++)
                claim_drop(rck, r0 + j);
            rn = 0;
        }
        if (pend) {
            if (!rn) {
                rck = ck;
                r0 = i;
                rp = p;
            }
            needs_protection |= !ck->pend_protected[i] || (flags & F_EXACT) ||
                                __atomic_load_n(&ck->imp, __ATOMIC_ACQUIRE);
            rn++;
        } else if (ck) {
            claim_drop(ck, i);
        }
        if (p >= end)
            break;
    }
}

uint64_t nvn_track_pend_probe(uint64_t *pending)
{
    *pending = 0;
    uint64_t open = 0;
    if (!g_ready)
        return 0;
#if defined(__linux__)
    uint64_t hp = NVN_VM_HOST_PAGE;
    pid_t self = getpid();
    for (uint64_t c = 0; c < g_nchunks; c++) {
        chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
        for (uint32_t i = 0; ck && i < CHUNK_PAGES; i++) {
            if (!(__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_PEND) ||
                __atomic_load_n(&ck->claim[i], __ATOMIC_ACQUIRE))
                continue;
            (*pending)++;
            uint8_t byte;
            struct iovec local = { &byte, 1 }, remote = { (void *)(uintptr_t)(NVN_VM_BASE + (c * CHUNK_PAGES + i) * hp), 1 };
            /* fails on a no-access page without a fault: a read that succeeds would have seen the old bytes */
            if (process_vm_readv(self, &local, 1, &remote, 1, 0) == 1 &&
                (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_PEND))
                open++;
        }
    }
#endif
    return open;
}

uint64_t nvn_track_pend_inplace(void) { return __atomic_load_n(&g_land_inplace, __ATOMIC_RELAXED); }

bool nvn_track_dirty_before(uint64_t addr, uint64_t size, uint64_t stamp)
{
    if (!g_ready || !size)
        return false;
    uint64_t hp = NVN_VM_HOST_PAGE;
    for (uint64_t p = addr / hp, end = (addr + size + hp - 1) / hp; p < end; p++) {
        uint32_t i;
        chunk *ck = page_chunk(p, &i);
        uint8_t fl = ck ? __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) : 0;
        if ((fl & F_MIRROR) && (fl & F_DIRTY) && __atomic_load_n(&ck->dstamp[i], __ATOMIC_ACQUIRE) <= stamp)
            return true;
    }
    return false;
}

/** @brief Marks page i of ck dirty for the collector, at stamp. */
/** @brief Mirror pages made dirty, by who made them (nvn_track_dirty_causes; a measurement). */
static uint64_t g_dirty_by[6];

uint64_t nvn_track_dirty_cause(int i) { return __atomic_load_n(&g_dirty_by[i], __ATOMIC_RELAXED); }

static void set_dirty_by(chunk *ck, uint32_t i, uint64_t stamp, int cause)
{
    if (__atomic_load_n(&ck->flags[i], __ATOMIC_RELAXED) & F_MIRROR)
        __atomic_add_fetch(&g_dirty_by[cause], 1, __ATOMIC_RELAXED);
    __atomic_store_n(&ck->dstamp[i], stamp, __ATOMIC_RELEASE);
    __atomic_or_fetch(&ck->flags[i], F_DIRTY, __ATOMIC_RELEASE);
    __atomic_store_n(&ck->dirty, 1, __ATOMIC_RELEASE);
}

static void stack_added(uint64_t lo, uint64_t hi);

/** @brief A test's choice for nvn_track_add_marks (0: fault tracking as nvn_track_add; -1: marks where kept). */
static int g_marks_force = -1;

void nvn_track_marks_force(int on) { g_marks_force = on; }

/** @brief Whether nvn_track_add_marks tracks by marks: the guest space keeps them and no test forced faults. */
static bool marks_on(void) { return g_marks_force != 0 && nvn_dirty_on(); }

/** @brief debug.check_marks as read when the tracker was made ready, and a test's choice over it (-1: none). */
static bool g_check_setting;
static int g_check_force = -1;

static bool check_on(void) { return g_check_force < 0 ? g_check_setting : g_check_force != 0; }

/**
 * @brief Whether the collector arms a tracked page with flags fl: a page tracked by marks only when an exact watch
 * needs its faults (nvn_watch_cpu_after; the collector armed it before marks) or as the marks check's observer.
 */
static bool arms(uint8_t fl) { return !(fl & F_MARK) || (fl & F_EXACT) || check_on(); }

/**
 * @brief The marks check (debug.check_marks): faults on armed pages tracked by marks, noted by the fault hook (the
 * guest page, the collection count then, and the host code that wrote), in a ring the collector reads under the
 * harvest lock. Entries whose page was taken by no collection from theirs on, two collections later, are unmarked
 * writes, counted per site (up to CHECK_SITES sites, each logged once).
 */
#define CHECK_RING 4096u
#define CHECK_SITES 64u
static struct {
    uint64_t page[CHECK_RING], gen[CHECK_RING], seq[CHECK_RING];
    uintptr_t pc[CHECK_RING], ret[CHECK_RING], fpr[CHECK_RING];
    uint8_t layer[CHECK_RING];
    uint64_t head, tail, lost, checked, unmarked;
    struct {
        uintptr_t pc, ret, fpr;
        uint8_t layer;
        uint64_t n;
    } site[CHECK_SITES];
    uint32_t nsites;
} g_chk;
/** @brief Collections that took marks so far (harvest), the harvest's lock, and the seqlock nvn_track_page_dirty reads. */
static uint32_t g_hgen;
static pthread_mutex_t g_harvest_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_hseq;
/** @brief Harvests run, and tracked pages they found written. */
static uint64_t g_harvests, g_harvest_pages;
/** @brief Guest synchronization points (nvn_watch_guest_sync), the one the last watch collection followed, and the
 * watch collections made (nvn_watch_sync_harvests). */
static uint64_t g_sync_gen = 1, g_sync_seen, g_sync_harvests;

void nvn_watch_guest_sync(void) { __atomic_add_fetch(&g_sync_gen, 1, __ATOMIC_ACQ_REL); }

uint64_t nvn_watch_sync_harvests(void) { return __atomic_load_n(&g_sync_harvests, __ATOMIC_RELAXED); }

/** @brief Collect after a guest synchronization point. The stamp and log check map changes separately. */
static void harvest_for_watch(void)
{
    uint64_t gen = __atomic_load_n(&g_sync_gen, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_sync_seen, __ATOMIC_ACQUIRE) == gen)
        return;
    harvest();
    __atomic_add_fetch(&g_sync_harvests, 1, __ATOMIC_RELAXED);
    /* Only a completed collection covers this generation. A concurrent guest sync still needs its own collection. */
    __atomic_store_n(&g_sync_seen, gen, __ATOMIC_RELEASE);
}

/** @brief Notes a fault on armed page `page` tracked by marks for the check. Signal safe. */
static void check_note(uint64_t page, const rl_fault *f, uint8_t layer)
{
    uint64_t at = __atomic_load_n(&g_chk.head, __ATOMIC_ACQUIRE);
    do {
        if (at - __atomic_load_n(&g_chk.tail, __ATOMIC_ACQUIRE) >= CHECK_RING) {
            __atomic_add_fetch(&g_chk.lost, 1, __ATOMIC_RELAXED);
            return;
        }
    } while (!__atomic_compare_exchange_n(&g_chk.head, &at, at + 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    uint32_t k = (uint32_t)(at % CHECK_RING);
    g_chk.page[k] = page;
    g_chk.gen[k] = __atomic_load_n(&g_hgen, __ATOMIC_ACQUIRE);
    g_chk.pc[k] = f->host_pc;
    g_chk.ret[k] = f->host_ret;
    g_chk.fpr[k] = f->host_fp_ret;
    g_chk.layer[k] = layer;
    __atomic_store_n(&g_chk.seq[k], at + 1, __ATOMIC_RELEASE);
}

/** @brief Host code address a as module+offset (and its symbol when exported), for the check's log. */
static void code_name(uintptr_t a, char *buf, size_t n)
{
#if defined(__linux__) || defined(__ANDROID__) || defined(__APPLE__)
    Dl_info di;
    if (a && dladdr((void *)a, &di) && di.dli_fname) {
        const char *base = strrchr(di.dli_fname, '/');
        snprintf(buf, n, "%s+0x%llx%s%s", base ? base + 1 : di.dli_fname,
                 (unsigned long long)(a - (uintptr_t)di.dli_fbase), di.dli_sname ? " " : "",
                 di.dli_sname ? di.dli_sname : "");
        return;
    }
#endif
    snprintf(buf, n, "0x%llx", (unsigned long long)a);
}

/** @brief Counts the unmarked write of ring entry k at its site, logging a site's first (harvest lock held). */
static void check_unmarked(uint32_t k)
{
    g_chk.unmarked++;
    for (uint32_t s = 0; s < g_chk.nsites; s++)
        if (g_chk.site[s].pc == g_chk.pc[k] && g_chk.site[s].ret == g_chk.ret[k] && g_chk.site[s].fpr == g_chk.fpr[k] &&
            g_chk.site[s].layer == g_chk.layer[k]) {
            g_chk.site[s].n++;
            return;
        }
    char a[160], b[160], c[160];
    code_name(g_chk.pc[k], a, sizeof a);
    code_name(g_chk.ret[k], b, sizeof b);
    code_name(g_chk.fpr[k], c, sizeof c);
    rl_log(RL_LOG_WARN, "nvn",
           "write marks check: unmarked write by %s to tracked page 0x%llx, at %s (return %s, caller %s)",
           g_chk.layer[k] ? "the layer" : "a guest thread", (unsigned long long)(g_chk.page[k] * NVN_VM_HOST_PAGE), a,
           b, c);
    if (g_chk.nsites < CHECK_SITES) {
        g_chk.site[g_chk.nsites].pc = g_chk.pc[k];
        g_chk.site[g_chk.nsites].ret = g_chk.ret[k];
        g_chk.site[g_chk.nsites].fpr = g_chk.fpr[k];
        g_chk.site[g_chk.nsites].layer = g_chk.layer[k];
        g_chk.site[g_chk.nsites++].n = 1;
    }
}

/**
 * @brief Checks the noted faults of collections up to h - 2 (harvest lock held, after collection h took its marks): the
 * write that faulted at collection f lands its mark after the fault, so collection f or f + 1 takes it.
 */
static void check_resolve(uint32_t h)
{
    uint64_t head = __atomic_load_n(&g_chk.head, __ATOMIC_ACQUIRE);
    for (; g_chk.tail < head; g_chk.tail++) {
        uint32_t k = (uint32_t)(g_chk.tail % CHECK_RING);
        if (__atomic_load_n(&g_chk.seq[k], __ATOMIC_ACQUIRE) != g_chk.tail + 1 || g_chk.gen[k] + 2 > h)
            break;
        uint64_t p = g_chk.page[k];
        uint32_t i;
        chunk *ck = page_chunk(p, &i);
        uint32_t *mg = ck ? __atomic_load_n(&ck->mgen, __ATOMIC_ACQUIRE) : NULL;
        g_chk.checked++;
        if (mg && __atomic_load_n(&mg[i], __ATOMIC_ACQUIRE) < g_chk.gen[k] + 1)
            check_unmarked(k);
        __atomic_store_n(&g_chk.seq[k], 0, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_chk.tail, g_chk.tail, __ATOMIC_RELEASE);
}

/**
 * @brief Takes the write marks of every chunk that has pages tracked by marks, dirties those of its pages
 * (F_MIRROR | F_MARK) for the collector, and makes the bytes those marks stand for visible (rl_dirty_sync). Pages the
 * fault hook tracks keep their faults: a mark on them is not counted, so their stamps keep their order. Under the
 * marks check, it records which pages it took and checks the faults noted.
 */
/**
 * @brief Takes the write marks of guest [lo, hi) (harvest lock held) and applies each page's: an armed watch over an
 * imported page (nvn_watch_import) is found written, as a fault would have found it (imp_hit; layer: the write was the
 * layer's own); a page a capture tracks by marks is dirtied. Returns the tracked pages dirtied.
 */
static uint64_t take_span(uint64_t lo, uint64_t hi, uint32_t h, uint64_t stamp, bool layer)
{
    uint64_t hp = NVN_VM_HOST_PAGE, pages = 0;
    rl_dirty_run runs[256];
    for (uint64_t at = lo; at < hi;) {
        uint64_t next = hi;
        size_t n = nvn_dirty_take(at, hi, runs, sizeof runs / sizeof runs[0], &next);
        for (size_t r = 0; r < n; r++) {
            uint64_t p = runs[r].addr / hp, e = (runs[r].addr + runs[r].size - 1) / hp;
            for (; p <= e; p++) {
                uint64_t c = p / CHUNK_PAGES;
                chunk *ck = c < g_nchunks ? __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE) : NULL;
                if (!ck)
                    continue;
                uint32_t i = (uint32_t)(p - c * CHUNK_PAGES);
                uint32_t *use = __atomic_load_n(&ck->use, __ATOMIC_ACQUIRE), *mg = __atomic_load_n(&ck->mgen, __ATOMIC_ACQUIRE);
                if (mg)
                    __atomic_store_n(&mg[i], h + 1, __ATOMIC_RELEASE);
                uint8_t fl = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE);
                if ((fl & F_ON) && imp_of(ck, i))
                    imp_hit(ck, c, i, layer);
                if ((fl & (F_MIRROR | F_MARK)) != (F_MIRROR | F_MARK))
                    continue;
                set_dirty_by(ck, i, stamp, 0);
                pages++;
                if (use) {
                    __atomic_add_fetch(&use[i], 1, __ATOMIC_RELAXED);
                    __atomic_add_fetch(&use[CHUNK_PAGES + i], 1, __ATOMIC_RELAXED);
                }
            }
        }
        if (next <= at)
            break;
        at = next;
    }
    return pages;
}

/**
 * @brief take_span over [lo, hi) alone, under the harvest lock, with the marks' bytes made visible: what a watch over
 * imported pages runs before it answers or starts, so a store made before the call is placed before it.
 */
static void harvest_range(uint64_t lo, uint64_t hi, bool layer)
{
    if (!g_ready || !nvn_dirty_on() || hi <= lo)
        return;
    pthread_mutex_lock(&g_harvest_mu);
    __atomic_add_fetch(&g_hseq, 1, __ATOMIC_SEQ_CST);
    uint64_t pages = take_span(lo, hi, g_hgen, __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE) + 1, layer);
    rl_dirty_sync();
    if (pages)
        __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
    g_harvest_pages += pages;
    __atomic_add_fetch(&g_hseq, 1, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&g_harvest_mu);
}

static void harvest(void)
{
    if (!g_ready || !nvn_dirty_on())
        return;
    uint64_t hp = NVN_VM_HOST_PAGE, span = CHUNK_PAGES * hp;
    pthread_mutex_lock(&g_harvest_mu);
    __atomic_add_fetch(&g_hseq, 1, __ATOMIC_SEQ_CST);
    uint32_t h = g_hgen;
    uint64_t stamp = __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE) + 1, pages = 0;
    for (uint64_t c = 0; c < g_nchunks; c++) {
        chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
        if (!ck || !__atomic_load_n(&ck->marked, __ATOMIC_ACQUIRE))
            continue;
        pages += take_span(c * span, (c + 1) * span, h, stamp, false);
    }
    rl_dirty_sync();
    if (pages)
        __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
    g_harvest_pages += pages;
    g_harvests++;
    if (check_on())
        check_resolve(h);
    if (check_on() && __atomic_load_n(&g_imp_pages, __ATOMIC_RELAXED) && g_harvests % 1000 == 0)
        rl_log(RL_LOG_INFO, "nvn",
               "write marks check: %llu faults checked, %llu unmarked writes, %llu lost to a full ring (%llu imported "
               "pages watched by marks, %llu takes)",
               (unsigned long long)g_chk.checked, (unsigned long long)g_chk.unmarked,
               (unsigned long long)__atomic_load_n(&g_chk.lost, __ATOMIC_RELAXED),
               (unsigned long long)__atomic_load_n(&g_imp_pages, __ATOMIC_RELAXED), (unsigned long long)g_harvests);
    __atomic_store_n(&g_hgen, h + 1, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_hseq, 1, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&g_harvest_mu);
}

void nvn_track_mark_stats(uint64_t out[2])
{
    pthread_mutex_lock(&g_harvest_mu);
    out[0] = g_harvests;
    out[1] = g_harvest_pages;
    pthread_mutex_unlock(&g_harvest_mu);
}

void nvn_track_check_counts(uint64_t out[3])
{
    pthread_mutex_lock(&g_harvest_mu);
    out[0] = g_chk.checked;
    out[1] = g_chk.unmarked;
    out[2] = __atomic_load_n(&g_chk.lost, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&g_harvest_mu);
}

/**
 * @brief Gives each unit of host page k of chunk c (ck) that a shadow covers and that has no copy its copy of the
 * page's bytes now (nvn_track_shadow); waits for a unit another thread is copying. Signal safe: atomics and memcpy.
 */
static void shadow_page(chunk *ck, uint64_t c, uint32_t k)
{
    __atomic_add_fetch(&g_shadow_busy, 1, __ATOMIC_SEQ_CST);
    nvn_track_shadow **slots = __atomic_load_n(&ck->shadow, __ATOMIC_SEQ_CST);
    uint64_t hp = NVN_VM_HOST_PAGE, per = hp / NVN_SHADOW_UNIT, page = (c * CHUNK_PAGES + k) * hp;
    for (uint64_t j = 0; slots && j < per; j++) {
        nvn_track_shadow *s = __atomic_load_n(&slots[k * per + j], __ATOMIC_SEQ_CST);
        if (!s)
            continue;
        uint64_t a = page + j * NVN_SHADOW_UNIT, off = a - s->guest, n = s->size - off;
        uint8_t *st = &s->state[off / NVN_SHADOW_UNIT], want = NVN_SHADOW_NONE;
        if (__atomic_compare_exchange_n(st, &want, NVN_SHADOW_BUSY, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            memcpy(s->bytes + off, NVN_VM_BASE + a, n < NVN_SHADOW_UNIT ? n : NVN_SHADOW_UNIT);
            __atomic_add_fetch(&s->held, NVN_SHADOW_UNIT, __ATOMIC_RELAXED);
            __atomic_store_n(st, NVN_SHADOW_HELD, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_shadow_copies, 1, __ATOMIC_RELAXED);
            continue;
        }
        while (__atomic_load_n(st, __ATOMIC_ACQUIRE) == NVN_SHADOW_BUSY)
            ;
    }
    __atomic_sub_fetch(&g_shadow_busy, 1, __ATOMIC_SEQ_CST);
}

/** @brief Records a guest CPU fault at offset off of page i (signal safe: atomics only), before the page's cpu stamp is raised. */
static void cpu_hist_add(chunk *ck, uint32_t i, uint64_t off, uint64_t stamp)
{
    uint32_t slot = __atomic_fetch_add(&ck->hcount[i], 1, __ATOMIC_ACQ_REL) % CPU_HIST;
    __atomic_store_n(&ck->hoff[i][slot], (uint32_t)off, __ATOMIC_RELAXED);
    __atomic_store_n(&ck->hstamp[i][slot], stamp, __ATOMIC_RELEASE);
}

/**
 * @brief Whether the guest CPU wrote bytes [lo, hi) of page p (in the page) after since: a fault that began inside
 * them. A fault outside them is a neighbour's and does not count. When every remembered fault is after since, older
 * ones may have been forgotten, and the answer is yes: the bytes cannot be told from a write.
 */
static bool cpu_hist_hits(const chunk *ck, uint32_t i, uint64_t lo, uint64_t hi, uint64_t since)
{
    uint32_t after = 0;
    for (uint32_t k = 0; k < CPU_HIST; k++) {
        if (__atomic_load_n(&ck->hstamp[i][k], __ATOMIC_ACQUIRE) <= since)
            continue;
        after++;
        uint64_t off = __atomic_load_n(&ck->hoff[i][k], __ATOMIC_RELAXED);
        if (off >= lo && off < hi)
            return true;
    }
    return after == CPU_HIST;
}

static bool fault_hook(const rl_fault *f)
{
    uint64_t hp = NVN_VM_HOST_PAGE, page = f->guest_addr / hp;
    uint64_t c = page / CHUNK_PAGES;
    if (c >= g_nchunks)
        return false;
    chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
    if (!ck)
        return false;
    uint32_t i = (uint32_t)(page % CHUNK_PAGES);
    uint8_t fl = __atomic_load_n(&ck->flags[i], __ATOMIC_SEQ_CST);
    int cause = f->access == RL_FAULT_ACCESS_READ    ? NVN_LAND_READ
                : f->access == RL_FAULT_ACCESS_WRITE ? NVN_LAND_WRITE
                                                     : NVN_LAND_FAULT;
    /* GPU bytes not yet in guest memory: they land first; the access then runs again (a write on an armed page
     * faults once more and takes the path below) */
    if (fl & F_PEND)
        return land_page(ck, c, i, cause);
    if (!(fl & F_EVER) || !nvn_vm_host_writable(page * hp))
        return false;
    raise_enter();
    if (__atomic_load_n(&ck->flags[i], __ATOMIC_SEQ_CST) & F_PEND) {
        raise_leave();
        return land_page(ck, c, i, cause);
    }
    uint32_t lo = i & ~(GROUP_PAGES - 1), hi = lo + GROUP_PAGES;
    uint64_t stamp = __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL);
    /* the layer's own write (a mirror readback), or on a device that runs on the host CPU the device's (device_write),
     * is not a guest CPU write */
    bool device = device_write(f), layer = t_internal || device;
    if ((fl & F_ON) && ((fl & F_MARK) || imp_of(ck, i)) && !device && check_on())
        check_note(page, f, t_internal);
    if (!layer) {
        if (f->access == RL_FAULT_ACCESS_WRITE)
            nvn_indirect_write(f->guest_addr, 1, NVN_IND_CPU);
        cpu_hist_add(ck, i, f->guest_addr % hp, stamp);
        raise_max(&ck->gcpu[i / STAMP_GROUP], stamp);
        __atomic_store_n(&ck->cpu[i], stamp, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cpu_last, stamp, __ATOMIC_RELEASE);
    } else if ((fl & F_EXACT) && (fl & F_ON)) {
        /* it opened an exactly watched page, which must be armed again before the next CPU write into it can be
         * seen: noted for nvn_watch_rearm_layer_opened */
        __atomic_store_n(&ck->lopen[i], stamp, __ATOMIC_RELEASE);
        uint64_t at = __atomic_fetch_add(&g_ring.head, 1, __ATOMIC_ACQ_REL);
        if (at - __atomic_load_n(&g_ring.tail, __ATOMIC_ACQUIRE) < RING) {
            __atomic_store_n(&g_ring.page[at % RING], page + 1, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&g_ring.overflow, true, __ATOMIC_RELEASE);
            __atomic_store_n(&g_ring.page[at % RING], 0, __ATOMIC_RELEASE);
        }
    }
    prot_hold held = protection_lock(ck, lo, hi);
    bool open[GROUP_PAGES], single = track_page();
    uint32_t *use = __atomic_load_n(&ck->use, __ATOMIC_ACQUIRE);
    for (uint32_t k = lo; k < hi; k++) {
        open[k - lo] = k == i;
        uint8_t fk = __atomic_load_n(&ck->flags[k], __ATOMIC_SEQ_CST);
        /* a pending page of the group stays no access: its own access lands it */
        if (!(fk & F_ON) || (fk & F_PEND) || (k != i && (fk & F_EXACT)))
            continue;
        /* a page a capture tracks stays armed until it is written itself, so a take copies
         * the pages written, not the group a fault opened (93% of a take's pages were unchanged, cd1) */
        if (single && k != i && (fk & F_MIRROR))
            continue;
        /* before the page is dirtied and opened: its bytes are still the ones last uploaded */
        if (fk & F_MIRROR)
            shadow_page(ck, c, k);
        put_cstamp(ck, k, stamp);
        /* a page tracked by marks is found written from its marks, and an open page loses none */
        if ((__atomic_load_n(&ck->flags[k], __ATOMIC_ACQUIRE) & (F_MIRROR | F_MARK)) == F_MIRROR) {
            set_dirty_by(ck, k, stamp, 1);
            __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
        }
        __atomic_and_fetch(&ck->flags[k], (uint8_t)~F_ON, __ATOMIC_RELEASE);
        open[k - lo] = true;
        if (use && (fk & F_MIRROR))
            __atomic_add_fetch(&use[CHUNK_PAGES + k], 1, __ATOMIC_RELAXED);
    }
    if (use)
        __atomic_add_fetch(&use[i], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_faults, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_fault_kind[2 * !!(fl & F_EXACT) + !!(fl & F_MIRROR)], 1, __ATOMIC_RELAXED);
    log_range(((uint64_t)c * CHUNK_PAGES + lo) * hp, ((uint64_t)c * CHUNK_PAGES + hi) * hp);
    bool ok = true;
    for (uint32_t k = lo; k < hi;) {
        if (!open[k - lo]) {
            k++;
            continue;
        }
        uint32_t e = k;
        while (e < hi && open[e - lo])
            e++;
        if (fault_window_hook)
            fault_window_hook(NVN_WINDOW_OPEN);
        ok = nvn_vm_host_access(((uint64_t)c * CHUNK_PAGES + k) * hp, (uint64_t)(e - k) * hp, true) == 0 && ok;
        k = e;
    }
    protection_unlock(held);
    raise_leave();
    return ok;
}

/** @brief Watched imported pages found written from their marks (imp_hit), by guest stores and by the layer. */
static uint64_t g_imp_hits[2];

/**
 * @brief Armed page i of chunk c (ck), which a live import covers, was written (its mark was taken): what the fault
 * hook does for a write to an armed page, for this page alone. The write's offset in the page is not known, so every
 * remembered CPU write of the page is this one (cpu_hist_hits then counts it for any bytes of the page).
 */
static void imp_hit(chunk *ck, uint64_t c, uint32_t i, bool layer)
{
    uint8_t fl = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE);
    if (!(fl & F_ON))
        return;
    uint64_t stamp = __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL);
    if (!layer) {
        for (uint32_t k = 0; k < CPU_HIST; k++)
            cpu_hist_add(ck, i, 0, stamp);
        raise_max(&ck->gcpu[i / STAMP_GROUP], stamp);
        __atomic_store_n(&ck->cpu[i], stamp, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cpu_last, stamp, __ATOMIC_RELEASE);
    }
    put_cstamp(ck, i, stamp);
    if ((fl & (F_MIRROR | F_MARK)) == F_MIRROR) {
        set_dirty_by(ck, i, stamp, 1);
        __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
    }
    __atomic_and_fetch(&ck->flags[i], (uint8_t)~F_ON, __ATOMIC_RELEASE);
    log_range((c * CHUNK_PAGES + i) * NVN_VM_HOST_PAGE, (c * CHUNK_PAGES + i + 1) * NVN_VM_HOST_PAGE);
    __atomic_add_fetch(&g_imp_hits[layer], 1, __ATOMIC_RELAXED);
}

/** @brief Whether a page of [addr, addr + size) is covered by a live import. */
static bool imp_any(uint64_t addr, uint64_t size)
{
    if (!__atomic_load_n(&g_imp_pages, __ATOMIC_ACQUIRE) || !size)
        return false;
    uint64_t hp = NVN_VM_HOST_PAGE;
    for (uint64_t p = addr / hp, end = (addr + size + hp - 1) / hp; p < end && p / CHUNK_PAGES < g_nchunks; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (!ck || !__atomic_load_n(&ck->imp, __ATOMIC_ACQUIRE)) {
            p = (p / CHUNK_PAGES + 1) * CHUNK_PAGES - 1;
            continue;
        }
        if (imp_of(ck, (uint32_t)(p % CHUNK_PAGES)))
            return true;
    }
    return false;
}

#if defined(__linux__) && !defined(__ANDROID__)
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/userfaultfd.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <time.h>
#endif

#if defined(__linux__) && !defined(__ANDROID__) && defined(PAGEMAP_SCAN) && defined(UFFD_FEATURE_WP_ASYNC)
#define HAVE_UFFD 1
#else
#define HAVE_UFFD 0
#endif

#if HAVE_UFFD
static int g_uffd = -1, g_pagemap = -1;
#endif
static uint64_t g_uffd_scans, g_uffd_pages, g_uffd_ns;
#define UFFD_RANGES 256u
#if HAVE_UFFD
static uint64_t g_uffd_lo[UFFD_RANGES], g_uffd_hi[UFFD_RANGES];
static uint32_t g_uffd_n;
#endif
static pthread_mutex_t g_uffd_lock = PTHREAD_MUTEX_INITIALIZER;

static void uffd_refuse(const char *what)
{
    rl_log(RL_LOG_WARN, "nvn", "RELIFT_NVN_UFFD_WATCH: %s refused, texture watches use mprotect", what);
    __atomic_store_n(&g_uffd_on, 0, __ATOMIC_RELEASE);
}

static bool uffd_on(void)
{
    int on = __atomic_load_n(&g_uffd_on, __ATOMIC_ACQUIRE);
    if (on >= 0)
        return on;
    pthread_mutex_lock(&g_uffd_lock);
    if (g_uffd_on < 0) {
        const char *e = getenv("RELIFT_NVN_UFFD_WATCH");
        if (!e || *e != '1') {
            __atomic_store_n(&g_uffd_on, 0, __ATOMIC_RELEASE);
        } else {
#if HAVE_UFFD
            g_uffd = (int)syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY);
            struct uffdio_api api = { .api = UFFD_API,
                                      .features = UFFD_FEATURE_WP_ASYNC | UFFD_FEATURE_WP_UNPOPULATED |
                                                  UFFD_FEATURE_WP_HUGETLBFS_SHMEM };
            if (g_uffd < 0)
                uffd_refuse("userfaultfd");
            else if (ioctl(g_uffd, UFFDIO_API, &api))
                uffd_refuse("UFFDIO_API");
            else if ((g_pagemap = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC)) < 0)
                uffd_refuse("/proc/self/pagemap");
            else
                __atomic_store_n(&g_uffd_on, 1, __ATOMIC_RELEASE);
            if (!g_uffd_on && g_uffd >= 0)
                close(g_uffd);
#else
            uffd_refuse("this host");
#endif
        }
    }
    on = g_uffd_on;
    pthread_mutex_unlock(&g_uffd_lock);
    return on;
}

bool nvn_watch_uffd_active(void) { return uffd_on(); }

void nvn_watch_uffd_stats(uint64_t out[3])
{
    out[0] = __atomic_load_n(&g_uffd_scans, __ATOMIC_RELAXED);
    out[1] = __atomic_load_n(&g_uffd_pages, __ATOMIC_RELAXED);
    out[2] = __atomic_load_n(&g_uffd_ns, __ATOMIC_RELAXED);
}

#if HAVE_UFFD
static uint64_t uffd_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void uffd_stamp(uint64_t p, uint64_t stamp, bool layer)
{
    uint32_t i;
    chunk *ck = page_chunk(p, &i);
    if (!ck)
        return;
    put_cstamp(ck, i, stamp);
    if (!layer) {
        for (uint32_t k = 0; k < CPU_HIST; k++)
            cpu_hist_add(ck, i, 0, stamp);
        raise_max(&ck->gcpu[i / STAMP_GROUP], stamp);
        raise_max(&ck->cpu[i], stamp);
        raise_max(&g_cpu_last, stamp);
    }
}

static bool uffd_scan(uint64_t lo, uint64_t hi, bool layer, bool arming)
{
    uint64_t hp = NVN_VM_HOST_PAGE, t0 = uffd_ns(), stamp = 0, pages = 0;
    uintptr_t base = (uintptr_t)NVN_VM_BASE;
    struct page_region r[64];
    bool ok = true;
    while (lo < hi) {
        struct pm_scan_arg a = { .size = sizeof a,
                                 .flags = PM_SCAN_WP_MATCHING | PM_SCAN_CHECK_WPASYNC,
                                 .start = base + lo,
                                 .end = base + hi,
                                 .vec = (uintptr_t)r,
                                 .vec_len = 64,
                                 .category_mask = PAGE_IS_WRITTEN,
                                 .return_mask = PAGE_IS_WRITTEN };
        long k = ioctl(g_pagemap, PAGEMAP_SCAN, &a);
        if (k < 0) {
            ok = false;
            break;
        }
        for (long j = 0; j < k; j++) {
            uint64_t start = r[j].start - base, end = r[j].end - base;
            for (uint32_t i = 0; i < (arming ? g_uffd_n : 1u); i++) {
                uint64_t s = arming && start < g_uffd_lo[i] ? g_uffd_lo[i] : start;
                uint64_t e = arming && end > g_uffd_hi[i] ? g_uffd_hi[i] : end;
                if (s >= e)
                    continue;
                if (!stamp)
                    stamp = __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL);
                uint64_t first = s / hp, last = (e - 1) / hp;
                log_range(first * hp, (last + 1) * hp);
                for (uint64_t p = first; p <= last; p++)
                    uffd_stamp(p, stamp, layer);
                pages += last - first + 1;
            }
        }
        if (a.walk_end <= base + lo || a.walk_end >= base + hi)
            break;
        lo = a.walk_end - base;
    }
    __atomic_add_fetch(&g_uffd_scans, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_uffd_pages, pages, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_uffd_ns, uffd_ns() - t0, __ATOMIC_RELAXED);
    return ok;
}

static void uffd_sync(uint64_t lo, uint64_t hi)
{
    if (lo >= hi)
        return;
    pthread_mutex_lock(&g_uffd_lock);
    for (uint32_t i = 0; i < g_uffd_n; i++) {
        uint64_t l = lo > g_uffd_lo[i] ? lo : g_uffd_lo[i];
        uint64_t h = hi < g_uffd_hi[i] ? hi : g_uffd_hi[i];
        if (l < h && !uffd_scan(l, h, t_internal, false)) {
            uint64_t stamp = __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL);
            log_range(g_uffd_lo[i], g_uffd_hi[i]);
            for (uint64_t p = g_uffd_lo[i] / NVN_VM_HOST_PAGE; p < g_uffd_hi[i] / NVN_VM_HOST_PAGE; p++)
                uffd_stamp(p, stamp, false);
            g_uffd_n--;
            g_uffd_lo[i] = g_uffd_lo[g_uffd_n];
            g_uffd_hi[i--] = g_uffd_hi[g_uffd_n];
        }
    }
    pthread_mutex_unlock(&g_uffd_lock);
}

static bool uffd_arm(uint64_t lo, uint64_t hi, uint64_t *stamp)
{
    if (!uffd_on() || imp_any(lo, hi - lo) || check_on())
        return false;
    uint64_t hp = NVN_VM_HOST_PAGE;
    for (uint64_t p = lo / hp; p < hi / hp; p++) {
        chunk *ck = chunk_for(p / CHUNK_PAGES);
        if (!ck || (__atomic_load_n(&ck->flags[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) & (F_MIRROR | F_ON | F_PEND)))
            return false;
    }
    pthread_mutex_lock(&g_uffd_lock);
    if (!g_uffd_on) {
        pthread_mutex_unlock(&g_uffd_lock);
        return false;
    }
    uintptr_t base = (uintptr_t)NVN_VM_BASE;
    struct uffdio_register reg = { .range = { base + lo, hi - lo }, .mode = UFFDIO_REGISTER_MODE_WP };
    bool ok = g_uffd_n < UFFD_RANGES && !ioctl(g_uffd, UFFDIO_REGISTER, &reg) && uffd_scan(lo, hi, t_internal, true);
    if (ok) {
        *stamp = __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE);
        uint32_t k = 0;
        for (uint32_t i = 0; i < g_uffd_n; i++) {
            if (g_uffd_hi[i] >= lo && g_uffd_lo[i] <= hi) {
                lo = g_uffd_lo[i] < lo ? g_uffd_lo[i] : lo;
                hi = g_uffd_hi[i] > hi ? g_uffd_hi[i] : hi;
            } else {
                g_uffd_lo[k] = g_uffd_lo[i];
                g_uffd_hi[k++] = g_uffd_hi[i];
            }
        }
        g_uffd_lo[k] = lo;
        g_uffd_hi[k] = hi;
        g_uffd_n = k + 1;
    } else if (!g_uffd_n) {
        close(g_pagemap);
        close(g_uffd);
        uffd_refuse("range registration or PAGEMAP_SCAN");
    }
    pthread_mutex_unlock(&g_uffd_lock);
    return ok;
}
#else
static void uffd_sync(uint64_t lo, uint64_t hi)
{
    (void)lo;
    (void)hi;
}

static bool uffd_arm(uint64_t lo, uint64_t hi, uint64_t *stamp)
{
    (void)lo;
    (void)hi;
    (void)stamp;
    (void)uffd_on();
    return false;
}
#endif

void nvn_watch_scan(void) { watch_sync(0, UINT64_MAX); }

/** @brief Takes the marks of the imported pages of [lo, hi) before a watch answers or starts over them. */
static void imp_absorb(uint64_t lo, uint64_t hi, bool layer)
{
    uint64_t hp = NVN_VM_HOST_PAGE;
    lo = lo / hp * hp;
    hi = (hi + hp - 1) / hp * hp;
    watch_sync(lo, hi);
    if (imp_any(lo, hi - lo))
        harvest_range(lo, hi, layer);
}

/**
 * @brief Write protects the host pages [addr, addr + size) for their watches, but those a live import covers: the host
 * driver may check an imported range for write access at every submit (amdgpu refuses the submission, EPERM, when a
 * page of a userptr buffer object is read-only), so those stay writable and their watches learn writes from write
 * marks. Under the marks check (debug.check_marks) they are protected too, as the check's observers.
 */
static int watch_ro(uint64_t addr, uint64_t size)
{
    if (check_on() || !imp_any(addr, size))
        return nvn_vm_host_watch(addr, size, true);
    uint64_t hp = NVN_VM_HOST_PAGE, run = 0, n = 0;
    int rc = 0;
    for (uint64_t p = addr / hp, end = (addr + size) / hp; p <= end; p++) {
        uint32_t i;
        chunk *ck = p < end ? page_chunk(p, &i) : NULL;
        bool skip = p == end || (ck && imp_of(ck, i));
        if (skip) {
            if (n && nvn_vm_host_watch(run * hp, n * hp, true) != 0)
                rc = -1;
            n = 0;
            continue;
        }
        if (!n)
            run = p;
        n++;
    }
    return rc;
}

void nvn_watch_import(uint64_t addr, uint64_t size, bool on)
{
    if (!ready() || !size)
        return;
    uint64_t hp = NVN_VM_HOST_PAGE, first = addr / hp, end = (addr + size + hp - 1) / hp;
    if (!on)
        harvest_range(first * hp, end * hp, false);
    if (on) {
        __atomic_store_n(&NVN_VM_HOST_IMPORT_HOOK, imp_any, __ATOMIC_RELEASE);
        static uint64_t spans[STACK_SPANS][2];
        pthread_mutex_lock(&g_stack_mu);
        uint32_t nspans = hos_stack_spans(spans, STACK_SPANS);
        for (uint64_t p = first; p < end; p++) {
            rl_vm_block b = nvn_vm_query(p * hp);
            if (b.size && (uint32_t)b.tag == MS_SHARED_MEMORY)
                imp_unsafe(p, "shared memory");
            else if (near_stack(spans, nspans, STACK_SPANS, p))
                imp_unsafe(p, "within reach of a guest stack");
        }
        pthread_mutex_unlock(&g_stack_mu);
    }
    bool closed = false;
    raise_enter();
    for (uint64_t p = first; p < end && p / CHUNK_PAGES < g_nchunks; p++) {
        chunk *ck = chunk_for(p / CHUNK_PAGES);
        if (!ck)
            continue;
        uint16_t *imp = __atomic_load_n(&ck->imp, __ATOMIC_ACQUIRE);
        if (!imp) {
            pthread_mutex_lock(&g_lock);
            if (!(imp = ck->imp) && (imp = calloc(CHUNK_PAGES, sizeof *imp)))
                __atomic_store_n(&ck->imp, imp, __ATOMIC_RELEASE);
            pthread_mutex_unlock(&g_lock);
            if (!imp)
                continue;
        }
        uint32_t i = (uint32_t)(p % CHUNK_PAGES);
        if (on) {
            __atomic_store_n(&ck->marked, 1, __ATOMIC_RELEASE);
            if (__atomic_fetch_add(&imp[i], 1, __ATOMIC_ACQ_REL) == 0)
                __atomic_add_fetch(&g_imp_pages, 1, __ATOMIC_ACQ_REL);
            /* a page armed before the import: open, its watch goes on by marks (the marks set from now on) */
            prot_hold held = protection_lock(ck, i, i + 1);
            if (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_ON && !(ck->flags[i] & F_PEND))
                nvn_vm_host_access(p * hp, hp, true);
            protection_unlock(held);
        } else if (__atomic_load_n(&imp[i], __ATOMIC_ACQUIRE)) {
            if (__atomic_sub_fetch(&imp[i], 1, __ATOMIC_ACQ_REL) == 0) {
                __atomic_sub_fetch(&g_imp_pages, 1, __ATOMIC_ACQ_REL);
                /* the watch goes back on faults: armed again, its marks already taken */
                prot_hold held = protection_lock(ck, i, i + 1);
                bool again = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_ON && nvn_vm_host_writable(p * hp);
                if (again)
                    nvn_vm_host_watch(p * hp, hp, true);
                protection_unlock(held);
                if (again)
                    continue;
                if ((nvn_vm_host_prot(p * hp) & (PROT_READ | PROT_WRITE)) != (PROT_READ | PROT_WRITE))
                    closed = true;
            }
        }
    }
    raise_leave();
    /* pages the guest closed while the import kept them open (rl_vm.host_import_hook) get the guest's protection */
    for (uint64_t p = first; closed && p < end && p / CHUNK_PAGES < g_nchunks; p++) {
        uint32_t i;
        chunk *ck = page_chunk(p, &i);
        if (ck && !imp_of(ck, i) && !(__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_ON) &&
            (nvn_vm_host_prot(p * hp) & (PROT_READ | PROT_WRITE)) != (PROT_READ | PROT_WRITE))
            nvn_vm_host_reapply(p * hp, hp);
    }
}

void nvn_watch_wrote(uint64_t addr, uint64_t size, bool before)
{
    if (!g_ready || !__atomic_load_n(&g_imp_pages, __ATOMIC_ACQUIRE))
        return;
    uint64_t hp = NVN_VM_HOST_PAGE, lo = addr / hp * hp, hi = (addr + size + hp - 1) / hp * hp;
    bool armed = false;
    for (uint64_t p = lo / hp; p < hi / hp && !armed; p++) {
        uint32_t i;
        chunk *ck = page_chunk(p, &i);
        armed = ck && imp_of(ck, i) && (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_ON);
    }
    if (armed)
        harvest_range(lo, hi, before ? false : t_internal);
}

static void imp_unsafe(uint64_t page, const char *why)
{
    if (__atomic_fetch_add(&g_imp_unsafe, 1, __ATOMIC_RELAXED) < 16)
        rl_log(RL_LOG_ERROR, "nvn",
               "imported page 0x%llx is %s: write marks may miss writes to it, so its watches may miss changes",
               (unsigned long long)(page * NVN_VM_HOST_PAGE), why);
}

uint64_t nvn_watch_import_unsafe(void) { return __atomic_load_n(&g_imp_unsafe, __ATOMIC_RELAXED); }

void nvn_watch_import_counts(uint64_t out[3])
{
    out[0] = __atomic_load_n(&g_imp_pages, __ATOMIC_RELAXED);
    out[1] = __atomic_load_n(&g_imp_hits[0], __ATOMIC_RELAXED);
    out[2] = __atomic_load_n(&g_imp_hits[1], __ATOMIC_RELAXED);
}

static bool ready(void)
{
    pthread_mutex_lock(&g_lock);
    if (!g_ready && !g_failed && NVN_VM_HOST_PAGE) {
        uint64_t pages = NVN_VM_SIZE / NVN_VM_HOST_PAGE;
        g_nchunks = (pages + CHUNK_PAGES - 1) / CHUNK_PAGES;
        g_chunks = calloc(g_nchunks, sizeof *g_chunks);
        if (!rl_fault_installed() || !g_chunks || !rl_fault_add_hook(fault_hook)) {
            g_failed = true;
        } else {
            g_check_setting = rl_setting_bool("debug.check_marks");
            if (g_check_setting)
                want_rets(true);
            hos_stack_notify(stack_added);
            g_ready = true;
        }
    }
    bool ok = g_ready;
    pthread_mutex_unlock(&g_lock);
    return ok;
}

static chunk *chunk_for(uint64_t c)
{
    chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
    if (ck)
        return ck;
    pthread_mutex_lock(&g_lock);
    ck = g_chunks[c];
    if (!ck && (ck = calloc(1, sizeof *ck))) {
        if (g_use)
            ck->use = calloc(2 * CHUNK_PAGES, sizeof *ck->use);
        if (check_on())
            ck->mgen = calloc(CHUNK_PAGES, sizeof *ck->mgen);
        __atomic_store_n(&g_chunks[c], ck, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_lock);
    return ck;
}

static void track_pages(uint64_t addr, uint64_t size, uint64_t *first, uint64_t *end);
static void arm(chunk *ck, uint64_t base, uint32_t first, uint32_t last, bool consume);

bool nvn_track_use_on(void)
{
    if (!ready())
        return false;
    pthread_mutex_lock(&g_lock);
    g_use = true;
    bool ok = true;
    for (uint64_t c = 0; c < g_nchunks; c++) {
        chunk *ck = g_chunks[c];
        if (ck && !ck->use) {
            uint32_t *u = calloc(2 * CHUNK_PAGES, sizeof *u);
            ok = ok && u;
            __atomic_store_n(&ck->use, u, __ATOMIC_RELEASE);
        }
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

void nvn_track_check_force(int on)
{
    if (!ready())
        return;
    pthread_mutex_lock(&g_lock);
    g_check_force = on;
    for (uint64_t c = 0; check_on() && c < g_nchunks; c++)
        if (g_chunks[c] && !g_chunks[c]->mgen)
            __atomic_store_n(&g_chunks[c]->mgen, calloc(CHUNK_PAGES, sizeof(uint32_t)), __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_lock);
    want_rets(check_on());
}

void nvn_track_use_take(uint64_t addr, uint64_t size, uint64_t *faults, uint64_t *pages)
{
    *faults = *pages = 0;
    if (!g_ready || !size)
        return;
    harvest();
    uint64_t first, end;
    track_pages(addr, size, &first, &end);
    for (uint64_t p = first; p < end && p / CHUNK_PAGES < g_nchunks;) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        uint32_t *use = ck ? __atomic_load_n(&ck->use, __ATOMIC_ACQUIRE) : NULL;
        uint64_t stop = (p / CHUNK_PAGES + 1) * CHUNK_PAGES;
        if (stop > end)
            stop = end;
        for (; use && p < stop; p++) {
            uint32_t i = (uint32_t)(p % CHUNK_PAGES);
            *faults += __atomic_exchange_n(&use[i], 0u, __ATOMIC_RELAXED);
            *pages += __atomic_exchange_n(&use[CHUNK_PAGES + i], 0u, __ATOMIC_RELAXED);
        }
        p = stop;
    }
}

void nvn_track_rearm(uint64_t addr, uint64_t size)
{
    if (!g_ready || !size)
        return;
    harvest();
    uint64_t first, end;
    track_pages(addr, size, &first, &end);
    for (uint64_t p = first; p < end && p / CHUNK_PAGES < g_nchunks;) {
        uint64_t c = p / CHUNK_PAGES, stop = (c + 1) * CHUNK_PAGES;
        if (stop > end)
            stop = end;
        chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
        uint32_t i = (uint32_t)(p % CHUNK_PAGES), last = (uint32_t)(stop - c * CHUNK_PAGES);
        while (ck && i < last) {
            uint8_t fl = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE);
            if (!(fl & F_MIRROR) || (fl & F_ON)) {
                i++;
                continue;
            }
            uint32_t e = i + 1;
            while (e < last) {
                uint8_t f2 = __atomic_load_n(&ck->flags[e], __ATOMIC_ACQUIRE);
                if (!(f2 & F_MIRROR) || (f2 & F_ON))
                    break;
                e++;
            }
            arm(ck, c * CHUNK_PAGES, i, e, false);
            i = e;
        }
        p = stop;
    }
}

static bool watch_start(nvn_watch *w, uint64_t addr, uint64_t size, uint8_t extra);

bool nvn_watch_start(nvn_watch *w, uint64_t addr, uint64_t size) { return watch_start(w, addr, size, 0); }

bool nvn_watch_start_exact(nvn_watch *w, uint64_t addr, uint64_t size) { return watch_start(w, addr, size, F_EXACT); }

static bool watch_start(nvn_watch *w, uint64_t addr, uint64_t size, uint8_t extra)
{
    if (NVN_OWNER("watch start on a range worker"))
        return false;
    w->on = false;
    if (!ready())
        return false;
    uint64_t hp = NVN_VM_HOST_PAGE;
    uint64_t first = (addr + hp - 1) / hp, end = (addr + size) / hp;
    if (end <= first || !nvn_vm_contains(first * hp, (end - first) * hp))
        return false;
    for (uint64_t p = first; p < end; p++)
        if (!nvn_vm_host_writable(p * hp))
            return false;
    /* marks of imported pages made before the watch begins are writes before it */
    imp_absorb(first * hp, end * hp, false);
    uint64_t map_gen = __atomic_load_n(&NVN_VM_MAP_GEN, __ATOMIC_ACQUIRE);
    uint64_t stamp = __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE);
    bool kernel = uffd_arm(first * hp, end * hp, &stamp);
    raise_enter();
    for (uint64_t p = first; p < end; p++) {
        chunk *ck = chunk_for(p / CHUNK_PAGES);
        if (!ck) {
            raise_leave();
            return false;
        }
        /* the caller reads the range next: GPU bytes still pending land first, so the page can be armed */
        land_if_pending(p, NVN_LAND_SYNC);
        __atomic_or_fetch(&ck->flags[p % CHUNK_PAGES], (uint8_t)(F_EVER | (kernel ? 0 : F_ON) | extra), __ATOMIC_RELEASE);
    }
    bool armed = kernel || watch_ro(first * hp, (end - first) * hp) == 0;
    raise_leave();
    if (!armed)
        return false;
    w->addr = first * hp;
    w->size = (end - first) * hp;
    w->stamp = stamp;
    w->map_gen = map_gen;
    w->on = true;
    w->exact = extra != 0;
    __atomic_add_fetch(&g_starts, 1, __ATOMIC_RELAXED);
    return true;
}

void nvn_watch_release(uint64_t addr, uint64_t size)
{
    if (!g_ready || !size)
        return;
    uint64_t hp = NVN_VM_HOST_PAGE, first = addr / hp, end = (addr + size + hp - 1) / hp;
    uint64_t stamp = __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL);
    log_range(first * hp, end * hp);
    raise_enter();
    /* Per protection group: a page's F_ON, F_DIRTY and its opening change together (protection_lock), so a collector's
     * rearm cannot fall between the flags and the open and be undone by it (RW, F_ON set, F_DIRTY clear). The pages'
     * pending bytes land first, outside the hold: landing takes a page's claim and then its group. */
    for (uint64_t p = first; p < end && p / CHUNK_PAGES < g_nchunks;) {
        uint64_t stop = (p / GROUP_PAGES + 1) * GROUP_PAGES < end ? (p / GROUP_PAGES + 1) * GROUP_PAGES : end;
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        for (uint64_t q = p; q < stop; q++)
            land_if_pending(q, NVN_LAND_SYNC); /* opened for the device or the layer to read or write in place */
        prot_hold held = {0};
        if (ck)
            held = protection_lock(ck, (uint32_t)(p % CHUNK_PAGES), (uint32_t)(stop - p / CHUNK_PAGES * CHUNK_PAGES));
        uint64_t run = 0, n = 0;
        for (; p < stop; p++) {
            uint32_t i = (uint32_t)(p % CHUNK_PAGES);
            if (ck && __atomic_load_n(&g_uffd_on, __ATOMIC_ACQUIRE) == 1)
                put_cstamp(ck, i, stamp);
            if (!ck || !(__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_ON)) {
                if (n)
                    nvn_vm_host_access(run * hp, n * hp, true);
                n = 0;
                continue;
            }
            if (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_MIRROR)
                shadow_page(ck, p / CHUNK_PAGES, i);
            put_cstamp(ck, i, stamp);
            __atomic_and_fetch(&ck->flags[i], (uint8_t)~F_ON, __ATOMIC_RELEASE);
            /* a page a capture tracks by faults is open now: guest writes to it would go unseen, so the next take
             * copies it and arms it again (one tracked by marks loses none) */
            if ((__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & (F_MIRROR | F_MARK)) == F_MIRROR) {
                set_dirty_by(ck, i, stamp, 2);
                __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
            }
            if (!n)
                run = p;
            n++;
        }
        if (n) {
            if (fault_window_hook)
                fault_window_hook(NVN_WINDOW_RELEASE);
            nvn_vm_host_access(run * hp, n * hp, true);
        }
        if (ck)
            protection_unlock(held);
    }
    raise_leave();
}

uint64_t nvn_watch_stamp(void)
{
    watch_sync(0, UINT64_MAX);
    if (g_ready && __atomic_load_n(&g_imp_pages, __ATOMIC_ACQUIRE))
        harvest_for_watch();
    return __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE) + __atomic_load_n(&NVN_VM_MAP_GEN, __ATOMIC_ACQUIRE);
}

bool nvn_watch_changed(const nvn_watch *w) { return nvn_watch_changed_in(w, w->addr, w->size); }

/** @brief RELIFT_NVN_WATCH_MAP_ANY=1: any map change anywhere makes every watch changed (the path before). */
static bool map_any(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_WATCH_MAP_ANY");
        on = e && *e == '1';
    }
    return on;
}

static int map_settle_on = -1;

static int map_settle(void) { return map_settle_on != 0; }

void nvn_watch_map_settle_force(int on) { map_settle_on = on; }

/** @brief Why watches answered changed, since the last report: not on, the mappings changed, a page written. */
static _Atomic uint64_t why_off, why_map, why_page;

void nvn_watch_why(uint64_t out[3])
{
    out[0] = atomic_exchange(&why_off, 0);
    out[1] = atomic_exchange(&why_map, 0);
    out[2] = atomic_exchange(&why_page, 0);
}

bool nvn_watch_changed_in(const nvn_watch *w, uint64_t addr, uint64_t size)
{
    if (!w->on) {
        atomic_fetch_add_explicit(&why_off, 1, memory_order_relaxed);
        return true;
    }
    /* A map change counts only over the watch's own pages (the vm's changes ring; one too old to tell counts too). */
    uint64_t wg = __atomic_load_n(&w->map_gen, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&NVN_VM_MAP_GEN, __ATOMIC_ACQUIRE) != wg) {
        uint64_t at = wg;
        if (map_any() || nvn_vm_changed_since_at(wg, w->addr, w->size, &at)) {
            atomic_fetch_add_explicit(&why_map, 1, memory_order_relaxed);
            return true;
        }
        /* No map change up to at touched the watch's pages, so the next check starts
         * there instead of walking the same changes again (a later change has a later map_gen and is still seen) */
        if (map_settle())
            __atomic_store_n(&((nvn_watch *)(uintptr_t)w)->map_gen, at, __ATOMIC_RELEASE);
    }
    uint64_t lo = addr > w->addr ? addr : w->addr, hi = addr + size < w->addr + w->size ? addr + size : w->addr + w->size;
    if (hi > lo)
        imp_absorb(lo, hi, false);
    if (__atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE) == w->stamp)
        return false;
    if (hi <= lo)
        return false;
    uint64_t hp = NVN_VM_HOST_PAGE;
    if (!pages_after(lo / hp, (hi + hp - 1) / hp, w->stamp, false))
        return false;
    atomic_fetch_add_explicit(&why_page, 1, memory_order_relaxed);
    return true;
}

bool nvn_watch_cpu_changed(const nvn_watch *w)
{
    if (!w->on)
        return true;
    if (__atomic_load_n(&NVN_VM_MAP_GEN, __ATOMIC_ACQUIRE) != w->map_gen)
        return true;
    imp_absorb(w->addr, w->addr + w->size, false);
    if (__atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE) == w->stamp)
        return false;
    uint64_t hp = NVN_VM_HOST_PAGE;
    return pages_after(w->addr / hp, (w->addr + w->size + hp - 1) / hp, w->stamp, true);
}

void nvn_watch_touch(uint64_t addr, uint64_t size)
{
    if (!ready() || !size)
        return;
    nvn_wwatch_note(addr, size, "a GPU write to watched texture pages");
    uint64_t hp = NVN_VM_HOST_PAGE, first = addr / hp, end = (addr + size + hp - 1) / hp;
    if (end > g_nchunks * CHUNK_PAGES)
        end = g_nchunks * CHUNK_PAGES;
    uint64_t stamp = __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL);
    log_range(first * hp, end * hp);
    for (uint64_t p = first; p < end; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (ck && __atomic_load_n(&ck->flags[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) & F_EVER)
            put_stamp(ck, p % CHUNK_PAGES, stamp);
    }
}

uint64_t nvn_watch_now(void) { return __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE); }

bool nvn_watch_internal(bool on)
{
    bool was = t_internal;
    if (was != on)
        watch_sync(0, UINT64_MAX);
    t_internal = on;
    return was;
}

#if defined(__linux__) || defined(__ANDROID__)
static int add_object(struct dl_phdr_info *info, size_t size, void *user)
{
    (void)size;
    struct objs *o = user;
    const char *name = info->dlpi_name ? info->dlpi_name : "";
    bool device = strstr(name, "lvp") || strstr(name, "gallium") || strstr(name, "LLVM") || strstr(name, "swrast");
    for (int k = 0; k < info->dlpi_phnum && o->n < OBJS; k++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[k];
        if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_X))
            continue;
        o->lo[o->n] = (uintptr_t)(info->dlpi_addr + ph->p_vaddr);
        o->hi[o->n] = o->lo[o->n] + ph->p_memsz;
        o->device[o->n++] = device;
    }
    return 0;
}
#endif

void nvn_watch_objects(void)
{
    if (!__atomic_load_n(&g_device_cpu, __ATOMIC_ACQUIRE))
        return;
#if defined(__linux__) || defined(__ANDROID__)
    uint32_t next = (__atomic_load_n(&g_objs_at, __ATOMIC_ACQUIRE) + 1) & 1;
    struct objs *o = &g_objs[next];
    o->n = 0;
    dl_iterate_phdr(add_object, o);
    __atomic_store_n(&g_objs_at, next, __ATOMIC_RELEASE);
#endif
}

void nvn_watch_device_runs_on_cpu(bool on)
{
#if !defined(__linux__) && !defined(__ANDROID__)
    on = false; /* no object list to tell the device's writes from relift's: every host write stays a CPU write */
#endif
    __atomic_store_n(&g_device_cpu, on, __ATOMIC_RELEASE);
    nvn_watch_objects();
    want_rets(check_on());
}

uint64_t nvn_watch_rearm_calls(void) { return __atomic_load_n(&g_rearm_calls, __ATOMIC_RELAXED); }

/**
 * @brief Arms page p again if it is exactly watched and open: F_ON and the read only protection together under the
 * page's group, so a fault that cleared F_ON before and has not opened the page yet cannot open it after (it would
 * leave it writable with F_ON set: exact watches would miss every later write).
 */
static void rearm_page(uint64_t p)
{
    uint64_t hp = NVN_VM_HOST_PAGE;
    chunk *ck = p / CHUNK_PAGES < g_nchunks ? __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE) : NULL;
    uint32_t i = (uint32_t)(p % CHUNK_PAGES);
    if (!ck)
        return;
    claim_take(ck, i);
    prot_hold held = protection_lock(ck, i, i + 1);
    uint8_t flags = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE);
    if ((flags & (F_EXACT | F_ON)) == F_EXACT) {
        __atomic_or_fetch(&ck->flags[i], F_ON, __ATOMIC_RELEASE);
        if (!(flags & F_PEND)) {
            watch_ro(p * hp, hp);
            __atomic_add_fetch(&g_rearm_calls, 1, __ATOMIC_RELAXED);
        }
    }
    protection_unlock(held);
    claim_drop(ck, i);
}

void nvn_watch_rearm_layer_opened(void)
{
    if (!g_ready)
        return;
    uint64_t head = __atomic_load_n(&g_ring.head, __ATOMIC_ACQUIRE), tail = g_ring.tail;
    if (head == tail)
        return;
    bool lost = __atomic_exchange_n(&g_ring.overflow, false, __ATOMIC_ACQ_REL);
    for (uint64_t k = tail; k < head && k - tail < RING; k++) {
        uint64_t e = __atomic_exchange_n(&g_ring.page[k % RING], 0, __ATOMIC_ACQ_REL);
        if (e)
            rearm_page(e - 1);
        else
            lost = true;
    }
    __atomic_store_n(&g_ring.tail, head, __ATOMIC_RELEASE);
    /* entries lost to a full ring: every open exactly watched page of the watched chunks */
    for (uint64_t c = 0; lost && c < g_nchunks; c++) {
        chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
        for (uint32_t i = 0; ck && i < CHUNK_PAGES; i++)
            if ((__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & (F_EXACT | F_ON)) == F_EXACT && ck->lopen[i])
                rearm_page(c * CHUNK_PAGES + i);
    }
}

/**
 * @brief Whether the guest CPU wrote the bytes of page p that [addr, addr + size) covers after since: any fault on a
 * page the range covers whole, only a fault inside the range on a page it covers in part.
 */
static bool page_cpu_after(uint64_t p, uint64_t addr, uint64_t size, uint64_t since)
{
    uint64_t hp = NVN_VM_HOST_PAGE;
    chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
    if (!ck)
        return false;
    uint32_t i = (uint32_t)(p % CHUNK_PAGES);
    if (__atomic_load_n(&ck->cpu[i], __ATOMIC_ACQUIRE) <= since)
        return false;
    uint64_t lo = addr > p * hp ? addr - p * hp : 0, hi = addr + size < (p + 1) * hp ? addr + size - p * hp : hp;
    return (lo == 0 && hi == hp) || cpu_hist_hits(ck, i, lo, hi, since);
}

static inline bool cpu_after(uint64_t addr, uint64_t size, uint64_t since, uint64_t *visited)
{
    if (visited)
        *visited = 0;
    if (g_ready && size)
        imp_absorb(addr, addr + size, false);
    if (!g_ready || !size || __atomic_load_n(&g_cpu_last, __ATOMIC_ACQUIRE) <= since)
        return false;
    uint64_t hp = NVN_VM_HOST_PAGE, first = addr / hp, end = (addr + size + hp - 1) / hp;
    if (end > g_nchunks * CHUNK_PAGES)
        end = g_nchunks * CHUNK_PAGES;
    for (uint64_t p = first; p < end; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (!ck) {
            p = (p / CHUNK_PAGES + 1) * CHUNK_PAGES - 1;
            continue;
        }
        uint32_t group = (uint32_t)(p % CHUNK_PAGES) / STAMP_GROUP;
        if (__atomic_load_n(&ck->gcpu[group], __ATOMIC_ACQUIRE) <= since) {
            p = (p / STAMP_GROUP + 1) * STAMP_GROUP - 1;
            continue;
        }
        if (visited)
            ++*visited;
        if (page_cpu_after(p, addr, size, since))
            return true;
    }
    return false;
}

bool nvn_watch_cpu_after(uint64_t addr, uint64_t size, uint64_t since)
{
    return cpu_after(addr, size, since, NULL);
}

#if defined(RL_CHECKS)
bool nvn_watch_cpu_after_visits(uint64_t addr, uint64_t size, uint64_t since, uint64_t *visited)
{
    return cpu_after(addr, size, since, visited);
}
#endif

bool nvn_watch_cpu_opened_after(uint64_t addr, uint64_t size, uint64_t since)
{
    if (g_ready && size)
        imp_absorb(addr, addr + size, false);
    if (!g_ready || !size || __atomic_load_n(&g_cpu_last, __ATOMIC_ACQUIRE) <= since)
        return false;
    uint64_t hp = NVN_VM_HOST_PAGE, first = addr / hp, end = (addr + size + hp - 1) / hp;
    if (end > g_nchunks * CHUNK_PAGES)
        end = g_nchunks * CHUNK_PAGES;
    for (uint64_t p = first; p < end; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (!ck) {
            p = (p / CHUNK_PAGES + 1) * CHUNK_PAGES - 1;
            continue;
        }
        if (__atomic_load_n(&ck->cpu[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) > since)
            return true;
    }
    return false;
}

void nvn_watch_cpu_pages(uint64_t addr, uint64_t size, uint64_t since, uint64_t *pages, uint64_t *written)
{
    *pages = *written = 0;
    uint64_t hp = NVN_VM_HOST_PAGE;
    if (!g_ready || !hp || !size)
        return;
    imp_absorb(addr, addr + size, false);
    uint64_t first = addr / hp, end = (addr + size + hp - 1) / hp;
    if (end > g_nchunks * CHUNK_PAGES)
        end = g_nchunks * CHUNK_PAGES;
    for (uint64_t p = first; p < end; p++) {
        (*pages)++;
        *written += page_cpu_after(p, addr, size, since);
    }
}

void nvn_watch_report(char *out, size_t size, double frames)
{
    static uint64_t base[PROT_LINES], prior[4];
    uint64_t top[6] = {0};
    unsigned line[6] = {0};
    for (unsigned i = 0; i < PROT_LINES; i++) {
        uint64_t now = __atomic_load_n(&g_prot_line[i], __ATOMIC_RELAXED), delta = now - base[i];
        base[i] = now;
        for (unsigned j = 0; j < 6 && delta; j++) {
            if (delta <= top[j])
                continue;
            for (unsigned k = 5; k > j; k--) {
                top[k] = top[k - 1];
                line[k] = line[k - 1];
            }
            top[j] = delta;
            line[j] = i;
            break;
        }
    }
    char sites[384] = {0};
    size_t at = 0;
    for (unsigned i = 0; i < 6 && top[i]; i++) {
        int n = snprintf(sites + at, sizeof sites - at, " line %u %.1f;", line[i], (double)top[i] / frames);
        if (n < 0 || (size_t)n >= sizeof sites - at)
            break;
        at += (size_t)n;
    }
    double faults[4];
    for (unsigned i = 0; i < 4; i++) {
        uint64_t now = __atomic_load_n(&g_fault_kind[i], __ATOMIC_RELAXED);
        faults[i] = (double)(now - prior[i]) / frames;
        prior[i] = now;
    }
    snprintf(out, size, "protect calls per present by line:%s faults per present: plain %.1f, mirror %.1f, exact %.1f, exact mirror %.1f",
             at ? sites : " none;", faults[0], faults[1], faults[2], faults[3]);
}

void nvn_watch_prot_counts(uint64_t out[3])
{
    out[0] = __atomic_load_n(&g_prot[0], __ATOMIC_RELAXED);
    out[1] = __atomic_load_n(&g_prot[1], __ATOMIC_RELAXED);
    out[2] = __atomic_load_n(&g_faults, __ATOMIC_RELAXED);
}

void nvn_watch_exact_pages(uint64_t *pages, uint64_t *armed)
{
    *pages = *armed = 0;
    for (uint64_t c = 0; g_ready && c < g_nchunks; c++) {
        chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
        for (uint32_t i = 0; ck && i < CHUNK_PAGES; i++) {
            uint8_t fl = __atomic_load_n(&ck->flags[i], __ATOMIC_RELAXED);
            *pages += (fl & F_EXACT) != 0;
            *armed += (fl & (F_EXACT | F_ON)) == (F_EXACT | F_ON);
        }
    }
}

void nvn_watch_stats(uint64_t *faults, uint64_t *starts)
{
    *faults = __atomic_load_n(&g_faults, __ATOMIC_RELAXED);
    *starts = __atomic_load_n(&g_starts, __ATOMIC_RELAXED);
}

/** @brief The pages [first, end) a track call over [addr, addr + size) touches, rounded outward to whole host pages. */
static void track_pages(uint64_t addr, uint64_t size, uint64_t *first, uint64_t *end)
{
    uint64_t hp = NVN_VM_HOST_PAGE;
    *first = addr / hp;
    *end = (addr + size + hp - 1) / hp;
}

static bool track_add(uint64_t addr, uint64_t size, bool marks);

bool nvn_track_add(uint64_t addr, uint64_t size) { return track_add(addr, size, false); }

/**
 * @brief The stack guard: lifted code leaves no mark for a plain store near the stack pointer (RL_DIRTY_STACK_REACH),
 * so no page within that distance of a guest stack (hos_stack_spans) is tracked by marks. Held over the spans read and
 * the flags set at an add, and over a new thread's demotion (stack_added), so neither order of the two misses.
 */
static pthread_mutex_t g_stack_mu = PTHREAD_MUTEX_INITIALIZER;
/** @brief Pages the stack guard kept on faults, at adds and at thread creation. */
static uint64_t g_stack_pages;

/** @brief Whether host page p lies within RL_DIRTY_STACK_REACH of one of the n spans (n above max: of any memory). */
static bool near_stack(const uint64_t (*spans)[2], uint32_t n, uint32_t max, uint64_t p)
{
    if (n > max)
        return true;
    uint64_t hp = NVN_VM_HOST_PAGE, lo = p * hp, hi = lo + hp;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t a = spans[i][0] > RL_DIRTY_STACK_REACH ? spans[i][0] - RL_DIRTY_STACK_REACH : 0;
        if (lo < spans[i][1] + RL_DIRTY_STACK_REACH && hi > a)
            return true;
    }
    return false;
}

static void stack_log(uint64_t pages, uint64_t lo, uint64_t hi, const char *when)
{
    rl_log(RL_LOG_INFO, "nvn",
           "%llu tracked pages within 0x%llx bytes of a guest stack (0x%llx-0x%llx), %s, are tracked by write faults: "
           "lifted code sets no write marks for its stack stores",
           (unsigned long long)pages, (unsigned long long)RL_DIRTY_STACK_REACH, (unsigned long long)lo,
           (unsigned long long)hi, when);
}

/** @brief hos_stack_notify's hook: a new thread's stack span [lo, hi); its pages tracked by marks go to faults. */
static void stack_added(uint64_t lo, uint64_t hi)
{
    if (!g_ready)
        return;
    uint64_t span[1][2] = { { lo, hi } }, hp = NVN_VM_HOST_PAGE;
    uint64_t a = lo > RL_DIRTY_STACK_REACH ? lo - RL_DIRTY_STACK_REACH : 0, b = hi + RL_DIRTY_STACK_REACH;
    pthread_mutex_lock(&g_stack_mu);
    harvest();
    uint64_t stamp = __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE) + 1, n = 0;
    for (uint64_t p = a / hp, end = (b + hp - 1) / hp; p < end && p / CHUNK_PAGES < g_nchunks; p++) {
        uint32_t i;
        chunk *ck = page_chunk(p, &i);
        if (ck && imp_of(ck, i) && near_stack(span, 1, 1, p))
            imp_unsafe(p, "within reach of a guest stack made or moved now");
        if (!ck || !(__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_MARK) || !near_stack(span, 1, 1, p))
            continue;
        __atomic_and_fetch(&ck->flags[i], (uint8_t)~F_MARK, __ATOMIC_RELEASE);
        set_dirty_by(ck, i, stamp, 3);
        n++;
    }
    if (n) {
        __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
        g_stack_pages += n;
        stack_log(n, lo, hi, "of a thread made now");
    }
    pthread_mutex_unlock(&g_stack_mu);
}

bool nvn_track_add_marks(uint64_t addr, uint64_t size) { return track_add(addr, size, marks_on()); }

uint64_t nvn_track_stack_pages(void)
{
    pthread_mutex_lock(&g_stack_mu);
    uint64_t n = g_stack_pages;
    pthread_mutex_unlock(&g_stack_mu);
    return n;
}

/**
 * @brief nvn_track_add, by marks or by faults. A page tracked both ways keeps faults: a page added by marks that is
 * already tracked by faults stays so, and one added by faults stops being tracked by marks.
 */
static bool track_add(uint64_t addr, uint64_t size, bool marks)
{
    if (!size || !ready())
        return false;
    uint64_t first, end;
    track_pages(addr, size, &first, &end);
    if (end * NVN_VM_HOST_PAGE > NVN_VM_SIZE)
        return false;
    static uint64_t spans[STACK_SPANS][2];
    uint32_t nspans = 0;
    uint64_t near = 0;
    /* A mirror add holds mi.lock. A guest map change holds NVN_LOCK while its readback hook takes mi.lock;
     * an import can also hold g_stack_mu while it waits for NVN_LOCK. Never wait for either here. Without a
     * stack snapshot every page must use write faults, including unmarked stack stores. The kernel mutex is
     * recursive, so the successful try covers hos_stack_spans without changing its lock contract. */
    if (marks && pthread_mutex_trylock(&g_stack_mu) != 0)
        marks = false;
    if (marks) {
        if (pthread_mutex_trylock(&NVN_LOCK) == 0) {
            nspans = hos_stack_spans(spans, STACK_SPANS);
            pthread_mutex_unlock(&NVN_LOCK);
        } else {
            pthread_mutex_unlock(&g_stack_mu);
            marks = false;
        }
    }
    bool ok = true;
    /* past the stamp now without moving it (the watches' stamps stay as they are): a sync that starts later sees it */
    uint64_t stamp = __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE) + 1;
    for (uint64_t p = first; ok && p < end; p++) {
        chunk *ck = chunk_for(p / CHUNK_PAGES);
        if (!ck) {
            ok = false;
            break;
        }
        uint8_t *fl = &ck->flags[p % CHUNK_PAGES];
        uint8_t was = __atomic_load_n(fl, __ATOMIC_ACQUIRE);
        __atomic_store_n(&ck->dstamp[p % CHUNK_PAGES], stamp, __ATOMIC_RELEASE);
        bool stack = marks && near_stack(spans, nspans, STACK_SPANS, p);
        near += stack;
        if (stack) {
            __atomic_and_fetch(fl, (uint8_t)~F_MARK, __ATOMIC_RELEASE);
        } else if (marks && (!(was & F_MIRROR) || (was & F_MARK))) {
            __atomic_store_n(&ck->marked, 1, __ATOMIC_RELEASE);
            __atomic_or_fetch(fl, F_MARK, __ATOMIC_RELEASE);
        } else if (!marks) {
            __atomic_and_fetch(fl, (uint8_t)~F_MARK, __ATOMIC_RELEASE);
        }
        __atomic_or_fetch(fl, F_EVER | F_MIRROR | F_DIRTY | F_FRESH, __ATOMIC_RELEASE);
        __atomic_store_n(&ck->dirty, 1, __ATOMIC_RELEASE);
    }
    if (marks) {
        g_stack_pages += near;
        pthread_mutex_unlock(&g_stack_mu);
        if (near)
            stack_log(near, addr, addr + size, "a range made now");
    }
    __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
    return ok;
}

void nvn_track_remove(uint64_t addr, uint64_t size)
{
    if (!g_ready)
        return;
    uint64_t first, end;
    track_pages(addr, size, &first, &end);
    for (uint64_t p = first; p < end && p / CHUNK_PAGES < g_nchunks; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (ck)
            __atomic_and_fetch(&ck->flags[p % CHUNK_PAGES], (uint8_t)~(F_MIRROR | F_DIRTY | F_FRESH | F_MARK),
                               __ATOMIC_RELEASE);
    }
}

void nvn_track_dirty_all(uint64_t addr, uint64_t size)
{
    if (!g_ready)
        return;
    uint64_t first, end;
    track_pages(addr, size, &first, &end);
    uint64_t stamp = __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE) + 1;
    bool any = false;
    for (uint64_t p = first; p < end && p / CHUNK_PAGES < g_nchunks; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (ck && (ck->flags[p % CHUNK_PAGES] & F_MIRROR)) {
            set_dirty_by(ck, (uint32_t)(p % CHUNK_PAGES), stamp, 4);
            any = true;
        }
    }
    if (any)
        __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
}

uint64_t nvn_track_epoch(void) { return __atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE); }

bool nvn_track_any(uint64_t addr, uint64_t size)
{
    if (!g_ready || !size)
        return false;
    uint64_t hp = NVN_VM_HOST_PAGE;
    for (uint64_t p = addr / hp, end = (addr + size + hp - 1) / hp; p < end; p++) {
        if (p / CHUNK_PAGES >= g_nchunks)
            return true;
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (ck && (__atomic_load_n(&ck->flags[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) & F_MIRROR))
            return true;
    }
    return false;
}

bool nvn_track_shadow_set(uint64_t addr, uint64_t size, nvn_track_shadow *s)
{
    if (!g_ready || !size || addr % NVN_SHADOW_UNIT || NVN_VM_HOST_PAGE % NVN_SHADOW_UNIT)
        return false;
    uint64_t per = NVN_VM_HOST_PAGE / NVN_SHADOW_UNIT, first = addr / NVN_SHADOW_UNIT;
    uint64_t end = (addr + size + NVN_SHADOW_UNIT - 1) / NVN_SHADOW_UNIT;
    bool ok = true;
    pthread_mutex_lock(&g_lock);
    for (uint64_t u = first; u < end && u / per / CHUNK_PAGES < g_nchunks; u++) {
        chunk *ck = g_chunks[u / per / CHUNK_PAGES];
        if (!ck)
            continue;
        if (!ck->shadow && s) {
            nvn_track_shadow **v = calloc((size_t)CHUNK_PAGES * per, sizeof *v);
            if (!v) {
                ok = false;
                continue;
            }
            __atomic_store_n(&ck->shadow, v, __ATOMIC_SEQ_CST);
        }
        if (ck->shadow)
            __atomic_store_n(&ck->shadow[u % (CHUNK_PAGES * per)], s, __ATOMIC_SEQ_CST);
    }
    pthread_mutex_unlock(&g_lock);
    /* a hook that loaded the old shadow is counted in g_shadow_busy; one that counts itself later loads NULL */
    while (!s && __atomic_load_n(&g_shadow_busy, __ATOMIC_SEQ_CST))
        ;
    return ok;
}

uint64_t nvn_track_shadow_copies(void) { return __atomic_load_n(&g_shadow_copies, __ATOMIC_RELAXED); }

uint64_t nvn_track_stamp(void) { return __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE); }

bool nvn_track_cpu_since(uint64_t addr, uint64_t size, uint64_t stamp)
{
    if (!g_ready || !NVN_VM_HOST_PAGE || !size)
        return false;
    uint64_t hp = NVN_VM_HOST_PAGE;
    for (uint64_t p = addr / hp, end = (addr + size + hp - 1) / hp; p < end; p++) {
        if (p / CHUNK_PAGES >= g_nchunks)
            return false;
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (ck && __atomic_load_n(&ck->cstamp[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) > stamp)
            return true;
        /* a page tracked by marks has no CPU stamp: a mark not yet taken may be one made after stamp */
        if (ck && (__atomic_load_n(&ck->flags[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) & F_MARK) &&
            nvn_dirty_any(p * hp, (p + 1) * hp))
            return true;
    }
    return false;
}

bool nvn_track_page_dirty(uint64_t addr)
{
    if (!g_ready || !NVN_VM_HOST_PAGE)
        return false;
    uint64_t p = addr / NVN_VM_HOST_PAGE;
    if (p / CHUNK_PAGES >= g_nchunks)
        return false;
    chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
    /* A harvest clears a mark before it dirties the page: one in progress is waited out and the page read again. */
    for (;;) {
        uint64_t seq = __atomic_load_n(&g_hseq, __ATOMIC_SEQ_CST);
        if (seq & 1)
            continue;
        uint8_t fl = ck ? __atomic_load_n(&ck->flags[p % CHUNK_PAGES], __ATOMIC_SEQ_CST) : 0;
        bool dirty = (fl & F_MIRROR) && ((fl & F_DIRTY) || ((fl & F_MARK) && nvn_dirty_any(p * NVN_VM_HOST_PAGE,
                                                                                            (p + 1) * NVN_VM_HOST_PAGE)));
        if (dirty || __atomic_load_n(&g_hseq, __ATOMIC_SEQ_CST) == seq)
            return dirty;
    }
}

uint64_t nvn_track_tracked_bytes(void)
{
    if (!g_ready)
        return 0;
    uint64_t pages = 0;
    for (uint64_t c = 0; c < g_nchunks; c++) {
        chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
        for (uint32_t i = 0; ck && i < CHUNK_PAGES; i++)
            pages += (__atomic_load_n(&ck->flags[i], __ATOMIC_RELAXED) & F_MIRROR) != 0;
    }
    return pages * NVN_VM_HOST_PAGE;
}

unsigned nvn_track_since(uint64_t addr, uint64_t size, uint64_t take)
{
    if (!g_ready || !size)
        return 0;
    uint64_t hp = NVN_VM_HOST_PAGE;
    unsigned out = 0;
    for (uint64_t p = addr / hp, end = (addr + size + hp - 1) / hp; p < end; p++) {
        chunk *ck = p / CHUNK_PAGES < g_nchunks ? __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE) : NULL;
        uint32_t i = (uint32_t)(p % CHUNK_PAGES);
        uint8_t fl = ck ? __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) : 0;
        if (!(fl & F_MIRROR))
            out |= NVN_SINCE_UNTRACKED;
        else if ((fl & F_DIRTY) || __atomic_load_n(&ck->ctake[i], __ATOMIC_ACQUIRE) > take)
            out |= NVN_SINCE_WRITTEN;
        if (out == (NVN_SINCE_WRITTEN | NVN_SINCE_UNTRACKED))
            break;
    }
    return out;
}

/**
 * @brief Arms the pages [first, last) of chunk ck (global page numbers from base) that the policy lets the guest write,
 * so the next write to them faults and dirties them again. Runs of pages the guest cannot write are left unarmed: only a
 * map change alters them.
 */
static void arm(chunk *ck, uint64_t base, uint32_t first, uint32_t last, bool consume)
{
    uint64_t hp = NVN_VM_HOST_PAGE;
    raise_enter();
    /* the collector copies these pages next (an upload, a take): pending GPU bytes land first */
    for (uint32_t k = first; k < last && !__atomic_load_n(&g_skip_land, __ATOMIC_ACQUIRE); k++)
        land_if_pending(base + k, NVN_LAND_UPLOAD);
    for (uint32_t k = first; k < last;) {
        if (!arms(__atomic_load_n(&ck->flags[k], __ATOMIC_ACQUIRE)) || !nvn_vm_host_writable((base + k) * hp)) {
            if (consume)
                __atomic_and_fetch(&ck->flags[k], (uint8_t)~(F_DIRTY | F_FRESH), __ATOMIC_RELEASE);
            k++;
            continue;
        }
        uint32_t e = k;
        while (e < last && arms(__atomic_load_n(&ck->flags[e], __ATOMIC_ACQUIRE)) &&
               nvn_vm_host_writable((base + e) * hp))
            e++;
        prot_hold held = protection_lock(ck, k, e);
        for (uint32_t j = k; j < e; j++)
            __atomic_or_fetch(&ck->flags[j], F_EVER | F_ON, __ATOMIC_RELEASE);
        watch_ro((base + k) * hp, (uint64_t)(e - k) * hp);
        if (fault_window_hook)
            fault_window_hook(NVN_WINDOW_ARM);
        /* A fault that opened first is covered by this take. One that opens later must dirty the page anew. */
        if (consume)
            for (uint32_t j = k; j < e; j++)
                __atomic_and_fetch(&ck->flags[j], (uint8_t)~(F_DIRTY | F_FRESH), __ATOMIC_RELEASE);
        protection_unlock(held);
        k = e;
    }
    raise_leave();
}

static void collect(uint64_t take, bool take_marks, void (*run)(void *user, uint64_t addr, uint64_t size, bool fresh),
                    void *user);

void nvn_track_collect(void (*run)(void *user, uint64_t addr, uint64_t size, bool fresh), void *user)
{
    collect(0, true, run, user);
}

void nvn_track_collect_at(uint64_t take, void (*run)(void *user, uint64_t addr, uint64_t size, bool fresh), void *user)
{
    collect(take, true, run, user);
}

void nvn_track_collect_taken(void (*run)(void *user, uint64_t addr, uint64_t size, bool fresh), void *user)
{
    collect(0, false, run, user);
}

void nvn_track_harvest(void)
{
    if (g_ready)
        harvest();
}

void nvn_track_harvest_range(uint64_t addr, uint64_t size)
{
    if (!g_ready || !size || !marks_on())
        return;
    uint64_t hp = NVN_VM_HOST_PAGE;
    harvest_range(addr / hp * hp, (addr + size + hp - 1) / hp * hp, false);
}

bool nvn_track_marks_on(void) { return marks_on(); }

static void collect(uint64_t take, bool take_marks, void (*run)(void *user, uint64_t addr, uint64_t size, bool fresh),
                    void *user)
{
    if (!g_ready)
        return;
    if (take_marks)
        harvest();
    uint64_t hp = NVN_VM_HOST_PAGE;
    for (uint64_t c = 0; c < g_nchunks; c++) {
        chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
        if (!ck || !__atomic_exchange_n(&ck->dirty, 0, __ATOMIC_ACQ_REL))
            continue;
        for (uint32_t i = 0; i < CHUNK_PAGES;) {
            uint8_t fl = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE);
            if (!(fl & F_MIRROR) || !(fl & F_DIRTY)) {
                i++;
                continue;
            }
            bool fresh = fl & F_FRESH;
            uint32_t e = i + 1;
            while (e < CHUNK_PAGES) {
                uint8_t f2 = __atomic_load_n(&ck->flags[e], __ATOMIC_ACQUIRE);
                if (!(f2 & F_MIRROR) || !(f2 & F_DIRTY) || !!(f2 & F_FRESH) != fresh)
                    break;
                e++;
            }
            for (uint32_t j = i; j < e; j++) {
                if (take)
                    __atomic_store_n(&ck->ctake[j], take, __ATOMIC_RELEASE);
            }
            arm(ck, c * CHUNK_PAGES, i, e, true);
            run(user, (c * CHUNK_PAGES + i) * hp, (uint64_t)(e - i) * hp, fresh);
            i = e;
        }
    }
}

static void (*write_window_hook)(uint64_t page);

void nvn_track_write_window_hook(void (*fn)(uint64_t page)) { write_window_hook = fn; }

/** @brief The part of s inside [lo, hi), as [*a, *b); false when empty. */
static bool seg_clip(const nvn_rw_seg *s, uint64_t lo, uint64_t hi, uint64_t *a, uint64_t *b)
{
    *a = s->addr > lo ? s->addr : lo;
    *b = s->addr + s->n < hi ? s->addr + s->n : hi;
    return *a < *b;
}

/** @brief Writes segs[i, j) clipped to the host page at p (one page), armed or as is; see nvn_track_write. */
static void write_page(const uint8_t *mem, const nvn_rw_seg *segs, uint32_t i, uint32_t j, uint64_t p, nvn_rw_count *out,
                       uint64_t *stamp)
{
    uint64_t hp = NVN_VM_HOST_PAGE, e = p + hp, a, b;
    chunk *ck = NULL;
    if (g_ready && hp && p / hp / CHUNK_PAGES < g_nchunks)
        ck = __atomic_load_n(&g_chunks[p / hp / CHUNK_PAGES], __ATOMIC_ACQUIRE);
    uint32_t pi = (uint32_t)(p / hp % CHUNK_PAGES);
    raise_enter();
    /* the layer's write lands over pending GPU bytes only after they land */
    if (ck)
        land_if_pending(p / hp, NVN_LAND_SYNC);
    uint8_t fl = ck ? __atomic_load_n(&ck->flags[pi], __ATOMIC_ACQUIRE) : 0;
    bool armed = (fl & F_MIRROR) && (fl & F_ON) && nvn_vm_host_writable(p);
    static _Thread_local uint8_t *snap;
    static _Thread_local uint64_t snap_size;
    if (armed && snap_size < hp) {
        uint8_t *n = realloc(snap, hp);
        armed = n != NULL;
        if (n) {
            snap = n;
            snap_size = hp;
        }
    }
    /* open, write and read only again as one step of the page's group: a collector's rearm or a fault's open between
     * them would leave the page writable with F_DIRTY clear (the group comes before the vm lock, as in a fault) */
    prot_hold held = {0};
    if (armed) {
        held = protection_lock(ck, pi, pi + 1);
        armed = (__atomic_load_n(&ck->flags[pi], __ATOMIC_ACQUIRE) & F_ON) && nvn_vm_host_writable(p);
    }
    if (armed) {
        pthread_mutex_lock(&NVN_VM_LOCK);
        memcpy(snap, mem + p, hp);
        armed = nvn_vm_host_access(p, hp, true) == 0;
        if (!armed)
            pthread_mutex_unlock(&NVN_VM_LOCK);
    }
    if (!armed && held.ck)
        protection_unlock(held);
    /* Not armed (or it could not be opened): written as is; an armed page that still faults is a guest-visible write
     * the hook dirties, as before. */
    for (uint32_t k = i; k < j; k++)
        if (seg_clip(&segs[k], p, e, &a, &b))
            nvn_land_bytes(mem + a, segs[k].src + (a - segs[k].addr), b - a);
    if (!armed) {
        raise_leave();
        out->plain++;
        return;
    }
    if (write_window_hook)
        write_window_hook(p);
    watch_ro(p, hp);
    pthread_mutex_unlock(&NVN_VM_LOCK);
    protection_unlock(held);
    raise_leave();
    /* Read-only again: a guest write from here faults. One that ran while the page was open changed bytes the
     * segments did not write, or bytes they wrote after they wrote them; one before that the segments wrote over, as
     * a device write after it would. */
    bool raced = false;
    uint64_t at = p;
    for (uint32_t k = i; k < j && !raced; k++) {
        if (!seg_clip(&segs[k], p, e, &a, &b))
            continue;
        raced = memcmp(mem + at, snap + (at - p), a - at) || memcmp(mem + a, segs[k].src + (a - segs[k].addr), b - a);
        at = b;
    }
    raced = raced || memcmp(mem + at, snap + (at - p), e - at);
    if (!*stamp)
        *stamp = __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL);
    put_cstamp(ck, pi, *stamp);
    if (raced) {
        set_dirty_by(ck, pi, *stamp, 5);
        __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
        out->raced++;
    }
    out->armed++;
}

void nvn_track_write(const nvn_rw_seg *segs, uint32_t nsegs, nvn_rw_count *out)
{
    uint64_t hp = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096, prev = 0;
    bool sorted = true;
    for (uint32_t k = 0; k < nsegs && sorted; k++) {
        if (!segs[k].n)
            continue;
        uint64_t at;
        if (!nvn_guest_range((nvn_guest_view){ 0 }, segs[k].addr, segs[k].n, &at))
            return;
        sorted = segs[k].addr >= prev;
        prev = segs[k].addr + segs[k].n;
    }
    if (!sorted) {
        for (uint32_t k = 0; k < nsegs; k++)
            nvn_track_write(&segs[k], 1, out);
        return;
    }
    uint64_t stamp = 0, lo = UINT64_MAX, hi = 0;
    uint32_t i = 0;
    while (i < nsegs && !segs[i].n)
        i++;
    uint64_t pos = i < nsegs ? segs[i].addr : 0;
    while (i < nsegs) {
        uint64_t p = pos / hp * hp, e = p + hp;
        uint32_t j = i;
        while (j < nsegs && segs[j].addr < e)
            j++;
        uint64_t armed = out->armed;
        write_page(NVN_VM_BASE, segs, i, j, p, out, &stamp);
        if (out->armed != armed) {
            lo = p < lo ? p : lo;
            hi = e > hi ? e : hi;
        }
        while (i < nsegs && (!segs[i].n || segs[i].addr + segs[i].n <= e))
            i++;
        if (i < nsegs)
            pos = segs[i].addr > e ? segs[i].addr : e;
    }
    if (hi > lo)
        log_range(lo, hi);
}

#define WW_RANGES 8u

static struct {
    uint64_t lo[WW_RANGES], hi[WW_RANGES];
    uint32_t n, hits;
} ww;
static pthread_once_t ww_once = PTHREAD_ONCE_INIT;

bool nvn_wwatch_parse(const char *e)
{
    ww.n = 0;
    for (const char *at = e; *at;) {
        char *end;
        uint64_t a = strtoull(at, &end, 0), n = *end == ':' ? strtoull(end + 1, &end, 0) : 0;
        if ((*end && *end != ',') || !n || ww.n == WW_RANGES) {
            rl_log(RL_LOG_WARN, "nvn", "RELIFT_GUEST_WRITE_WATCH \"%s\" is not up to %u <addr>:<len>, comma separated; the "
                   "watch is off", e, WW_RANGES);
            ww.n = 0;
            return false;
        }
        nvn_wwatch_add(a, n);
        at = *end ? end + 1 : end;
    }
    return ww.n != 0;
}

static void ww_init(void)
{
    const char *e = getenv("RELIFT_GUEST_WRITE_WATCH");
    if (e && *e)
        nvn_wwatch_parse(e);
}

void nvn_wwatch_set(uint64_t addr, uint64_t len)
{
    pthread_once(&ww_once, ww_init);
    ww.n = 0;
    __atomic_store_n(&ww.hits, 0, __ATOMIC_RELAXED);
    if (len)
        nvn_wwatch_add(addr, len);
}

void nvn_wwatch_add(uint64_t addr, uint64_t len)
{
    if (!len || ww.n == WW_RANGES)
        return;
    ww.lo[ww.n] = addr;
    ww.hi[ww.n++] = addr + len;
    rl_log(RL_LOG_INFO, "nvn", "guest write watch: [0x%" PRIx64 ", 0x%" PRIx64 ")", addr, addr + len);
}

bool nvn_wwatch_active(void)
{
    pthread_once(&ww_once, ww_init);
    return ww.n != 0;
}

uint32_t nvn_wwatch_hits(void) { return __atomic_load_n(&ww.hits, __ATOMIC_RELAXED); }

bool nvn_wwatch_note(uint64_t guest, uint64_t size, const char *what)
{
    pthread_once(&ww_once, ww_init);
    if (!size)
        return false;
    bool hit = false;
    for (uint32_t i = 0; i < ww.n && !hit; i++)
        hit = guest < ww.hi[i] && guest + size > ww.lo[i];
    if (!hit)
        return false;
    if (__atomic_fetch_add(&ww.hits, 1, __ATOMIC_RELAXED) < 2000)
        rl_log(RL_LOG_WARN, "nvn", "guest write watch: %s writes [0x%" PRIx64 ", 0x%" PRIx64 ") (noted from host %p)",
               what, guest, guest + size, __builtin_return_address(0));
    return true;
}
