#define NVN_COMMIT_TRACK
#include "nvn_memory.h"
/**
 * @file nvn_capture.c
 * @brief Captures at submit (RELIFT_NVN_CAPTURE): at each take (a queue submit, a CPU event signal) the guest pages
 * written since the last take are copied into a capture, so a replay that runs after the guest went on can read
 * memory as it was at its own take (notes/capture-design.md; Longshot's submit-time capture, design only).
 *
 * A replay of take k reads page P (nvn_capture_read):
 * 1. live, when no capture after k holds P and the tracker does not have P dirty (not written since k);
 * 2. else from the newest capture at or before k that holds P: its bytes are P's bytes at take k, because no capture
 *    between it and k holds P;
 * 3. else (written since k, its bytes at k in no capture kept) live, counted as late: the loss is measured.
 * Captures are kept in a ring of NVN_CAPTURE_KEEP; a take reuses the oldest one's buffer (kept blocks: a fresh block
 * costs a page fault per page).
 *
 * The replay's own CPU writes (RELIFT_NVN_REPLAY_WRITES, nvn_replay_writev_at) keep the rule true: they leave armed
 * pages armed and unmarked, and go into live memory and into the captures later readers of the page would take.
 */
#include "nvn_capture.h"
#include "nvn_priv.h"
#include "nvn_watch.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

_Thread_local bool (*nvn_range_read_guard)(uint64_t guest, uint64_t size);

/** @brief One run of captured bytes: guest [addr, addr + size) at offset off of the capture's data. */
typedef struct cap_run {
    uint64_t addr, size, off;
} cap_run;

/** @brief One take's capture: its number, its runs in address order and their bytes. */
typedef struct cap {
    uint64_t take;
    cap_run *runs;
    uint32_t nruns, cap_runs;
    uint8_t *data;
    uint64_t used, cap_data;
} cap;

static struct {
    pthread_mutex_t mu;
    cap ring[NVN_CAPTURE_KEEP];
    /** @brief The number of the last take (0: none yet). */
    uint64_t last;
    uint64_t late, bytes, takes, ns;
    /** @brief FlushMappedRange calls seen and the takes they made. */
    uint64_t flushes, flush_takes;
    int on, at_flush;
} C = { .mu = PTHREAD_MUTEX_INITIALIZER, .on = -1, .at_flush = -1 };

/** @brief RELIFT_NVN_READ_STATS as set (read once; a test's choice stands). */
static bool nvn_rd_stats_env(void)
{
    if (nvn_rd_stats_flag < 0) {
        const char *e = getenv("RELIFT_NVN_READ_STATS");
        nvn_rd_stats_flag = e && *e && strcmp(e, "0") != 0;
    }
    return nvn_rd_stats_flag > 0;
}

/**
 * @brief Whether takes are made: for the read statistics (RELIFT_NVN_READ_STATS) or a test. The replay reads guest
 * memory live: the bytes the console's driver reads at a call are taken at that call (command data, deferred bind
 * arrays, program keys), and what the GPU reads it reads after the submit and before the work is reported finished,
 * as the replay does, so a copy of every written page at each submit served no reader.
 */
bool nvn_capture_on(void)
{
    if (C.on < 0)
        C.on = nvn_rd_stats_env() ? 1 : 0;
    return C.on > 0;
}

void nvn_capture_force(int on) { C.on = on; }

/** @brief Whether FlushMappedRange takes a capture too (a test's choice); takes are at submits and signals: 82 flushes a
 * frame each armed the written pages again for nothing the replay reads earlier than its submit. */
static bool at_flush(void) { return C.at_flush > 0; }

void nvn_capture_at_flush_force(int on) { C.at_flush = on; }

uint64_t nvn_capture_take_flush(const uint8_t *mem)
{
    if (!nvn_capture_on())
        return 0;
    __atomic_add_fetch(&C.flushes, 1, __ATOMIC_RELAXED);
    if (!at_flush())
        return 0;
    __atomic_add_fetch(&C.flush_takes, 1, __ATOMIC_RELAXED);
    return nvn_capture_take(mem);
}

