/**
 * @file nvn_async.c
 * @brief The replay worker (RELIFT_NVN_ASYNC_REPLAY): one thread that runs queued items in the order they were posted,
 * and the drain every other NVN entry point makes first. See NOTES.md of the lane that made it for the design; in short,
 * a submit's replay can run beside the game's own thread, and anything that could see what replay changes waits for the
 * worker to be idle.
 */
#include "nvn_async.h"
#include "nvn_attr.h"
#include "nvn_capture.h"
#include "nvn_priv.h"
#include "place.h"

#include <pthread.h>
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
    struct item *next;
    /** @brief The entry point that posted it (a string literal), or NULL. */
    const char *entry;
} item;

static struct {
    pthread_mutex_t mu;
    pthread_cond_t work, idle;
    item *head, *tail;
    bool busy, started;
    /** @brief Items posted and items finished, in post order; posters waiting for their own item (render thread). */
    uint64_t posted, finished;
    uint32_t waiters;
    /** @brief Items posted and not yet finished, read without the lock by every entry point's drain. */
    _Atomic uint32_t pending;
} A = { .mu = PTHREAD_MUTEX_INITIALIZER, .work = PTHREAD_COND_INITIALIZER, .idle = PTHREAD_COND_INITIALIZER };

static _Thread_local bool t_worker;
/** @brief Whether this worker made itself the frame attribution's thread (nvn_attr_thread). */
static _Thread_local bool t_attr_joined;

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
    return rt_force != 0;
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
                                         "nvnDeviceFinalizeCommandHandle", "nvnTexturePoolRegisterTexture" };
    if (!entry)
        return false;
    for (size_t i = 0; i < sizeof ahead / sizeof ahead[0]; i++)
        if (!strcmp(entry, ahead[i]))
            return true;
    return false;
}

bool nvn_async_enabled(void)
{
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
#if defined(__linux__)
    pthread_setname_np(pthread_self(), "relift-render");
#endif
    t_worker = true;
    uint64_t presents = 0;
    rl_place_render_tick(render_place_on(), presents);
    pthread_mutex_lock(&A.mu);
    for (;;) {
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
        pthread_mutex_unlock(&A.mu);
        nvn_capture_replay_begin(it->take);
        t_seq = it->seq;
        if (NVN_ATTR_ON())
            nvn_attr_begin(it->entry ? it->entry : "job");
        it->run(it->arg);
        if (NVN_ATTR_ON()) {
            nvn_attr_end();
            if (it->entry && !strcmp(it->entry, "nvnQueuePresentTexture"))
                nvn_attr_present(nvn_ab_arm_now());
        }
        if (it->entry && !strcmp(it->entry, "nvnQueuePresentTexture"))
            rl_place_render_tick(render_place_on(), ++presents);
        t_seq = 0;
        nvn_capture_replay_begin(0);
        free(it);
        pthread_mutex_lock(&A.mu);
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

bool nvn_async_post_at(const char *entry, nvn_async_fn run, void *arg)
{
    item *it = calloc(1, sizeof *it);
    if (!it)
        return false;
    it->run = run;
    it->arg = arg;
    it->entry = entry;
    it->take = nvn_capture_last();
    bool wait = !t_worker && nvn_render_thread_on() && !(nvn_rt_ahead_entry(entry) && nvn_rt_ahead_on());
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
    /* The render thread runs the job; this thread holds no NVN lock and gives up its core until the job is done. */
    pthread_mutex_unlock(&A.mu);
    nvn_core_leave();
    int64_t t0 = rl_clock_ns();
    pthread_mutex_lock(&A.mu);
    A.waiters++;
    while (A.finished < seq)
        pthread_cond_wait(&A.idle, &A.mu);
    A.waiters--;
    job_note(entry ? entry : "other", rl_clock_ns() - t0);
    pthread_mutex_unlock(&A.mu);
    nvn_core_return();
    return true;
}

bool nvn_async_post(nvn_async_fn run, void *arg) { return nvn_async_post_at(NULL, run, arg); }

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

static _Atomic uint64_t drain_ns;

uint64_t nvn_async_drain_ns(void) { return atomic_load_explicit(&drain_ns, memory_order_relaxed); }

void nvn_async_drain_prev_present(void)
{
    if (t_worker || !atomic_load_explicit(&A.pending, memory_order_acquire))
        return;
    pthread_mutex_lock(&A.mu);
    uint64_t upto = present_prev;
    while (A.finished < upto)
        pthread_cond_wait(&A.idle, &A.mu);
    pthread_mutex_unlock(&A.mu);
}

void nvn_async_drain(void)
{
    if (t_worker || !atomic_load_explicit(&A.pending, memory_order_acquire))
        return;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    pthread_mutex_lock(&A.mu);
    while (A.head || A.busy)
        pthread_cond_wait(&A.idle, &A.mu);
    pthread_mutex_unlock(&A.mu);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    atomic_fetch_add_explicit(&drain_ns, (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec)),
                              memory_order_relaxed);
}

bool nvn_async_on_worker(void) { return t_worker; }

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
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_DRAIN");
        on = e && !strcmp(e, "narrow");
    }
    return on != 0;
}
