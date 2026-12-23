/** @file worker.c
 * @brief Run the launch worker synchronously. Every pipeline lookup hits, while unrelated registrations cost
 * simulated driver time. No display, driver, sleeps or scheduler-dependent timing thresholds are needed.
 */
#define nvn_pipe_recorded_at cached_record
#define nvn_pipe_graphics cached_graphics
#define nvn_vk_ready slow_registration
#define nvn_pipe_warmed finish_cache
#define rl_warmup_done screen_done
#define t_fail warm_failure
#include "../../nvn/nvn_warm.c"
#undef t_fail
#include "runner.h"

#include <stdatomic.h>

static uint32_t elapsed, finished_at, hits, progress_at_first_registration, screen;

static bool mixed, programs_only;

const nvn_pipe_rec *cached_record(uint32_t i)
{
    static const nvn_pipe_rec registration = { .kind = NVN_REC_PROGRAM };
    if (programs_only || (mixed && i % 2 == 0))
        return &registration;
    static const nvn_pipe_rec rec = { .kind = NVN_REC_GRAPHICS };
    return i < W.nrecorded ? &rec : NULL;
}

/** @brief Arms one pipeline make that stalls, like a driver compile that runs for minutes, until released. */
static _Atomic int stall_armed, stall_in, stall_release, warm_finished;

VkPipeline cached_graphics(const nvn_pipe_key *key)
{
    (void)key;
    if (atomic_exchange(&stall_armed, 0)) {
        atomic_store(&stall_in, 1);
        while (!atomic_load(&stall_release)) {
            struct timespec ts = { 0, 1000 * 1000 };
            nanosleep(&ts, NULL);
        }
    }
    hits++;
    elapsed++;
    return (VkPipeline)(uintptr_t)1;
}

bool slow_registration(void)
{
    if (progress_at_first_registration == UINT32_MAX)
        progress_at_first_registration = screen;
    elapsed += 1000;
    return false;
}

void screen_done(uint32_t n, uint32_t failed) { screen += n - failed; }
void finish_cache(void)
{
    finished_at = elapsed;
    atomic_store(&warm_finished, 1);
}

static void run_cached(uint32_t count)
{
    static job registrations[8];
    elapsed = finished_at = hits = screen = 0;
    progress_at_first_registration = UINT32_MAX;
    W.queue = registrations;
    W.nqueue = sizeof registrations / sizeof registrations[0];
    W.launched = true;
    W.started = 1;
    W.nrecorded = count;
    launch_plan("recorded");
    W.done = W.failed = W.exited = W.cursor.next = 0;
    W.ready = W.counted_done = false;
    W.t0 = W.last_log = rl_clock_ns();
    rl_warmup_begin(W.total, RL_WARMUP_BLOCKING);
    job j;
    CHECK(!take_set(&j));
    launch_worker(NULL);
    if (!mixed)
        CHECK_EQ(elapsed, count);
    while (take_set(&j))
        make_set(&j);
    rl_warmup_reset();
}

TEST(cached_records_advance_the_screen_before_unrelated_registrations)
{
    run_cached(232);
    CHECK_EQ(hits, W.total);
    CHECK_EQ(screen, W.total);
    CHECK_EQ(progress_at_first_registration, W.total);
}

TEST(cached_startup_time_excludes_unrelated_registration_work)
{
    run_cached(37);
    CHECK_EQ(finished_at, W.total);
    CHECK_EQ(W.nqueue, 0u);
}

TEST(persisted_registrations_are_warmed_after_recorded_draws)
{
    mixed = true;
    run_cached(7);
    CHECK_EQ(W.total, 3u);
    CHECK_EQ(screen, 3u);
    CHECK_EQ(hits, 3u);
    CHECK_EQ(finished_at, 3u);
    CHECK_EQ(progress_at_first_registration, 3u);
    CHECK_EQ(elapsed, 3u + (4u + 8u) * 1000u);
}

static void *worker_thread(void *arg)
{
    (void)arg;
    launch_worker(NULL);
    return NULL;
}

/**
 * One pipeline the driver spends minutes on (the NVIDIA compiler took ten on one translated program) is counted out
 * once it passes the slow limit: the counted warm-up ends without it, and its own late finish is not counted again.
 */
TEST(a_slow_pipeline_is_counted_out_so_the_warm_up_ends_without_it)
{
    mixed = programs_only = false;
    W.queue = NULL;
    W.nqueue = 0;
    W.launched = true;
    W.nrecorded = 40;
    launch_plan("recorded");
    W.done = W.failed = W.exited = W.cursor.next = 0;
    W.ready = W.counted_done = false;
    W.started = 2;
    W.t0 = W.last_log = rl_clock_ns();
    rl_warmup_begin(W.total, RL_WARMUP_BLOCKING);
    nvn_gate_set_slow_ms(50);
    atomic_store(&warm_finished, 0);
    atomic_store(&stall_in, 0);
    atomic_store(&stall_release, 0);
    atomic_store(&stall_armed, 1);
    pthread_t t[2], watch;
    for (int i = 0; i < 2; i++)
        CHECK_EQ(pthread_create(&t[i], NULL, worker_thread, NULL), 0);
    CHECK_EQ(pthread_create(&watch, NULL, warm_watch, NULL), 0);
    uint64_t start = rl_clock_ns();
    while (!atomic_load(&warm_finished) && rl_clock_ns() - start < 3000ull * 1000000ull) {
        struct timespec ts = { 0, 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    bool ended_while_stalled = atomic_load(&warm_finished) && atomic_load(&stall_in);
    atomic_store(&stall_release, 1);
    for (int i = 0; i < 2; i++)
        pthread_join(t[i], NULL);
    pthread_join(watch, NULL);
    nvn_gate_set_slow_ms(0);
    rl_warmup_reset();
    CHECK(ended_while_stalled);
    CHECK_EQ(W.done, W.total);
    CHECK_EQ(W.slow, 1u);
}

TEST(only_mixed_records_split_and_only_when_the_table_is_not_counted)
{
    W.nrecorded = 7;
    W.nshader = 11;
    mixed = true;
    nvn_warm_plan p = launch_plan("all");
    CHECK_EQ(p.total, 18u);
    CHECK(!W.records);
    programs_only = true;
    p = launch_plan("recorded");
    CHECK_EQ(p.total, 7u);
    CHECK(!W.records);
    programs_only = false;
    p = launch_plan(NULL);
    CHECK_EQ(p.total, 3u);
    CHECK_EQ(p.extra, 11u);
    CHECK(W.records != NULL);
    const uint32_t expected[] = { 1, 3, 5, 0, 2, 4, 6 };
    CHECK(!memcmp(W.records, expected, sizeof expected));
    free(W.records);
    W.records = NULL;
}
