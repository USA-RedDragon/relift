/**
 * @file test_perf.c
 * @brief The per-thread time split (relift/perf.h) on a scripted clock: phases, waits and idle sum exactly to the
 * wall time, nested phases charge the innermost, the tool's own clock reads land in its own part, the report line
 * names each part per present, and off means nothing is counted.
 */
#include "runner.h"

#include <relift/perf.h>

#include <stdio.h>
#include <string.h>

#if !defined(RL_NO_DEBUG_STUB)

/** @brief A clock that advances 10 ns per read plus whatever the test adds. */
static uint64_t now_ns;
static uint64_t fake_clock(void) { return now_ns += 10; }

static char line[2048];
static void sink(const char *l) { snprintf(line, sizeof line, "%s", l); }

TEST(perf_splits_a_thread_exactly_into_phases_waits_idle_and_its_own_cost)
{
    now_ns = 1000;
    rl_perf_test_reset(fake_clock, true, 2);
    rl_perf_test_sink(sink);
    rl_perf_thread("render");
    uint32_t pump = rl_perf_name("pump"), draw = rl_perf_name("draw"), fence = rl_perf_name("fence");
    CHECK(pump == 1 && draw == 2 && fence == 3 && rl_perf_name("pump") == 1);
    rl_perf_present(); /* window start */
    for (int p = 0; p < 2; p++) {
        now_ns += 100; /* idle 100 (+10 of the first clock read) */
        rl_perf_phase_begin(pump);
        now_ns += 1000;
        rl_perf_phase_begin(draw); /* nested: draw gets its own time, pump keeps the rest */
        now_ns += 500;
        rl_perf_phase_end();
        now_ns += 200;
        rl_perf_phase_end();
        rl_perf_wait_begin(RL_PERF_WAIT_GPU, fence);
        now_ns += 3000;
        rl_perf_wait_end();
        now_ns += 50;
        rl_perf_present();
    }
    rl_perf_test_sink(NULL);
    char name[32];
    rl_perf_totals t;
    CHECK(rl_perf_get(0, name, sizeof name, &t) && !strcmp(name, "render"));
    CHECK(t.transitions == 12);
    CHECK(t.tool == 12 * 10);                              /* the second read of each transition */
    CHECK(t.phase[draw] == 2 * 510 && t.phase[pump] == 2 * (1010 + 210));
    CHECK(t.busy == t.phase[draw] + t.phase[pump]);
    CHECK(t.wait[RL_PERF_WAIT_GPU] == 2 * 3010 && t.reason[fence] == t.wait[RL_PERF_WAIT_GPU]);
    CHECK(t.wait[RL_PERF_WAIT_THREAD] == 0 && t.wait[RL_PERF_WAIT_OTHER] == 0);
    CHECK(strstr(line, "perf render: ") && strstr(line, "busy 0.002 (pump 0.001)") &&
          strstr(line, "gpu 0.003") && strstr(line, "fence 0.003") && strstr(line, "perf tool 0.0001 (6 transitions/present)"));
    rl_perf_test_reset(NULL, false, 0);
}

TEST(perf_off_counts_nothing)
{
    rl_perf_test_reset(fake_clock, false, 2);
    rl_perf_thread("render");
    rl_perf_phase_begin(rl_perf_name("pump"));
    rl_perf_phase_end();
    rl_perf_totals t;
    CHECK(!rl_perf_get(0, NULL, 0, &t));
    rl_perf_test_reset(NULL, false, 0);
}

#endif