static cap *slot_of(uint64_t take) { return &C.ring[take % NVN_CAPTURE_KEEP]; }

/** @brief The capture of take, or NULL when it is not kept. */
static cap *held(uint64_t take)
{
    if (!take || take > C.last)
        return NULL;
    cap *c = slot_of(take);
    return c->take == take ? c : NULL;
}

/** @brief nvn_capture_begin with C.mu held. */
static uint64_t begin_locked(void)
{
    uint64_t take = ++C.last;
    cap *c = slot_of(take);
    c->take = take;
    c->nruns = 0;
    c->used = 0;
    return take;
}

uint64_t nvn_capture_begin(void)
{
    pthread_mutex_lock(&C.mu);
    uint64_t take = begin_locked();
    pthread_mutex_unlock(&C.mu);
    return take;
}

/** @brief nvn_capture_add with C.mu held. */
static bool add_locked(uint64_t take, const uint8_t *mem, uint64_t addr, uint64_t size)
{
    cap *c = held(take);
    bool ok = c != NULL;
    if (ok && c->nruns == c->cap_runs) {
        uint32_t n = c->cap_runs ? c->cap_runs * 2 : 256;
        cap_run *nr = realloc(c->runs, sizeof *nr * n);
        ok = nr != NULL;
        if (ok) {
            c->runs = nr;
            c->cap_runs = n;
        }
    }
    if (ok && c->used + size > c->cap_data) {
        uint64_t n = c->cap_data ? c->cap_data : (uint64_t)4 << 20;
        while (n < c->used + size)
            n *= 2;
        uint8_t *nd = realloc(c->data, n);
        ok = nd != NULL;
        if (ok) {
            c->data = nd;
            c->cap_data = n;
        }
    }
    if (ok) {
        /* Runs arrive in address order from the tracker; one out of order is put in place. */
        uint32_t at = c->nruns;
        while (at && c->runs[at - 1].addr > addr)
            at--;
        memmove(&c->runs[at + 1], &c->runs[at], sizeof c->runs[0] * (c->nruns - at));
        c->runs[at] = (cap_run){ addr, size, c->used };
        c->nruns++;
        memcpy(c->data + c->used, mem + addr, size);
        c->used += size;
        C.bytes += size;
    }
    return ok;
}

bool nvn_capture_add(uint64_t take, const uint8_t *mem, uint64_t addr, uint64_t size)
{
    pthread_mutex_lock(&C.mu);
    bool ok = add_locked(take, mem, addr, size);
    pthread_mutex_unlock(&C.mu);
    return ok;
}

/** @brief The run of c holding guest byte a, or NULL. */
static const cap_run *run_at(const cap *c, uint64_t a)
{
    uint32_t lo = 0, hi = c->nruns;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (c->runs[mid].addr + c->runs[mid].size <= a)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < c->nruns && c->runs[lo].addr <= a ? &c->runs[lo] : NULL;
}

/** @brief The tracker's take on page a: dirty (written since the last collect). Tests replace it. */
static bool (*written_now)(uint64_t a) = nvn_track_page_dirty;

void nvn_capture_written_hook(bool (*fn)(uint64_t a)) { written_now = fn ? fn : nvn_track_page_dirty; }

void nvn_capture_read(uint64_t take, const uint8_t *mem, uint64_t guest, void *dst, uint64_t n)
{
    uint8_t *out = dst;
    uint64_t page = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096;
    pthread_mutex_lock(&C.mu);
    while (n) {
        uint64_t end = (guest / page + 1) * page, k = end - guest < n ? end - guest : n;
        bool newer = written_now(guest);
        for (uint64_t t = take + 1; !newer && t <= C.last; t++) {
            const cap *c = held(t);
            newer = c && run_at(c, guest);
        }
        const uint8_t *src = mem + guest;
        if (newer) {
            const cap_run *hit = NULL;
            const cap *from = NULL;
            for (uint64_t t = take; t && t + NVN_CAPTURE_KEEP > C.last && !hit; t--) {
                const cap *c = held(t);
                if (c && (hit = run_at(c, guest)))
                    from = c;
            }
            if (hit)
                src = from->data + hit->off + (guest - hit->addr);
            else
                C.late++;
        }
        memcpy(out, src, k);
        out += k;
        guest += k;
        n -= k;
    }
    pthread_mutex_unlock(&C.mu);
}

