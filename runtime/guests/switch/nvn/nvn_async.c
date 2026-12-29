#include "nvn_memory.h"
/**
 * @file nvn_async.c
 * @brief The replay worker (RELIFT_NVN_ASYNC_REPLAY): one thread that runs queued items in the order they were posted,
 * and the drain every other NVN entry point makes first. See NOTES.md of the lane that made it for the design; in short,
 * a submit's replay can run beside the game's own thread, and anything that could see what replay changes waits for the
 * worker to be idle.
 */
#include "nvn_async.h"
#include <relift/thread_name.h>
#include "nvn_attr.h"
#include "nvn_capture.h"
#include "nvn_priv.h"
#include "nvn_watch.h"
#include "nvn_vk.h"
#include "place.h"

#include "hos.h"

#include <pthread.h>
#if defined(__linux__)
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#endif
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct item {
    nvn_async_fn run;
    void *arg;
    /** @brief Its place in post order (1 for the first): a waiting poster waits until finished reaches it. */
    uint64_t seq;
    /** @brief The last capture when it was posted: what it reads guest memory as (nvn_capture_view). */
    uint64_t take;
    /** @brief The entry point that posted it (a string literal), or NULL, and the guest ranges it names (DRAIN_WHY's range rule). */
    const char *entry;
    uint32_t nr;
    nvn_async_range r[8];
    /** @brief What the pool span wait reads of it (nvn_async_wait_span): its kind, and a submit's set and queue. */
    uint8_t cls;
    const struct nvn_cmdset *set;
    uint64_t queue;
    struct item *next;
} item;

/** @brief Item kinds for the pool span wait: may reach anything; reaches no pool memory; a submit (its commands say). */
enum { CLS_ANY = 0, CLS_NONE, CLS_SUBMIT };

static uint8_t item_cls(const char *entry)
{
    static const char *const none[] = { "nvnQueueFenceSync", "nvnQueueWaitSync", "nvnQueuePresentTexture",
                                        "nvnDeviceFinalizeCommandHandle", "nvnTexturePoolRegisterTexture",
                                        "nvnWindowAcquireTexture", "nvnSyncWait", "nvnQueueFinish" };
    for (size_t i = 0; entry && i < sizeof none / sizeof none[0]; i++)
        if (!strcmp(entry, none[i]))
            return CLS_NONE;
    return CLS_ANY;
}

/** @brief The batch each item's replay recorded into last (nvn_vk_fence_seq at its end), by post number. */
#define VK_RING 4096u
static uint64_t vk_end[VK_RING];
/** @brief Each item's run on the render thread (start, end ns), entry and command count, by post number. */
static int64_t run_t0[VK_RING], run_t1[VK_RING];
static const char *run_entry[VK_RING];
static uint32_t run_cmds[VK_RING];
/** @brief The queue states after an item, asked for by a span wait (under A.mu). */
static bool snap_want;
static uint64_t snap_seq;
static void span_snap_take(uint64_t seq);

static struct {
    pthread_mutex_t mu;
    pthread_cond_t work, idle;
    item *head, *tail;
    bool busy, started;
    /** @brief The item the worker runs (under mu, NULL between items): the range rule and wait records see it. */
    item *running;
    /** @brief When the running item started (RELIFT_NVN_DRAIN_WHY only). */
    int64_t run_t0;
    /** @brief Items posted and items finished, in post order; posters waiting for their own item (render thread). */
    uint64_t posted, finished, guest_progress;
    uint32_t waiters;
    /** @brief Items posted and not yet finished, read without the lock by every entry point's drain. */
    _Atomic uint32_t pending;
} A = { .mu = PTHREAD_MUTEX_INITIALIZER, .work = PTHREAD_COND_INITIALIZER, .idle = PTHREAD_COND_INITIALIZER };

static pthread_cond_t test_drain = PTHREAD_COND_INITIALIZER;
static bool test_drain_watcher; /* Under A.mu. */

static _Thread_local bool t_worker;
/** @brief Whether this worker made itself the frame attribution's thread (nvn_attr_thread). */
static _Thread_local bool t_attr_joined;

/** @brief Under A.mu: each item kind's mean run time on the worker (RELIFT_NVN_DRAIN_WHY), for the work-ahead estimate. */
static struct {
    const char *entry[32];
    double mean_ns[32];
    uint32_t used;
} K;

static int kind_slot(const char *entry)
{
    const char *e = entry ? entry : "other";
    for (uint32_t i = 0; i < K.used; i++)
        if (K.entry[i] == e || !strcmp(K.entry[i], e))
            return (int)i;
    if (K.used == 32)
        return -1;
    K.entry[K.used] = e;
    K.mean_ns[K.used] = 0;
    return (int)K.used++;
}

static void kind_note(const char *entry, int64_t ns)
{
    int k = kind_slot(entry);
    if (k < 0)
        return;
    double v = (double)(ns > 0 ? ns : 0);
    K.mean_ns[k] = K.mean_ns[k] ? K.mean_ns[k] * 0.9 + v * 0.1 : v;
}

/** @brief The post number of the item the worker is running, 0 between items. */
static _Thread_local uint64_t t_seq;

/** @brief The test override of the render thread (-1: none; on unless a test turns it off). */
static int rt_force = -1;

void nvn_render_thread_force(int on) { rt_force = on; }

bool nvn_render_thread_configured(void)
{
    return rt_force != 0;
}

bool nvn_render_thread_on(void)
{
    return !hos_fixed() && rt_force != 0;
}

/** @brief The test override of the game running ahead of the render thread (-1: none; on with captures). */
static int ahead_force = -1;

void nvn_rt_ahead_force(int on) { ahead_force = on; }

bool nvn_rt_ahead_on(void)
{
    return ahead_force != 0;
}

bool nvn_rt_ahead_entry(const char *entry)
{
    static const char *const ahead[] = { "nvnQueueSubmitCommands", "nvnEventSignal", "nvnQueueFenceSync",
                                         "nvnQueueWaitSync", "nvnQueuePresentTexture",
                                         "nvnDeviceFinalizeCommandHandle", "nvnTexturePoolRegisterTexture",
                                         "nvnSamplerPoolRegisterSampler" };
    if (!entry)
        return false;
    for (size_t i = 0; i < sizeof ahead / sizeof ahead[0]; i++)
        if (!strcmp(entry, ahead[i]))
            return true;
    return false;
}

bool nvn_async_enabled(void)
{
    if (hos_fixed())
        return false;
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_ASYNC_REPLAY");
        on = e && *e == '1';
    }
    if (on || nvn_render_thread_on())
        return true;
    /* The render thread was just switched off (an A/B arm at a present): what it still has queued runs first. */
    if (atomic_load_explicit(&A.pending, memory_order_acquire))
        nvn_async_drain();
    return false;
}

/**
 * @brief RELIFT_NVN_RENDER_PLACE=0 (dev, lane and debug-key builds only; player packages always place it,
 * RL_NO_DEBUG_STUB): the render thread keeps no core of its own and no raised priority (place.h), as before. An in-run
 * A/B takes it (RELIFT_NVN_AB=RENDER_PLACE:<n>): the placement is applied and undone at the arm's presents.
 */
static bool render_place_on(void)
{
#if defined(RL_NO_DEBUG_STUB)
    return true;
#else
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_RENDER_PLACE", &on, &is_ab) != 0;
#endif
}

static void *worker_main(void *arg)
{
    (void)arg;
    rl_thread_name("relift-render");
    t_worker = true;
    uint64_t presents = 0;
    rl_place_render_tick(render_place_on(), presents);
    pthread_mutex_lock(&A.mu);
    for (;;) {
        if (nvn_window_parked_present_pending()) {
            pthread_mutex_unlock(&A.mu);
            nvn_window_pump_presents();
            pthread_mutex_lock(&A.mu);
            if (!A.head && nvn_window_parked_present_pending()) {
                struct timespec check;
                clock_gettime(CLOCK_REALTIME, &check);
                check.tv_nsec += 1000000;
                check.tv_sec += check.tv_nsec / 1000000000;
                check.tv_nsec %= 1000000000;
                pthread_cond_timedwait(&A.work, &A.mu, &check);
                continue;
            }
        }
        if (NVN_ATTR_ON() && !t_attr_joined) {
            /* Attribution turned on after this thread started (a test): it becomes the attributed thread now. */
            t_attr_joined = true;
            nvn_attr_thread();
        }
        if (NVN_ATTR_ON() && !A.head) {
            /* No job: the render thread waits for a game thread to post one (the frame's game part). */
            uint64_t w0 = rl_clock_ns();
            while (!A.head)
                pthread_cond_wait(&A.work, &A.mu);
            nvn_attr_span_ending_now(NVN_ATTR_IDLE, (int64_t)(rl_clock_ns() - w0));
        }
        while (!A.head)
            pthread_cond_wait(&A.work, &A.mu);
        item *it = A.head;
        A.head = it->next;
        if (!A.head)
            A.tail = NULL;
        A.busy = true;
        A.running = it;
        bool waited = A.waiters != 0;
        A.run_t0 = nvn_why_on() ? rl_clock_ns() : 0;
        pthread_mutex_unlock(&A.mu);
        nvn_capture_replay_begin(it->take);
        t_seq = it->seq;
        if (NVN_ATTR_ON()) {
            nvn_attr_item_begin(it->seq, it->entry, it->set ? it->set->n : 0, it->set ? it->set->pool : 0,
                                it->set ? it->set->start : 0, waited);
            nvn_attr_begin(it->entry ? it->entry : "job");
        }
        run_t0[it->seq % VK_RING] = rl_clock_ns();
        run_entry[it->seq % VK_RING] = it->entry;
        run_cmds[it->seq % VK_RING] = it->set ? it->set->n : 0;
        it->run(it->arg);
        run_t1[it->seq % VK_RING] = rl_clock_ns();
        nvn_vk_tline_span('J', run_t0[it->seq % VK_RING], run_t1[it->seq % VK_RING], it->entry);
        if (NVN_ATTR_ON()) {
            nvn_attr_end();
            pthread_mutex_lock(&A.mu);
            waited = A.waiters != 0;
            pthread_mutex_unlock(&A.mu);
            nvn_attr_item_end(waited);
            if (it->entry && !strcmp(it->entry, "nvnQueuePresentTexture"))
                nvn_attr_present(nvn_ab_arm_now());
        }
        nvn_span_item_done(it->seq, it->entry);
        if (it->entry && !strcmp(it->entry, "nvnQueuePresentTexture"))
            rl_place_render_tick(render_place_on(), ++presents);
        t_seq = 0;
        nvn_capture_replay_begin(0);
        __atomic_store_n(&vk_end[it->seq % VK_RING], nvn_vk_fence_seq(), __ATOMIC_RELEASE);
        pthread_mutex_lock(&A.mu);
        if (snap_want) {
            /* a span wait asked for the queue states as this item left them: the worker alone writes them */
            span_snap_take(it->seq);
            snap_want = false;
        }
        if (A.run_t0)
            kind_note(it->entry, rl_clock_ns() - A.run_t0);
        A.running = NULL;
        if (!it->entry || (strcmp(it->entry, "nvnQueueFinish") && strcmp(it->entry, "nvnWindowAcquireDeferred")))
            A.guest_progress++;
        free(it);
        A.busy = false;
        A.finished++;
        atomic_fetch_sub_explicit(&A.pending, 1, memory_order_release);
        if (!A.head || A.waiters)
            pthread_cond_broadcast(&A.idle);
    }
    return NULL;
}

/** @brief Render-thread jobs by the entry point that posted them since the last report: count and wait, under A.mu. */
static struct {
    const char *name[32];
    uint64_t n[32], ns[32];
    uint32_t used;
} J;

static void job_note(const char *name, int64_t ns)
{
    uint32_t i = 0;
    while (i < J.used && J.name[i] != name)
        i++;
    if (i == J.used) {
        if (J.used == 32)
            return;
        J.name[J.used++] = name;
    }
    J.n[i]++;
    J.ns[i] += (uint64_t)(ns > 0 ? ns : 0);
}

