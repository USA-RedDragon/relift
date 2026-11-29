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
 */
#include "nvn_capture.h"
#include "nvn_priv.h"
#include "nvn_watch.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

bool nvn_capture_on(void)
{
    if (C.on < 0) {
        const char *e = getenv("RELIFT_NVN_CAPTURE");
        C.on = e && *e == '1';
    }
    return C.on;
}

void nvn_capture_force(int on) { C.on = on; }

/** @brief RELIFT_NVN_CAPTURE_AT_FLUSH (default 1): FlushMappedRange takes a capture; 0 takes only at submit and signal. */
static bool at_flush(void)
{
    if (C.at_flush < 0) {
        const char *e = getenv("RELIFT_NVN_CAPTURE_AT_FLUSH");
        C.at_flush = !e || !*e || strcmp(e, "0") != 0;
    }
    return C.at_flush;
}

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
    uint64_t page = hos.vm.host_page ? hos.vm.host_page : 4096;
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
    uint64_t page = hos.vm.host_page ? hos.vm.host_page : 4096;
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
    uint64_t page = hos.vm.host_page ? hos.vm.host_page : 4096;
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
    nvn_track_collect(take_run, &t);
    uint64_t take = t.take;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    C.takes++;
    C.ns += (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec));
    pthread_mutex_unlock(&C.mu);
    return take;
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
    if (!nvn_capture_on() || frames <= 0)
        return;
    static uint64_t late0, bytes0, takes0, ns0;
    uint64_t late, bytes, takes, ns;
    nvn_capture_stats(&late, &bytes, &takes, &ns);
    static uint64_t fl0, ft0;
    uint64_t fl = __atomic_load_n(&C.flushes, __ATOMIC_RELAXED), ft = __atomic_load_n(&C.flush_takes, __ATOMIC_RELAXED);
    rl_log(RL_LOG_INFO, "nvn",
           "captures per present: %.1f takes (%.1f of them at a flush, of %.1f flushes), %.1f KiB copied, %.2f ms taking, "
           "%.1f late page reads",
           (double)(takes - takes0) / frames, (double)(ft - ft0) / frames, (double)(fl - fl0) / frames,
           (double)(bytes - bytes0) / 1024 / frames, (double)(ns - ns0) / 1e6 / frames, (double)(late - late0) / frames);
    fl0 = fl;
    ft0 = ft;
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
