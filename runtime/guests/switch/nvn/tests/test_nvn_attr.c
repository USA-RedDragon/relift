/**
 * @file test_nvn_attr.c
 * @brief Frame time attribution (RELIFT_NVN_FRAME_ATTR): known answers through the real render thread.
 *
 * A 2 ms spin injected in one named phase must show as +2 ms in that phase and in the frame's render-busy part, and a
 * game thread that posts its next job 3 ms late must show as 3 ms of the frame's game part. With the attribution's
 * hooks removed (nvn_attr_begin or the idle span doing nothing) both fail: the phase reads 0 and the game part 0.
 */
#include "nvn_async.h"
#include "nvn_attr.h"
#include "nvn_vk.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void sleep_us(long us)
{
    struct timespec ts = { us / 1000000, (us % 1000000) * 1000 };
    nanosleep(&ts, NULL);
}

/** @brief A job standing in for a submit's replay: a named phase with a little work. */
static void work_run(void *arg)
{
    (void)arg;
    nvn_attr_begin("test: record");
    volatile unsigned x = 0;
    for (unsigned i = 0; i < 20000; i++)
        x += i;
    nvn_attr_mark("test: loop");
    nvn_attr_end();
}

static void present_run(void *arg) { (void)arg; }

/** @brief Runs n frames: each a submit job then a present job, the game thread pausing gap_us before each submit. */
static void frames(int n, long gap_us)
{
    for (int i = 0; i < n; i++) {
        if (gap_us)
            sleep_us(gap_us);
        nvn_async_post_at("nvnQueueSubmitCommands", work_run, NULL);
        nvn_async_post_at("nvnQueuePresentTexture", present_run, NULL);
        nvn_async_drain();
    }
}

/** @brief ms per present of the phase, and the totals, over the frames run since the last reset. */
static double phase_ms(nvn_attr_totals *t)
{
    nvn_attr_totals_get(-1, t);
    uint64_t ns = 0, n = 0;
    if (!nvn_attr_part_get(-1, "test: record", &ns, &n) || !t->presents)
        return 0;
    return (double)ns / 1e6 / (double)t->presents;
}

TEST(nvn_attr_injected_spin_shows_in_its_phase_and_on_the_render_busy_part)
{
    nvn_attr_force(1);
    nvn_attr_spin_set(NULL, 0);
    frames(12, 0);
    nvn_attr_force(1); /* drop the warm-up: the first present only starts a frame */
    frames(20, 0);
    nvn_attr_totals base;
    double ph0 = phase_ms(&base);
    CHECK(base.presents >= 19);

    nvn_attr_spin_set("test: record", 2000000);
    nvn_attr_force(1);
    frames(1, 0);
    nvn_attr_force(1);
    frames(20, 0);
    nvn_attr_totals spun;
    double ph1 = phase_ms(&spun);
    nvn_attr_spin_set(NULL, 0);
    CHECK(spun.presents >= 19);

    double dph = ph1 - ph0;
    double dbusy = (double)spun.busy_ns / 1e6 / (double)spun.presents - (double)base.busy_ns / 1e6 / (double)base.presents;
    /* The parts are wall time, so a render thread the scheduler takes off its core while busy (a loaded machine) shows
     * that time in whatever phase it was in. Busy wall time minus the thread's CPU time is that off-core time (the busy
     * part never sleeps; its waits are the gpu, display and game parts), per present in each window: the bounds below
     * widen by exactly what was measured, and are the unloaded 0.3 ms ones when nothing was preempted. */
    double off_base = base.busy_ns > base.cpu_ns ? (double)(base.busy_ns - base.cpu_ns) / 1e6 / (double)base.presents : 0;
    double off_spun = spun.busy_ns > spun.cpu_ns ? (double)(spun.busy_ns - spun.cpu_ns) / 1e6 / (double)spun.presents : 0;
    /* +2 ms in the phase and on the render-busy part: the spin is 2 ms of wall time, so never less in the phase. */
    CHECK(dph > 1.9 && dph < 2.3 + off_spun);
    CHECK(dbusy > 1.8 - off_base && dbusy < 2.3 + off_spun);
    if (!(dph > 1.9 && dph < 2.3 + off_spun) || !(dbusy > 1.8 - off_base && dbusy < 2.3 + off_spun))
        t_note("  phase +%.3f ms, busy +%.3f ms, off core %.3f ms (base) %.3f ms (spun) per present\n", dph, dbusy, off_base,
               off_spun);
    /* The parts sum to the frame. */
    CHECK_EQ(spun.frame_ns, spun.game_ns + spun.gpu_ns + spun.display_ns + spun.busy_ns);
    /* A mark charges the loop after the spin to its own segment, once per frame, and leaves the spin in the phase. */
    uint64_t lns = 0, ln = 0;
    CHECK(nvn_attr_part_get(-1, "test: loop", &lns, &ln));
    CHECK_EQ(ln, spun.presents);
    nvn_attr_force(0);
}