/** @brief The post numbers of the last two presents handed to the worker (under A.mu). */
static uint64_t present_last, present_prev;

static bool post_item(const char *entry, nvn_async_fn run, void *arg, const nvn_async_range *r, uint32_t n,
                      const struct nvn_cmdset *set, uint64_t queue, bool acquire_sync, bool force_wait)
{
    /* Guest-clock waits must run on the scheduled guest thread, not this host worker. */
    if (hos_fixed())
        return false;
    item *it = calloc(1, sizeof *it);
    if (!it)
        return false;
    /* the guest's writes before the call handed on may be read by its replay: a watch collects marks once after it */
    nvn_watch_guest_sync();
    it->entry = entry;
    it->cls = set ? CLS_SUBMIT : item_cls(entry);
    it->set = set;
    it->queue = queue;
    it->nr = n < 8 ? n : 8;
    if (r && it->nr)
        memcpy(it->r, r, it->nr * sizeof *r);
    it->run = run;
    it->arg = arg;
    it->take = nvn_capture_last();
    bool wait = !t_worker && (force_wait || (nvn_render_thread_on() && !(nvn_rt_ahead_entry(entry) && nvn_rt_ahead_on())));
    pthread_mutex_lock(&A.mu);
    if (!A.started) {
        pthread_t th;
        if (pthread_create(&th, NULL, worker_main, NULL) != 0) {
            pthread_mutex_unlock(&A.mu);
            free(it);
            return false;
        }
        pthread_detach(th);
        A.started = true;
    }
    it->seq = ++A.posted;
    uint64_t seq = it->seq;
    if (entry && !strcmp(entry, "nvnQueuePresentTexture")) {
        present_prev = present_last;
        present_last = seq;
    }
    if (A.tail)
        A.tail->next = it;
    else
        A.head = it;
    A.tail = it;
    atomic_fetch_add_explicit(&A.pending, 1, memory_order_relaxed);
    pthread_cond_signal(&A.work);
    if (!wait) {
        pthread_mutex_unlock(&A.mu);
        return true;
    }
    /* The index comes from the window, not from replay. Immediately after a present, allow recording while
     * that frame replays, with the same one-frame limit as readback. The sync stays behind the present in
     * the FIFO: it cannot make the texture available until the GPU and display waits have both finished. */
    if (acquire_sync && nvn_rt_ahead_on())
        seq = present_last && present_last == seq - 1 ? present_prev : seq - 1;
    pthread_mutex_unlock(&A.mu);
    nvn_core_leave();
    int64_t t0 = rl_clock_ns();
    pthread_mutex_lock(&A.mu);
    A.waiters++;
    while (A.finished < seq)
        pthread_cond_wait(&A.idle, &A.mu);
    A.waiters--;
    int64_t end = rl_clock_ns();
    job_note(entry ? entry : "other", end - t0);
    pthread_mutex_unlock(&A.mu);
    nvn_vk_tline_span('A', t0, end, entry);
    nvn_core_return();
    return true;
}

bool nvn_async_post_ranges(const char *entry, nvn_async_fn run, void *arg, const nvn_async_range *r, uint32_t n)
{
    return post_item(entry, run, arg, r, n, NULL, 0, false, false);
}

bool nvn_async_post_submit(const char *entry, nvn_async_fn run, void *arg, uint64_t queue, const struct nvn_cmdset *s)
{
    return post_item(entry, run, arg, NULL, 0, s, queue, false, false);
}

bool nvn_async_post_acquire(nvn_async_fn run, void *arg)
{
    return post_item("nvnWindowAcquireTexture", run, arg, NULL, 0, NULL, 0, true, false);
}

bool nvn_async_post_at(const char *entry, nvn_async_fn run, void *arg)
{
    return nvn_async_post_ranges(entry, run, arg, NULL, 0);
}

bool nvn_async_post(nvn_async_fn run, void *arg) { return nvn_async_post_at(NULL, run, arg); }

bool nvn_async_post_wait(const char *entry, nvn_async_fn run, void *arg)
{
    return !t_worker && post_item(entry, run, arg, NULL, 0, NULL, 0, false, true);
}

uint64_t nvn_async_guest_progress(void)
{
    pthread_mutex_lock(&A.mu);
    uint64_t progress = A.guest_progress;
    pthread_mutex_unlock(&A.mu);
    return progress;
}

void nvn_render_thread_report(double frames)
{
    if (frames <= 0 || !(nvn_render_thread_configured() || nvn_drain_stats_on()))
        return;
    char line[1400];
    int len = 0;
    line[0] = 0;
    pthread_mutex_lock(&A.mu);
    for (uint32_t i = 0; i < J.used && len < (int)sizeof line - 120; i++)
        len += snprintf(line + len, sizeof line - (size_t)len, "%s%s %.1f (%.2f ms)", i ? ", " : "",
                        J.name[i] + (strncmp(J.name[i], "nvn", 3) ? 0 : 3), (double)J.n[i] / frames,
                        (double)J.ns[i] / 1e6 / frames);
    memset(J.n, 0, sizeof J.n);
    memset(J.ns, 0, sizeof J.ns);
    pthread_mutex_unlock(&A.mu);
    nvn_vk_lock_stats ls;
    nvn_vk_lock_stats_take(&ls);
    rl_log(RL_LOG_INFO, "nvn",
           "render thread %s per present: jobs %s; nvn_lock waits game %.1f (%.2f ms), render %.1f (%.2f ms); device "
           "waits under nvn_lock game %.1f (%.2f ms), render %.1f (%.2f ms)",
           nvn_render_thread_on() ? "on" : "off", *line ? line : "none", (double)ls.wait_n[0] / frames,
           (double)ls.wait_ns[0] / 1e6 / frames, (double)ls.wait_n[1] / frames, (double)ls.wait_ns[1] / 1e6 / frames,
           (double)ls.dev_n[0] / frames, (double)ls.dev_ns[0] / 1e6 / frames, (double)ls.dev_n[1] / frames,
           (double)ls.dev_ns[1] / 1e6 / frames);
    char sites[1200];
    nvn_vk_game_dev_sites(sites, sizeof sites, frames);
    if (*sites)
        rl_log(RL_LOG_INFO, "nvn", "device waits game threads made under nvn_lock per present, by where they took it: %s",
               sites);
}

/** @brief Under A.mu: the items queued or running and the entry point of the oldest. */
static void queue_census(nvn_why_ahead *a)
{
    uint32_t n = 0, cnt[32] = { 0 };
    double ms[32] = { 0 };
    const item *first = A.running;
    a->ms = 0;
    a->kinds[0] = 0;
    a->running = A.running ? (A.running->entry ? A.running->entry : "other") : NULL;
    a->running_ms = A.running && A.run_t0 ? (double)(rl_clock_ns() - A.run_t0) / 1e6 : 0;
    if (A.running) {
        int k = kind_slot(A.running->entry);
        double left = 0;
        if (k >= 0) {
            left = K.mean_ns[k] - (double)(A.run_t0 ? rl_clock_ns() - A.run_t0 : 0);
            left = left > 0 ? left / 1e6 : 0;
            cnt[k]++;
            ms[k] += left;
        }
        a->ms += left;
    }
    for (const item *it = A.head; it; it = it->next) {
        if (!first)
            first = it;
        n++;
        int k = kind_slot(it->entry);
        if (k >= 0) {
            cnt[k]++;
            ms[k] += K.mean_ns[k] / 1e6;
            a->ms += K.mean_ns[k] / 1e6;
        }
    }
    a->queued = n + (A.running ? 1u : 0u);
    a->oldest = first ? (first->entry ? first->entry : "other") : NULL;
    int len = 0;
    for (int t = 0; t < 3; t++) {
        int best = -1;
        for (uint32_t i = 0; i < K.used; i++)
            if (cnt[i] && (best < 0 || ms[i] > ms[best]))
                best = (int)i;
        if (best < 0)
            break;
        const char *nm = K.entry[best] + (strncmp(K.entry[best], "nvn", 3) ? 0 : 3);
        int w = snprintf(a->kinds + len, sizeof a->kinds - (size_t)len, "%s%s x%u %.2f ms", t ? ", " : "", nm,
                         cnt[best], ms[best]);
        if (w < 0 || len + w >= (int)sizeof a->kinds)
            break;
        len += w;
        cnt[best] = 0;
    }
}

static void why_wait_ahead(const char *site, int64_t ns, const nvn_why_ahead *a);

static _Atomic uint64_t drain_ns;

uint64_t nvn_async_drain_ns(void) { return atomic_load_explicit(&drain_ns, memory_order_relaxed); }

/**
 * @brief With A.mu held, before a drain blocks: gives up the calling guest thread's core (nvn_core_leave) as every
 * other blocking NVN wait does, so threads of that core run while the render thread finishes. True when this call left
 * it; the caller then takes it back with nvn_core_return once A.mu is let go.
 */
static bool drain_leaves_core(void)
{
    if (nvn_core_left())
        return false;
    pthread_mutex_unlock(&A.mu);
    nvn_core_leave();
    pthread_mutex_lock(&A.mu);
    return nvn_core_left();
}

void nvn_async_drain_prev_present(void)
{
    if (t_worker || !atomic_load_explicit(&A.pending, memory_order_acquire))
        return;
    bool why = nvn_why_on();
    int64_t t0 = why ? rl_clock_ns() : 0;
    pthread_mutex_lock(&A.mu);
    uint64_t upto = present_prev;
    nvn_why_ahead ah = { 0 };
    if (why)
        queue_census(&ah);
    bool waited = A.finished < upto;
    bool left = waited && drain_leaves_core();
    /* the worker wakes waiters on each item only while one is counted (else only when it runs dry) */
    A.waiters++;
    while (A.finished < upto)
        pthread_cond_wait(&A.idle, &A.mu);
    A.waiters--;
    pthread_mutex_unlock(&A.mu);
    if (left)
        nvn_core_return();
    if (why && waited)
        why_wait_ahead("drain-prev-present", rl_clock_ns() - t0, &ah);
}

void nvn_async_drain(void)
{
    if (t_worker || !atomic_load_explicit(&A.pending, memory_order_acquire))
        return;
    struct timespec t0, t1;
    bool why = nvn_why_on();
    nvn_why_ahead ah = { 0 };
    clock_gettime(CLOCK_MONOTONIC, &t0);
    pthread_mutex_lock(&A.mu);
    /* Only the items posted before the call: work another thread posts while it waits cannot be something the call
     * needs (it was not queued when the call began), and chasing it made drains with ~1 ms queued wait 19-25 ms
     * (in one measured workload, 110-115 items were posted during each wait). */
    uint64_t posted0 = A.posted;
    if (why)
        queue_census(&ah);
    bool left = A.finished < posted0 && drain_leaves_core();
    A.waiters++;
    if (test_drain_watcher)
        pthread_cond_signal(&test_drain);
    while (A.finished < posted0)
        pthread_cond_wait(&A.idle, &A.mu);
    A.waiters--;
    ah.posted_during = (uint32_t)(A.posted - posted0);
    pthread_mutex_unlock(&A.mu);
    if (left)
        nvn_core_return();
    clock_gettime(CLOCK_MONOTONIC, &t1);
    if (why)
        why_wait_ahead("drain", (t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec), &ah);
    atomic_fetch_add_explicit(&drain_ns, (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec)),
                              memory_order_relaxed);
}

bool nvn_async_await_drain_for_test(unsigned ms)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += (long)(ms % 1000) * 1000000;
    until.tv_sec += ms / 1000 + until.tv_nsec / 1000000000;
    until.tv_nsec %= 1000000000;
    pthread_mutex_lock(&A.mu);
    test_drain_watcher = true;
    while (!A.waiters && !pthread_cond_timedwait(&test_drain, &A.mu, &until)) {
    }
    bool waiting = A.waiters != 0;
    test_drain_watcher = false;
    pthread_mutex_unlock(&A.mu);
    return waiting;
}

bool nvn_async_on_worker(void) { return t_worker; }