/** @brief The take the replay on this thread reads as (0: live), and its scratch: blocks that stay put until reset. */
static _Thread_local uint64_t t_take;
typedef struct scratch_block {
    struct scratch_block *next;
    uint64_t used, size;
    uint8_t bytes[];
} scratch_block;
static _Thread_local scratch_block *t_blocks, *t_cur;

void nvn_capture_replay_begin(uint64_t take)
{
    t_take = nvn_capture_on() ? take : 0;
    t_cur = t_blocks;
    for (scratch_block *b = t_blocks; b; b = b->next)
        b->used = 0;
}

uint64_t nvn_capture_replay_take(void) { return t_take; }

/** @brief n bytes of this thread's scratch, valid until the next nvn_capture_replay_begin; NULL without memory. */
static uint8_t *scratch(uint64_t n)
{
    n = (n + 15) & ~(uint64_t)15;
    while (t_cur && t_cur->used + n > t_cur->size)
        t_cur = t_cur->next;
    if (!t_cur) {
        uint64_t size = n > ((uint64_t)8 << 20) ? n : (uint64_t)8 << 20;
        scratch_block *b = malloc(sizeof *b + size);
        if (!b)
            return NULL;
        b->used = 0;
        b->size = size;
        b->next = NULL;
        scratch_block **tail = &t_blocks;
        while (*tail)
            tail = &(*tail)->next;
        *tail = b;
        t_cur = b;
    }
    uint8_t *p = t_cur->bytes + t_cur->used;
    t_cur->used += n;
    return p;
}

const uint8_t *nvn_capture_view(const uint8_t *mem, uint64_t guest, uint64_t n)
{
    uint64_t take = t_take;
    if (!take || !n)
        return mem + guest;
    uint64_t page = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096;
    bool newer = false;
    pthread_mutex_lock(&C.mu);
    for (uint64_t a = guest / page * page; a < guest + n && !newer; a += page) {
        newer = written_now(a);
        for (uint64_t t = take + 1; !newer && t <= C.last; t++) {
            const cap *c = held(t);
            newer = c && run_at(c, a);
        }
    }
    pthread_mutex_unlock(&C.mu);
    if (!newer)
        return mem + guest;
    uint8_t *out = scratch(n);
    if (!out)
        return mem + guest;
    nvn_capture_read(take, mem, guest, out, n);
    return out;
}

int nvn_rd_stats_flag = -1;

void nvn_rd_stats_force(int on) { nvn_rd_stats_flag = on; }

/** @brief The most takes a counted replay read was behind the newest take, since the last report. */
static uint64_t rd_behind;

#define RD_SITES 512u
#define RD_COUNTS 8

/** @brief RELIFT_NVN_READ_STATS: per read site (open addressing by the site string's address), its counts. */
static struct {
    const char *name;
    uint64_t n[RD_COUNTS];
} RD[RD_SITES];