/** @brief A job standing in for a submit: a 'submit: test' phase holding a 1 ms fence wait. */
static void submit_wait_run(void *arg)
{
    (void)arg;
    nvn_attr_begin("submit: test");
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    sleep_us(1000);
    clock_gettime(CLOCK_MONOTONIC, &b);
    nvn_attr_span(VKG_vkWaitForFences, (int64_t)a.tv_sec * 1000000000 + a.tv_nsec,
                  (int64_t)b.tv_sec * 1000000000 + b.tv_nsec);
    nvn_attr_end();
}

TEST(nvn_attr_a_fence_wait_inside_a_submit_phase_shows_as_its_own_gpu_part)
{
    nvn_attr_force(1);
    for (int i = 0; i < 2; i++) {
        nvn_async_post_at("nvnQueueSubmitCommands", submit_wait_run, NULL);
        nvn_async_post_at("nvnQueuePresentTexture", present_run, NULL);
        nvn_async_drain();
    }
    nvn_attr_force(1);
    for (int i = 0; i < 10; i++) {
        nvn_async_post_at("nvnQueueSubmitCommands", submit_wait_run, NULL);
        nvn_async_post_at("nvnQueuePresentTexture", present_run, NULL);
        nvn_async_drain();
    }
    nvn_attr_totals t;
    nvn_attr_totals_get(-1, &t);
    uint64_t wns = 0, wn = 0, fns = 0, fn = 0;
    bool w = nvn_attr_part_get(-1, "gpu wait in submit: test", &wns, &wn);
    bool f = nvn_attr_part_get(-1, "vkWaitForFences", &fns, &fn);
    nvn_attr_force(0);
    CHECK(t.presents >= 9);
    /* every wait is filed under the submit's own GPU part, on the frame's GPU part, none under the entry point */
    CHECK(w);
    CHECK(wn >= t.presents && wn <= t.presents + 1);
    double ms = (double)wns / 1e6 / (double)t.presents;
    CHECK(ms > 0.95 && ms < 3.0);
    CHECK(t.gpu_ns >= wns);
    CHECK(!f || fns == 0);
    CHECK_EQ(t.frame_ns, t.game_ns + t.gpu_ns + t.display_ns + t.busy_ns);
}

TEST(nvn_attr_a_late_game_post_shows_as_the_game_part)
{
    nvn_attr_force(1);
    frames(2, 0);
    nvn_attr_force(1);
    frames(20, 3000);
    nvn_attr_totals t;
    nvn_attr_totals_get(-1, &t);
    nvn_attr_force(0);
    CHECK(t.presents >= 19);
    double game = (double)t.game_ns / 1e6 / (double)t.presents;
    double frame = (double)t.frame_ns / 1e6 / (double)t.presents;
    /* The game thread slept 3 ms before each submit: at least that much of each frame waited for the game. */
    CHECK(game > 2.9);
    CHECK(game <= frame);
    CHECK_EQ(t.frame_ns, t.game_ns + t.gpu_ns + t.display_ns + t.busy_ns);
}

TEST(nvn_attr_a_slow_job_gets_its_own_line_with_its_parts)
{
    FILE *f = tmpfile();
    CHECK(f != NULL);
    if (!f)
        return;
    nvn_attr_force(1);
    frames(2, 0);
    nvn_attr_items_set(f, 1000000);
    nvn_attr_spin_set("test: record", 2000000);
    frames(3, 0);
    nvn_attr_spin_set(NULL, 0);
    nvn_attr_items_set(NULL, 0);
    nvn_attr_force(0);
    rewind(f);
    char line[4096];
    int jobs = 0;
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, " nvnQueuePresentTexture "))
            continue;
        CHECK(strstr(line, " nvnQueueSubmitCommands ") != NULL);
        unsigned long long pr = 0, seq = 0;
        unsigned place = 0, cmds = 0;
        char entry[64];
        double ms = 0, cpu = 0;
        int wb = 0, we = 0;
        unsigned long long pool = 0, start = 0;
        CHECK_EQ(sscanf(line, "%llu %u %llu %63s %u %llx %llx %d %d %lf %lf", &pr, &place, &seq, entry, &cmds, &pool, &start,
                        &wb, &we, &ms, &cpu), 11);
        CHECK(ms > 1.95);
        CHECK_EQ(place, 1u);
        char *r = strstr(line, "\"test: record\" ");
        CHECK(r != NULL);
        if (r)
            CHECK(atof(r + strlen("\"test: record\" ")) > 1.95);
        double sum = 0;
        for (char *q = strchr(line, '|'); q && (q = strchr(q + 1, '"'));) {
            q = strchr(q + 1, '"');
            if (!q)
                break;
            sum += atof(q + 1);
            q = strchr(q + 2, ' ');
        }
        CHECK(sum > ms - 0.001 && sum < ms + 0.001);
        jobs++;
    }
    CHECK_EQ(jobs, 3);
    fclose(f);
}