bool nvn_async_adjacent_submit(uint64_t queue)
{
    if (!t_worker)
        return false;
    pthread_mutex_lock(&A.mu);
    bool adjacent = A.running && A.running->set && A.running->queue == queue && A.head && A.head->set &&
                    A.head->queue == queue && A.head->take == A.running->take;
    pthread_mutex_unlock(&A.mu);
    return adjacent;
}

uint64_t nvn_async_replay_seq(void) { return t_seq; }

uint64_t nvn_async_posted(void)
{
    pthread_mutex_lock(&A.mu);
    uint64_t n = A.posted;
    pthread_mutex_unlock(&A.mu);
    return n;
}

uint64_t nvn_async_finished(void)
{
    pthread_mutex_lock(&A.mu);
    uint64_t n = A.finished;
    pthread_mutex_unlock(&A.mu);
    return n;
}

uint32_t nvn_async_pending(void) { return atomic_load_explicit(&A.pending, memory_order_acquire); }

static uint64_t g_stack_top;

void nvn_async_set_stack(uint64_t top) { g_stack_top = top; }

rl_ctx *nvn_async_snapshot(const rl_ctx *c)
{
    rl_ctx *snap = malloc(sizeof *snap);
    if (!snap)
        return NULL;
    *snap = *c;
    /* The worker's own guest stack: the game's thread goes on using the one it had. */
    if (g_stack_top)
        snap->sp = g_stack_top;
    return snap;
}

bool nvn_drain_stats_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_DRAIN_STATS");
        on = e && *e && strcmp(e, "0") != 0;
    }
    return on != 0;
}

/** @brief The draining procs counted for RELIFT_NVN_DRAIN_STATS, each given a slot at its first call. */
static struct {
    pthread_mutex_t mu;
    struct {
        const char *name;
        _Atomic uint64_t calls, drains, ns;
    } p[256];
    uint32_t n;
} D = { .mu = PTHREAD_MUTEX_INITIALIZER };

void nvn_drain_count(const char *name, int *slot, int64_t waited, bool drained)
{
    if (!nvn_drain_stats_on())
        return;
    int s = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (s < 0) {
        pthread_mutex_lock(&D.mu);
        s = *slot;
        if (s < 0 && D.n < sizeof D.p / sizeof D.p[0]) {
            s = (int)D.n;
            D.p[s].name = name;
            __atomic_store_n(&D.n, D.n + 1, __ATOMIC_RELEASE);
            __atomic_store_n(slot, s, __ATOMIC_RELEASE);
        }
        pthread_mutex_unlock(&D.mu);
        if (s < 0)
            return;
    }
    if (drained) {
        atomic_fetch_add_explicit(&D.p[s].drains, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&D.p[s].ns, (uint64_t)(waited > 0 ? waited : 0), memory_order_relaxed);
    } else
        atomic_fetch_add_explicit(&D.p[s].calls, 1, memory_order_relaxed);
}

void nvn_drain_stats_report(double frames)
{
    if (!nvn_drain_stats_on() || frames <= 0)
        return;
    uint32_t n = __atomic_load_n(&D.n, __ATOMIC_ACQUIRE);
    uint64_t calls[256], drains[256], ns[256];
    for (uint32_t i = 0; i < n; i++) {
        calls[i] = atomic_exchange_explicit(&D.p[i].calls, 0, memory_order_relaxed);
        drains[i] = atomic_exchange_explicit(&D.p[i].drains, 0, memory_order_relaxed);
        ns[i] = atomic_exchange_explicit(&D.p[i].ns, 0, memory_order_relaxed);
    }
    char line[1200];
    int len = 0;
    line[0] = 0;
    for (int k = 0; k < 12 && len < (int)sizeof line - 120; k++) {
        uint32_t best = UINT32_MAX;
        for (uint32_t i = 0; i < n; i++)
            if (calls[i] && (best == UINT32_MAX || calls[i] > calls[best]))
                best = i;
        if (best == UINT32_MAX)
            break;
        len += snprintf(line + len, sizeof line - (size_t)len, "%s%s %.1f (%.1f drained, %.2f ms)", k ? ", " : "",
                        D.p[best].name + (strncmp(D.p[best].name, "nvn", 3) ? 0 : 3), (double)calls[best] / frames,
                        (double)drains[best] / frames, (double)ns[best] / 1e6 / frames);
        calls[best] = 0;
    }
    rl_log(RL_LOG_INFO, "nvn", "draining procs per present: %s", *line ? line : "none");
}

bool nvn_async_narrow_drains(void)
{
#if defined(RL_NO_DEBUG_STUB)
    return true;
#else
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_DRAIN_NARROW", &on, &is_ab) != 0;
#endif
}

bool nvn_async_defer(const char *entry, nvn_async_fn run, void *arg)
{
    if (t_worker || !atomic_load_explicit(&A.pending, memory_order_acquire) || !nvn_async_post_at(entry, run, arg)) {
        run(arg);
        return false;
    }
    return true;
}
/* ---- RELIFT_NVN_DRAIN_WHY: the reason behind each wait made on the guest's behalf ---- */

static const char *const why_names[NVN_WHY_KINDS] = { "unconditional", "range", "remade", "gpu-write", "idle" };

/** @brief -2 unread; -1 off; else the dump threshold in µs (INT64_MAX: per-present summaries only). */
static int64_t why_dump_us = -2;
static int64_t why_force_us = -1;

void nvn_why_force(int64_t dump_us) { why_force_us = dump_us; }

static int64_t why_threshold(void)
{
    if (why_force_us >= 0)
        return why_force_us;
    if (why_dump_us == -2) {
        const char *e = getenv("RELIFT_NVN_DRAIN_WHY");
        if (!e || !*e || !strcmp(e, "0"))
            why_dump_us = -1;
        else if (!strcmp(e, "1"))
            why_dump_us = INT64_MAX; /* summaries only */
        else
            why_dump_us = (int64_t)(strtod(e, NULL) * 1000.0);
    }
    return why_dump_us;
}

bool nvn_why_on(void) { return why_threshold() >= 0; }

static _Thread_local const char *t_why_proc;
/** @brief The DRAIN-class proc the thread is inside (named by its wrap until it returns). */
static _Thread_local const char *t_why_wrap;

void nvn_why_wrap(const char *proc)
{
    if (nvn_why_on())
        t_why_wrap = t_why_proc = proc;
}
static _Thread_local struct {
    bool set;
    nvn_why_kind kind;
    uint64_t lo, hi, obj, seq;
    int64_t cmd;
    const char *what;
} t_why;

void nvn_why_proc(const char *proc)
{
    if (nvn_why_on())
        t_why_proc = proc;
}

void nvn_why_set(nvn_why_kind kind, uint64_t lo, uint64_t hi, uint64_t obj, const char *what)
{
    if (!nvn_why_on())
        return;
    t_why.set = true;
    t_why.kind = kind;
    t_why.lo = lo;
    t_why.hi = hi;
    t_why.obj = obj;
    t_why.seq = 0;
    t_why.cmd = -1;
    t_why.what = what;
}

bool nvn_why_object(uint64_t addr, uint64_t size)
{
    if (!nvn_why_on() || !size)
        return false;
    bool hit = false;
    pthread_mutex_lock(&A.mu);
    const item *it = A.running ? A.running : A.head;
    while (it && !hit) {
        for (uint32_t i = 0; i < it->nr && !hit; i++)
            if (it->r[i].lo < addr + size && addr < it->r[i].hi) {
                hit = true;
                t_why.set = true;
                t_why.kind = NVN_WHY_RANGE;
                t_why.lo = it->r[i].lo;
                t_why.hi = it->r[i].hi;
                t_why.obj = addr;
                t_why.seq = it->seq;
                t_why.cmd = it->r[i].cmd;
                t_why.what = it->entry ? it->entry : "other";
            }
        it = it == A.running ? A.head : it->next;
    }
    pthread_mutex_unlock(&A.mu);
    return hit;
}

/** @brief Per-present totals by (proc, reason), under W.mu; the last record for the tests. */
static struct {
    pthread_mutex_t mu;
    uint64_t present;
    struct {
        const char *proc;
        nvn_why_kind kind;
        uint32_t n;
        uint64_t ns, max_ns;
        nvn_why_rec last;
    } e[64];
    uint32_t used;
    bool have_last;
    nvn_why_rec last;
} W = { .mu = PTHREAD_MUTEX_INITIALIZER };

static void why_describe(const nvn_why_rec *r, char *buf, size_t size)
{
    int n = snprintf(buf, size, "%s", why_names[r->kind]);
    if (n < 0 || (size_t)n >= size)
        return;
    switch (r->kind) {
    case NVN_WHY_RANGE:
        snprintf(buf + n, size - (size_t)n, " [0x%llx,0x%llx) by queued item %llu (%s) cmd %lld, object 0x%llx",
                 (unsigned long long)r->lo, (unsigned long long)r->hi, (unsigned long long)r->seq,
                 r->what ? r->what : "?", (long long)r->cmd, (unsigned long long)r->obj);
        break;
    case NVN_WHY_REMADE:
        snprintf(buf + n, size - (size_t)n, " object 0x%llx%s%s", (unsigned long long)r->obj, r->what ? " " : "",
                 r->what ? r->what : "");
        break;
    case NVN_WHY_GPU_WRITE:
        snprintf(buf + n, size - (size_t)n, " [0x%llx,0x%llx)%s%s", (unsigned long long)r->lo,
                 (unsigned long long)r->hi, r->what ? " " : "", r->what ? r->what : "");
        break;
    default:
        if (r->what)
            snprintf(buf + n, size - (size_t)n, " (%s)", r->what);
        break;
    }
}

void nvn_why_wait(const char *site, int64_t ns, uint32_t queued, const char *oldest)
{
    nvn_why_ahead a = { .queued = queued, .oldest = oldest };
    why_wait_ahead(site, ns, &a);
}

static void why_wait_ahead(const char *site, int64_t ns, const nvn_why_ahead *ah)
{
    uint32_t queued = ah->queued;
    const char *oldest = ah->oldest;
    int64_t thr = why_threshold();
    if (thr < 0)
        return;
    nvn_why_rec r = { .kind = t_why.set ? t_why.kind : NVN_WHY_UNCOND,
                      .proc = t_why_proc ? t_why_proc : "runtime",
                      .site = site,
                      .what = t_why.set ? t_why.what : NULL,
                      .lo = t_why.lo,
                      .hi = t_why.hi,
                      .seq = t_why.seq,
                      .obj = t_why.obj,
                      .cmd = t_why.set ? t_why.cmd : -1,
                      .wait_ns = (uint64_t)(ns > 0 ? ns : 0),
                      .queued = queued,
                      .oldest = oldest,
                      .ahead_ms = ah->ms,
                      .running = ah->running,
                      .running_ms = ah->running_ms,
                      .posted_during = ah->posted_during };
    snprintf(r.ahead, sizeof r.ahead, "%s", ah->kinds);
    t_why.set = false;
    t_why_proc = t_why_wrap;
    /* the guest thread: its svcGetThreadId id and entry; the host thread id beside it */
    hos_thread *gt = hos_current();
    r.guest_tid = gt ? gt->id : 0;
    r.guest_entry = gt ? gt->entry : 0;
#if defined(__linux__)
    r.host_tid = (uint64_t)syscall(SYS_gettid);
#else
    r.host_tid = 0;
#endif
    pthread_mutex_lock(&W.mu);
    r.present = W.present;
    W.last = r;
    W.have_last = true;
    uint32_t i = 0;
    while (i < W.used && !(W.e[i].proc == r.proc && W.e[i].kind == r.kind))
        i++;
    if (i == W.used && W.used < 64)
        W.e[W.used++] = (__typeof__(W.e[0])){ .proc = r.proc, .kind = r.kind };
    if (i < W.used) {
        W.e[i].n++;
        W.e[i].ns += r.wait_ns;
        if (r.wait_ns >= W.e[i].max_ns) {
            W.e[i].max_ns = r.wait_ns;
            W.e[i].last = r;
        }
    }
    pthread_mutex_unlock(&W.mu);
    if ((int64_t)(r.wait_ns / 1000) >= thr) {
        char why[256];
        why_describe(&r, why, sizeof why);
        rl_log(RL_LOG_INFO, "nvn",
               "drain-why present %llu: %s waited %.3f ms at %s, why %s; ahead %u items ~%.2f ms (oldest %s; %s; "
               "running %s for %.2f ms; %u posted during the wait); guest thread %llu (entry 0x%llx, host tid %llu)",
               (unsigned long long)r.present, r.proc, (double)r.wait_ns / 1e6, r.site, why, r.queued, r.ahead_ms,
               r.oldest ? r.oldest : "none", *r.ahead ? r.ahead : "-", r.running ? r.running : "none", r.running_ms,
               r.posted_during, (unsigned long long)r.guest_tid,
               (unsigned long long)r.guest_entry, (unsigned long long)r.host_tid);
    }
}