static uint32_t rd_slot(const char *site)
{
    uint32_t h = (uint32_t)(((uintptr_t)site >> 3) * 2654435761u) % RD_SITES;
    for (uint32_t k = 0; k < RD_SITES; k++, h = (h + 1) % RD_SITES) {
        const char *at = __atomic_load_n(&RD[h].name, __ATOMIC_ACQUIRE);
        if (at == site)
            return h;
        if (!at) {
            const char *none = NULL;
            if (__atomic_compare_exchange_n(&RD[h].name, &none, site, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ||
                none == site)
                return h;
        }
    }
    return UINT32_MAX;
}

/** @brief Whether every page of [guest, guest + n) written after take has its bytes at take in a kept capture. */
static bool rd_kept(uint64_t take, uint64_t guest, uint64_t n)
{
    uint64_t page = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096;
    bool kept = true;
    pthread_mutex_lock(&C.mu);
    for (uint64_t a = guest / page * page; a < guest + n && kept; a += page) {
        if (!(nvn_track_since(a, 1, take) & NVN_SINCE_WRITTEN))
            continue;
        const cap_run *hit = NULL;
        for (uint64_t t = take; t && t + NVN_CAPTURE_KEEP > C.last && !hit; t--) {
            const cap *c = held(t);
            hit = c ? run_at(c, a) : NULL;
        }
        kept = hit != NULL;
    }
    pthread_mutex_unlock(&C.mu);
    return kept;
}

void nvn_rd_note(const char *site, const uint8_t *mem, uint64_t guest, uint64_t n)
{
    if (nvn_vk_range_worker())
        return;
    if (!nvn_rd_stats_env() || !n)
        return;
    uint32_t s = rd_slot(site);
    if (s == UINT32_MAX)
        return;
    uint64_t *c = RD[s].n;
    __atomic_add_fetch(&c[0], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&c[1], n, __ATOMIC_RELAXED);
    uint64_t take = t_take;
    if (!take) {
        __atomic_add_fetch(&c[6], 1, __ATOMIC_RELAXED);
        return;
    }
    uint64_t behind = __atomic_load_n(&C.last, __ATOMIC_RELAXED) - take;
    if (behind > __atomic_load_n(&rd_behind, __ATOMIC_RELAXED))
        __atomic_store_n(&rd_behind, behind, __ATOMIC_RELAXED);
    unsigned since = mem == NVN_VM_BASE ? nvn_track_since(guest, n, take) : NVN_SINCE_UNTRACKED;
    if (since & NVN_SINCE_UNTRACKED)
        __atomic_add_fetch(&c[5], 1, __ATOMIC_RELAXED);
    if (!(since & NVN_SINCE_WRITTEN))
        return;
    __atomic_add_fetch(&c[2], 1, __ATOMIC_RELAXED);
    bool kept = rd_kept(take, guest, n);
    __atomic_add_fetch(&c[kept ? 3 : 4], 1, __ATOMIC_RELAXED);
    uint8_t *was = kept ? malloc(n) : NULL;
    if (!was)
        return;
    nvn_capture_read(take, mem, guest, was, n);
    if (memcmp(was, mem + guest, n))
        __atomic_add_fetch(&c[7], 1, __ATOMIC_RELAXED);
    free(was);
}

bool nvn_rd_site_counts(const char *site, uint64_t out[8])
{
    for (uint32_t i = 0; i < RD_SITES; i++) {
        const char *at = __atomic_load_n(&RD[i].name, __ATOMIC_ACQUIRE);
        if (at && !strcmp(at, site)) {
            for (int k = 0; k < RD_COUNTS; k++)
                out[k] = __atomic_load_n(&RD[i].n[k], __ATOMIC_RELAXED);
            return true;
        }
    }
    return false;
}

void nvn_rd_report(double frames)
{
    if (nvn_rd_stats_flag <= 0 || frames <= 0)
        return;
    static uint64_t last[RD_SITES][RD_COUNTS];
    static uint64_t d[RD_SITES][RD_COUNTS];
    uint64_t sum[RD_COUNTS] = { 0 };
    for (uint32_t i = 0; i < RD_SITES; i++)
        for (int k = 0; k < RD_COUNTS; k++) {
            uint64_t v = __atomic_load_n(&RD[i].n[k], __ATOMIC_RELAXED);
            d[i][k] = v - last[i][k];
            last[i][k] = v;
            sum[k] += d[i][k];
        }
    uint64_t behind = __atomic_exchange_n(&rd_behind, 0, __ATOMIC_RELAXED);
    rl_log(RL_LOG_INFO, "nvn",
           "replay reads per present: %.1f reads (%.1f KiB), %.1f of a page written after their take: %.1f with the "
           "take's bytes kept (%.1f of them differ from live), %.1f late; %.1f of untracked pages, %.1f by inline "
           "replay; %.1f MiB tracked; a replay read at most %llu takes behind the guest",
           (double)sum[0] / frames, (double)sum[1] / 1024 / frames, (double)sum[2] / frames, (double)sum[3] / frames,
           (double)sum[7] / frames, (double)sum[4] / frames, (double)sum[5] / frames, (double)sum[6] / frames,
           (double)nvn_track_tracked_bytes() / (1024 * 1024), (unsigned long long)behind);
    char line[8192];
    int at = 0;
    for (;;) {
        uint32_t best = UINT32_MAX;
        for (uint32_t i = 0; i < RD_SITES; i++)
            if (d[i][0] && (best == UINT32_MAX || d[i][2] > d[best][2] || (d[i][2] == d[best][2] && d[i][0] > d[best][0])))
                best = i;
        if (best == UINT32_MAX || at >= (int)sizeof line - 200)
            break;
        const uint64_t *v = d[best];
        at += snprintf(line + at, sizeof line - (size_t)at,
                       "%s%s %.1f (%.1f KiB; newer %.1f, kept %.1f, differ %.1f, late %.1f, untracked %.1f, inline %.1f)",
                       at ? "; " : "", RD[best].name, (double)v[0] / frames, (double)v[1] / 1024 / frames,
                       (double)v[2] / frames, (double)v[3] / frames, (double)v[7] / frames, (double)v[4] / frames,
                       (double)v[5] / frames, (double)v[6] / frames);
        d[best][0] = 0;
    }
    if (at)
        rl_log(RL_LOG_INFO, "nvn", "replay reads per present by site: %s", line);
}

uint64_t nvn_capture_last(void)
{
    pthread_mutex_lock(&C.mu);
    uint64_t t = C.last;
    pthread_mutex_unlock(&C.mu);
    return t;
}

/** @brief What a take's tracker callback copies from and into. */
typedef struct take_ctx {
    const uint8_t *mem;
    uint64_t take;
} take_ctx;

/** @brief RELIFT_NVN_CAPTURE_DIFF=1: pages copied, and of them equal to the page in the newest older capture holding it,
 * and held by no older capture kept (C.mu held). Says how much of the copy is pages the fault grouping opened but the
 * guest did not change. */
static struct {
    int on;
    uint64_t pages, same, first;
} cd = { .on = -1 };

static void diff_run(uint64_t take, const uint8_t *mem, uint64_t addr, uint64_t size)
{
    uint64_t page = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096;
    for (uint64_t a = addr; a < addr + size; a += page) {
        cd.pages++;
        const cap_run *r = NULL;
        const cap *c = NULL;
        for (uint64_t t = take - 1; t && t + NVN_CAPTURE_KEEP > take && !r; t--)
            if ((c = held(t)) != NULL)
                r = run_at(c, a);
        if (!r) {
            cd.first++;
            continue;
        }
        uint64_t n = a + page <= r->addr + r->size ? page : r->addr + r->size - a;
        cd.same += n == page && !memcmp(c->data + r->off + (a - r->addr), mem + a, page);
    }
}

static void take_run(void *user, uint64_t addr, uint64_t size, bool fresh)
{
    (void)fresh;
    const take_ctx *t = user;
    if (__builtin_expect(cd.on < 0, 0)) {
        const char *e = getenv("RELIFT_NVN_CAPTURE_DIFF");
        cd.on = e && *e == '1';
    }
    if (cd.on)
        diff_run(t->take, t->mem, addr, size);
    add_locked(t->take, t->mem, addr, size);
}

uint64_t nvn_capture_take(const uint8_t *mem)
{
    if (!nvn_capture_on())
        return 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    /* The lock is held over the whole take: the tracker clears a page's dirty mark before the run holding it is
     * copied, and a reader between the two would take the page for unwritten and read it live. */
    pthread_mutex_lock(&C.mu);
    take_ctx t = { mem, begin_locked() };
    nvn_track_collect_at(t.take, take_run, &t);
    uint64_t take = t.take;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    C.takes++;
    C.ns += (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec));
    pthread_mutex_unlock(&C.mu);
    return take;
}

