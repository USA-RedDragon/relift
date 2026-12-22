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

VkPipeline cached_graphics(const nvn_pipe_key *key)
{
    (void)key;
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
void finish_cache(void) { finished_at = elapsed; }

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