void nvn_why_present(void)
{
    if (!nvn_why_on())
        return;
    pthread_mutex_lock(&W.mu);
    uint64_t present = W.present++;
    nvn_span_present(present);
    nvn_span_wait_report(present);
    char line[1400];
    int len = 0;
    uint64_t total = 0;
    for (uint32_t i = 0; i < W.used; i++)
        total += W.e[i].ns;
    line[0] = 0;
    for (int k = 0; k < 5 && len < (int)sizeof line - 300; k++) {
        uint32_t best = UINT32_MAX;
        for (uint32_t i = 0; i < W.used; i++)
            if (W.e[i].n && (best == UINT32_MAX || W.e[i].ns > W.e[best].ns))
                best = i;
        if (best == UINT32_MAX)
            break;
        char why[256];
        why_describe(&W.e[best].last, why, sizeof why);
        len += snprintf(line + len, sizeof line - (size_t)len,
                        "%s%s %ux %.2f ms (max %.2f, %s, ahead %u ~%.2f ms: %s)", k ? "; " : "", W.e[best].proc,
                        W.e[best].n, (double)W.e[best].ns / 1e6, (double)W.e[best].max_ns / 1e6, why,
                        W.e[best].last.queued, W.e[best].last.ahead_ms,
                        *W.e[best].last.ahead ? W.e[best].last.ahead : "-");
        W.e[best].n = 0;
    }
    W.used = 0;
    pthread_mutex_unlock(&W.mu);
    if (*line)
        rl_log(RL_LOG_INFO, "nvn", "drain-why present %llu: waits %.2f ms: %s", (unsigned long long)present,
               (double)total / 1e6, line);
}

bool nvn_why_last(nvn_why_rec *out)
{
    pthread_mutex_lock(&W.mu);
    bool have = W.have_last;
    if (have)
        *out = W.last;
    pthread_mutex_unlock(&W.mu);
    return have;
}

/* ---- span checks (RELIFT_NVN_POOL_USE=1 with RELIFT_NVN_DRAIN_WHY): see nvn_async.h ---- */

#define SC_MAX 16u

typedef struct span_chk {
    bool used;
    const char *proc;
    uint64_t lo, hi, from, upto, present;
    bool partial;
    uint32_t items, submits, hits, wide, wide_table, wide_store, wide_bindless;
    uint64_t first_seq, first_addr, last_wide_seq;
    const char *first_entry;
    uint32_t first_op;
} span_chk;

static struct {
    pthread_mutex_t mu;
    span_chk c[SC_MAX];
    _Atomic uint32_t active;
    uint64_t sub, sub_wide, sub_table, sub_store, sub_bindless;
    _Atomic uint64_t touches;
} SC = { .mu = PTHREAD_MUTEX_INITIALIZER };

static int sc_on = -1;
static nvn_span_result sc_last;
static bool sc_last_set;

bool nvn_span_last(nvn_span_result *out)
{
    pthread_mutex_lock(&SC.mu);
    bool ok = sc_last_set;
    *out = sc_last;
    pthread_mutex_unlock(&SC.mu);
    return ok;
}
static _Thread_local int t_chk = -1;
static _Thread_local uint32_t t_touch, t_op, t_first_op[SC_MAX];
static _Thread_local uint64_t t_first_addr[SC_MAX];
static _Thread_local uint8_t t_wide;
static _Thread_local bool t_ranged;
static _Atomic uint64_t sc_ranged;

void nvn_span_store_ranged(void) { t_ranged = true; }

bool nvn_span_on(void)
{
    if (__builtin_expect(sc_on < 0, 0))
        sc_on = nvn_pool_use_on() && nvn_why_on();
    return sc_on > 0;
}

void nvn_span_force(int on) { sc_on = on; }

void nvn_span_cmd(uint32_t op) { t_op = op; }

void nvn_span_wide(bool table, bool store, bool bindless)
{
    if (nvn_vk_range_worker())
        return;
    if (sc_on <= 0 || !t_worker)
        return;
    if (store && t_ranged) {
        store = false;
        atomic_fetch_add_explicit(&sc_ranged, 1, memory_order_relaxed);
    }
    t_ranged = false;
    t_wide |= (uint8_t)((table ? 1u : 0u) | (store ? 2u : 0u) | (bindless ? 4u : 0u));
}

void nvn_span_touch(uint64_t guest, uint64_t size)
{
    if (nvn_vk_range_worker())
        return;
    if (sc_on <= 0 || !t_worker || !t_seq || !guest)
        return;
    atomic_fetch_add_explicit(&SC.touches, 1, memory_order_relaxed);
    if (!atomic_load_explicit(&SC.active, memory_order_acquire))
        return;
    uint64_t end = guest + (size ? size : 1);
    pthread_mutex_lock(&SC.mu);
    for (uint32_t k = 0; k < SC_MAX; k++) {
        const span_chk *s = &SC.c[k];
        if (!s->used || t_seq < s->from || t_seq > s->upto || (t_touch & (1u << k)))
            continue;
        if (guest < s->hi && s->lo < end) {
            t_touch |= 1u << k;
            t_first_op[k] = t_op;
            t_first_addr[k] = guest;
        }
    }
    pthread_mutex_unlock(&SC.mu);
}

void nvn_span_item_done(uint64_t seq, const char *entry)
{
    if (sc_on <= 0)
        return;
    bool submit = entry && !strcmp(entry, "nvnQueueSubmitCommands");
    pthread_mutex_lock(&SC.mu);
    if (submit) {
        SC.sub++;
        SC.sub_wide += t_wide != 0;
        SC.sub_table += (t_wide & 1) != 0;
        SC.sub_store += (t_wide & 2) != 0;
        SC.sub_bindless += (t_wide & 4) != 0;
    }
    for (uint32_t k = 0; k < SC_MAX; k++) {
        span_chk *s = &SC.c[k];
        if (!s->used || seq < s->from || seq > s->upto)
            continue;
        s->items++;
        s->submits += submit;
        s->wide += t_wide != 0;
        if (t_wide)
            s->last_wide_seq = seq;
        s->wide_table += (t_wide & 1) != 0;
        s->wide_store += (t_wide & 2) != 0;
        s->wide_bindless += (t_wide & 4) != 0;
        if (t_touch & (1u << k)) {
            s->hits++;
            if (!s->first_seq) {
                s->first_seq = seq;
                s->first_entry = entry;
                s->first_op = t_first_op[k];
                s->first_addr = t_first_addr[k];
            }
        }
    }
    pthread_mutex_unlock(&SC.mu);
    t_touch = 0;
    t_wide = 0;
}

void nvn_span_check_begin(const char *proc, uint64_t lo, uint64_t hi)
{
    t_chk = -1;
    if (!nvn_span_on() || t_worker || hi <= lo)
        return;
    pthread_mutex_lock(&A.mu);
    uint64_t from = A.finished + 1, upto = A.posted;
    bool partial = A.running != NULL;
    pthread_mutex_unlock(&A.mu);
    if (from > upto)
        return;
    pthread_mutex_lock(&SC.mu);
    for (uint32_t k = 0; k < SC_MAX; k++)
        if (!SC.c[k].used) {
            SC.c[k] = (span_chk){ .used = true, .proc = proc, .lo = lo, .hi = hi, .from = from, .upto = upto,
                                  .present = W.present, .partial = partial };
            t_chk = (int)k;
            atomic_fetch_add_explicit(&SC.active, 1, memory_order_release);
            break;
        }
    pthread_mutex_unlock(&SC.mu);
}

void nvn_span_check_end(void)
{
    if (t_chk < 0)
        return;
    uint32_t k = (uint32_t)t_chk;
    t_chk = -1;
    pthread_mutex_lock(&SC.mu);
    uint64_t upto = SC.c[k].upto;
    pthread_mutex_unlock(&SC.mu);
    /* every checked item must have run (the drain made sure; a caller that did not drain waits here) */
    pthread_mutex_lock(&A.mu);
    bool left = A.finished < upto && drain_leaves_core();
    A.waiters++;
    while (A.finished < upto)
        pthread_cond_wait(&A.idle, &A.mu);
    A.waiters--;
    pthread_mutex_unlock(&A.mu);
    if (left)
        nvn_core_return();
    pthread_mutex_lock(&SC.mu);
    span_chk s = SC.c[k];
    SC.c[k].used = false;
    sc_last = (nvn_span_result){ s.items, s.hits, s.wide, s.first_seq, s.first_op };
    sc_last_set = true;
    atomic_fetch_sub_explicit(&SC.active, 1, memory_order_release);
    pthread_mutex_unlock(&SC.mu);
    char lastw[64] = "";
    if (s.last_wide_seq)
        snprintf(lastw, sizeof lastw, ", last wide item %llu of %u", (unsigned long long)(s.last_wide_seq - s.from + 1),
                 s.items);
    char first[200] = "none";
    if (s.first_seq)
        snprintf(first, sizeof first, "item %llu of %u (seq %llu, %s) cmd %s at 0x%llx",
                 (unsigned long long)(s.first_seq - s.from + 1), s.items, (unsigned long long)s.first_seq,
                 s.first_entry ? s.first_entry : "other", nvn_cmd_name(s.first_op), (unsigned long long)s.first_addr);
    rl_log(RL_LOG_INFO, "nvn",
           "span-check present %llu: %s [0x%llx,0x%llx) waited for %u items (%u submits, seq %llu..%llu%s): touched by "
           "%u, first %s; wide %u (table %u, store %u, bindless %u)%s",
           (unsigned long long)s.present, s.proc, (unsigned long long)s.lo, (unsigned long long)s.hi, s.items, s.submits,
           (unsigned long long)s.from, (unsigned long long)s.upto, s.partial ? ", first one running at the call" : "",
           s.hits, first, s.wide, s.wide_table, s.wide_store, s.wide_bindless, lastw);
}

void nvn_span_present(uint64_t present)
{
    if (sc_on <= 0)
        return;
    pthread_mutex_lock(&SC.mu);
    uint64_t n = SC.sub, w = SC.sub_wide, t = SC.sub_table, st = SC.sub_store, b = SC.sub_bindless;
    uint64_t touches = atomic_exchange_explicit(&SC.touches, 0, memory_order_relaxed);
    SC.sub = SC.sub_wide = SC.sub_table = SC.sub_store = SC.sub_bindless = 0;
    pthread_mutex_unlock(&SC.mu);
    rl_log(RL_LOG_INFO, "nvn",
           "span-use present %llu: submits %llu, named %llu, wide %llu (table %llu, store %llu, bindless %llu); %llu "
           "addresses resolved, %llu built-address stores bounded by their records",
           (unsigned long long)present, (unsigned long long)n, (unsigned long long)(n - w), (unsigned long long)w,
           (unsigned long long)t, (unsigned long long)st, (unsigned long long)b, (unsigned long long)touches,
           (unsigned long long)atomic_exchange_explicit(&sc_ranged, 0, memory_order_relaxed));
}

/* ---- pool span waits (RELIFT_NVN_POOL_SPAN): see nvn_async.h ---- */

#include "nvn_module.h"
#include "nvn_sched.h"

#include "nvn_vk.h"

enum { IND_RECORDS = 1024, IND_EVENTS = 4096 };

typedef struct {
    uint64_t guest;
    uint32_t size, words[5];
} ind_record;