/** @brief Replay writes (C.mu held): the counts nvn_replay_write_stats gives, and the newest take one was made at. */
static struct {
    uint64_t n[8];
    uint64_t hi;
    uint64_t site[NVN_RW_SITES][2];
    /** @brief Writes to pages no capture tracks, made without the lock (atomic), their bytes, and by site. */
    uint64_t fast, fast_bytes, site_fast[NVN_RW_SITES];
} RW;

static const char *const rw_site_name[NVN_RW_SITES] = { "reports", "reports at completion", "xfb words", "xfb records",
                                                        "copies", "fills", "uniform updates", "readbacks",
                                                        "getter scratch" };

static int rw_on = -1;
static int8_t rw_ab = -1;

bool nvn_replay_writes_on(void)
{
    return nvn_capture_on() && nvn_flag("RELIFT_NVN_REPLAY_WRITES", &rw_on, &rw_ab) && !nvn_mirror_any();
}

void nvn_replay_writes_force(int on) { rw_on = on; }

/** @brief Puts the replay's bytes [a, a + n) (inside one page) into the captures a reader at or after take k would use
 * for the page (see nvn_replay_writev_at), C.mu held. True when the guest also wrote the page since take k. */
static bool patch_captures(uint64_t k, uint64_t a, const uint8_t *src, uint64_t n)
{
    bool since = written_now(a);
    for (uint64_t t = C.last; t && t + NVN_CAPTURE_KEEP > C.last; t--) {
        cap *c = held(t);
        const cap_run *r = c ? run_at(c, a) : NULL;
        if (!r)
            continue;
        uint64_t m = r->addr + r->size - a < n ? r->addr + r->size - a : n;
        memcpy(c->data + r->off + (a - r->addr), src, m);
        RW.n[5]++;
        if (t <= k)
            break;
        since = true;
    }
    return since;
}

/** Segments reaching the tracker and capture ledger always use absolute VM offsets. */
static void replay_segments(nvn_rw_site site, uint64_t take, const nvn_rw_seg *segs, uint32_t nsegs)
{
    bool publication = site == NVN_RW_REPORT_GPU;
    bool replay_on = nvn_replay_writes_on();
    uint64_t page = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096;
    bool tracked = false;
    for (uint32_t i = 0; replay_on && i < nsegs && !tracked; i++)
        tracked = nvn_track_any(segs[i].addr, segs[i].n);
    if (!tracked) {
        for (uint32_t i = 0; i < nsegs; i++) {
            nvn_notify_write(segs[i].addr, segs[i].n, publication ? NVN_WRITE_PUBLISH : NVN_WRITE_CPU, segs[i].src);
            if (replay_on)
                __atomic_add_fetch(&RW.fast_bytes, segs[i].n, __ATOMIC_RELAXED);
        }
        if (replay_on) {
            __atomic_add_fetch(&RW.fast, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&RW.site_fast[site], 1, __ATOMIC_RELAXED);
        }
        return;
    }
    /* An in-progress report may itself need C.mu. Order before taking the capture lock. */
    for (uint32_t i = 0; i < nsegs; i++)
        nvn_notify_write(segs[i].addr, segs[i].n, publication ? NVN_WRITE_PUBLISH_TRACKED : NVN_WRITE_TRACKED, NULL);
    pthread_mutex_lock(&C.mu);
    uint64_t k = take && take < C.last ? take : C.last;
    if (take && take < RW.hi)
        RW.n[7]++;
    if (take > RW.hi)
        RW.hi = take;
    nvn_rw_count cnt = { 0 };
    nvn_track_write(segs, nsegs, &cnt);
    uint64_t last_page = UINT64_MAX;
    for (uint32_t i = 0; i < nsegs; i++) {
        for (uint64_t a = segs[i].addr, end = a + segs[i].n; a < end;) {
            uint64_t e = (a / page + 1) * page, m = (e < end ? e : end) - a;
            if (patch_captures(k, a, segs[i].src + (a - segs[i].addr), m) && a / page != last_page)
                RW.n[6]++;
            last_page = a / page;
            a += m;
        }

        RW.n[1] += segs[i].n;
        RW.site[site][1] += segs[i].n;
    }
    RW.n[0]++;
    RW.site[site][0]++;
    RW.n[2] += cnt.armed;
    RW.n[3] += cnt.plain;
    RW.n[4] += cnt.raced;
    pthread_mutex_unlock(&C.mu);
}