struct nvn_indirect_snap {
    uint64_t seq;
    uint32_t n;
    ind_record records[];
};

typedef struct {
    atomic_bool busy;
    uint64_t seq, guest, size, generation;
    nvn_indirect_source source;
} ind_event;

static ind_event ind_events[IND_EVENTS];
static _Atomic uint64_t ind_seq;
static _Atomic int ind_on = -1;

void nvn_indirect_force(int on) { atomic_store(&ind_on, on); }

uint64_t nvn_indirect_sequence(void) { return atomic_load(&ind_seq); }

static uint64_t ind_note(uint64_t guest, uint64_t size, nvn_indirect_source source)
{
    uint64_t seq = atomic_fetch_add(&ind_seq, 1) + 1;
    ind_event *e = &ind_events[seq % IND_EVENTS];
    if (!atomic_exchange(&e->busy, true)) {
        e->guest = guest;
        e->size = size;
        e->source = source;
        e->generation = nvn_pool_generation();
        e->seq = seq;
        atomic_store(&e->busy, false);
    }
    return seq;
}

void nvn_indirect_write(uint64_t guest, uint64_t size, nvn_indirect_source source)
{
    if (atomic_load_explicit(&ind_on, memory_order_relaxed) == 1 && size)
        ind_note(guest, size, source);
}

static bool ind_peek(const void *src, void *dst, uint32_t size)
{
#if defined(__linux__) && defined(SYS_process_vm_readv) && !defined(__ANDROID__)
    struct iovec local = { dst, size }, remote = { (void *)(uintptr_t)src, size };
    return syscall(SYS_process_vm_readv, getpid(), &local, 1ul, &remote, 1ul, 0ul) == (long)size;
#else
    (void)src;
    (void)dst;
    (void)size;
    return false;
#endif
}

struct nvn_indirect_snap *nvn_indirect_take(const uint8_t *mem, const nvn_cmdset *set)
{
    if (atomic_load_explicit(&ind_on, memory_order_relaxed) < 0) {
        const char *v = getenv("RELIFT_NVN_INDIRECT_DIAG");
        atomic_store(&ind_on, v && !strcmp(v, "1"));
    }
    if (!atomic_load_explicit(&ind_on, memory_order_relaxed))
        return NULL;
    uint64_t seq = ind_note(0, 0, NVN_IND_CPU), bad;
    uint32_t n = 0, cap = 0, budget = 65536;
    nvn_sched_item *items = NULL;
    struct nvn_indirect_snap *snap = NULL;
    if (!nvn_sched_extend(set, &items, &n, &cap, &bad, &budget)) {
        for (uint32_t i = 0; i < n; i++) {
            const nvn_cmd *e = items[i].e;
            bool indexed = e->op == NVN_CMD_DRAW_ELEMENTS_INDIRECT || e->op == NVN_CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT;
            bool multi = e->op == NVN_CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT || e->op == NVN_CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT;
            if (!indexed && !multi && e->op != NVN_CMD_DRAW_ARRAYS_INDIRECT)
                continue;
            if (!snap) {
                snap = malloc(sizeof *snap + IND_RECORDS * sizeof(ind_record));
                if (!snap)
                    break;
                snap->seq = seq;
                snap->n = 0;
            }
            uint32_t j = indexed ? 4 : 2, size = indexed ? 20 : 16;
            uint32_t max = multi ? (uint32_t)e->x[j + 2] : 1;
            uint32_t stride = nvn_indirect_stride(indexed, multi ? (int64_t)e->x[j + 3] : 0);
            for (uint32_t k = 0; k < max && snap->n < IND_RECORDS; k++) {
                uint64_t addr = e->x[j] + (uint64_t)k * stride;
                if (addr < e->x[j] || !nvn_gpu_mapped(addr, size))
                    break;
                ind_record *rec = &snap->records[snap->n++];
                rec->guest = nvn_gpu_guest(addr);
                rec->size = ind_peek((const void *)((uintptr_t)mem + rec->guest), rec->words, size) ? size : 0;
            }
        }
    }
    nvn_sched_items_release(items, n);
    free(items);
    return snap;
}

static const char *ind_class(const uint32_t *words, uint32_t size)
{
    bool zero = true, plausible = true;
    for (uint32_t i = 0; i < size / 4; i++) {
        uint32_t w = words[i], mag = w & 0x7fffffffu;
        if (mag >= 0x38000000u && mag < 0x48000000u)
            return "float-like";
        zero &= !w;
        plausible &= w < (1u << 24) || (size == 20 && i == 3 && -w < (1u << 24));
    }
    return zero ? "zero" : plausible ? "plausible" : "other";
}

const char *nvn_indirect_report(uint64_t guest, const uint32_t words[5], uint32_t size, uint64_t read_seq,
                                bool multi, uint32_t ordinal, uint32_t stride, const char *fallback, bool pending)
{
    static _Thread_local char text[384];
    const struct nvn_indirect_snap *snap = nvn_deferred_now->indirect;
    const char *before = "unknown", *match = "unknown", *writer = "unknown", *after = "unknown";
    char when[24] = "unknown", gpu[64] = "unknown";
    for (uint32_t i = 0; i < snap->n; i++) {
        const ind_record *rec = &snap->records[i];
        if (rec->guest == guest && rec->size == size) {
            before = ind_class(rec->words, size);
            match = memcmp(words, rec->words, size) ? "changed" : "equal";
            break;
        }
    }
    for (uint64_t seq = read_seq; seq && read_seq - seq < IND_EVENTS; seq--) {
        ind_event *e = &ind_events[seq % IND_EVENTS];
        if (atomic_exchange(&e->busy, true))
            break;
        bool valid = e->seq == seq && e->generation == nvn_pool_generation();
        bool hit = e->size && (guest >= e->guest ? guest - e->guest < e->size : e->guest - guest < size);
        nvn_indirect_source source = e->source;
        atomic_store(&e->busy, false);
        if (!valid)
            break;
        if (!hit)
            continue;
        if (source == NVN_IND_COMPUTE)
            snprintf(gpu, sizeof gpu, "compute:%llu:%s", (unsigned long long)seq, seq > snap->seq ? "after" : "before");
        else {
            writer = source == NVN_IND_CPU ? "cpu-store" : "copy";
            snprintf(when, sizeof when, "%llu", (unsigned long long)seq);
            after = seq > snap->seq ? "yes" : "no";
        }
        break;
    }
    snprintf(text, sizeof text, "; indirect submit-seq=%llu submit=%s live=%s %s writer=%s writer-seq=%s after-submit=%s "
             "gpu-possible=%s pending-range=%s %s ordinal=%u stride=%u fallback=%s", (unsigned long long)snap->seq,
             before, ind_class(words, size), match, writer, when, after, gpu, pending ? "yes" : "no",
             multi ? "multi" : "single", ordinal, stride, fallback);
    return text;
}

static int ps_force = -1;

void nvn_pool_span_force(int on) { ps_force = on; }

bool nvn_pool_span_on(void)
{
    if (ps_force >= 0)
        return ps_force != 0;
#if defined(RL_NO_DEBUG_STUB)
    return true;
#else
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_POOL_SPAN", &on, &is_ab) != 0;
#endif
}

static void span_snap_take(uint64_t seq)
{
    nvn_vk_span_snap();
    snap_seq = seq;
}

/** @brief Guest spans reached through objects (nvn_span_indirect), merged and sorted, per kind (NVN_IND_*); a failed
 * grow makes every span so. */
static struct ind_set {
    uint64_t (*v)[2];
    uint32_t n, cap;
    bool all;
} IND[NVN_IND_KINDS];
static pthread_mutex_t ind_mu = PTHREAD_MUTEX_INITIALIZER;

static void ind_add(struct ind_set *I, uint64_t lo, uint64_t hi)
{
    uint32_t i = 0;
    while (i < I->n && I->v[i][1] < lo)
        i++;
    if (i < I->n && I->v[i][0] <= hi) {
        /* overlaps or touches entry i: widen it and swallow the entries it now reaches */
        if (lo < I->v[i][0])
            I->v[i][0] = lo;
        if (hi > I->v[i][1])
            I->v[i][1] = hi;
        uint32_t j = i + 1;
        while (j < I->n && I->v[j][0] <= I->v[i][1]) {
            if (I->v[j][1] > I->v[i][1])
                I->v[i][1] = I->v[j][1];
            j++;
        }
        memmove(&I->v[i + 1], &I->v[j], (I->n - j) * sizeof I->v[0]);
        I->n -= j - i - 1;
        return;
    }
    if (I->n == I->cap) {
        uint32_t cap = I->cap ? I->cap * 2 : 256;
        void *nv = realloc(I->v, cap * sizeof I->v[0]);
        if (!nv) {
            I->all = true;
            return;
        }
        I->v = nv;
        I->cap = cap;
    }
    memmove(&I->v[i + 1], &I->v[i], (I->n - i) * sizeof I->v[0]);
    I->v[i][0] = lo;
    I->v[i][1] = hi;
    I->n++;
}

void nvn_span_indirect(int kind, uint64_t lo, uint64_t hi)
{
    if (hi <= lo || kind < 0 || kind >= NVN_IND_KINDS)
        return;
    pthread_mutex_lock(&ind_mu);
    ind_add(&IND[kind], lo, hi);
    pthread_mutex_unlock(&ind_mu);
}

int nvn_span_indirect_in(uint64_t lo, uint64_t hi) { return nvn_span_indirect_in_kinds(lo, hi, ~0u); }

int nvn_span_indirect_in_kinds(uint64_t lo, uint64_t hi, unsigned kinds)
{
    pthread_mutex_lock(&ind_mu);
    int kind = -1;
    for (int k = 0; k < NVN_IND_KINDS && kind < 0; k++) {
        if (!(kinds & (1u << k)))
            continue;
        bool in = IND[k].all;
        for (uint32_t i = 0; !in && i < IND[k].n && IND[k].v[i][0] < hi; i++)
            in = lo < IND[k].v[i][1];
        if (in)
            kind = k;
    }
    pthread_mutex_unlock(&ind_mu);
    return kind;
}

/** @brief Modules the replay met, by the first 16 hex digits of the key: 1 narrow, 2 wide (open addressing). */
#define LEARN_CAP 32768u
static struct {
    pthread_mutex_t mu;
    uint64_t k[LEARN_CAP];
    /** @brief Memory reach (1 narrow, 2 wide) and texture reach (0 not learned: wide, 1 bank 2 handles only, 2 wide). */
    uint8_t v[LEARN_CAP], t[LEARN_CAP];
    uint32_t n;
} LRN = { .mu = PTHREAD_MUTEX_INITIALIZER };

/** @brief Modules whose stores through built addresses are affine entries from compute storage slots
 * (nvn_span_learn_affine). */
#define AFFINE_CAP 64u
static struct {
    uint64_t k;
    uint32_t block[3], n, slot[4];
    nvn_iface_rec recs[4][5];
    /** @brief Its built-address loads (nvn_span_loads_clear). */
    uint32_t nl;
    nvn_span_load ld[NVN_SPAN_LOADS];
} AFF[AFFINE_CAP];
static uint32_t AFF_N;

static uint64_t key16(const char *key)
{
    uint64_t h = 0;
    for (int i = 0; i < 16 && key[i]; i++) {
        char c = key[i];
        h = h << 4 | (uint64_t)(c >= 'a' ? c - 'a' + 10 : c >= 'A' ? c - 'A' + 10 : c - '0');
    }
    return h | 1; /* 0 marks a free slot */
}

void nvn_span_learn(const char *key, bool wide)
{
    if (!key)
        return;
    uint64_t k = key16(key);
    pthread_mutex_lock(&LRN.mu);
    uint32_t i = (uint32_t)(k * 0x9E3779B97F4A7C15ull >> 49) & (LEARN_CAP - 1);
    while (LRN.k[i] && LRN.k[i] != k)
        i = (i + 1) & (LEARN_CAP - 1);
    if (!LRN.k[i] && LRN.n < LEARN_CAP / 2) {
        LRN.k[i] = k;
        LRN.n++;
    }
    if (LRN.k[i] == k)
        LRN.v[i] = wide ? 2 : (LRN.v[i] == 2 ? 2 : 1);
    pthread_mutex_unlock(&LRN.mu);
}