void nvn_replay_writev_at(nvn_rw_site site, uint64_t take, nvn_guest_view view, const nvn_rw_seg *segs, uint32_t nsegs)
{
    for (uint32_t i = 0; i < nsegs; i++) {
        uint64_t at;
        if (segs[i].n && !nvn_guest_range(view, segs[i].addr, segs[i].n, &at))
            return;
    }
    if (!view.offset) {
        replay_segments(site, take, segs, nsegs);
        return;
    }
    /* Subviews are rare. Preserve ordering without allocating a second segment array. */
    for (uint32_t i = 0; i < nsegs; i++) {
        if (!segs[i].n)
            continue;
        nvn_rw_seg one = segs[i];
        one.addr += view.offset;
        replay_segments(site, take, &one, 1);
    }
}

void nvn_replay_write(nvn_rw_site site, nvn_guest_view view, uint64_t addr, const void *src, uint64_t n)
{
    if (!nvn_guest_range(view, addr, n, &addr))
        return;
    if (!nvn_replay_writes_on()) {
        nvn_rw_seg one = { addr, n, src };
        replay_segments(site, t_take, &one, 1);
        return;
    }
    /* A source in guest memory (a CPU copy) is read first, so a write over it reads what it was, as memmove does. */
    const uint8_t *s = src;
    uint8_t small[256], *tmp = NULL;
    if (s < NVN_VM_BASE + NVN_VM_SIZE && s + n > NVN_VM_BASE) {
        tmp = n <= sizeof small ? small : malloc(n);
        if (!tmp) {
            rl_log(RL_LOG_ERROR, "nvn", "a replay copy of %llu bytes has no memory for its source; not written",
                   (unsigned long long)n);
            return;
        }
        memcpy(tmp, s, n);
        s = tmp;
    }
    nvn_rw_seg seg = { addr, n, s };
    replay_segments(site, t_take, &seg, 1);
    if (tmp != small)
        free(tmp);
}

void nvn_replay_fill32(nvn_rw_site site, nvn_guest_view view, uint64_t addr, uint32_t value, uint64_t n)
{
    if (!nvn_guest_range(view, addr, n, &addr))
        return;
    uint8_t small[256], *tmp = n <= sizeof small ? small : malloc(n);
    if (!tmp) {
        rl_log(RL_LOG_ERROR, "nvn", "a replay fill of %llu bytes has no memory; not written", (unsigned long long)n);
        return;
    }
    for (uint64_t i = 0; i < n; i++)
        tmp[i] = (uint8_t)(value >> (8 * (i % 4)));
    nvn_replay_write(site, (nvn_guest_view){ 0 }, addr, tmp, n);
    if (tmp != small)
        free(tmp);
}

void nvn_replay_write_stats(uint64_t out[8])
{
    pthread_mutex_lock(&C.mu);
    memcpy(out, RW.n, sizeof RW.n);
    pthread_mutex_unlock(&C.mu);
}

void nvn_replay_write_site_stats(nvn_rw_site site, uint64_t *writes, uint64_t *bytes)
{
    pthread_mutex_lock(&C.mu);
    *writes = RW.site[site][0];
    *bytes = RW.site[site][1];
    pthread_mutex_unlock(&C.mu);
}

void nvn_capture_stats(uint64_t *late, uint64_t *bytes, uint64_t *takes, uint64_t *ns)
{
    pthread_mutex_lock(&C.mu);
    *late = C.late;
    *bytes = C.bytes;
    *takes = C.takes;
    *ns = C.ns;
    pthread_mutex_unlock(&C.mu);
}

void nvn_capture_report(double frames)
{
    nvn_rd_report(frames);
    if (!nvn_capture_on() || frames <= 0)
        return;
    static uint64_t late0, bytes0, takes0, ns0;
    uint64_t late, bytes, takes, ns;
    nvn_capture_stats(&late, &bytes, &takes, &ns);
    static uint64_t fl0, ft0;
    uint64_t fl = __atomic_load_n(&C.flushes, __ATOMIC_RELAXED), ft = __atomic_load_n(&C.flush_takes, __ATOMIC_RELAXED);
    static uint64_t mk0[2], ck0[3];
    uint64_t mk[2], ck[3];
    nvn_track_mark_stats(mk);
    nvn_track_check_counts(ck);
    rl_log(RL_LOG_INFO, "nvn",
           "captures per present: %.1f takes (%.1f of them at a flush, of %.1f flushes), %.1f KiB copied, %.2f ms taking, "
           "%.1f late page reads; %.1f pages found written by marks; marks check: %.1f faults checked, %llu unmarked "
           "writes in all, %llu not noted",
           (double)(takes - takes0) / frames, (double)(ft - ft0) / frames, (double)(fl - fl0) / frames,
           (double)(bytes - bytes0) / 1024 / frames, (double)(ns - ns0) / 1e6 / frames, (double)(late - late0) / frames,
           (double)(mk[1] - mk0[1]) / frames, (double)(ck[0] - ck0[0]) / frames, (unsigned long long)ck[1],
           (unsigned long long)ck[2]);
    mk0[0] = mk[0];
    mk0[1] = mk[1];
    ck0[0] = ck[0];
    ck0[1] = ck[1];
    ck0[2] = ck[2];
    fl0 = fl;
    ft0 = ft;
    if (nvn_replay_writes_on()) {
        static uint64_t rw0[8];
        uint64_t rw[8];
        nvn_replay_write_stats(rw);
        double d[8];
        for (int i = 0; i < 8; i++)
            d[i] = (double)(rw[i] - rw0[i]) / frames;
        rl_log(RL_LOG_INFO, "nvn",
               "replay writes per present: %.1f writes, %.1f KiB, %.1f pages opened and armed again, %.1f pages written "
               "open or untracked, %.2f raced by a guest write (dirtied), %.1f capture pages patched, %.1f pages the "
               "guest also wrote since the take, %.2f out of take order (inexact)",
               d[0], d[1] / 1024, d[2], d[3], d[4], d[5], d[6], d[7]);
        memcpy(rw0, rw, sizeof rw);
        static uint64_t s0[NVN_RW_SITES][2];
        char line[1024];
        int at = 0;
        for (int s = 0; s < NVN_RW_SITES; s++) {
            uint64_t w, b;
            nvn_replay_write_site_stats((nvn_rw_site)s, &w, &b);
            if (w != s0[s][0] && at < (int)sizeof line)
                at += snprintf(line + at, sizeof line - (size_t)at, "%s%s %.1f (%.1f KiB)", at ? ", " : "",
                               rw_site_name[s], (double)(w - s0[s][0]) / frames, (double)(b - s0[s][1]) / 1024 / frames);
            s0[s][0] = w;
            s0[s][1] = b;
        }
        if (at)
            rl_log(RL_LOG_INFO, "nvn", "replay writes per present by site: %s", line);
        static uint64_t f0, fb0;
        uint64_t f = __atomic_load_n(&RW.fast, __ATOMIC_RELAXED), fb = __atomic_load_n(&RW.fast_bytes, __ATOMIC_RELAXED);
        rl_log(RL_LOG_INFO, "nvn", "replay writes per present to untracked pages, without the lock: %.1f (%.1f KiB)",
               (double)(f - f0) / frames, (double)(fb - fb0) / 1024 / frames);
        f0 = f;
        fb0 = fb;
    }
    if (cd.on > 0) {
        pthread_mutex_lock(&C.mu);
        rl_log(RL_LOG_INFO, "nvn",
               "capture page diff per present: %.0f pages copied, %.0f equal to their last capture, %.0f in no capture kept",
               (double)cd.pages / frames, (double)cd.same / frames, (double)cd.first / frames);
        cd.pages = cd.same = cd.first = 0;
        pthread_mutex_unlock(&C.mu);
    }
    late0 = late;
    bytes0 = bytes;
    takes0 = takes;
    ns0 = ns;
}