/** @brief The learn slot of k (LRN.mu held), adding it; LEARN_CAP when full. */
static uint32_t learn_slot(uint64_t k)
{
    uint32_t i = (uint32_t)(k * 0x9E3779B97F4A7C15ull >> 49) & (LEARN_CAP - 1);
    while (LRN.k[i] && LRN.k[i] != k)
        i = (i + 1) & (LEARN_CAP - 1);
    if (!LRN.k[i] && LRN.n < LEARN_CAP / 2) {
        LRN.k[i] = k;
        LRN.n++;
    }
    return LRN.k[i] == k ? i : LEARN_CAP;
}

void nvn_span_learn_tex(const char *key, bool tex_wide)
{
    if (!key)
        return;
    pthread_mutex_lock(&LRN.mu);
    uint32_t i = learn_slot(key16(key));
    if (i < LEARN_CAP)
        LRN.t[i] = tex_wide ? 2 : (LRN.t[i] == 2 ? 2 : 1);
    pthread_mutex_unlock(&LRN.mu);
}

void nvn_span_learn_affine(const char *key, const uint32_t block[3], uint32_t n, const uint32_t *slot,
                           const nvn_iface_rec *recs, uint32_t nl, const nvn_span_load *loads)
{
    if (!key || n > 4 || nl > NVN_SPAN_LOADS)
        return;
    uint64_t k = key16(key);
    pthread_mutex_lock(&LRN.mu);
    uint32_t i = 0;
    while (i < AFF_N && AFF[i].k != k)
        i++;
    if (i == AFF_N && AFF_N < AFFINE_CAP) {
        AFF[i].k = k;
        memcpy(AFF[i].block, block, sizeof AFF[i].block);
        AFF[i].n = n;
        for (uint32_t e = 0; e < n; e++) {
            AFF[i].slot[e] = slot[e];
            memcpy(AFF[i].recs[e], recs + 5 * e, sizeof AFF[i].recs[e]);
        }
        AFF[i].nl = nl;
        if (nl)
            memcpy(AFF[i].ld, loads, nl * sizeof *loads);
        __atomic_store_n(&AFF_N, AFF_N + 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&LRN.mu);
}

/**
 * @brief 1 narrow, 2 wide, 0 not met yet (a wide one for the wait), for the module of the code at code; *tex the same
 * for its texture reach (1 only through bank 2 handles).
 */
static int code_wide_tex(uint64_t code, char key_out[17], int *tex)
{
    if (tex)
        *tex = 1;
    if (!code)
        return 1;
    char key[65];
    uint64_t len;
    if (tex)
        *tex = 0;
    if (!nvn_set_key_get(code, key, &len))
        return 0;
    uint64_t k = key16(key);
    pthread_mutex_lock(&LRN.mu);
    uint32_t i = (uint32_t)(k * 0x9E3779B97F4A7C15ull >> 49) & (LEARN_CAP - 1);
    while (LRN.k[i] && LRN.k[i] != k)
        i = (i + 1) & (LEARN_CAP - 1);
    int v = LRN.k[i] == k ? LRN.v[i] : 0;
    if (tex)
        *tex = LRN.k[i] == k && LRN.t[i] == 1 ? 1 : LRN.k[i] == k && LRN.t[i] == 2 ? 2 : 0;
    pthread_mutex_unlock(&LRN.mu);
    if (v != 1 && key_out) {
        memcpy(key_out, key, 16);
        key_out[16] = 0;
    }
    return v;
}

static int code_wide(uint64_t code, char key_out[17]) { return code_wide_tex(code, key_out, NULL); }

/** @brief Whether a word names the span: inside one of the n ranges. */
static bool word_in(uint64_t w, const uint64_t *lo, const uint64_t *hi, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (w - lo[i] < hi[i] - lo[i])
            return true;
    return false;
}

static bool op_draws(uint32_t op)
{
    switch (op) {
    case NVN_CMD_DRAW_ARRAYS:
    case NVN_CMD_DRAW_ARRAYS_INSTANCED:
    case NVN_CMD_DRAW_ELEMENTS_INSTANCED:
    case NVN_CMD_DRAW_ELEMENTS:
    case NVN_CMD_DRAW_ELEMENTS_BASE_VERTEX:
    case NVN_CMD_DRAW_ARRAYS_INDIRECT:
    case NVN_CMD_DRAW_ELEMENTS_INDIRECT:
    case NVN_CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT:
    case NVN_CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT:
    case NVN_CMD_DRAW_MESH_TASKS:
    case NVN_CMD_DRAW_MESH_TASKS_3D:
    case NVN_CMD_DRAW_MESH_TASKS_INDIRECT:
    case NVN_CMD_DRAW_MESH_TASKS_3D_INDIRECT:
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT:
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT_COUNT:
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT:
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT_COUNT:
    case NVN_CMD_DRAW_TRANSFORM_FEEDBACK:
    case NVN_CMD_BEGIN_TRANSFORM_FEEDBACK:
    case NVN_CMD_RESUME_TRANSFORM_FEEDBACK:
    case NVN_CMD_PAUSE_TRANSFORM_FEEDBACK:
    case NVN_CMD_END_TRANSFORM_FEEDBACK:
        return true;
    default:
        return false;
    }
}

static bool op_dispatches(uint32_t op)
{
    return op == NVN_CMD_DISPATCH_COMPUTE || op == NVN_CMD_DISPATCH_COMPUTE_INDIRECT || op == NVN_CMD_CUDA_LAUNCH;
}

#define SPAN_QUEUES 16u
/** @brief Per queue while a span wait walks the items: whether its bound state may name the span, and each stage's
 * program kind (code_wide: 0 not met, 1 narrow, 2 wide) with a wide one's key. */
typedef struct walk_q {
    uint64_t queue;
    bool carried;
    int8_t wide[NVN_STAGES];
    char key[NVN_STAGES][17];
    /** @brief Texture spans: the bound state may name a texture with storage in the span (a handle, an image or a
     * render target), and each stage's program's texture reach (code_wide_tex). */
    bool tcarried;
    int8_t texw[NVN_STAGES];
    /** @brief The compute storage slots' addresses, for affine stores; sknown bit k: slot k's address is known. */
    uint64_t saddr[NVN_STORAGE_SLOTS];
    uint32_t sknown;
    /** @brief The compute uniform buffer slots' addresses, for ranged loads; uknown as sknown. */
    uint64_t uaddr[NVN_UBO_SLOTS];
    uint32_t uknown;
} walk_q;

typedef struct walk {
    const uint64_t *lo, *hi;
    uint32_t n;
    /** @brief Program code lies in the span: a recorded BindProgram whose stages' code is in it names the span. */
    bool code;
    /** @brief Texture storage lies in the guest span [tlo, thi): tbits holds the texture ids that may name it. */
    bool tex;
    uint64_t tlo, thi;
    uint8_t *tbits;
    walk_q q[SPAN_QUEUES];
    uint32_t nq;
    char why_key[17];
    /** @brief Dispatches of affine-store programs found to stay out of the span. */
    uint32_t affine_clear;
} walk;

static bool tid_in(const walk *w, uint32_t h) { return w->tbits[(h & 0xfffffu) >> 3] >> (h & 7u) & 1u; }

static bool rng_hits(const walk *w, uint64_t l, uint64_t h)
{
    for (uint32_t i = 0; i < w->n; i++)
        if (l < w->hi[i] && w->lo[i] < h)
            return true;
    return false;
}

/**
 * @brief Whether a direct dispatch (groups x, y, z) of the affine-store program key on queue q writes nothing in the
 * span: every entry's range from its storage slot's address, as nvn_store_ranges gives it at the replay.
 */
static bool affine_clear(walk *w, const walk_q *q, const char *key, const nvn_cmd *e)
{
    if (!key[0])
        return false;
    uint64_t k = key16(key);
    uint32_t na = __atomic_load_n(&AFF_N, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < na; i++) {
        if (AFF[i].k != k)
            continue;
        const uint32_t dims[6] = { (uint32_t)e->x[1], (uint32_t)e->x[2], (uint32_t)e->x[3],
                                   AFF[i].block[0], AFF[i].block[1], AFF[i].block[2] };
        for (uint32_t j = 0; j < AFF[i].n; j++) {
            uint32_t sl = AFF[i].slot[j];
            if (sl >= NVN_STORAGE_SLOTS || !(q->sknown >> sl & 1u))
                return false;
            uint64_t l, h;
            int got = nvn_affine_range(AFF[i].recs[j], q->saddr[sl], dims, &l, &h);
            if (got < 0 || (got == 0 && rng_hits(w, l, h)))
                return false;
        }
        /* its loads through built addresses, from the slots bound at the dispatch */
        if (!nvn_span_loads_clear(AFF[i].ld, AFF[i].nl, q->uaddr, q->uknown, q->saddr, q->sknown, dims, w->lo, w->hi,
                                  w->n))
            return false;
        w->affine_clear++;
        return true;
    }
    return false;
}

/** @brief Whether a texture object at t may have storage in the texture span (not a texture: no). */
static bool tobj_in(const walk *w, uint64_t t) { return t && !(t & NVN_SNAP) && nvn_tex_obj_in(t, w->tlo, w->thi) == 1; }

static bool op_tex_bind(uint32_t op)
{
    return op == NVN_CMD_BIND_TEXTURE || op == NVN_CMD_BIND_IMAGE || op == NVN_CMD_BIND_SEPARATE_TEXTURE;
}

static bool op_tex_binds(uint32_t op)
{
    return op == NVN_CMD_BIND_TEXTURES || op == NVN_CMD_BIND_SEPARATE_TEXTURES || op == NVN_CMD_BIND_IMAGES;
}

static bool op_tex_deferred(uint32_t op)
{
    return op == NVN_CMD_BIND_TEXTURES_DEFERRED || op == NVN_CMD_BIND_IMAGES_DEFERRED ||
           op == NVN_CMD_BIND_SEPARATE_TEXTURES_DEFERRED;
}

/** @brief Commands that take texture objects as arguments. */
static bool op_tex_objects(uint32_t op)
{
    switch (op) {
    case NVN_CMD_CLEAR_TEXTURE:
    case NVN_CMD_CLEAR_TEXTUREI:
    case NVN_CMD_CLEAR_TEXTUREUI:
    case NVN_CMD_COPY_BUFFER_TO_TEXTURE:
    case NVN_CMD_COPY_TEXTURE_TO_BUFFER:
    case NVN_CMD_COPY_TEXTURE_TO_TEXTURE:
    case NVN_CMD_DOWNSAMPLE:
    case NVN_CMD_DOWNSAMPLE_TEXTURE_VIEW:
    case NVN_CMD_TILED_DOWNSAMPLE:
    case NVN_CMD_TILED_DOWNSAMPLE_TEXTURE_VIEW:
    case NVN_CMD_SET_RENDER_TARGETS:
    case NVN_CMD_BIND_SHADING_RATE_IMAGE:
    case NVN_CMD_SAVE_ZCULL_DATA:
    case NVN_CMD_RESTORE_ZCULL_DATA:
        return true;
    default:
        return false;
    }
}

/** @brief Commands that read or write the bound render targets (besides draws). */
static bool op_uses_targets(uint32_t op)
{
    switch (op) {
    case NVN_CMD_CLEAR_COLOR:
    case NVN_CMD_CLEAR_COLORI:
    case NVN_CMD_CLEAR_COLORUI:
    case NVN_CMD_CLEAR_DEPTH_STENCIL:
    case NVN_CMD_DRAW_TEXTURE:
    case NVN_CMD_SAVE_ZCULL_DATA:
    case NVN_CMD_RESTORE_ZCULL_DATA:
    case NVN_CMD_SET_TILED_CACHE_ACTION:
    case NVN_CMD_BARRIER:
        return true;
    default:
        return false;
    }
}

static walk_q *walk_queue(walk *w, uint64_t queue)
{
    for (uint32_t i = 0; i < w->nq; i++)
        if (w->q[i].queue == queue)
            return &w->q[i];
    if (w->nq == SPAN_QUEUES)
        return NULL;
    walk_q *q = &w->q[w->nq++];
    memset(q, 0, sizeof *q);
    q->queue = queue;
    q->sknown = (uint32_t)((1ull << NVN_STORAGE_SLOTS) - 1);
    q->uknown = (uint32_t)((1ull << NVN_UBO_SLOTS) - 1);
    int qi = nvn_vk_span_queue(queue);
    if (qi < 0) {
        /* a queue the replay has not run yet: its state is the initial one, which names nothing */
        for (uint32_t s = 0; s < NVN_STAGES; s++)
            q->wide[s] = q->texw[s] = 1;
        return q;
    }
    q->carried = nvn_vk_span_state_names(qi, w->lo, w->hi, w->n);
    for (uint32_t s = 0; s < NVN_STAGES; s++) {
        int t;
        q->wide[s] = (int8_t)code_wide_tex(nvn_vk_span_code(qi, s), q->key[s], &t);
        q->texw[s] = (int8_t)t;
    }
    for (uint32_t k = 0; k < NVN_STORAGE_SLOTS; k++)
        q->saddr[k] = nvn_vk_span_storage(qi, k);
    for (uint32_t k = 0; k < NVN_UBO_SLOTS; k++)
        q->uaddr[k] = nvn_vk_span_ubo(qi, k);
    if (w->tex) {
        uint32_t n;
        const uint64_t *rt = nvn_vk_span_rts(qi, &n);
        for (uint32_t k = 0; k < n && !q->tcarried; k++)
            q->tcarried = rt[2 * k] < rt[2 * k + 1] && rt[2 * k] < w->thi && w->tlo < rt[2 * k + 1];
        const uint32_t *hw = nvn_vk_span_handles(qi, &n);
        for (uint32_t k = 0; k < n && !q->tcarried; k++)
            q->tcarried = tid_in(w, hw[k]);
    }
    return q;
}

/** @brief A queued submit's reach: 0 none, else 1 named, 2 carried, 3 wide, 4 unreadable (as any). */
static int walk_submit(walk *w, const item *it)
{
    walk_q *q = walk_queue(w, it->queue);
    if (!q)
        return 4;
    nvn_sched_item *items = NULL;
    uint32_t n = 0;
    uint64_t bad = 0;
    if (nvn_sched_flatten(it->set, &items, &n, &bad))
        return 4;
    int reach = 0;
    const nvn_cmdset *scanned = NULL;
    uint64_t base = (uint64_t)(uintptr_t)rl_mem_base();
    for (uint32_t i = 0; i < n; i++) {
        const nvn_cmd *e = items[i].e;
        if (items[i].s != scanned) {
            /* the bytes the set's commands point at (arrays of bound ranges, kept views): any word naming the span */
            scanned = items[i].s;
            const uint8_t *b = scanned->bytes;
            for (uint32_t k = 0; k + 8 <= scanned->nbytes; k += 8) {
                uint64_t v;
                memcpy(&v, b + k, 8);
                if (word_in(v, w->lo, w->hi, w->n)) {
                    q->carried = true;
                    if (!reach)
                        reach = 1;
                    break;
                }
            }
        }
        bool named = false;
        for (unsigned k = 1; k < 8 && !named; k++) {
            uint64_t v = e->x[k];
            if (e->op == NVN_CMD_WAIT_EVENT || e->op == NVN_CMD_SIGNAL_EVENT)
                v = k == 1 && v ? v - base : v; /* an event word is kept as a host pointer */
            named = !(v & NVN_SNAP) && word_in(v, w->lo, w->hi, w->n);
        }
        if (named) {
            q->carried = true;
            if (!reach)
                reach = 1;
        }
        if (e->op == NVN_CMD_BIND_STORAGE_BUFFER && e->x[1] == NVN_STAGE_COMPUTE && e->x[2] < NVN_STORAGE_SLOTS) {
            q->saddr[e->x[2]] = e->x[3];
            q->sknown |= 1u << e->x[2];
        } else if (e->op == NVN_CMD_BIND_STORAGE_BUFFERS && e->x[1] == NVN_STAGE_COMPUTE) {
            uint32_t first = (uint32_t)e->x[2], cnt = (uint32_t)e->x[3];
            const uint8_t *v = nvn_cmd_bytes(items[i].s, e->x[4]);
            for (uint32_t k = 0; k < cnt && first + k < NVN_STORAGE_SLOTS; k++) {
                if (v) {
                    memcpy(&q->saddr[first + k], v + 16u * k, 8);
                    q->sknown |= 1u << (first + k);
                } else {
                    q->sknown &= ~(1u << (first + k));
                }
            }
        } else if (e->op == NVN_CMD_BIND_STORAGE_BUFFERS_DEFERRED && e->x[1] == NVN_STAGE_COMPUTE) {
            q->sknown = 0; /* the array is read at the replay */
        } else if (e->op == NVN_CMD_BIND_UNIFORM_BUFFER && e->x[1] == NVN_STAGE_COMPUTE && e->x[2] < NVN_UBO_SLOTS) {
            q->uaddr[e->x[2]] = e->x[3];
            q->uknown |= 1u << e->x[2];
        } else if (e->op == NVN_CMD_BIND_UNIFORM_BUFFERS && e->x[1] == NVN_STAGE_COMPUTE) {
            uint32_t first = (uint32_t)e->x[2], cnt = (uint32_t)e->x[3];
            const uint8_t *v = nvn_cmd_bytes(items[i].s, e->x[4]);
            for (uint32_t k = 0; k < cnt && first + k < NVN_UBO_SLOTS; k++) {
                if (v) {
                    memcpy(&q->uaddr[first + k], v + 16u * k, 8);
                    q->uknown |= 1u << (first + k);
                } else {
                    q->uknown &= ~(1u << (first + k));
                }
            }
        } else if (e->op == NVN_CMD_BIND_UNIFORM_BUFFERS_DEFERRED && e->x[1] == NVN_STAGE_COMPUTE) {
            q->uknown = 0; /* the array is read at the replay, from guest memory the GPU may write */
        }
        if (w->tex) {
            /* texture storage is reached only through texture ids and objects the commands name */
            bool tnamed = false;
            if (e->op == NVN_CMD_DRAW_TEXTURE) {
                if (!reach && tid_in(w, (uint32_t)e->x[1]))
                    reach = 1;
            } else if (op_tex_bind(e->op)) {
                tnamed = tid_in(w, (uint32_t)e->x[3]) ||
                         (e->op == NVN_CMD_BIND_SEPARATE_TEXTURE && tid_in(w, (uint32_t)e->x[2]));
            } else if (op_tex_binds(e->op)) {
                const uint8_t *v = nvn_cmd_bytes(items[i].s, e->x[4]);
                uint32_t cnt = (uint32_t)e->x[3];
                if (!v && cnt)
                    tnamed = true;
                for (uint32_t k = 0; v && k < cnt && !tnamed; k++) {
                    uint64_t h;
                    memcpy(&h, v + 8u * k, 8);
                    tnamed = tid_in(w, (uint32_t)h);
                }
            } else if (op_tex_deferred(e->op)) {
                tnamed = true; /* the handles are read at the replay */
            } else if (op_tex_objects(e->op)) {
                for (unsigned k = 1; k < 8 && !tnamed; k++)
                    tnamed = tobj_in(w, e->x[k]);
                if (e->op == NVN_CMD_SET_RENDER_TARGETS && !tnamed) {
                    const uint8_t *v = nvn_cmd_bytes(items[i].s, e->x[2]);
                    for (uint32_t k = 0; v && k < (uint32_t)e->x[1] && !tnamed; k++) {
                        uint64_t t;
                        memcpy(&t, v + 8u * k, 8);
                        tnamed = tobj_in(w, t);
                    }
                }
            } else if (e->op == NVN_CMD_EVALUATE_DLSS) {
                tnamed = true;
            }
            if (tnamed) {
                q->tcarried = true;
                if (!reach)
                    reach = 1;
            }
            if (q->tcarried && op_uses_targets(e->op) && !reach)
                reach = 2;
        }
        if (e->op == NVN_CMD_BIND_PROGRAM) {
            uint32_t nc = 0, mask = (uint32_t)e->x[2] & 0xffu;
            const nvn_consts *consts = NULL;
            const uint64_t *control = NULL;
            const uint64_t *code = e->x[1] ? nvn_program_code(e->x[1], &nc, &consts, &control, NULL) : NULL;
            int8_t kind = 1, tkind = 1;
            char key[17] = "";
            for (uint32_t c = 0; c < nc && code; c++) {
                int tk;
                (void)code_wide_tex(code[c], NULL, &tk);
                if (tk != 1 && (tkind == 1 || (tkind == 0 && tk == 2)))
                    tkind = (int8_t)tk;
                if (w->code && word_in(code[c], w->lo, w->hi, w->n)) {
                    /* the program's code is in the span: the bind reads it at its draws */
                    q->carried = true;
                    if (!reach)
                        reach = 1;
                }
                char k1[17] = "";
                int v = code_wide(code[c], k1);
                if (v != 1 && (kind == 1 || (kind == 0 && v == 2))) {
                    kind = (int8_t)v;
                    memcpy(key, k1, sizeof key);
                }
            }
            if (e->x[1] && !code)
                kind = tkind = 0;
            for (uint32_t s = 0; s < NVN_STAGES; s++)
                if (mask & (1u << s)) {
                    q->wide[s] = kind;
                    q->texw[s] = tkind;
                    memcpy(q->key[s], key, sizeof key);
                }
        }
        bool draws = op_draws(e->op), disp = op_dispatches(e->op);
        if (!draws && !disp)
            continue;
        if ((q->carried || (w->tex && q->tcarried)) && !reach)
            reach = 2;
        for (uint32_t s = 0; s < NVN_STAGES; s++) {
            if ((s == NVN_STAGE_COMPUTE) != disp)
                continue;
            bool mem_wide = q->wide[s] != 1, tex_wide = w->tex && q->texw[s] != 1;
            /* a program whose only reach past its binds is affine stores from its storage slots: their ranges */
            if (mem_wide && q->wide[s] == 2 && e->op == NVN_CMD_DISPATCH_COMPUTE && affine_clear(w, q, q->key[s], e))
                mem_wide = false;
            if (!mem_wide && !tex_wide)
                continue;
            if (reach != 3)
                memcpy(w->why_key, q->key[s][0] ? q->key[s] : mem_wide ? "unmet" : "texture", 17);
            reach = 3;
        }
    }
    nvn_sched_items_release(items, n);
    free(items);
    return reach;
}

static struct {
    pthread_mutex_t mu;
    bool have;
    nvn_span_wait last;
    uint64_t waits, narrow, ended[5], items, upto_pos, ns, dev_ns, dev_fallback, fallback[NVN_IND_KINDS + 1];
    char wide_key[17];
} SW = { .mu = PTHREAD_MUTEX_INITIALIZER };

void nvn_async_wait_span(const char *proc, uint64_t lo, uint64_t hi, uint64_t obj, nvn_span_wait *out)
{
    memset(out, 0, sizeof *out);
    out->ended_by = "none";
    if (t_worker || !nvn_pool_span_on())
        return;
    const char *fb = NULL;
    uint64_t rlo[18], rhi[18], last_vk = 0;
    uint32_t nr = 0;
    /* program code is reached only through binds of programs (walk.code), so only the other kinds fall back */
    int ind = nvn_span_indirect_in_kinds(lo, hi, ~((1u << NVN_IND_CODE) | (1u << NVN_IND_TEXTURE)));
    bool code = nvn_span_indirect_in_kinds(lo, hi, 1u << NVN_IND_CODE) >= 0;
    /* texture storage is reached only through texture ids and objects commands name (walk.tex) */
    bool tex = nvn_span_indirect_in_kinds(lo, hi, 1u << NVN_IND_TEXTURE) >= 0;
    uint8_t *tbits = NULL;
    if (ind < 0 && tex) {
        uint32_t nt;
        uint32_t *ids = nvn_tex_ids_in(lo, hi, &nt);
        tbits = ids ? calloc(1u << 17, 1) : NULL;
        for (uint32_t i = 0; tbits && i < nt; i++)
            tbits[(ids[i] & 0xfffffu) >> 3] |= (uint8_t)(1u << (ids[i] & 7u));
        free(ids);
        if (!tbits)
            ind = NVN_IND_TEXTURE;
    }
    static const char *const ind_why[NVN_IND_KINDS] = { "texture storage in the span", "a descriptor pool in the span",
                                                        "program code in the span" };
    if (ind >= 0)
        fb = ind_why[ind];
    else if ((nr = nvn_pool_gpu_spans(lo, hi, rlo, rhi, 16, &last_vk)) == UINT32_MAX)
        fb = "more than 16 pool-table spans";
    if (fb) {
        pthread_mutex_lock(&SW.mu);
        SW.fallback[ind >= 0 ? ind : NVN_IND_KINDS]++;
        pthread_mutex_unlock(&SW.mu);
        if (nvn_why_on())
            rl_log(RL_LOG_INFO, "nvn", "span-wait %s [0x%llx,0x%llx): full drain: %s", proc, (unsigned long long)lo,
                   (unsigned long long)hi, fb);
        free(tbits);
        return;
    }
    rlo[nr] = lo;
    rhi[nr++] = hi;
    if (obj) {
        rlo[nr] = obj;
        rhi[nr++] = obj + 0x100; /* the pool object: SetShaderScratchMemory and the like name it */
    }
    int64_t t0 = rl_clock_ns();
    walk w = { .lo = rlo, .hi = rhi, .n = nr, .code = code, .tex = tbits != NULL, .tlo = lo, .thi = hi, .tbits = tbits };
    pthread_mutex_lock(&A.mu);
    /* the batches of the items finished before the call may still run on the device: they are waited for whole */
    uint64_t upto = 0, from = 0, fin0 = A.finished;
    bool left = false;
    if (A.running || A.head) {
        left = drain_leaves_core();
        /* registrations queued at the call may run before the state copy: their ids count from now */
        for (const item *it = A.running ? A.running : A.head; w.tex && it; it = it == A.running ? A.head : it->next) {
            uint32_t id;
            uint64_t t;
            int in;
            if (it->cls == CLS_NONE && nvn_tex_reg_item(it->run, it->arg, &id, &t, &in, lo, hi) && in)
                w.tbits[(id & 0xfffffu) >> 3] |= (uint8_t)(1u << (id & 7u));
        }
        /* the queue states as the running item leaves them; the items after it are read against them */
        snap_want = true;
        A.waiters++;
        uint64_t f0 = A.finished;
        while (snap_want && A.finished == f0)
            pthread_cond_wait(&A.idle, &A.mu);
        while (snap_want && (A.running || A.head))
            pthread_cond_wait(&A.idle, &A.mu);
        A.waiters--;
        if (snap_want) {
            /* the worker ran dry before it could take them: every item finished, the state is the live one */
            snap_want = false;
            span_snap_take(A.finished);
        }
        from = snap_seq;
        const item *it = A.running ? A.running : A.head;
        uint32_t pos = 0;
        for (; it; it = it == A.running ? A.head : it->next) {
            if (it->seq <= from)
                continue;
            pos++;
            int reach = it->cls == CLS_NONE ? 0 : it->cls == CLS_ANY ? 4 : walk_submit(&w, it);
            if (w.tex && it->cls == CLS_NONE) {
                uint32_t id;
                uint64_t t;
                int in;
                if (nvn_tex_reg_item(it->run, it->arg, &id, &t, &in, lo, hi)) {
                    /* a later bind of the id names the texture this registration gives it */
                    if (in)
                        w.tbits[(id & 0xfffffu) >> 3] |= (uint8_t)(1u << (id & 7u));
                } else if (nvn_window_present_item(it->run, it->arg, &t) && nvn_tex_obj_in(t, lo, hi) != 0) {
                    reach = 4; /* the present reads the window texture */
                }
            }
            if (!reach)
                continue;
            out->named += reach == 1;
            out->carried += reach == 2;
            out->wide += reach == 3;
            out->other += reach == 4;
            upto = it->seq;
            out->upto_pos = pos;
            out->ended_by = reach == 1 ? "named" : reach == 2 ? "carried" : reach == 3 ? "wide" : "entry";
            out->entry = it->entry ? it->entry : "other";
            if (reach == 3)
                memcpy(out->wide_key, w.why_key, sizeof out->wide_key);
        }
        out->items = pos;
        A.waiters++;
        while (A.finished < upto)
            pthread_cond_wait(&A.idle, &A.mu);
        A.waiters--;
    }
    pthread_mutex_unlock(&A.mu);
    if (left)
        nvn_core_return();
    free(tbits);
    out->narrow = true;
    out->texture = w.tex;
    out->affine_clear = w.affine_clear;
    out->upto = upto;
    uint64_t vk = upto ? __atomic_load_n(&vk_end[upto % VK_RING], __ATOMIC_ACQUIRE) : 0;
    uint64_t v0 = fin0 ? __atomic_load_n(&vk_end[fin0 % VK_RING], __ATOMIC_ACQUIRE) : 0;
    (void)last_vk;
    if (v0 > vk)
        vk = v0;
    if (!fin0 && !upto)
        vk = nvn_vk_fence_seq(); /* nothing finished through the worker: the device as the replay left it */
    out->vk = vk;
    int64_t ns = rl_clock_ns() - t0;
    /* where the replay wait went: the item whose end the state copy waited for, then each item up to upto */
    out->total_ms = (double)ns / 1e6;
    if (from) {
        int64_t e = run_t1[from % VK_RING] - t0;
        out->running_ms = e > 0 ? (double)e / 1e6 : 0;
    }
    for (uint64_t q = from + 1; upto && q <= upto && upto - q < VK_RING; q++) {
        double d = (double)(run_t1[q % VK_RING] - run_t0[q % VK_RING]) / 1e6;
        if (d < 0)
            d = 0;
        out->items_ms += d;
        for (int k = 0; k < 3; k++)
            if (d > out->top[k].ms) {
                memmove(&out->top[k + 1], &out->top[k], (size_t)(2 - k) * sizeof out->top[0]);
                out->top[k].entry = run_entry[q % VK_RING] ? run_entry[q % VK_RING] : "other";
                out->top[k].ms = d;
                out->top[k].pos = (uint32_t)(q - from);
                out->top[k].cmds = run_cmds[q % VK_RING];
                break;
            }
    }
    out->gap_ms = out->total_ms - out->running_ms - out->items_ms;
    if (nvn_why_on() && (int64_t)(ns / 1000) >= why_threshold())
        rl_log(RL_LOG_INFO, "nvn",
               "span-time %s: %.3f ms = running item %.3f + %u items ahead %.3f + other %.3f; top %s %.3f ms (place %u, "
               "%u cmds), %s %.3f (place %u, %u cmds), %s %.3f (place %u, %u cmds)",
               proc, out->total_ms, out->running_ms, out->upto_pos, out->items_ms, out->gap_ms,
               out->top[0].entry ? out->top[0].entry : "-", out->top[0].ms, out->top[0].pos, out->top[0].cmds,
               out->top[1].entry ? out->top[1].entry : "-", out->top[1].ms, out->top[1].pos, out->top[1].cmds,
               out->top[2].entry ? out->top[2].entry : "-", out->top[2].ms, out->top[2].pos, out->top[2].cmds);
    pthread_mutex_lock(&SW.mu);
    SW.have = true;
    SW.last = *out;
    SW.waits++;
    SW.narrow++;
    SW.items += out->items;
    SW.upto_pos += out->upto_pos;
    SW.ns += (uint64_t)(ns > 0 ? ns : 0);
    int e = !upto ? 0 : !strcmp(out->ended_by, "named") ? 1 : !strcmp(out->ended_by, "carried") ? 2
            : !strcmp(out->ended_by, "wide") ? 3 : 4;
    SW.ended[e]++;
    if (e == 3)
        memcpy(SW.wide_key, out->wide_key, sizeof SW.wide_key);
    pthread_mutex_unlock(&SW.mu);
    if (nvn_why_on() && (int64_t)(ns / 1000) >= why_threshold())
        rl_log(RL_LOG_INFO, "nvn",
               "span-wait %s [0x%llx,0x%llx): %.3f ms for %u of %u items (ended by %s%s%s, item %s); reaching: named "
               "%u, carried %u, wide %u, other %u; device through batch %llu (finished %llu); texture span %d, affine-clear "
               "dispatches %u",
               proc, (unsigned long long)lo, (unsigned long long)hi, (double)ns / 1e6, out->upto_pos, out->items,
               out->ended_by, out->wide_key[0] ? " " : "", out->wide_key, out->entry ? out->entry : "-", out->named,
               out->carried, out->wide, out->other, (unsigned long long)vk, (unsigned long long)nvn_vk_finished(),
               (int)out->texture, out->affine_clear);
}

bool nvn_span_device_wait(uint64_t vk)
{
    int64_t t0 = rl_clock_ns();
    bool ok = true;
    if (vk && !nvn_vk_seq_met(vk)) {
        if (vk > nvn_vk_submitted()) {
            ok = false; /* still in the batch being recorded: the caller idles the device as before */
        } else if (!nvn_vk_sync_retire(vk)) {
            nvn_lock();
            ok = nvn_vk_settle_through(vk);
            nvn_unlock();
        }
    }
    int64_t ns = rl_clock_ns() - t0;
    pthread_mutex_lock(&SW.mu);
    SW.dev_ns += (uint64_t)(ns > 0 ? ns : 0);
    SW.dev_fallback += !ok;
    pthread_mutex_unlock(&SW.mu);
    if (nvn_why_on())
        rl_log(RL_LOG_INFO, "nvn", "span-device: %.3f ms for the device through batch %llu (%s)", (double)ns / 1e6,
               (unsigned long long)vk, ok ? "waited" : "in the batch being recorded: device idle instead");
    return ok;
}

bool nvn_span_wait_last(nvn_span_wait *out)
{
    pthread_mutex_lock(&SW.mu);
    bool have = SW.have;
    if (have)
        *out = SW.last;
    pthread_mutex_unlock(&SW.mu);
    return have;
}

void nvn_span_wait_report(uint64_t present)
{
    pthread_mutex_lock(&SW.mu);
    uint64_t n = SW.narrow;
    if (SW.fallback[0] || SW.fallback[1] || SW.fallback[2] || SW.fallback[3])
        rl_log(RL_LOG_INFO, "nvn",
               "span-wait present %llu: full drains: texture storage %llu, descriptor pool %llu, program code %llu, "
               "over 16 pool-table spans %llu",
               (unsigned long long)present, (unsigned long long)SW.fallback[0], (unsigned long long)SW.fallback[1],
               (unsigned long long)SW.fallback[2], (unsigned long long)SW.fallback[3]);
    memset(SW.fallback, 0, sizeof SW.fallback);
    if (n)
        rl_log(RL_LOG_INFO, "nvn",
               "span-wait present %llu: %llu narrow waits %.2f ms (device %.2f ms, %llu device fallbacks), mean place "
               "%.1f of %.1f items; ended by none %llu, named %llu, carried %llu, wide %llu (last %s), entry %llu",
               (unsigned long long)present, (unsigned long long)n, (double)SW.ns / 1e6, (double)SW.dev_ns / 1e6,
               (unsigned long long)SW.dev_fallback, (double)SW.upto_pos / (double)n, (double)SW.items / (double)n,
               (unsigned long long)SW.ended[0], (unsigned long long)SW.ended[1], (unsigned long long)SW.ended[2],
               (unsigned long long)SW.ended[3], SW.wide_key[0] ? SW.wide_key : "-", (unsigned long long)SW.ended[4]);
    SW.narrow = SW.items = SW.upto_pos = SW.ns = SW.dev_ns = SW.dev_fallback = 0;
    memset(SW.ended, 0, sizeof SW.ended);
    pthread_mutex_unlock(&SW.mu);
}
