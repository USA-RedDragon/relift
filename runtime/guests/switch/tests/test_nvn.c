/**
 * @file test_nvn.c
 * @brief relift's NVN2 procs called as lifted code calls them: texture
 * layout, device queries, syncs and command recording.
 */
#include "../nvn/tests/nvn_test_vm.h"
#include "nvn/nvn.h"
#include "nvn/nvn_async.h"
#include "nvn/nvn_capture.h"
#include "nvn/nvn_priv.h"
#include "vkdev.h"
#ifdef RL_NVN_XLATE
#include "rlx.h"
#endif
#include "nvn/nvn_sched.h"
#include "nvn/nvn_slots.h"
#include "nvn/nvn_watch.h"
#include "owncode.h"
#include "tc.h"
#include "gdbstub.h"
#include "vi.h"
#include "vkf.h"

#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/upscale.h>

#include <ftw.h>
#include <limits.h>
#include <math.h>
#include <relift/scene_upscale.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <errno.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#endif

#define RET 0x7000000ull

static int test_device_probe(void)
{
    nvn_probes probes;
    return nvn_vk_probe_status(&probes);
}

static uint64_t call(rl_ctx *c, nvn_proc_fn *fn, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3)
{
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
    c->x[3] = x3;
    c->x[30] = RET;
    return fn(c, t_mem());
}

/** @brief The fake memory of the compile gate tests: gate_avail bytes free when idle, less what each running compile holds. */

static _Atomic uint64_t gate_avail;
static _Atomic uint64_t gate_cur, gate_peak;
static _Atomic uint32_t gate_in_flight, gate_over;

static uint64_t fake_avail(void)
{
    uint64_t cur = atomic_load(&gate_cur);
    return gate_avail > cur ? gate_avail - cur : 1;
}

static uint64_t fake_peak(void) { return atomic_load(&gate_peak); }

static uint64_t fake_rss(void) { return atomic_load(&gate_cur); }

static void fake_reset(void) { atomic_store(&gate_peak, atomic_load(&gate_cur)); }

static void *gate_compile(void *arg)
{
    uint64_t size = *(uint64_t *)arg;
    nvn_gate_enter_warm();
    uint32_t now = atomic_fetch_add(&gate_in_flight, 1) + 1;
    uint32_t over = atomic_load(&gate_over);
    while (now > over && !atomic_compare_exchange_weak(&gate_over, &over, now)) {
    }
    uint64_t cur = atomic_fetch_add(&gate_cur, size) + size;
    uint64_t pk = atomic_load(&gate_peak);
    while (cur > pk && !atomic_compare_exchange_weak(&gate_peak, &pk, cur)) {
    }
    struct timespec ts = { 0, 15 * 1000 * 1000 };
    nanosleep(&ts, NULL);
    atomic_fetch_sub(&gate_cur, size);
    atomic_fetch_sub(&gate_in_flight, 1);
    nvn_gate_leave();
    return NULL;
}

static void gate_run(uint64_t *size, int n)
{
    pthread_t t[16];
    for (int i = 0; i < n; i++)
        CHECK_EQ(pthread_create(&t[i], NULL, gate_compile, size), 0);
    for (int i = 0; i < n; i++)
        pthread_join(t[i], NULL);
}

TEST(nvn_warm_gate_desktop_uses_measured_memory_only_on_the_compile_screen)
{
    uint64_t available = 11ull << 30;
    CHECK_EQ(nvn_warm_workers(16, available, 0, true), 15u);
    CHECK_EQ(nvn_warm_workers(16, available, 0, false), 2u);
    CHECK_EQ(nvn_warm_workers(16, 0, 0, true), 15u);
    CHECK_EQ(nvn_warm_gate_fit(available, 2ull << 30, 150ull << 20, 0, 0, 15), 15u);
    CHECK_EQ(nvn_warm_workers(8, available, 5, true), 5u);
    CHECK_EQ(nvn_warm_workers(8, available, 0, false), 2u);
    CHECK_EQ(nvn_warm_workers(4, available, 4, true), 3u);
    CHECK_EQ(nvn_warm_workers(1, available, 1, true), 1u);
}

TEST(nvn_warm_gate_reserve_scales_with_device_memory)
{
    CHECK_EQ(nvn_warm_reserve_mb(8192), 1024u);
    CHECK_EQ(nvn_warm_reserve_mb(16384), 2048u);
    CHECK_EQ(nvn_warm_reserve_mb(65536), 4096u);
    CHECK_EQ(nvn_warm_reserve_mb(0), 2048u);
}

TEST(nvn_warm_gate_demand_does_not_wait_for_memory)
{
    nvn_gate_src src = { fake_avail, fake_peak, fake_rss, fake_reset };
    gate_avail = 3788ull << 20;
    atomic_store(&gate_cur, 0);
    nvn_gate_init(&src, 1, 4096ull << 20);
    nvn_gate_set_lone_wait(1);
    nvn_gate_enter();
    nvn_gate_leave();
    nvn_gate_set_lone_wait(2000);
    CHECK_EQ(nvn_gate_lone_runs(), 0u);
}

TEST(nvn_warm_gate_lets_a_compile_finish_that_a_waiting_worker_needs)
{
    /* Memory under the reserve, a warm-up worker inside the gate waiting for a library a draw's thread is making: the
     * draw's thread must get a place to compile it (FE on the Thor stopped for good here). */
    gate_avail = 1ull << 30;
    atomic_store(&gate_cur, 0);
    nvn_gate_src src = { fake_avail, fake_peak, fake_rss, fake_reset };
    nvn_gate_init(&src, 8, 2ull << 30);
    nvn_gate_set_lone_wait(60);
    CHECK_EQ(nvn_pipe_claim_check(5000), 0);
    nvn_gate_set_lone_wait(2000);
}

/**
 * A thread preparing a replay range takes only pipelines already made: one nobody made, or one being made, fails its
 * range without being claimed or waited for, so a make the worker could not do is never recorded as failed (in
 * Scarlet's battle that record made the replay thread stop: "an earlier make of the same pipeline or library failed").
 */
TEST(nvn_a_range_worker_never_claims_or_waits_for_a_pipeline)
{
    CHECK_EQ(nvn_pipe_range_claim_check(), 0);
}

TEST(nvn_a_range_worker_finds_a_noted_pipeline_record_and_fails_on_a_new_one)
{
    CHECK_EQ(nvn_pipe_range_record_check(), 0);
}

TEST(nvn_warm_gate_waits_once_in_each_memory_pressure_level)
{
    const uint64_t G = 1ull << 30;
    nvn_gate_src src = { fake_avail, fake_peak, fake_rss, fake_reset };
    atomic_store(&gate_cur, 0);
    atomic_store(&gate_peak, 0);
    nvn_gate_init(&src, 1, 2 * G);
    nvn_gate_set_lone_wait(20);
    const uint64_t levels[] = { G, G, G / 2, G / 2, 3 * G, G };
    const uint32_t expected[] = { 1, 1, 2, 2, 2, 3 };
    uint32_t waits[sizeof levels / sizeof *levels];
    uint64_t start = rl_clock_ns();
    for (unsigned i = 0; i < sizeof levels / sizeof *levels; i++) {
        gate_avail = levels[i];
        nvn_gate_enter_warm();
        CHECK_EQ(nvn_gate_high_water(), 1u);
        nvn_gate_leave();
        waits[i] = nvn_gate_lone_runs();
    }
    uint64_t elapsed = rl_clock_ns() - start;
    t_note("pressure fixture: %llu ns across six ordered admissions; timeout counts %u/%u/%u/%u/%u/%u\n",
           (unsigned long long)elapsed, waits[0], waits[1], waits[2], waits[3], waits[4], waits[5]);
    nvn_gate_set_lone_wait(2000);
    nvn_gate_init(NULL, 8, 0);
    for (unsigned i = 0; i < sizeof levels / sizeof *levels; i++)
        CHECK_EQ(waits[i], expected[i]);
}

TEST(nvn_warm_gate_fit_counts_what_running_compiles_will_still_take)
{
    uint64_t G = 1ull << 30;
    /* Before a footprint is measured only a first compile runs. */
    CHECK_EQ(nvn_warm_gate_fit(16 * G, 2 * G, 0, 0, 0, 8), 1u);
    CHECK_EQ(nvn_warm_gate_fit(16 * G, 2 * G, 0, 0, 1, 8), 0u);
    CHECK_EQ(nvn_warm_gate_fit(1 * G, 2 * G, 0, 0, 0, 8), 0u);
    /* 16 GiB free, 2 kept, 3 per compile: four fit. */
    CHECK_EQ(nvn_warm_gate_fit(16 * G, 2 * G, 3 * G, 0, 0, 8), 4u);
    /* Two running that have taken nothing yet still owe 6 GiB: 10 GiB left, three more would be 9. */
    CHECK_EQ(nvn_warm_gate_fit(16 * G, 2 * G, 3 * G, 0, 2, 8), 2u);
    /* Once they have taken their 6 GiB the free memory already shows it. */
    CHECK_EQ(nvn_warm_gate_fit(10 * G, 2 * G, 3 * G, 6 * G, 2, 8), 2u);
    CHECK_EQ(nvn_warm_gate_fit(1 * G, 2 * G, 3 * G, 0, 0, 8), 0u);
    /* The wanted count caps it. */
    CHECK_EQ(nvn_warm_gate_fit(64 * G, 0, 1 * G, 0, 6, 8), 2u);
    CHECK_EQ(nvn_warm_gate_fit(64 * G, 0, 1 * G, 0, 8, 8), 0u);
}

TEST(nvn_warm_gate_keeps_compiles_in_flight_within_the_memory)
{
    uint64_t G = 1ull << 30, small = 3 * G, big = 6 * G;
    nvn_gate_src src = { fake_avail, fake_peak, fake_rss, fake_reset };
    gate_avail = 10 * G;
    atomic_store(&gate_cur, 0);
    atomic_store(&gate_peak, 0);
    atomic_store(&gate_over, 0);
    nvn_gate_init(&src, 8, 1 * G);
    /* The first compile ran alone and measured 3 GiB; then (10 - 1) / 3 compiles at once, no more. */
    gate_run(&small, 12);
    CHECK(nvn_gate_footprint() >= small);
    CHECK(atomic_load(&gate_over) <= 3u);
    CHECK(nvn_gate_high_water() >= 2u);
    /* A bigger program comes along: its growth raises the footprint, and fewer compiles fit from then on. */
    gate_run(&big, 1);
    CHECK(nvn_gate_footprint() >= big);
    atomic_store(&gate_over, 0);
    gate_run(&small, 12);
    CHECK_EQ(atomic_load(&gate_over), 1u);
    CHECK(nvn_gate_footprint() >= big);
    /* One big and two small in flight at once: the footprint is at least the big one's, not a third of the sum. */
    gate_avail = 64 * G;
    nvn_gate_init(&src, 8, 1 * G);
    pthread_t bt, st[2];
    CHECK_EQ(pthread_create(&bt, NULL, gate_compile, &big), 0);
    for (int i = 0; i < 2; i++)
        CHECK_EQ(pthread_create(&st[i], NULL, gate_compile, &small), 0);
    pthread_join(bt, NULL);
    for (int i = 0; i < 2; i++)
        pthread_join(st[i], NULL);
    CHECK(nvn_gate_footprint() >= big);
    /* With memory short and nothing running, a compile waits for memory, then goes on (logged) so the draw is not stalled
     * for good. */
    gate_avail = 1 * G;
    atomic_store(&gate_over, 0);
    nvn_gate_init(&src, 8, 2 * G);
    nvn_gate_set_lone_wait(60);
    gate_run(&small, 1);
    CHECK_EQ(atomic_load(&gate_over), 1u);
    CHECK_EQ(nvn_gate_lone_runs(), 1u);
    /* Memory that comes back during the wait lets the compile go without the fallback. */
    gate_avail = 1 * G;
    nvn_gate_init(&src, 8, 2 * G);
    nvn_gate_set_lone_wait(2000);
    pthread_t late;
    CHECK_EQ(pthread_create(&late, NULL, gate_compile, &small), 0);
    struct timespec nap = { 0, 80 * 1000 * 1000 };
    nanosleep(&nap, NULL);
    CHECK_EQ(atomic_load(&gate_in_flight), 0u);
    gate_avail = 32 * G;
    pthread_join(late, NULL);
    CHECK_EQ(nvn_gate_lone_runs(), 0u);
    nvn_gate_set_lone_wait(2000);
}

/**
 * @brief Memory the rest of the process takes and keeps while compiles run (a scene's textures loaded during a long
 * warm-up) is not a compile's footprint: a 1 GiB compile during an 8 GiB load measures 1 GiB, so compiles still run
 * side by side and none waits alone for memory.
 */
TEST(nvn_warm_gate_does_not_count_the_process_growth_as_a_compile)
{
    uint64_t G = 1ull << 30, small = 1 * G;
    nvn_gate_src src = { fake_avail, fake_peak, fake_rss, fake_reset };
    gate_avail = 24 * G;
    atomic_store(&gate_cur, 2 * G);
    atomic_store(&gate_peak, 2 * G);
    nvn_gate_init(&src, 8, 2 * G);
    nvn_gate_set_lone_wait(60);
    nvn_gate_enter();
    atomic_fetch_add(&gate_cur, 8 * G + small);
    atomic_store(&gate_peak, atomic_load(&gate_cur));
    atomic_fetch_sub(&gate_cur, small);
    nvn_gate_leave();
    CHECK(nvn_gate_footprint() >= small);
    CHECK(nvn_gate_footprint() < 2 * small);
    atomic_store(&gate_over, 0);
    gate_run(&small, 8);
    CHECK(atomic_load(&gate_over) >= 2u);
    CHECK_EQ(nvn_gate_lone_runs(), 0u);
    nvn_gate_set_lone_wait(2000);
    atomic_store(&gate_cur, 0);
    atomic_store(&gate_peak, 0);
}

/** @brief A compile made inside another on one thread (a warm-up item that makes libraries) counts once at the gate. */
TEST(nvn_warm_gate_counts_a_nested_compile_once)
{
    uint64_t G = 1ull << 30;
    nvn_gate_src src = { fake_avail, fake_peak, fake_rss, fake_reset };
    gate_avail = 64 * G;
    atomic_store(&gate_cur, 0);
    atomic_store(&gate_peak, 0);
    nvn_gate_init(&src, 1, 0);
    nvn_gate_enter();
    nvn_gate_enter(); /* would deadlock with wanted = 1 if it counted */
    nvn_gate_leave();
    nvn_gate_leave();
    CHECK_EQ(nvn_gate_high_water(), 1u);
}

static _Atomic int gate_late_done;

static void *gate_late_compile(void *arg)
{
    (void)arg;
    nvn_gate_enter();
    nvn_gate_leave();
    atomic_store(&gate_late_done, 1);
    return NULL;
}

/**
 * @brief A compile already in the gate when the warm-up sets the gate up (the replay worker's compute pipeline of the
 * first submit) is still counted: its leave once took the count below zero, and every later compile waited for good
 * (Ocarina on a cold cache, one frame, the warm-up and the replay worker all at nvn_gate_enter).
 */
TEST(nvn_warm_gate_init_keeps_compiles_in_flight)
{
    uint64_t G = 1ull << 30;
    nvn_gate_src src = { fake_avail, fake_peak, fake_rss, fake_reset };
    gate_avail = 64 * G;
    atomic_store(&gate_cur, 0);
    atomic_store(&gate_peak, 0);
    nvn_gate_init(&src, 4, 1 * G);
    nvn_gate_enter();
    nvn_gate_init(&src, 4, 1 * G);
    nvn_gate_leave();
    atomic_store(&gate_late_done, 0);
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, gate_late_compile, NULL), 0);
    for (int ms = 0; ms < 3000 && !atomic_load(&gate_late_done); ms++) {
        struct timespec ts = { 0, 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    CHECK_EQ(atomic_load(&gate_late_done), 1);
    if (atomic_load(&gate_late_done))
        pthread_join(t, NULL);
    else
        pthread_detach(t);
}

static _Atomic int gate_slow_in, gate_slow_release, gate_quick_in;

static void *gate_slow_compile(void *arg)
{
    (void)arg;
    nvn_gate_enter_warm();
    atomic_store(&gate_slow_in, 1);
    while (!atomic_load(&gate_slow_release)) {
        struct timespec ts = { 0, 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    nvn_gate_leave();
    return NULL;
}

static void *gate_quick_compile(void *arg)
{
    (void)arg;
    nvn_gate_enter_warm();
    atomic_store(&gate_quick_in, 1);
    nvn_gate_leave();
    return NULL;
}

/**
 * While the game presents, the warm-up compiles one program at a time. A compile that runs past the slow limit no
 * longer holds the others: one program the NVIDIA compiler took ten minutes over froze a launch's warm-up counter
 * for all of them.
 */
TEST(nvn_warm_gate_a_slow_compile_does_not_hold_the_others_while_the_game_presents)
{
    nvn_gate_src unmeasured = { 0 };
    nvn_gate_init(&unmeasured, 8, 0);
    nvn_gate_set_slow_ms(100);
    atomic_store(&gate_slow_in, 0);
    atomic_store(&gate_slow_release, 0);
    atomic_store(&gate_quick_in, 0);
    nvn_frame_presented(1);
    pthread_t slow, quick;
    CHECK_EQ(pthread_create(&slow, NULL, gate_slow_compile, NULL), 0);
    while (!atomic_load(&gate_slow_in)) {
        struct timespec ts = { 0, 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    CHECK_EQ(pthread_create(&quick, NULL, gate_quick_compile, NULL), 0);
    uint64_t start = rl_clock_ns();
    bool early = false;
    while (rl_clock_ns() - start < 2000ull * 1000000ull) {
        nvn_frame_presented(1);
        if (atomic_load(&gate_quick_in)) {
            early = true;
            break;
        }
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    uint64_t waited = rl_clock_ns() - start;
    atomic_store(&gate_slow_release, 1);
    pthread_join(slow, NULL);
    pthread_join(quick, NULL);
    nvn_gate_set_slow_ms(0);
    nvn_warm_activity(false);
    t_note("second compile admitted after %llu ms\n", (unsigned long long)(waited / 1000000));
    CHECK(early);
    CHECK(waited < 1000ull * 1000000ull);
}

#if !defined(_WIN32)
struct nvn_module *nvn_module_get(const char key[65], int stage, char *why, size_t why_n);

static const char guard_bad[] = "0e709eea9987c443882045a671fb81076b9835fca0c3a73a8324476929ec96af";
static const char guard_good[] = "076b2637c6c230fdcf78af38410ac1b01e48893514e16aabaa282e39e5518a0c";
static _Atomic int guard_other_in;

static void *guard_other_compile(void *arg)
{
    (void)arg;
    (void)nvn_guard_begin(guard_good);
    atomic_store(&guard_other_in, 1);
    for (;;)
        pause();
    return NULL;
}

/**
 * A driver crash while it compiles one program (NVIDIA's compiler took a launch's warm-up down on one translated
 * program) names that program, and the next launch neither compiles it again nor runs past it: it is refused with
 * the reason, so its draw stops with a report naming it. A program another warm-up thread was compiling when the
 * driver crashed is not blamed.
 */
TEST(nvn_a_program_that_crashed_the_driver_compiler_is_refused_on_the_next_launch)
{
    T_SCOPED_DIR(scratch);
    CHECK(t_scoped_dir_make(&scratch, "nvn-guard-XXXXXX"));
    const char *dir = scratch.path;
    const char *driver = "NVIDIA GeForce RTX 3090 driver 615.78.08", *stamp = "b3c147a044e18e38";
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        nvn_guard_open_at(dir, driver, stamp);
        pthread_t other;
        if (pthread_create(&other, NULL, guard_other_compile, NULL))
            _exit(3);
        while (!atomic_load(&guard_other_in))
            sched_yield();
        (void)nvn_guard_begin(guard_bad);
        raise(SIGSEGV);
        _exit(4);
    }
    int st = 0;
    CHECK_EQ(waitpid(pid, &st, 0), pid);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV);
    nvn_guard_open_at(dir, driver, stamp);
    char why[800] = "";
    CHECK(nvn_guard_bad(guard_bad, why, sizeof why));
    CHECK(strstr(why, guard_bad) && strstr(why, "crashed the GPU driver") && strstr(why, "earlier launch"));
    CHECK(strstr(why, driver) != NULL);
    CHECK(!nvn_guard_bad(guard_good, why, sizeof why));
    CHECK(!nvn_module_get(guard_bad, -1, why, sizeof why));
    CHECK(strstr(why, "crashed the GPU driver") && strstr(why, "615.78.08"));
    nvn_guard_open_at(dir, "NVIDIA GeForce RTX 3090 driver 615.80.01", stamp);
    CHECK(!nvn_guard_bad(guard_bad, why, sizeof why));
    nvn_guard_open_at(dir, driver, "c0ffee0000000000");
    CHECK(!nvn_guard_bad(guard_bad, why, sizeof why));
    nvn_guard_open_at(dir, driver, stamp);
    CHECK(nvn_guard_bad(guard_bad, why, sizeof why));
    uint32_t s = nvn_guard_begin(guard_good);
    CHECK(s != 0);
    nvn_guard_end(s);
    nvn_guard_open_at(dir, driver, stamp);
    CHECK(!nvn_guard_bad(guard_good, why, sizeof why));
    nvn_guard_open_at(NULL, NULL, NULL);
}
#endif

/** @brief The replay worker: items run in the order they were posted, a drain waits for all of them, and a drain made by the worker itself returns. */
static _Atomic uint32_t async_seen[64];
static _Atomic uint32_t async_n;

static void async_item(void *arg)
{
    struct timespec ts = { 0, 2 * 1000 * 1000 };
    nanosleep(&ts, NULL);
    atomic_store(&async_seen[atomic_fetch_add(&async_n, 1)], (uint32_t)(uintptr_t)arg);
}

static void async_nested(void *arg)
{
    (void)arg;
    nvn_async_drain();
    atomic_store(&async_seen[atomic_fetch_add(&async_n, 1)], 999);
}

#if defined(RL_DEBUG_STUB) /* rl_log_tail reads the diagnostic snapshot ring. */
TEST(nvn_device_log_names_the_active_driver_generation)
{
    static const struct rl_nvn_driver driver = { .generation = 1 };
    rl_nvn_set_driver(&driver);
    CHECK_EQ(nvn_generation(), 1u);
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    char log[8192];
    rl_log_tail(log, sizeof log, 24);
    CHECK(strstr(log, "NVN1 device on ") != NULL);
}

static void hold_nvn_lock(void *arg)
{
    nvn_lock_at(arg);
    const struct timespec ts = { 0, 30 * 1000 * 1000 };
    nanosleep(&ts, NULL);
    nvn_unlock();
}

TEST(nvn_only_guest_lock_holds_warn_about_the_guest_core)
{
    char log[4096];
    CHECK(nvn_async_post(hold_nvn_lock, "replay_item"));
    nvn_async_drain();
    rl_log_tail(log, sizeof log, 16);
    CHECK(!strstr(log, "guest thread held its core"));
    CHECK(strstr(log, "render worker held the NVN lock") && strstr(log, "replay_item"));
    hold_nvn_lock("guest_item");
    rl_log_tail(log, sizeof log, 16);
    CHECK(strstr(log, "guest thread held its core") && strstr(log, "guest_item"));
}
#endif

TEST(nvn_async_every_proc_has_a_class)
{
    /* The table of classes (free, queued, drain) names every generated proc but the command buffer's; one missing would
     * be drained by default, so the list is checked whole. */
    const char *missing = nvn_async_unclassified();
    CHECK(missing == NULL);
    if (missing)
        t_note("no async class for %s\n", missing);
}

TEST(nvn_async_worker_runs_items_in_order_and_drains)
{
    atomic_store(&async_n, 0);
    for (uintptr_t i = 1; i <= 20; i++)
        CHECK(nvn_async_post(async_item, (void *)i));
    nvn_async_drain();
    CHECK_EQ(nvn_async_pending(), 0u);
    CHECK_EQ(atomic_load(&async_n), 20u);
    for (uint32_t i = 0; i < 20; i++)
        CHECK_EQ(atomic_load(&async_seen[i]), i + 1);
    CHECK(nvn_async_post(async_nested, NULL));
    CHECK(nvn_async_post(async_item, (void *)7));
    nvn_async_drain();
    CHECK_EQ(atomic_load(&async_n), 22u);
    CHECK_EQ(atomic_load(&async_seen[20]), 999u);
    CHECK_EQ(atomic_load(&async_seen[21]), 7u);
}

static _Atomic int tex_gate;
static uint32_t tex_seen[3];

static void tex_hold(void *arg)
{
    (void)arg;
    while (!atomic_load(&tex_gate)) {
        struct timespec ts = { 0, 100 * 1000 };
        nanosleep(&ts, NULL);
    }
}

static void check_adjacent(void *arg)
{
    unsigned *seen = arg;
    *seen = nvn_async_adjacent_submit(7);
}

TEST(nvn_only_adjacent_submits_on_the_same_queue_can_share_a_batch)
{
    nvn_async_drain();
    nvn_render_thread_force(0);
    atomic_store(&tex_gate, 0);
    nvn_cmdset set = { 0 };
    unsigned seen[5] = { 0 };
    CHECK(nvn_async_post(tex_hold, NULL));
    for (unsigned i = 0; i < 5; i++) {
        if (i == 3)
            CHECK(nvn_async_post_at("nvnQueueFenceSync", check_adjacent, &seen[i]));
        else
            CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", check_adjacent, &seen[i], i == 2 ? 8 : 7, &set));
    }
    atomic_store(&tex_gate, 1);
    nvn_async_drain();
    nvn_render_thread_force(-1);
    CHECK_EQ(seen[0], 1u);
    for (unsigned i = 1; i < 5; i++)
        CHECK_EQ(seen[i], 0u);
}

static void tex_read(void *arg)
{
    uintptr_t i = (uintptr_t)arg;
    nvn_tex_desc d;
    tex_seen[i] = nvn_texture_desc(0x7a000, &d) ? d.width : 0;
}

TEST(nvn_queued_replay_sees_the_texture_as_it_was_posted_without_a_drain)
{
    nvn_async_drain();
    nvn_render_thread_force(0);
    atomic_store(&tex_gate, 0);
    nvn_tex_desc a = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1 };
    nvn_tex_desc b = a;
    b.width = 128;
    /* the worker is held, so every read below runs after both records */
    CHECK(nvn_async_post(tex_hold, NULL));
    CHECK(nvn_async_post(tex_read, (void *)0));
    CHECK(nvn_texture_record(0x7a000, &a, NULL));
    CHECK(nvn_async_post(tex_read, (void *)1));
    CHECK(nvn_texture_record(0x7a000, &b, NULL));
    CHECK(nvn_async_post(tex_read, (void *)2));
    CHECK(nvn_async_pending() == 4u);
    nvn_tex_desc now;
    CHECK(nvn_texture_desc(0x7a000, &now) && now.width == 128);
    atomic_store(&tex_gate, 1);
    nvn_async_drain();
    CHECK_EQ(tex_seen[0], 0u);
    CHECK_EQ(tex_seen[1], 64u);
    CHECK_EQ(tex_seen[2], 128u);
    nvn_render_thread_force(-1);
}

static void *pool_gate_open(void *arg)
{
    (void)arg;
    struct timespec ts = { 0, 300 * 1000 * 1000 };
    nanosleep(&ts, NULL);
    atomic_store(&tex_gate, 1);
    return NULL;
}

TEST(nvn_a_pool_init_waits_for_queued_replay_only_over_bytes_queued_commands_can_name)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t old = heap, fresh = heap + 0x100, over = heap + 0x200;
    uint64_t at = heap + 0x100000, elsewhere = heap + 0x200000;
    nvn_async_drain();
    nvn_render_thread_force(0);
    CHECK(nvn_pool_make(old, at, 0x40000, 0x18c));
    atomic_store(&tex_gate, 0);
    atomic_store(&async_n, 0);
    CHECK(nvn_async_post(tex_hold, NULL));
    CHECK(nvn_async_post(async_item, (void *)41));
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, pool_gate_open, NULL), 0);
    CHECK(!nvn_pool_init_wait(fresh, elsewhere, 0x10000));
    CHECK(nvn_async_pending() > 0u);
    CHECK_EQ(atomic_load(&async_n), 0u);
    CHECK(nvn_pool_init_wait(over, at + 0x10000, 0x10000));
    CHECK_EQ(nvn_async_pending(), 0u);
    CHECK_EQ(atomic_load(&async_n), 1u);
    CHECK_EQ(atomic_load(&async_seen[0]), 41u);
    pthread_join(th, NULL);
    atomic_store(&tex_gate, 1);
    CHECK(nvn_async_post(async_item, (void *)42));
    CHECK(nvn_pool_init_wait(old, elsewhere, 0x10000));
    CHECK_EQ(atomic_load(&async_n), 2u);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, old, 0, 0, 0), RET);
    nvn_render_thread_force(-1);
}

TEST(nvn_a_pool_made_again_over_its_kept_import_neither_drains_nor_leaves_a_gap)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t pool = heap, at = heap + 0x100000;
    nvn_async_drain();
    nvn_render_thread_force(0);
    nvn_import_revalidates_force(0);
    CHECK(nvn_pool_make(pool, at, 0x40000, 0x21));
    uint64_t gpu = nvn_pool_gpu(pool);
    if (!T_NEED_VK(test_device_probe()) || !T_NEED_FEATURE("guest memory import", nvn_vk_can_import())) {
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
        nvn_import_revalidates_force(-1);
        nvn_render_thread_force(-1);
        return;
    }
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    uint64_t cuts = nvn_pool_cuts();
    atomic_store(&tex_gate, 0);
    atomic_store(&async_n, 0);
    CHECK(nvn_async_post(tex_hold, NULL));
    CHECK(nvn_async_post(async_item, (void *)43));
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, pool_gate_open, NULL), 0);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x1230), at + 0x1230);
    CHECK(!nvn_pool_init_wait(pool, at, 0x40000));
    CHECK(nvn_pool_make(pool, at, 0x40000, 0x21));
    CHECK(nvn_async_pending() > 0u);
    CHECK_EQ(atomic_load(&async_n), 0u);
    CHECK_EQ(nvn_pool_gpu(pool), gpu);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x1230), at + 0x1230);
    CHECK_EQ(nvn_pool_cuts(), cuts);
    CHECK(nvn_pool_init_wait(pool + 0x100, at + 0x10000, 0x40000));
    CHECK_EQ(nvn_async_pending(), 0u);
    CHECK_EQ(atomic_load(&async_n), 1u);
    CHECK_EQ(atomic_load(&async_seen[0]), 43u);
    pthread_join(th, NULL);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    for (int round = 0; round < 3; round++) {
        CHECK(nvn_pool_make(pool, at, 0x40000, 0x21));
        CHECK_EQ(nvn_pool_gpu(pool), gpu);
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
        CHECK(!nvn_pool_init_wait(pool, at, 0x40000));
    }
    nvn_import_revalidates_force(-1);
    nvn_render_thread_force(-1);
}

static _Atomic int present_gate, acquire_returned;

static void held_present(void *arg)
{
    while (atomic_load(&present_gate) < (int)(uintptr_t)arg) {
        struct timespec ts = { 0, 100000 };
        nanosleep(&ts, NULL);
    }
}

static void *post_acquire(void *arg)
{
    atomic_store(&acquire_returned, nvn_async_post_acquire(async_item, arg) ? 1 : -1);
    return NULL;
}

TEST(nvn_sync_acquire_can_record_one_frame_ahead_but_signals_in_queue_order)
{
    nvn_async_drain();
    atomic_store(&async_n, 0);
    atomic_store(&present_gate, 0);
    atomic_store(&acquire_returned, 0);
    CHECK(nvn_async_post_at("nvnQueuePresentTexture", held_present, (void *)1));
    CHECK(nvn_async_post_at("nvnQueuePresentTexture", held_present, (void *)2));
    pthread_t poster;
    CHECK_EQ(pthread_create(&poster, NULL, post_acquire, (void *)7), 0);
    struct timespec tick = { 0, 1000000 };
    for (int i = 0; i < 1000 && nvn_async_pending() != 3; i++)
        nanosleep(&tick, NULL);
    CHECK_EQ(nvn_async_pending(), 3u);
    CHECK_EQ(atomic_load(&acquire_returned), 0);
    atomic_store(&present_gate, 1);
    for (int i = 0; i < 1000 && !atomic_load(&acquire_returned); i++)
        nanosleep(&tick, NULL);
    int returned = atomic_load(&acquire_returned);
    CHECK_EQ(atomic_load(&async_n), 0u);
    CHECK(nvn_async_post_at("nvnQueueWaitSync", async_item, (void *)8));
    atomic_store(&present_gate, 2);
    pthread_join(poster, NULL);
    nvn_async_drain();
    CHECK_EQ(returned, 1);
    CHECK_EQ(atomic_load(&async_n), 2u);
    CHECK_EQ(atomic_load(&async_seen[0]), 7u);
    CHECK_EQ(atomic_load(&async_seen[1]), 8u);
}

TEST(nvn_rt_ahead_lets_the_game_run_past_a_submit_and_waits_at_its_own_sync_wait)
{
    nvn_async_drain();
    nvn_render_thread_force(1);
    nvn_capture_force(1);
    nvn_rt_ahead_force(1);
    atomic_store(&async_n, 0);
    /* a submit's job takes 2 ms: the poster returns before it ran */
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", async_item, (void *)1));
    CHECK(nvn_async_post_at("nvnQueuePresentTexture", async_item, (void *)2));
    CHECK(atomic_load(&async_n) < 2u);
    /* the game's own nvnSyncWait waits for its job and every one before it */
    CHECK(nvn_async_post_at("nvnSyncWait", async_item, (void *)3));
    CHECK_EQ(atomic_load(&async_n), 3u);
    CHECK_EQ(atomic_load(&async_seen[0]), 1u);
    CHECK_EQ(atomic_load(&async_seen[2]), 3u);
    /* the game runs ahead without captures too: what the GPU reads it reads after the submit and before the work is
     * reported finished, live */
    nvn_capture_force(0);
    CHECK(nvn_rt_ahead_on());
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", async_item, (void *)4));
    CHECK(nvn_async_post_at("nvnSyncWait", async_item, (void *)5));
    CHECK_EQ(atomic_load(&async_n), 5u);
    nvn_capture_force(-1);
    /* held back, a submit's poster waits for its job */
    nvn_rt_ahead_force(0);
    CHECK(!nvn_rt_ahead_on());
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", async_item, (void *)6));
    CHECK_EQ(atomic_load(&async_n), 6u);
    nvn_rt_ahead_force(-1);
    nvn_render_thread_force(-1);
    CHECK(!nvn_rt_ahead_entry("nvnWindowAcquireTexture"));
    CHECK(!nvn_rt_ahead_entry(NULL));
    nvn_async_drain();
}

TEST(nvn_warm_registered_programs_advance_the_table_before_the_queue_drains)
{
    bool credited[6] = { false };
    nvn_warm_cursor c = { .total = 6, .credited = credited };
    /* A cold launch: the workers first finish registered programs in newest-first order. */
    CHECK(nvn_warm_credit(&c, 4));
    CHECK(nvn_warm_credit(&c, 2));
    CHECK(!nvn_warm_credit(&c, 4));
    CHECK(!nvn_warm_credit(&c, 6));
    CHECK_EQ(nvn_warm_next(&c), 0u);
    CHECK(!nvn_warm_credit(&c, 0)); /* already in flight on a table worker */
    CHECK(nvn_warm_credit(&c, 1));
    CHECK_EQ(nvn_warm_next(&c), 3u);
    CHECK_EQ(nvn_warm_next(&c), 5u);
    CHECK_EQ(nvn_warm_next(&c), 6u);
}

TEST(nvn_warm_defers_table_work_until_the_gap_between_frames)
{
    nvn_warm_cursor c = { .total = 2 };
    nvn_frame_presented(1);
    nvn_warm_activity(false);
    CHECK_EQ(nvn_warm_next(&c), UINT32_MAX);
    CHECK_EQ(c.next, 0u);
    nvn_frame_presented(1);
    CHECK_EQ(nvn_warm_next(&c), 0u);
}

TEST(nvn_warm_makes_the_rest_of_the_table_after_the_record_in_the_background)
{
    nvn_warm_plan p = nvn_warm_plan_for(NULL, 1100, 12000, 0);
    CHECK_EQ(p.total, 1100u);
    CHECK_EQ(p.extra, 12000u);
    CHECK(p.hold);
    CHECK(!p.table_counted);
    p = nvn_warm_plan_for("registered", 1100, 12000, 0);
    CHECK_EQ(p.total, 1100u);
    CHECK_EQ(p.extra, 12000u);
    p = nvn_warm_plan_for(NULL, 0, 12000, 0);
    CHECK_EQ(p.total, 12000u);
    CHECK_EQ(p.extra, 0u);
    CHECK(p.table_counted);
    p = nvn_warm_plan_for(NULL, 0, 12000, 1100);
    CHECK_EQ(p.total, 1100u);
    CHECK_EQ(p.extra, 10900u);
    CHECK(p.hold);
    p = nvn_warm_plan_for("all", 1100, 12000, 1100);
    CHECK_EQ(p.total, 13100u);
    CHECK_EQ(p.extra, 0u);
    CHECK(p.hold);
    p = nvn_warm_plan_for("all-background", 1100, 12000, 0);
    CHECK_EQ(p.total, 13100u);
    CHECK(!p.hold);
    p = nvn_warm_plan_for("recorded", 1100, 12000, 0);
    CHECK_EQ(p.total, 1100u);
    CHECK_EQ(p.extra, 0u);
    CHECK(p.hold);
    p = nvn_warm_plan_for("recorded", 0, 12000, 0);
    CHECK_EQ(p.total, 12000u);
    p = nvn_warm_plan_for("off", 1100, 12000, 0);
    CHECK_EQ(p.total, 0u);
    CHECK_EQ(p.extra, 0u);
}

#if defined(__linux__)
static void *warm_nice_probe(void *arg)
{
    int *out = arg;
    id_t tid = (id_t)syscall(SYS_gettid);
    out[0] = setpriority(PRIO_PROCESS, tid, out[3]);
    nvn_warm_yield_to_draws();
    errno = 0;
    out[1] = getpriority(PRIO_PROCESS, tid);
    out[2] = errno;
    return NULL;
}

TEST(nvn_warm_workers_run_below_game_threads_of_a_niced_process)
{
    errno = 0;
    int inherited = getpriority(PRIO_PROCESS, 0);
    CHECK_EQ(errno, 0);
    if (!T_PREREQUISITE("Linux worker priority can be lowered (inherited nice below 19)", inherited < 19))
        return;
    int game = inherited > 10 ? inherited : 10;
    int r[4] = { -1, 0, -1, game };
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, warm_nice_probe, r), 0);
    CHECK_EQ(pthread_join(th, NULL), 0);
    CHECK_EQ(r[0], 0);
    CHECK_EQ(r[2], 0);
    CHECK(r[1] > game);
}
#endif

TEST(nvn_trained_warmup_never_sweeps_other_table_entries)
{
    nvn_warm_plan cold = nvn_warm_plan_for("trained", 0, 1, 0);
    CHECK_EQ(cold.total, 1u);
    CHECK_EQ(cold.extra, 0u);
    CHECK(cold.table_counted);
    nvn_warm_plan recorded = nvn_warm_plan_for("trained", 3, 1, 0);
    CHECK_EQ(recorded.total, 4u);
    CHECK_EQ(recorded.extra, 0u);
    CHECK(recorded.table_counted);
    nvn_warm_plan empty = nvn_warm_plan_for("trained", 3, 0, 0);
    CHECK_EQ(empty.total, 3u);
    CHECK_EQ(empty.extra, 0u);
}

TEST(nvn_warm_holds_the_first_submit_unless_background_compilation_is_requested)
{
    unsetenv("RELIFT_PIPELINE_WARM_WAIT");
    CHECK(nvn_warm_plan_for(NULL, 10982, 12000, 0).hold);
    CHECK(nvn_warm_plan_for("recorded", 10982, 12000, 0).hold);
    setenv("RELIFT_PIPELINE_WARM_WAIT", "0", 1);
    CHECK(!nvn_warm_plan_for("recorded", 10982, 12000, 0).hold);
    setenv("RELIFT_PIPELINE_WARM_WAIT", "1", 1);
    CHECK(!nvn_warm_plan_for("all-background", 10982, 12000, 0).hold);
    unsetenv("RELIFT_PIPELINE_WARM_WAIT");
}

TEST(nvn_warm_warns_when_mappings_near_the_limit)
{
    char msg[512] = "untouched";
    CHECK(!nvn_warm_maps_note(4000, 65530, 0, msg, sizeof msg));
    CHECK(!nvn_warm_maps_note(49146, 65530, 0, msg, sizeof msg));
    CHECK(!nvn_warm_maps_note(60000, 0, 0, msg, sizeof msg));
    CHECK(!strcmp(msg, "untouched"));
    CHECK(nvn_warm_maps_note(49148, 65530, 0, msg, sizeof msg));
    CHECK(strstr(msg, "49148 memory mappings of the 65530 vm.max_map_count allows") != NULL);
    CHECK(strstr(msg, "RELIFT_WARM_THREADS") == NULL);
    CHECK(nvn_warm_maps_note(60272, 65530, 6, msg, sizeof msg));
    CHECK(strstr(msg, "RELIFT_WARM_THREADS=6") != NULL);
    CHECK(strstr(msg, "skips the memory rule") != NULL);
}

TEST(nvn_block_linear_layout)
{
    nvn_tex_desc d = { .target = 1, .format = 0x38, .width = 1920, .height = 1080, .depth = 1, .levels = 1, .samples = 0 };
    CHECK(nvn_tex_layout(&d));
    CHECK_EQ(d.block_h, 16);
    CHECK_EQ(d.size, 7680ull * 1152);
    CHECK_EQ(d.align, 512);
    nvn_tex_desc m = { .target = 1, .format = 0x25, .width = 256, .height = 256, .levels = 3 };
    CHECK(nvn_tex_layout(&m));
    CHECK_EQ(m.level_offset[1], 1024ull * 256);
    CHECK_EQ(m.size, 1024ull * 256 + 512ull * 128 + 256ull * 64);
    nvn_tex_desc a = { .target = 4, .format = 0x25, .width = 16, .height = 16, .depth = 3, .levels = 1 };
    CHECK(nvn_tex_layout(&a));
    CHECK_EQ(a.block_h, 2);
    CHECK_EQ(a.layer_stride, 1024);
    CHECK_EQ(a.size, 3072);
    nvn_tex_desc astc = { .target = 4, .format = 123, .width = 64, .height = 56, .depth = 3, .levels = 7, .flags = 4 };
    CHECK(nvn_tex_layout(&astc));
    CHECK_EQ(astc.block_h, 2);
    CHECK_EQ(astc.size, 0x6000);
    CHECK(nvn_tex_layout_block(&astc, 1));
    CHECK_EQ(astc.block_h, 1);
    CHECK_EQ(astc.layer_stride, 0x1e00);
    CHECK_EQ(astc.size, 0x5a00);
    nvn_tex_desc lut = { .target = 2, .format = 0x25, .width = 32, .height = 32, .depth = 32, .levels = 1 };
    CHECK(nvn_tex_layout(&lut));
    CHECK_EQ(lut.block_h, 1);
    CHECK_EQ(lut.block_d, 16);
    CHECK_EQ(lut.size, 128ull * 32 * 32);
    nvn_tex_desc h20 = { .target = 1, .format = 0x25, .width = 16, .height = 20, .levels = 1 };
    CHECK(nvn_tex_layout(&h20));
    CHECK_EQ(h20.block_h, 2);
    CHECK_EQ(h20.size, 64ull * 32);
    nvn_tex_desc h10 = { .target = 1, .format = 0x25, .width = 16, .height = 10, .levels = 1 };
    CHECK(nvn_tex_layout(&h10));
    CHECK_EQ(h10.block_h, 1);
    nvn_tex_desc bc = { .target = 1, .format = 0x41, .width = 64, .height = 64, .levels = 1 };
    CHECK(nvn_tex_layout(&bc));
    CHECK_EQ(bc.size, 128ull * 16);
    nvn_tex_desc lin = { .target = 1, .format = 0x25, .width = 100, .height = 10, .levels = 1, .flags = 1u << 4 };
    CHECK(nvn_tex_layout(&lin));
    CHECK_EQ(lin.align, 32);
    CHECK_EQ(lin.size, 416ull * 10);
    nvn_tex_desc bad = { .target = 1, .format = 0x7fff, .width = 1, .height = 1 };
    CHECK(!nvn_tex_layout(&bad));
}

/** A map change elsewhere in guest memory leaves a watch unchanged; one over its pages marks it changed. */
TEST(nvn_watch_sees_map_changes_over_its_own_pages_only)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, size = 8 * hp;
    (void)c;
    nvn_watch w;
    CHECK(nvn_watch_start(&w, at, size));
    CHECK(!nvn_watch_changed(&w));
    CHECK_EQ(rl_vm_set(&hos.vm, at + size + 16 * hp, hp, RL_VM_RW, 0, RL_VM_KEEP), 0);
    CHECK(!nvn_watch_changed(&w));
    CHECK_EQ(rl_vm_set(&hos.vm, at + 2 * hp, hp, RL_VM_RW, 0, RL_VM_KEEP), 0);
    CHECK(nvn_watch_changed(&w));
}

TEST(nvn_watch_settled_past_map_changes_elsewhere_still_sees_a_later_one_over_its_pages)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, size = 8 * hp;
    (void)c;
    nvn_watch_map_settle_force(1);
    nvn_watch w;
    CHECK(nvn_watch_start(&w, at, size));
    uint64_t g0 = w.map_gen;
    CHECK_EQ(rl_vm_set(&hos.vm, at + size + 16 * hp, hp, RL_VM_RW, 0, RL_VM_KEEP), 0);
    CHECK(!nvn_watch_changed(&w));
    /* the check proved the change elsewhere and starts after it next time */
    CHECK(w.map_gen > g0);
    CHECK(!nvn_watch_changed(&w));
    CHECK_EQ(rl_vm_set(&hos.vm, at + 2 * hp, hp, RL_VM_RW, 0, RL_VM_KEEP), 0);
    CHECK(nvn_watch_changed(&w));
    /* and keeps answering changed: a change over its pages is never settled past */
    CHECK(nvn_watch_changed(&w));
    nvn_watch_map_settle_force(-1);
}

static void watch_answers(bool uffd, uint64_t off)
{
    setenv("RELIFT_NVN_UFFD_WATCH", uffd ? "1" : "0", 1);
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t group = 16 * hp, at = (heap + off + group - 1) / group * group;
    nvn_watch a, b;
    CHECK(!t_write(at + 5, 3).faulted);
    uint64_t initial = nvn_watch_now();
    CHECK(nvn_watch_start(&a, at, 4 * hp));
    CHECK(!nvn_watch_cpu_after(at, 4 * hp, initial));
    CHECK(nvn_watch_start(&b, at + group, 4 * hp));
    CHECK(!nvn_watch_changed(&a));
    CHECK(!nvn_watch_changed(&b));
    CHECK(!t_write(at + hp + 5, 1).faulted);
    CHECK(nvn_watch_changed_in(&a, at + hp + 5, 1));
    CHECK(nvn_watch_cpu_changed(&a));
    CHECK(!nvn_watch_changed(&b));
    CHECK(nvn_watch_start(&a, at, 4 * hp));
    nvn_watch_scan();
    CHECK(!nvn_watch_changed(&a));
    CHECK(!t_write(at + 2 * hp, 2).faulted);
    CHECK(nvn_watch_changed(&a));
    CHECK(nvn_watch_start(&b, at + group, 4 * hp));
    nvn_watch_touch(at + group + hp, 8);
    CHECK(nvn_watch_changed(&b));
    CHECK(!nvn_watch_cpu_changed(&b));
    nvn_watch x;
    CHECK(nvn_watch_start_exact(&x, at + 4 * hp, 4 * hp));
    uint64_t since = nvn_watch_now();
    CHECK(!t_write(at + 8, 1).faulted);
    CHECK(!nvn_watch_cpu_after(at + 4 * hp, 4 * hp, since));
    CHECK(!t_write(at + 5 * hp + 3, 2).faulted);
    CHECK(nvn_watch_cpu_after(at + 4 * hp, 4 * hp, since));
    uint64_t pages, written;
    nvn_watch_cpu_pages(at + 4 * hp, 4 * hp, since, &pages, &written);
    CHECK_EQ(pages, 4);
    CHECK_EQ(written, 1);
    CHECK(nvn_watch_start_exact(&x, at + 4 * hp, 4 * hp));
    since = nvn_watch_now();
    nvn_watch_internal(true);
    CHECK(!t_write(at + 6 * hp, 3).faulted);
    nvn_watch_internal(false);
    CHECK(!nvn_watch_cpu_after(at + 4 * hp, 4 * hp, since));
    CHECK(!t_write(at + 7 * hp, 3).faulted);
    CHECK(nvn_watch_cpu_after(at + 4 * hp, 4 * hp, since));
    uint64_t faults, starts;
    nvn_watch_stats(&faults, &starts);
    uint64_t st[3];
    nvn_watch_uffd_stats(st);
    if (uffd && nvn_watch_uffd_active()) {
        CHECK_EQ(faults, 0);
        CHECK(st[0] > 0 && st[1] > 0);
    } else {
        CHECK(faults > 0);
    }
}
TEST(nvn_watch_answers_with_mprotect) { watch_answers(false, 0x80000); }
TEST(nvn_watch_answers_with_the_kernels_write_protection) { watch_answers(true, 0xc0000); }

TEST(nvn_watch_sees_writes_to_watched_pages_only)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp;
    uint64_t size = 40 * hp;
    uint8_t *m = t_mem();
    m[at + 5] = 1;
    nvn_watch w;
    CHECK(nvn_watch_start(&w, at + 7, size));
    CHECK(!nvn_watch_changed(&w));
    m[at + size + 3 * hp] = 9;
    CHECK(!nvn_watch_changed(&w));
    CHECK(!t_write(at + 21 * hp + 1, 7).faulted);
    CHECK_EQ(m[at + 21 * hp + 1], 7);
    CHECK(nvn_watch_changed(&w));
    nvn_watch w2;
    CHECK(nvn_watch_start(&w2, at + 7, size));
    CHECK(!nvn_watch_changed(&w2));
    CHECK(!t_write(at + 22 * hp, 3).faulted);
    CHECK(nvn_watch_changed(&w2));
    nvn_watch w3;
    CHECK(nvn_watch_start(&w3, at + 7, size));
    CHECK(!nvn_watch_changed(&w3));
    uint64_t faults, starts;
    nvn_watch_stats(&faults, &starts);
    CHECK((faults >= 2 || nvn_watch_uffd_active()) && starts >= 3);
}

TEST(nvn_exact_rearm_keeps_pending_mirror_bytes_inaccessible)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t at = t_heap(c, 0x400000), hp = hos.vm.host_page;
    nvn_watch w;
    CHECK(nvn_watch_start_exact(&w, at, hp));
    bool was = nvn_watch_internal(true);
    CHECK(!t_write(at, 1).faulted);
    nvn_watch_internal(was);
    CHECK(nvn_track_pend_claim(at));
    nvn_track_pend_release(at, true);
    nvn_track_pend_protect(at, hp);
    nvn_watch_rearm_layer_opened();
    CHECK(nvn_track_pend_any(at, hp));
    CHECK_EQ(*(const volatile uint8_t *)(t_mem() + at), 1);
    CHECK(!nvn_track_pend_any(at, hp));
    uint64_t since = nvn_watch_now();
    CHECK(!t_write(at, 2).faulted);
    CHECK(nvn_watch_cpu_after(at, hp, since));
}

TEST(nvn_an_exact_watch_sees_a_cpu_write_after_a_fault_elsewhere_in_its_group)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t group = 16 * hp, at = (heap + 0x40000 + group - 1) / group * group;
    nvn_watch plain, exact;
    /* one group: a plain watch on its first 4 pages, an exact one on the next 4 */
    CHECK(nvn_watch_start(&plain, at, 4 * hp));
    CHECK(nvn_watch_start_exact(&exact, at + 4 * hp, 4 * hp));
    uint64_t since = nvn_watch_now();
    CHECK(!t_write(at + 8, 1).faulted);
    CHECK(!nvn_watch_cpu_after(at + 4 * hp, 4 * hp, since));
    CHECK(!t_write(at + 5 * hp + 3, 2).faulted);
    CHECK(nvn_watch_cpu_after(at + 4 * hp, 4 * hp, since));
    /* the layer's own writes are not the CPU's */
    nvn_watch_start_exact(&exact, at + 4 * hp, 4 * hp);
    since = nvn_watch_now();
    nvn_watch_internal(true);
    CHECK(!t_write(at + 6 * hp, 3).faulted);
    nvn_watch_internal(false);
    CHECK(!nvn_watch_cpu_after(at + 4 * hp, 4 * hp, since));
}

#if defined(RL_NATIVE_EXEC) && defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
TEST(nvn_registered_native_text_and_island_stores_are_cpu_writes)
{
#if defined(__x86_64__)
    static const uint8_t store[] = { 0x40, 0x88, 0x37, 0xc3 };
#else
    static const uint32_t store[] = { 0x39000001, 0xd65f03c0 };
#endif
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    CHECK(heap != 0);
    uint64_t hp = hos.vm.host_page;
    uint8_t *code = mmap(NULL, hp, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(code != MAP_FAILED);
    const unsigned offsets[] = { 64, 0, 128 };
    for (unsigned i = 0; i < 3; i++)
        memcpy(code + offsets[i], store, sizeof store);
    __builtin___clear_cache((char *)code, (char *)code + hp);
    CHECK_EQ(mprotect(code, hp, PROT_READ | PROT_EXEC), 0);
    CHECK(rl_own_code_add((uintptr_t)code, (uintptr_t)code + 64));
    CHECK(rl_own_code_add((uintptr_t)code + 128, (uintptr_t)code + 128 + sizeof store));

    typedef void (*write_byte)(volatile uint8_t *, unsigned);
    nvn_watch_device_runs_on_cpu(true);
    nvn_watch watches[3];
    for (unsigned i = 0; i < 3; i++) {
        uint64_t group = 16 * hp;
        uint64_t at = (heap + group - 1) / group * group + (i + 1) * group;
        volatile uint8_t *dst = hos.vm.base + at;
        CHECK(nvn_watch_start_exact(&watches[i], at, hp));
        uint64_t since = nvn_watch_now();
        ((write_byte)(code + offsets[i]))(dst, 31 + i);
        CHECK_EQ(*dst, 31 + i);
        CHECK_EQ(nvn_watch_cpu_after(at, hp, since), i != 0);
    }
    nvn_watch_device_runs_on_cpu(false);
    CHECK_EQ(munmap(code, hp), 0);
}
#endif

/** A range that covers a host page in part counts a fault on it only when the fault lies inside the range. */
TEST(nvn_cpu_after_counts_a_partial_page_only_for_a_write_inside_the_range)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    const char *want = getenv("RELIFT_HOST_PAGE");
    if (want)
        CHECK_EQ(hp, (uint64_t)strtoull(want, NULL, 10));
    CHECK(hp >= 4096);
    uint64_t group = 16 * hp, at = (heap + 0x80000 + group - 1) / group * group;
    uint64_t page = at + 2 * hp, img = page + 256, imgn = 512, nb = page + 2048, nbn = 256;
    nvn_watch w;
    CHECK(nvn_watch_start_exact(&w, page, hp));
    uint64_t since = nvn_watch_now();
    CHECK(!t_write(nb + 1, 1).faulted);
    CHECK(!nvn_watch_cpu_after(img, imgn, since));
    CHECK(nvn_watch_cpu_after(nb, nbn, since));
    CHECK(nvn_watch_cpu_after(page, hp, since));
    uint64_t pages, written;
    nvn_watch_cpu_pages(img, imgn, since, &pages, &written);
    CHECK(pages == 1 && written == 0);
    CHECK(nvn_watch_cpu_opened_after(img, imgn, since));
    CHECK(nvn_watch_start_exact(&w, page, hp));
    CHECK(!nvn_watch_cpu_opened_after(img, imgn, nvn_watch_now()));
    since = nvn_watch_now();
    CHECK(!t_write(img + imgn - 1, 2).faulted);
    CHECK(nvn_watch_cpu_after(img, imgn, since));
    CHECK(!nvn_watch_cpu_after(nb, nbn, since));
    nvn_watch_cpu_pages(img, imgn, since, &pages, &written);
    CHECK(pages == 1 && written == 1);
    CHECK(nvn_watch_start_exact(&w, page, hp));
    since = nvn_watch_now();
    CHECK(!t_write(img - 1, 3).faulted);
    CHECK(!t_write(img + imgn, 4).faulted);
    CHECK(!nvn_watch_cpu_after(img, imgn, since));
}

TEST(nvn_cpu_after_splits_an_unaligned_range_into_its_partial_and_whole_pages)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t group = 16 * hp, at = (heap + 0x80000 + group - 1) / group * group;
    uint64_t lo = at + 3 * hp - 100, size = hp + 200 + hp;
    nvn_watch w;
    CHECK(nvn_watch_start_exact(&w, at + 2 * hp, 4 * hp));
    uint64_t since = nvn_watch_now();
    CHECK(!t_write(at + 3 * hp - 101, 1).faulted);
    CHECK(!t_write(at + 5 * hp + 100, 1).faulted);
    CHECK(!nvn_watch_cpu_after(lo, size, since));
    CHECK(nvn_watch_start_exact(&w, at + 2 * hp, 4 * hp));
    since = nvn_watch_now();
    CHECK(!t_write(at + 4 * hp + 7, 2).faulted);
    CHECK(nvn_watch_cpu_after(lo, size, since));
    CHECK(nvn_watch_start_exact(&w, at + 2 * hp, 4 * hp));
    since = nvn_watch_now();
    CHECK(!t_write(at + 5 * hp + 99, 3).faulted);
    CHECK(nvn_watch_cpu_after(lo, size, since));
}

TEST(nvn_cpu_after_counts_a_partial_page_whose_fault_history_overflowed_and_misses_a_write_after_the_page_opened)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t group = 16 * hp, at = (heap + 0x80000 + group - 1) / group * group;
    uint64_t page = at + 2 * hp, img = page + 256, nb = page + 2048;
    nvn_watch w;
    CHECK(nvn_watch_start_exact(&w, page, hp));
    uint64_t since = nvn_watch_now();
    CHECK(!t_write(nb, 1).faulted);
    CHECK(!t_write(img + 8, 2).faulted);
    CHECK(!nvn_watch_cpu_after(img, 512, since));
    for (int k = 0; k < 4; k++) {
        CHECK(nvn_watch_start_exact(&w, page, hp));
        CHECK(!t_write(nb + k, 3).faulted);
    }
    CHECK(nvn_watch_cpu_after(img, 512, since));
    CHECK(nvn_watch_cpu_after(img, 512, since));
}

/** A GPU write nvn_watch_touch records changes a watch but not its CPU view; a CPU write after it changes both. */
TEST(nvn_watch_tells_gpu_writes_from_cpu_writes)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp;
    uint64_t size = 8 * hp;
    nvn_watch w;
    CHECK(nvn_watch_start(&w, at, size));
    CHECK(!nvn_watch_changed(&w));
    CHECK(!nvn_watch_cpu_changed(&w));
    nvn_watch_touch(at + 3 * hp, 16);
    CHECK(nvn_watch_changed(&w));
    CHECK(!nvn_watch_cpu_changed(&w));
    CHECK(!t_write(at + 5 * hp + 2, 4).faulted);
    CHECK(nvn_watch_changed(&w));
    CHECK(nvn_watch_cpu_changed(&w));
    nvn_watch w2;
    CHECK(nvn_watch_start(&w2, at, size));
    nvn_watch_release(at + hp, hp);
    CHECK(nvn_watch_cpu_changed(&w2));
}

/**
 * A watch over many stamp groups sees a write in any one of them, the GPU's or the CPU's, and a write next to it
 * in a group it shares, outside the asked range, changes nothing.
 */
TEST(nvn_watch_sees_writes_across_stamp_groups)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x800000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 64 * hp - 1) / (64 * hp) * (64 * hp) + 8 * hp;
    uint64_t size = 160 * hp;
    if (!T_PREREQUISITE("host pages fit the watch fixture", at + size + 8 * hp <= heap + 0x800000))
        return;
    nvn_watch w;
    CHECK(nvn_watch_start(&w, at, size));
    nvn_watch_touch(at - hp, 16);
    nvn_watch_touch(at + size, 16);
    CHECK(!nvn_watch_changed(&w));
    CHECK(!nvn_watch_changed_in(&w, at, 100 * hp));
    nvn_watch_touch(at + 130 * hp, 16);
    CHECK(!nvn_watch_changed_in(&w, at, 100 * hp));
    CHECK(!nvn_watch_cpu_changed(&w));
    CHECK(nvn_watch_changed(&w));
    CHECK(nvn_watch_changed_in(&w, at + 120 * hp, 20 * hp));
    CHECK(!nvn_watch_changed_in(&w, at + 131 * hp, 20 * hp));
    CHECK(!t_write(at + 159 * hp + 8, 4).faulted);
    CHECK(nvn_watch_cpu_changed(&w));
    nvn_watch w2;
    CHECK(nvn_watch_start(&w2, at, size));
    CHECK(!nvn_watch_cpu_changed(&w2));
    CHECK(!t_write(at + 70 * hp, 4).faulted);
    CHECK(nvn_watch_cpu_changed(&w2));
    CHECK(nvn_watch_changed_in(&w2, at + 70 * hp, hp));
    CHECK(!nvn_watch_changed_in(&w2, at + 96 * hp, 50 * hp));
}

/** RELIFT_NVN_AB flips only the setting it names, every N presents, starting off; other settings keep their values. */
TEST(nvn_ab_flips_one_setting_every_n_presents)
{
    setenv("RELIFT_NVN_AB", "AB_TEST_FLAG:2", 1);
    setenv("RELIFT_NVN_AB_ORDER", "fixed", 1);
    setenv("RELIFT_NVN_AB_OTHER_FLAG", "1", 1);
    int c = -1, o = -1;
    int8_t a = -1, b = -1;
    int want[] = { 0, 0, 1, 1, 0, 0, 1 };
    for (uint32_t i = 0; i < sizeof want / sizeof want[0]; i++) {
        CHECK_EQ(nvn_flag("RELIFT_NVN_AB_TEST_FLAG", &c, &a), want[i]);
        CHECK_EQ(nvn_flag("RELIFT_NVN_AB_OTHER_FLAG", &o, &b), 1);
        nvn_ab_present(i + 1);
    }
}

/** The default A/B order puts one block of each arm in every pair of blocks, in random order, and not always off first. */
TEST(nvn_ab_pairs_hold_one_block_of_each_arm_in_random_order)
{
    setenv("RELIFT_NVN_AB", "AB_PAIR_FLAG:3", 1);
    unsetenv("RELIFT_NVN_AB_ORDER");
    int c = -1;
    int8_t a = -1;
    int arms[120], on_first = 0;
    for (uint32_t i = 0; i < 120; i++) {
        arms[i] = nvn_flag("RELIFT_NVN_AB_PAIR_FLAG", &c, &a);
        nvn_ab_present(i + 1);
    }
    for (int p = 0; p < 20; p++) {
        int sum = 0;
        for (int k = 0; k < 6; k++)
            sum += arms[p * 6 + k];
        CHECK_EQ(sum, 3);
        for (int k = 1; k < 3; k++) {
            CHECK_EQ(arms[p * 6 + k], arms[p * 6]);
            CHECK_EQ(arms[p * 6 + 3 + k], arms[p * 6 + 3]);
        }
        on_first += arms[p * 6];
    }
    CHECK(on_first > 3 && on_first < 17);
    setenv("RELIFT_NVN_AB_ORDER", "fixed", 1);
}

#ifdef RL_CHECKS
typedef struct deferred_post_case {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool consumer_ready, consumer_waiting, let_consumer_post, let_worker_run;
    bool consumer_held, worker_held;
    uint32_t snap_word, snap_neighbor;
    rl_ctx *ctx;
    uint64_t queue, consumer;
    int rc;
} deferred_post_case;

static _Thread_local deferred_post_case *deferred_post_current;

static bool deferred_post_wait(deferred_post_case *p, const bool *ready)
{
    struct timespec until;
    timespec_get(&until, TIME_UTC);
    until.tv_sec += 5;
    while (!*ready && !pthread_cond_timedwait(&p->cv, &p->mu, &until)) {}
    return *ready;
}

static void deferred_post_hold_worker(void *arg)
{
    deferred_post_case *p = arg;
    pthread_mutex_lock(&p->mu);
    p->worker_held = deferred_post_wait(p, &p->let_worker_run);
    pthread_mutex_unlock(&p->mu);
}

static void deferred_post_after_snapshot(const nvn_deferred_snap *snap)
{
    deferred_post_case *p = deferred_post_current;
    pthread_mutex_lock(&p->mu);
    if (snap->n == 1 && snap->bytes) {
        p->snap_word = rl_ld32(snap->bytes, snap->at[0]);
        p->snap_neighbor = rl_ld32(snap->bytes, snap->at[0] + 16);
    }
    p->consumer_ready = true;
    p->consumer_waiting = true;
    pthread_cond_broadcast(&p->cv);
    p->consumer_held = deferred_post_wait(p, &p->let_consumer_post);
    p->consumer_waiting = false;
    pthread_mutex_unlock(&p->mu);
}

static void *deferred_post_consumer(void *arg)
{
    deferred_post_case *p = arg;
    deferred_post_current = p;
    nvn_test_after_deferred_take = deferred_post_after_snapshot;
    p->rc = nvn_cmd_submit(p->ctx, t_mem(), p->queue, p->consumer);
    nvn_test_after_deferred_take = NULL;
    deferred_post_current = NULL;
    pthread_mutex_lock(&p->mu);
    p->consumer_ready = true;
    pthread_cond_broadcast(&p->cv);
    pthread_mutex_unlock(&p->mu);
    return NULL;
}

typedef enum deferred_post_order {
    DEFERRED_REPORT_QUEUED,
    DEFERRED_REPORT_PUBLISHED,
    DEFERRED_REPORT_LATER,
} deferred_post_order;

static void deferred_post_release_worker(deferred_post_case *p)
{
    pthread_mutex_lock(&p->mu);
    p->let_worker_run = true;
    pthread_cond_broadcast(&p->cv);
    pthread_mutex_unlock(&p->mu);
}

static void deferred_post_check(deferred_post_order order)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x100, queue = heap + 0x800;
    uint64_t pool = heap + 0x1000, storage = heap + 0x100000;
    CHECK(nvn_pool_make(pool, storage, 0x40000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != storage);
    rl_st32(t_mem(), storage + 0x40, 41);
    rl_st32(t_mem(), storage + 0x50, 97);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferReportValue, cb, 53, gpu + 0x40, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t producer = c->x[0];
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    c->x[4] = gpu + 0x40;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindTexturesDeferred, cb, 0, 0, 3), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t consumer = c->x[0];
    rl_ctx *other = malloc(sizeof *other);
    CHECK(other);
    *other = *c;
    deferred_post_case p = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER,
                             .ctx = other, .queue = queue, .consumer = consumer };
    nvn_async_drain();
    nvn_render_thread_force(1);
    nvn_rt_ahead_force(1);
    uint64_t start = nvn_async_posted();
    bool posted = nvn_async_enabled() && nvn_async_post_at("nvnQueueSubmitCommands", deferred_post_hold_worker, &p);
    pthread_t thread;
    int created = posted ? pthread_create(&thread, NULL, deferred_post_consumer, &p) : -1;
    int report_rc = RL_PENDING, joined = -1;
    bool captured = false, gap_settled = false, gap_reports = true;
    uint64_t at_snapshot = 0, report_post = 0, consumer_post = 0, gap_posted = 0, gap_finished = 0;
    uint64_t gap_value = 0;
    if (!created) {
        pthread_mutex_lock(&p.mu);
        captured = deferred_post_wait(&p, &p.consumer_ready) && p.consumer_waiting &&
                   p.snap_word == 41 && p.snap_neighbor == 97;
        pthread_mutex_unlock(&p.mu);
        at_snapshot = nvn_async_posted();
        if (captured && order != DEFERRED_REPORT_LATER) {
            report_rc = nvn_cmd_submit(c, t_mem(), queue, producer);
            report_post = nvn_async_posted();
            if (order == DEFERRED_REPORT_PUBLISHED) {
                deferred_post_release_worker(&p);
                nvn_async_drain();
                nvn_lock();
                gap_settled = nvn_vk_settle();
                gap_reports = nvn_counters_have_reports();
                gap_value = rl_ld64(t_mem(), storage + 0x40);
                nvn_unlock();
                gap_finished = nvn_async_finished();
                gap_posted = nvn_async_posted();
            }
        }
        pthread_mutex_lock(&p.mu);
        if (captured && p.consumer_waiting) {
            if (order == DEFERRED_REPORT_LATER)
                rl_st32(t_mem(), storage + 0x40, 67);
            rl_st32(t_mem(), storage + 0x50, 101);
        }
        p.let_consumer_post = true;
        pthread_cond_broadcast(&p.cv);
        pthread_mutex_unlock(&p.mu);
        joined = pthread_join(thread, NULL);
        consumer_post = nvn_async_posted();
        if (captured && order == DEFERRED_REPORT_LATER) {
            report_rc = nvn_cmd_submit(c, t_mem(), queue, producer);
            report_post = nvn_async_posted();
        }
    }
    uint32_t pending = nvn_async_pending();
    deferred_post_release_worker(&p);
    nvn_async_drain();
    nvn_rt_ahead_force(-1);
    nvn_render_thread_force(-1);
    pthread_cond_destroy(&p.cv);
    pthread_mutex_destroy(&p.mu);
    free(other);
    nvn_lock();
    bool settled = nvn_vk_settle();
    nvn_vk_span_snap();
    nvn_unlock();
    nvn_cmdset_free(producer);
    nvn_cmdset_free(consumer);
    CHECK(posted);
    CHECK_EQ(created, 0);
    CHECK_EQ(joined, 0);
    CHECK(p.consumer_held);
    CHECK(p.worker_held);
    CHECK_EQ(p.snap_word, 41u);
    CHECK_EQ(p.snap_neighbor, 97u);
    CHECK(captured);
    CHECK_EQ(report_rc, RL_OK);
    CHECK_EQ(p.rc, RL_OK);
    CHECK_EQ(at_snapshot, start + 1);
    CHECK_EQ(report_post, start + (order == DEFERRED_REPORT_LATER ? 3 : 2));
    CHECK_EQ(consumer_post, start + (order == DEFERRED_REPORT_LATER ? 2 : 3));
    if (order == DEFERRED_REPORT_PUBLISHED) {
        CHECK_EQ(gap_posted, report_post);
        CHECK_EQ(gap_finished, report_post);
        CHECK(gap_settled);
        CHECK(!gap_reports);
        CHECK_EQ(gap_value, 53u);
    } else
        CHECK_EQ(pending, 3u);
    CHECK(settled);
    CHECK_EQ(rl_ld64(t_mem(), storage + 0x40), 53u);
    CHECK_EQ(rl_ld32(t_mem(), storage + 0x50), 101u);
    int qi = nvn_vk_span_queue(queue);
    CHECK(qi >= 0);
    uint32_t n;
    const uint32_t *handles = nvn_vk_span_handles(qi, &n);
    CHECK(n > 12);
    CHECK_EQ(handles[12], 97u);
    CHECK_EQ(handles[8], order == DEFERRED_REPORT_LATER ? 41u : 53u);
}

TEST(nvn_async_deferred_binding_observes_an_earlier_post_after_its_snapshot)
{
    deferred_post_check(DEFERRED_REPORT_QUEUED);
}

TEST(nvn_async_deferred_binding_observes_a_report_published_before_its_post)
{
    deferred_post_check(DEFERRED_REPORT_PUBLISHED);
}

TEST(nvn_async_deferred_binding_preserves_its_snapshot_before_a_later_report)
{
    deferred_post_check(DEFERRED_REPORT_LATER);
}
#endif

/** RELIFT_NVN_AB=<a>+<b>:N flips both settings together, each named with or without RELIFT_NVN_. */
TEST(nvn_ab_flips_settings_joined_by_plus_together)
{
    setenv("RELIFT_NVN_AB", "AB_JOIN_ONE+RELIFT_NVN_AB_JOIN_TWO:1", 1);
    setenv("RELIFT_NVN_AB_ORDER", "fixed", 1);
    setenv("RELIFT_NVN_AB_JOIN_THREE", "1", 1);
    int c1 = -1, c2 = -1, c3 = -1;
    int8_t a1 = -1, a2 = -1, a3 = -1;
    int want[] = { 0, 1, 0, 1 };
    for (uint32_t i = 0; i < sizeof want / sizeof want[0]; i++) {
        CHECK_EQ(nvn_flag("RELIFT_NVN_AB_JOIN_ONE", &c1, &a1), want[i]);
        CHECK_EQ(nvn_flag("RELIFT_NVN_AB_JOIN_TWO", &c2, &a2), want[i]);
        CHECK_EQ(nvn_flag("RELIFT_NVN_AB_JOIN_THREE", &c3, &a3), 1);
        nvn_ab_present(i + 1);
    }
}

TEST(nvn_async_deferred_binding_observes_a_report_from_the_previous_submit)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x100, queue = heap + 0x800;
    uint64_t pool = heap + 0x1000, storage = heap + 0x100000;
    CHECK(nvn_pool_make(pool, storage, 0x40000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != storage);
    rl_st32(t_mem(), storage + 0x40, 41);
    rl_st32(t_mem(), storage + 0x50, 97);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferReportValue, cb, 53, gpu + 0x40, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t producer = c->x[0];
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    c->x[4] = gpu + 0x40;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindTexturesDeferred, cb, 0, 0, 3), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t consumer = c->x[0];
    nvn_async_drain();
    nvn_render_thread_force(1);
    nvn_rt_ahead_force(1);
    atomic_store(&tex_gate, 0);
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", tex_hold, NULL));
    int first = nvn_cmd_submit(c, t_mem(), queue, producer);
    int second = nvn_cmd_submit(c, t_mem(), queue, consumer);
    uint32_t before = rl_ld32(t_mem(), storage + 0x40);
    rl_st32(t_mem(), storage + 0x50, 101);
    atomic_store(&tex_gate, 1);
    nvn_async_drain();
    nvn_rt_ahead_force(-1);
    nvn_render_thread_force(-1);
    CHECK_EQ(first, RL_OK);
    CHECK_EQ(second, RL_OK);
    CHECK_EQ(before, 41u);
    nvn_lock();
    CHECK(nvn_vk_settle());
    nvn_vk_span_snap();
    nvn_unlock();
    nvn_cmdset_free(producer);
    nvn_cmdset_free(consumer);
    CHECK_EQ(rl_ld32(t_mem(), storage + 0x40), 53u);
    int qi = nvn_vk_span_queue(queue);
    CHECK(qi >= 0);
    uint32_t n;
    const uint32_t *handles = nvn_vk_span_handles(qi, &n);
    CHECK(n > 12);
    CHECK_EQ(handles[12], 97u);
    CHECK_EQ(handles[8], 53u);
}

TEST(nvn_reused_fences_in_called_sets_are_pending_before_replay)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x100, sync = heap + 0x500, handles = heap + 0x1000;
    CHECK_EQ(call(c, nvnh_nvnSyncInitialize, sync, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferFenceSync, cb, sync, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t inner = c->x[0];
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCallCommand, cb, inner, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t middle = c->x[0];
    rl_st64(t_mem(), handles, middle);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCallCommands, cb, 1, handles, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t outer = c->x[0];
    nvn_async_drain();
    nvn_render_thread_force(1);
    nvn_rt_ahead_force(1);
    nvn_sync_signal(sync);
    CHECK_EQ(call(c, nvnh_nvnSyncWait, sync, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    atomic_store(&tex_gate, 0);
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", tex_hold, NULL));
    int submitted = nvn_cmd_submit(c, t_mem(), heap + 0x800, outer);
    uint64_t ret = call(c, nvnh_nvnSyncWait, sync, 0, 0, 0), poll = c->x[0];
    atomic_store(&tex_gate, 1);
    nvn_async_drain();
    CHECK_EQ(submitted, RL_OK);
    CHECK_EQ(ret, RET);
    CHECK_EQ(poll, 2);
    CHECK(!nvn_sync_has_queued(sync));
    CHECK_EQ(call(c, nvnh_nvnSyncWait, sync, UINT64_MAX, 0, 0), RET);
    CHECK(c->x[0] <= 1);
    nvn_rt_ahead_force(-1);
    nvn_render_thread_force(-1);
    nvn_cmdset_free(outer);
    nvn_cmdset_free(middle);
    nvn_cmdset_free(inner);
    CHECK_EQ(call(c, nvnh_nvnSyncFinalize, sync, 0, 0, 0), RET);
}

TEST(nvn_device_queries_and_syncs)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetInteger, heap, 0, heap + 0x100, 0), RET);
    CHECK_EQ(rl_ld32(t_mem(), heap + 0x100), 231);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetInteger, heap, 0x3a, heap + 0x100, 0), RET);
    CHECK_EQ(rl_ld32(t_mem(), heap + 0x100), 65536);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetTextureHandle, heap, 5, 3, 0), RET);
    CHECK_EQ(c->x[0], 5 | 3ull << 20);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetImageHandle, heap, 7, 0, 0), RET);
    CHECK_EQ(c->x[0], 7);
    uint64_t sync = heap + 0x200;
    CHECK_EQ(call(c, nvnh_nvnSyncInitialize, sync, heap, 0, 0), RET);
    CHECK_EQ(c->x[0], 1);
    CHECK_EQ(call(c, nvnh_nvnSyncWait, sync, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 2);
    nvn_sync_signal(sync);
    CHECK_EQ(call(c, nvnh_nvnSyncWait, sync, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(call(c, nvnh_nvnSyncFinalize, sync, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnSyncWait, sync, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 3);
}

/** @brief From nvn_vk.h, which cannot be included with vi.h (its global g shadows vi.h's parameters). */
void nvn_vk_assume_recording(bool on);
uint64_t nvn_vk_finished(void);

TEST(nvn_a_fence_behind_no_recorded_work_is_met_by_the_batches_already_submitted)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t sync = heap + 0x200;
    CHECK_EQ(call(c, nvnh_nvnSyncInitialize, sync, heap, 0, 0), RET);
    nvn_vk_assume_recording(false);
    CHECK_EQ(nvn_vk_fence_seq(), nvn_vk_submitted());
    nvn_vk_assume_recording(true);
    CHECK_EQ(nvn_vk_fence_seq(), nvn_vk_submitted() + 1);
    nvn_vk_assume_recording(false);
    /* The poll a game makes with no timeout: a fence made with nothing recorded is already signaled. */
    nvn_sync_signal_at(sync, nvn_vk_fence_seq());
    CHECK_EQ(call(c, nvnh_nvnSyncWait, sync, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    /* A fence made while a batch is recorded waits for that batch: it is not met by what finished before it. */
    nvn_vk_assume_recording(true);
    uint64_t seq = nvn_vk_fence_seq();
    nvn_vk_assume_recording(false);
    CHECK(seq > nvn_vk_finished());
    nvn_sync_signal_at(sync, seq);
    CHECK(!nvn_sync_is_signaled(sync) || seq > nvn_vk_finished());
    CHECK_EQ(call(c, nvnh_nvnSyncWait, sync, 0, 0, 0), RET);
    CHECK(c->x[0] != 0);
}

static _Atomic uint64_t pump_sync;

/** @brief A replay an event let go, on the worker: it runs a while, then signals the fence its set holds. */
static void pump_signals(void *arg)
{
    (void)arg;
    struct timespec d = { 0, 30 * 1000 * 1000 };
    nanosleep(&d, NULL);
    nvn_sync_signal(atomic_load(&pump_sync));
}

/**
 * While a replay an event signal released is on the replay worker, a fence it signals is the worker's: a poll answers
 * not signaled (the GPU has not run it), a wait with a time waits for the worker and answers signaled. The worker
 * overlapping the game is the async worker's; the render thread (whose posts wait for their job) is held off for it.
 */
TEST(nvn_a_sync_wait_waits_for_a_posted_event_pump)
{
    nvn_render_thread_force(0);
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t sync = heap + 0x300;
    CHECK_EQ(call(c, nvnh_nvnSyncInitialize, sync, heap, 0, 0), RET);
    atomic_store(&pump_sync, sync);
    CHECK(nvn_event_post(pump_signals, NULL));
    CHECK_EQ(nvn_event_pumps_pending(), 1u);
    CHECK_EQ(call(c, nvnh_nvnSyncWait, sync, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 2);
    CHECK_EQ(call(c, nvnh_nvnSyncWait, sync, 1000000000ull, 0, 0), RET);
    CHECK(c->x[0] == 0 || c->x[0] == 1);
    CHECK_EQ(nvn_event_pumps_pending(), 0u);
    CHECK_EQ(call(c, nvnh_nvnSyncFinalize, sync, 0, 0, 0), RET);
    nvn_render_thread_force(-1);
}

TEST(nvn_sync_wait_direct_needs_a_signal_on_submitted_batches)
{
    CHECK(nvn_sync_wait_direct(5, 5));
    CHECK(nvn_sync_wait_direct(4, 9));
    CHECK(!nvn_sync_wait_direct(6, 5));
    CHECK(!nvn_sync_wait_direct(0, 5));
}

static struct {
    rl_ctx *c;
    uint64_t sync;
    _Atomic int done;
    uint64_t rc;
} sd;

static void *sync_direct_waiter(void *arg)
{
    (void)arg;
    sd.rc = call(sd.c, nvnh_nvnSyncWait, sd.sync, 1000000000ull, 0, 0) == RET ? sd.c->x[0] : 99;
    atomic_store(&sd.done, 1);
    return NULL;
}

TEST(nvn_called_fences_survive_handle_release_and_timed_wait)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x100, sync = heap + 0x500, handles = heap + 0x1000;
    CHECK_EQ(call(c, nvnh_nvnSyncInitialize, sync, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferFenceSync, cb, sync, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t inner = c->x[0];
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCallCommand, cb, inner, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t middle = c->x[0];
    rl_st64(t_mem(), handles, middle);
    rl_st64(t_mem(), handles + 8, middle);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCallCommands, cb, 2, handles, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t outer = c->x[0];
    uint64_t unused = heap + 0x600;
    CHECK_EQ(call(c, nvnh_nvnSyncInitialize, unused, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferFenceSync, cb, unused, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t other = c->x[0];
    nvn_sync_signal(unused);
    nvn_async_drain();
    nvn_render_thread_force(1);
    nvn_rt_ahead_force(1);
    nvn_sync_signal(sync);
    CHECK_EQ(call(c, nvnh_nvnSyncWait, sync, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    atomic_store(&tex_gate, 0);
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", tex_hold, NULL));
    int submitted = nvn_cmd_submit(c, t_mem(), heap + 0x800, outer);
    uint64_t ret = call(c, nvnh_nvnSyncWait, sync, 0, 0, 0), poll = c->x[0];
    nvn_cmdset_free(inner);
    nvn_cmdset_free(middle);
    bool unrelated = nvn_sync_has_queued(unused);
    nvn_sync_fenced(sync);
    sd.c = c;
    sd.sync = sync;
    atomic_store(&sd.done, 0);
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, sync_direct_waiter, NULL), 0);
    bool waiting = nvn_async_await_drain_for_test(3000);
    atomic_store(&tex_gate, 1);
    pthread_join(thread, NULL);
    CHECK(waiting);
    CHECK(!unrelated);
    CHECK(sd.rc <= 1);
    nvn_async_drain();
    CHECK_EQ(submitted, RL_OK);
    CHECK_EQ(ret, RET);
    CHECK_EQ(poll, 2);
    CHECK(!nvn_sync_has_queued(sync));
    CHECK_EQ(call(c, nvnh_nvnSyncWait, sync, UINT64_MAX, 0, 0), RET);
    CHECK(c->x[0] <= 1);
    nvn_rt_ahead_force(-1);
    nvn_render_thread_force(-1);
    nvn_cmdset_free(outer);
    nvn_cmdset_free(other);
    CHECK_EQ(call(c, nvnh_nvnSyncFinalize, unused, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnSyncFinalize, sync, 0, 0, 0), RET);
}

/**
 * The render thread is busy with a job posted before the wait (a later frame's submit, held here): nvnSyncWait on a
 * sync signaled at a batch already on the device returns once the device finished that batch, without waiting for the
 * render thread (FE waited ~35 ms per present for the replay of the frame it had just submitted).
 */
TEST(nvn_sync_wait_on_submitted_batches_does_not_wait_for_later_render_thread_jobs)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("timeline semaphores", probes.timelines))
        return;
    uint64_t seq = nvn_vk_test_submit_batch();
    CHECK(seq != 0);
    nvn_async_drain();
    nvn_render_thread_force(1);
    sd.c = t_boot(NULL);
    uint64_t heap = t_heap(sd.c, 0x200000);
    sd.sync = heap + 0x400;
    CHECK_EQ(call(sd.c, nvnh_nvnSyncInitialize, sd.sync, heap, 0, 0), RET);
    seq = nvn_vk_test_submit_batch();
    CHECK(seq != 0);
    nvn_sync_signal_at(sd.sync, seq);
    atomic_store(&tex_gate, 0);
    atomic_store(&sd.done, 0);
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", tex_hold, NULL));
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, sync_direct_waiter, NULL), 0);
    for (int i = 0; i < 2000 && !atomic_load(&sd.done); i++) {
        struct timespec ts = { 0, 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    bool returned = atomic_load(&sd.done) != 0;
    CHECK(nvn_async_pending() >= 1u);
    atomic_store(&tex_gate, 1);
    pthread_join(th, NULL);
    CHECK(returned);
    CHECK(sd.rc == 0 || sd.rc == 1);
    nvn_async_drain();
    CHECK_EQ(call(sd.c, nvnh_nvnSyncFinalize, sd.sync, 0, 0, 0), RET);
    nvn_render_thread_force(-1);
}

TEST(nvn_submit_failure_is_not_a_device_skip)
{
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        if (unsetenv("RELIFT_VK_REQUIRE") != 0)
            _exit(1);
        nvn_vk_test_fail_submit(1);
        nvn_sync_wait_on_submitted_batches_does_not_wait_for_later_render_thread_jobs();
        int rc = t_result();
        nvn_probes probes;
        if (nvn_vk_probes(&probes) && probes.timelines) {
            const char *lost = nvn_vk_lost_text();
            _exit(rc == 1 && lost && strstr(lost, "a test made the submit fail") ? 0 : 1);
        }
        _exit(rc == 77 ? 77 : 1);
    }
    int st = 0;
    CHECK_EQ(waitpid(pid, &st, 0), pid);
    T_CHECK_CHILD(st, "submit regression needs a device with timeline semaphores");
}

/** @brief A fence job queued behind the held one: it signals sd.sync at sd_fence_seq when the render thread runs it. */
static uint64_t sd_fence_seq;

static void sd_fence_job(void *arg)
{
    (void)arg;
    nvn_sync_signal_at(sd.sync, sd_fence_seq);
    nvn_sync_queue_mark(sd.sync, -1);
}

/**
 * The same sync fenced again by a job still queued behind earlier ones (a reused per-frame fence): the wait must not
 * take its old signal, which names batches long on the device, but wait for the queued fence to run. Fails when
 * nvnSyncWait does not drain the queue for a sync a queued job signals.
 */
TEST(nvn_sync_wait_on_a_sync_a_queued_job_signals_waits_for_the_queue)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("timeline semaphores", probes.timelines))
        return;
    uint64_t old = nvn_vk_test_submit_batch();
    CHECK(old != 0);
    nvn_async_drain();
    nvn_render_thread_force(1);
    sd.c = t_boot(NULL);
    uint64_t heap = t_heap(sd.c, 0x200000);
    sd.sync = heap + 0x500;
    CHECK_EQ(call(sd.c, nvnh_nvnSyncInitialize, sd.sync, heap, 0, 0), RET);
    old = nvn_vk_test_submit_batch();
    CHECK(old != 0);
    nvn_sync_signal_at(sd.sync, old);
    sd_fence_seq = nvn_vk_test_submit_batch();
    CHECK(sd_fence_seq != 0);
    atomic_store(&tex_gate, 0);
    atomic_store(&sd.done, 0);
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", tex_hold, NULL));
    nvn_sync_queue_mark(sd.sync, 1);
    CHECK(nvn_async_post_at("nvnQueueFenceSync", sd_fence_job, NULL));
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, sync_direct_waiter, NULL), 0);
    struct timespec hold = { 0, 300 * 1000 * 1000 };
    nanosleep(&hold, NULL);
    bool early = atomic_load(&sd.done) != 0;
    atomic_store(&tex_gate, 1);
    pthread_join(th, NULL);
    CHECK(!early);
    CHECK(sd.rc == 0 || sd.rc == 1);
    nvn_async_drain();
    CHECK_EQ(call(sd.c, nvnh_nvnSyncFinalize, sd.sync, 0, 0, 0), RET);
    nvn_render_thread_force(-1);
}

TEST(nvn_device_modes_read_back_what_was_set)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK_EQ(call(c, nvnh_nvnDeviceSetWindowOriginMode, heap, 1, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetWindowOriginMode, heap, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 1);
    CHECK_EQ(call(c, nvnh_nvnDeviceSetDepthMode, heap, 1, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetDepthMode, heap, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 1);
    CHECK_EQ(call(c, nvnh_nvnDeviceSetDepthMode, heap, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetDepthMode, heap, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetWindowOriginMode, heap, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 1);
}

TEST(nvn_debug_domain_ids_count_up)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x1000);
    CHECK_EQ(call(c, nvnh_nvnDeviceGenerateDebugDomainId, heap, 0, 0, 0), RET);
    uint64_t first = c->x[0];
    CHECK_EQ(call(c, nvnh_nvnDeviceGenerateDebugDomainId, heap, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], first + 1);
    CHECK_EQ(call(c, nvnh_nvnDeviceGenerateDebugDomainId, heap + 8, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], first + 2);
}

TEST(nvn_pools_report_their_descriptor_count)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t tex = heap + 0x300, smp = heap + 0x380;
    CHECK_EQ(call(c, nvnh_nvnTexturePoolInitialize, tex, heap, 0x1000, 0x8000), RET);
    CHECK_EQ(c->x[0], 1);
    CHECK_EQ(call(c, nvnh_nvnSamplerPoolInitialize, smp, heap, 0x2000, 2048), RET);
    CHECK_EQ(call(c, nvnh_nvnTexturePoolGetSize, tex, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0x8000);
    CHECK_EQ(call(c, nvnh_nvnSamplerPoolGetSize, smp, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 2048);
    CHECK_EQ(call(c, nvnh_nvnTexturePoolFinalize, tex, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnSamplerPoolFinalize, smp, 0, 0, 0), RET);
}

TEST(nvn_pools_report_the_memory_they_were_initialized_over)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t tex = heap + 0x300, smp = heap + 0x380;
    CHECK_EQ(call(c, nvnh_nvnTexturePoolInitialize, tex, heap, 0x1000, 0x8000), RET);
    CHECK_EQ(call(c, nvnh_nvnSamplerPoolInitialize, smp, heap + 0x40, 0x2000, 2048), RET);
    CHECK_EQ(call(c, nvnh_nvnTexturePoolGetMemoryPool, tex, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], heap);
    CHECK_EQ(call(c, nvnh_nvnTexturePoolGetMemoryOffset, tex, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0x1000);
    CHECK_EQ(call(c, nvnh_nvnSamplerPoolGetMemoryPool, smp, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], heap + 0x40);
    CHECK_EQ(call(c, nvnh_nvnSamplerPoolGetMemoryOffset, smp, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0x2000);
    CHECK_EQ(call(c, nvnh_nvnTexturePoolGetMemoryPool, smp, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
}

TEST(nvn_fast_clear_depth_rejects_uninitialized_device)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x1000);
    c->v[0].d[0] = 0;
    CHECK_EQ(call(c, nvnh_nvnDeviceRegisterFastClearDepth, heap, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
}

TEST(nvn_color_reduction_hints_keep_their_arguments_in_command_order)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t cb = heap + 0x400;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetColorReductionThresholds, cb, 3, 7, 11), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetColorReductionEnable, cb, 1, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetColorReductionEnable, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    const nvn_cmdset *set = nvn_cmdset_of(c->x[0]);
    CHECK(set != NULL);
    CHECK_EQ(set->n, 3);
    CHECK(!strcmp(nvn_cmd_name(set->cmds[0].op), "nvnCommandBufferSetColorReductionThresholds"));
    CHECK_EQ(set->cmds[0].x[1], 3);
    CHECK_EQ(set->cmds[0].x[2], 7);
    CHECK_EQ(set->cmds[0].x[3], 11);
    CHECK(!strcmp(nvn_cmd_name(set->cmds[1].op), "nvnCommandBufferSetColorReductionEnable"));
    CHECK_EQ(set->cmds[1].x[1], 1);
    CHECK_EQ(set->cmds[2].op, set->cmds[1].op);
    CHECK_EQ(set->cmds[2].x[1], 0);
}

TEST(nvn_command_buffer_settings_relift_has_no_use_for_return_and_record_nothing)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t cb = heap + 0x400;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    nvn_proc_fn *const procs[] = {
        nvnh_nvnCommandBufferSetStencilCullCriteria,   nvnh_nvnCommandBufferOverrideSubtileSize,
        nvnh_nvnCommandBufferDiscardColor, nvnh_nvnCommandBufferDiscardDepthStencil,
    };
    for (size_t i = 0; i < sizeof procs / sizeof procs[0]; i++)
        CHECK_EQ(call(c, procs[i], cb, 1, 2, 3), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    const nvn_cmdset *set = nvn_cmdset_of(c->x[0]);
    CHECK(set != NULL);
    CHECK_EQ(set->n, 0);
}

TEST(nvn_dlss_optimal_settings_are_the_librarys)
{
    static const uint32_t rows[][9] = {
        { 3840, 2160, 0, 2227, 1253, 1920, 1080, 3840, 2160 }, { 3840, 2160, 1, 1280, 720, 1280, 720, 1280, 720 },
        { 3840, 2160, 2, 3840, 2160, 3802, 2138, 3840, 2160 }, { 3840, 2160, 5, 2227, 1253, 1920, 1080, 3840, 2160 },
        { 1920, 1080, 0, 1114, 626, 960, 540, 1920, 1080 },    { 1920, 1080, 2, 1920, 1080, 1901, 1069, 1920, 1080 },
        { 1366, 768, 1, 455, 256, 455, 256, 455, 256 },        { 1921, 1081, 0, 1114, 627, 961, 541, 1921, 1081 },
        { 25, 176, 0, 15, 102, 13, 88, 25, 176 },              { 232, 1625, 0, 135, 943, 116, 813, 232, 1625 },
        { 17, 9, 0, 10, 5, 9, 5, 17, 9 },                      { 17, 9, 2, 17, 9, 17, 9, 17, 9 },
        { 2048, 1152, 1, 683, 384, 683, 384, 683, 384 },
    };
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        uint32_t out[6];
        nvn_dlss_optimal(rows[i][0], rows[i][1], rows[i][2], out);
        for (int k = 0; k < 6; k++)
            CHECK_EQ(out[k], rows[i][3 + k]);
    }
}

TEST(nvn_dlss_parameters_read_as_the_setters_store_them)
{
    uint8_t raw[NVN_DLSS_PARAMS_BYTES] = { 0 };
    uint64_t color = 0x1000, view = 0x2000, out = 0x3000, expo = 0x4000;
    float jitter[2] = { 0.25f, -0.5f }, one = 1.0f;
    uint32_t size[2] = { 1280, 720 }, base[2] = { 8, 4 };
    memcpy(raw, &color, 8);
    memcpy(raw + 8, &view, 8);
    memcpy(raw + 16, &out, 8);
    memcpy(raw + 104, &expo, 8);
    memcpy(raw + 80, jitter, 8);
    memcpy(raw + 88, &one, 4);
    memcpy(raw + 92, &one, 4);
    memcpy(raw + 96, &one, 4);
    raw[120] = 1;
    memcpy(raw + 128, size, 8);
    memcpy(raw + 168, base, 8);
    nvn_dlss_params p;
    nvn_dlss_params_of(raw, &p);
    CHECK_EQ(p.color, color);
    CHECK_EQ(p.color_view, view);
    CHECK_EQ(p.out, out);
    CHECK_EQ(p.out_view, 0);
    CHECK_EQ(p.exposure, expo);
    CHECK(p.jitter[0] == 0.25f && p.jitter[1] == -0.5f);
    CHECK(p.motion_scale[0] == 1.0f && p.pre_exposure == 1.0f);
    CHECK(p.reset);
    CHECK_EQ(p.in_size[0], 1280);
    CHECK_EQ(p.in_size[1], 720);
    CHECK_EQ(p.out_base[0], 8);
    CHECK_EQ(p.out_base[1], 4);
}

/** @brief From nvn_vk.h (see above). */
bool nvn_scene_shape(bool have, uint32_t sw, uint32_t sh, uint32_t ntex, uint32_t nimg, uint32_t tw, uint32_t th,
                     uint32_t ow, uint32_t oh);
float nvn_scene_detail(const rl_scene_upscale *d, const char *key, const uint8_t *push, uint32_t bytes);

TEST(nvn_scene_detail_only_reads_the_matched_pass_push_range)
{
    rl_scene_upscale d = { .color_transfer = RL_UPSCALE_TRANSFER_SQRT, .detail_program = "0123456789abcdef",
                           .detail_offset = 4 };
    uint8_t push[8] = { 0 };
    float strength = 2.5f;
    memcpy(push + 4, &strength, sizeof strength);
    CHECK(nvn_scene_detail(&d, "0123456789abcdef01", push, 8) == strength);
    CHECK(nvn_scene_detail(&d, "0123456789abcdee01", push, 8) == 0);
    CHECK(nvn_scene_detail(&d, d.detail_program, push, 7) == 0);
    CHECK(nvn_scene_detail(&d, d.detail_program, NULL, 0) == 0);
    d.detail_offset = UINT32_MAX;
    CHECK(nvn_scene_detail(&d, d.detail_program, push, 8) == 0);
    d.detail_offset = 4;
    d.color_transfer = RL_UPSCALE_TRANSFER_LINEAR;
    CHECK(nvn_scene_detail(&d, d.detail_program, push, 8) == 0);
    d.color_transfer = RL_UPSCALE_TRANSFER_SQRT;
    strength = NAN;
    memcpy(push + 4, &strength, sizeof strength);
    CHECK(nvn_scene_detail(&d, d.detail_program, push, 8) == 0);
}

TEST(nvn_a_scene_upscale_pass_is_known_by_its_shape)
{
    /* Ocarina's networks: each share's scene into the 1920x1080 picture. */
    CHECK(nvn_scene_shape(true, 1280, 720, 1, 1, 1280, 720, 1920, 1080));
    CHECK(nvn_scene_shape(true, 1440, 810, 1, 1, 1440, 810, 1920, 1080));
    CHECK(nvn_scene_shape(true, 640, 360, 1, 1, 640, 360, 1920, 1080));
    /* No scene camera this frame, another input size, more bindings, a same-size or smaller output: not the pass. */
    CHECK(!nvn_scene_shape(false, 1280, 720, 1, 1, 1280, 720, 1920, 1080));
    CHECK(!nvn_scene_shape(true, 1280, 720, 1, 1, 640, 360, 1280, 720));
    CHECK(!nvn_scene_shape(true, 1280, 720, 2, 1, 1280, 720, 1920, 1080));
    CHECK(!nvn_scene_shape(true, 1280, 720, 1, 2, 1280, 720, 1920, 1080));
    CHECK(!nvn_scene_shape(true, 1280, 720, 1, 1, 1280, 720, 1280, 720));
    CHECK(!nvn_scene_shape(true, 1280, 720, 1, 1, 1280, 720, 640, 360));
}

TEST(nvn_dlss_history_starts_again_on_another_network_or_size)
{
    nvn_dlss_seen seen = { 0 };
    const uint32_t a[4] = { 1920, 1080, 3840, 2160 }, b[4] = { 960, 540, 1920, 1080 };
    CHECK(!nvn_dlss_continues(&seen, 0x1000, a));
    CHECK(nvn_dlss_continues(&seen, 0x1000, a));
    CHECK(!nvn_dlss_continues(&seen, 0x2000, a));
    CHECK(!nvn_dlss_continues(&seen, 0x2000, b));
    CHECK(nvn_dlss_continues(&seen, 0x2000, b));
    CHECK(!nvn_dlss_continues(&seen, 0x1000, b));
}

TEST(nvn_dlss_builder_texture_ids_round_trip_through_the_builder)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t builder = heap + 0x100, ids = heap + 0x400, out = heap + 0x600, pool = heap + 0x800;
    for (uint32_t i = 0; i < 32; i++)
        rl_st32(t_mem(), ids + 4 * i, 1000 + i);
    CHECK_EQ(call(c, nvnh_nvnDlssNetworkBuilderSetTextureIDs, builder, pool, ids, 0), RET);
    CHECK_EQ(rl_ld64(t_mem(), builder + 8), pool);
    CHECK_EQ(rl_ld32(t_mem(), builder + 0x38), 1000);
    CHECK_EQ(rl_ld32(t_mem(), builder + 0x38 + 124), 1031);
    CHECK_EQ(rl_ld32(t_mem(), builder + 0x38 + 128), 0);
    CHECK_EQ(call(c, nvnh_nvnDlssNetworkBuilderGetTextureIDs, builder, out, 0, 0), RET);
    for (uint32_t i = 0; i < 32; i++)
        CHECK_EQ(rl_ld32(t_mem(), out + 4 * i), 1000 + i);
}

static uint64_t dlss_test_output_resolution(rl_ctx *c, uint8_t *mem)
{
    rl_st32(mem, c->x[1], 1280);
    rl_st32(mem, c->x[2], 720);
    return c->x[30];
}

static uint64_t dlss_test_builder_default(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 0;
    return c->x[30];
}

static uint64_t dlss_test_driver_loader(rl_ctx *c, uint8_t *mem)
{
    c->x[0] = t_code(strcmp((const char *)mem + c->x[0], "nvnDlssNetworkBuilderGetOutputResolution") ? 1 : 0);
    return c->x[30];
}

const char *rl_menu_choice_unavailable(const rl_setting_def *d, uint32_t i, char *why, size_t size);

TEST(nvn_dlss_network_enables_temporal_choices_before_evaluation)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    c->sp = heap + 0x10000;
    t_guest_fns((const uint64_t[]){ t_code(0), t_code(1), t_code(2) },
                (rl_fn[]){ dlss_test_output_resolution, dlss_test_builder_default, dlss_test_driver_loader }, 3);
    const rl_switch_hook *hook = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(hook->start(hook->user, &code_free), 0);
    rl_dispatch_view(c);
    hook->defined(hook->user, "nvnBootstrapLoaderInternal", t_code(2));
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("picture.upscaler", "taa"), RL_SETTING_OK);
    const rl_setting_def *up = rl_settings_def("picture.upscaler");
    CHECK(up != NULL);
    char why[128];
    CHECK(rl_menu_choice_unavailable(up, RL_UPSCALE_TAA, why, sizeof why));
    CHECK_EQ(call(c, nvnh_nvnDlssNetworkInitialize, heap + 0x100, heap + 0x800, 0, 0), RET);
    CHECK_EQ(c->x[0], 1u);
    CHECK(!rl_upscale_window_off());
    CHECK(!rl_menu_choice_unavailable(up, RL_UPSCALE_TAA, why, sizeof why));
    CHECK_EQ(call(c, nvnh_nvnDlssNetworkFinalize, heap + 0x100, 0, 0, 0), RET);
    CHECK(rl_menu_choice_unavailable(up, RL_UPSCALE_TAA, why, sizeof why));
}

TEST(nvn_dlss_state_procs_stay_the_drivers_and_work_procs_do_not)
{
    CHECK(nvn_driver_index("nvnDlssNetworkBuilderSetDefaults") >= 0);
    CHECK(nvn_driver_index("nvnDlssParametersSetInputColor") >= 0);
    CHECK(nvn_driver_index("nvnDlssParametersGetPreExposure") >= 0);
    CHECK_EQ(nvn_driver_index("nvnCommandBufferEvaluateDlss"), -1);
    CHECK_EQ(nvn_driver_index("nvnDlssNetworkInitialize"), -1);
    CHECK_EQ(nvn_driver_index("nvnDlssNetworkBuilderGetStorageSize"), -1);
    CHECK_EQ(nvn_driver_index("nvnDlssNetworkBuilderGetOptimalSettings"), -1);
}

TEST(nvn_sampler_compare_stays_the_drivers)
{
    CHECK(nvn_driver_index("nvnSamplerCompare") >= 0);
    CHECK(nvn_driver_index("nvnTextureViewCompare") >= 0);
}

TEST(nvn_debug_and_checkpoint_procs_stay_the_drivers_and_the_layers_getters_do_not)
{
    CHECK(nvn_driver_index("nvnBufferGetDebugID") >= 0);
    CHECK(nvn_driver_index("nvnTextureGetDebugID") >= 0);
    CHECK(nvn_driver_index("nvnDeviceWalkDebugDatabase") >= 0);
    CHECK(nvn_driver_index("nvnCommandBufferInsertCheckpointDynamic") >= 0);
    CHECK(nvn_driver_index("nvnCommandBufferInsertCheckpointStatic") >= 0);
    CHECK(nvn_driver_index("nvnCommandBufferSetCommandMemoryCallbackEnabled") < 0);
    CHECK(nvn_driver_index("nvnCommandBufferSetControlMemoryCallbackEnabled") < 0);
    CHECK_EQ(nvn_driver_index("nvnCommandBufferIsRecording"), -1);
    CHECK_EQ(nvn_driver_index("nvnCommandBufferGetMemoryCallback"), -1);
    CHECK_EQ(nvn_driver_index("nvnTexturePoolGetMemoryPool"), -1);
    CHECK_EQ(nvn_driver_index("nvnWindowGetNativeWindow"), -1);
    CHECK(nvn_driver_index("nvnTextureGetSwizzle") >= 0);
    CHECK(nvn_driver_index("nvnTextureGetDepthStencilMode") >= 0);
    CHECK(nvn_driver_index("nvnTextureCompare") >= 0);
    CHECK(nvn_driver_reads_texture("nvnTextureGetSwizzle"));
    CHECK(nvn_driver_reads_texture("nvnTextureGetDepthStencilMode"));
    CHECK(nvn_driver_reads_texture("nvnTextureCompare"));
}

TEST(nvn_slots_hold_ids_past_the_device_limit)
{
    nvn_slots s;
    CHECK(nvn_slots_init(&s, 4, 1u << 20, 0));
    uint32_t ev;
    uint32_t a = nvn_slots_take(&s, 426141, &ev);
    CHECK(a < 4);
    CHECK_EQ(ev, 0);
    CHECK_EQ(nvn_slots_take(&s, 426141, &ev), a);
    CHECK_EQ(ev, 0);
    CHECK_EQ(nvn_slots_take(&s, 1u << 20, &ev), UINT32_MAX);
    uint32_t b = nvn_slots_take(&s, 7, &ev), c = nvn_slots_take(&s, 1048575, &ev);
    CHECK(b != a && c != a && b != c);
    nvn_slots_free(&s, b);
    CHECK_EQ(nvn_slots_take(&s, 99, &ev), b);
    CHECK_EQ(ev, 0);
    CHECK_EQ(nvn_slots_take(&s, 7, &ev) < 4, true);
    free(s.id_slot);
    free(s.slot_id);
    free(s.free_stack);
}

TEST(nvn_slots_pin_the_low_ids_to_their_own_numbers)
{
    nvn_slots s;
    CHECK(!nvn_slots_init(&s, 4, 1u << 20, 4));
    CHECK(nvn_slots_init(&s, 6, 1u << 20, 4));
    uint32_t ev = 9;
    CHECK_EQ(nvn_slots_take(&s, 0, &ev), 0);
    CHECK_EQ(nvn_slots_take(&s, 3, &ev), 3);
    CHECK_EQ(ev, 0);
    uint32_t a = nvn_slots_take(&s, 500000, &ev), b = nvn_slots_take(&s, 600000, &ev);
    CHECK(a >= 4 && a < 6 && b >= 4 && b < 6 && a != b);
    uint32_t c = nvn_slots_take(&s, 700000, &ev);
    CHECK_EQ(c, a);
    CHECK_EQ(ev, 500001);
    CHECK_EQ(nvn_slots_take(&s, 3, &ev), 3);
    nvn_slots_free(&s, 3);
    nvn_slots_free(&s, b);
    CHECK_EQ(nvn_slots_take(&s, 800000, &ev), b);
    CHECK_EQ(ev, 0);
    free(s.id_slot);
    free(s.slot_id);
    free(s.free_stack);
}

TEST(nvn_slots_evict_the_oldest_when_full)
{
    nvn_slots s;
    CHECK(nvn_slots_init(&s, 2, 1u << 20, 0));
    uint32_t ev;
    uint32_t a = nvn_slots_take(&s, 500000, &ev);
    uint32_t b = nvn_slots_take(&s, 600000, &ev);
    CHECK(a != b);
    uint32_t c = nvn_slots_take(&s, 700000, &ev);
    CHECK_EQ(c, a);
    CHECK_EQ(ev, 500001);
    CHECK_EQ(s.id_slot[500000], 0);
    CHECK_EQ(nvn_slots_take(&s, 600000, &ev), b);
    free(s.id_slot);
    free(s.slot_id);
    free(s.free_stack);
}

TEST(nvn_command_buffer_records_and_submits)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t cb = heap + 0x400, queue = heap + 0x800, handles = heap + 0x900;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(c->x[0], 1);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetCommandMemoryFree, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0x4000);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    c->v[0].d[0] = 0x3ff0000000000000ull;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, heap, 0xf), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetStencilRef, cb, 3, 0x80, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetCommandMemoryUsed, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 64);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t h = c->x[0];
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetCommandMemoryUsed, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 64);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetCommandMemoryFree, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0x4000 - 64);
    const nvn_cmdset *s = nvn_cmdset_of(h);
    CHECK(s != NULL);
    CHECK_EQ(s->n, 2);
    CHECK_EQ(s->cmds[0].op, NVN_CMD_CLEAR_COLOR);
    CHECK_EQ(s->cmds[0].x[3], 0xf);
    CHECK_EQ(s->cmds[0].d[0], 0x3ff0000000000000ull);
    CHECK_EQ(s->cmds[1].op, NVN_CMD_SET_STENCIL_REF);
    CHECK(nvn_cmdset_of(h + 0x100000) == NULL);
    CHECK(nvn_cmdset_of(5) == NULL);
    rl_st64(t_mem(), handles, h);
    CHECK_EQ(call(c, nvnh_nvnQueueSubmitCommands, queue, 1, handles, 0), RL_PENDING);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferFinalize, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RL_PENDING);
}

TEST(nvn_recording_keeps_ordered_snapshots_with_sparse_pointer_commands)
{
    enum { DRAW_COUNT = 31, CB = 0x800, DATA = 8, SNAP_BYTES = 128 };
    rl_ctx c = { 0 };
    uint8_t mem[DATA + SNAP_BYTES];
    uint8_t expected[SNAP_BYTES];
    for (unsigned i = 0; i < sizeof expected; i++)
        expected[i] = (uint8_t)(i + 1);
    memcpy(mem + DATA, expected, sizeof expected);

    const struct {
        uint32_t op;
        uint64_t args[4];
        uint64_t kept[4];
    } cases[] = {
        { UINT32_MAX, { 9, 8, 7, 6 }, { 9, 8, 7, 6 } },
        { NVN_CMD_SET_BLEND_COLOR, { DATA, 8, 7, 6 }, { NVN_SNAP, 8, 7, 6 } },
        { NVN_CMD_CLEAR_TEXTURE,
          { 9, DATA + 16, DATA + 56, DATA + 80 },
          { 9, NVN_SNAP | 16, NVN_SNAP | 56, NVN_SNAP | 80 } },
        { NVN_CMD_SET_VIEWPORTS, { 1, 2, DATA + 96, 6 }, { 1, 2, NVN_SNAP | 96, 6 } },
        { NVN_CMD_SET_VIEWPORTS, { 1, 0, DATA, 6 }, { 1, 0, NVN_SNAP | SNAP_BYTES, 6 } },
    };

    c.x[0] = CB;
    c.x[30] = RET;
    CHECK_EQ(nvnh_nvnCommandBufferInitialize(&c, mem), RET);
    CHECK_EQ(c.x[0], 1u);
    c.x[0] = CB;
    CHECK_EQ(nvnh_nvnCommandBufferBeginRecording(&c, mem), RET);
    for (unsigned j = 0; j < DRAW_COUNT + sizeof cases / sizeof cases[0]; j++) {
        c.x[0] = CB;
        for (unsigned i = 1; i < 8; i++)
            c.x[i] = 16 * j + i;
        for (unsigned i = 0; i < 8; i++)
            c.v[i].d[0] = 32 * j + i;
        uint32_t op = NVN_CMD_DRAW_ARRAYS;
        if (j >= DRAW_COUNT) {
            op = cases[j - DRAW_COUNT].op;
            memcpy(c.x + 1, cases[j - DRAW_COUNT].args, sizeof cases[0].args);
        }
        CHECK_EQ(nvn_cmd_record(&c, mem, op), RET);
    }
    memset(mem + DATA, 0xff, sizeof expected);
    c.x[0] = CB;
    CHECK_EQ(nvnh_nvnCommandBufferEndRecording(&c, mem), RET);
    const uint64_t handle = c.x[0];
    const nvn_cmdset *set = nvn_cmdset_of(handle);
    CHECK(set != NULL);
    CHECK_EQ(set->n, DRAW_COUNT + sizeof cases / sizeof cases[0]);
    CHECK_EQ(set->nbytes, sizeof expected);
    CHECK(memcmp(set->bytes, expected, sizeof expected) == 0);
    for (unsigned j = 0; j < set->n; j++) {
        const nvn_cmd *cmd = &set->cmds[j];
        CHECK_EQ(cmd->op, j < DRAW_COUNT ? NVN_CMD_DRAW_ARRAYS : cases[j - DRAW_COUNT].op);
        CHECK_EQ(cmd->x[0], CB);
        for (unsigned i = 1; i < 8; i++) {
            uint64_t arg = j >= DRAW_COUNT && i <= 4 ? cases[j - DRAW_COUNT].kept[i - 1] : 16 * j + i;
            CHECK_EQ(cmd->x[i], arg);
        }
        for (unsigned i = 0; i < 8; i++)
            CHECK_EQ(cmd->d[i], 32 * j + i);
    }
    nvn_cmdset_free(handle);
    c.x[0] = CB;
    CHECK_EQ(nvnh_nvnCommandBufferFinalize(&c, mem), RET);
}

/** Records one stencil-ref command into buffer cb and returns the set's handle. */
static uint64_t record_one(rl_ctx *c, uint64_t cb, uint64_t ref)
{
    call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0);
    call(c, nvnh_nvnCommandBufferSetStencilRef, cb, 3, ref, 0); /* two faces: 8 bytes of command memory */
    call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0);
    return c->x[0];
}

TEST(nvn_recording_compiles_only_valid_scalar_stores_without_growing_commands)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x400;
    CHECK_EQ(sizeof(nvn_cmd), 136);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindTexture, cb, 1, 3, 77), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindTexture, cb, 255, 3, 88), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, heap, 15), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    const nvn_cmdset *s = nvn_cmdset_of(c->x[0]);
    CHECK(s && s->n == 3);
    if (s && s->n == 3) {
        CHECK(s->cmds[0].edit != 0);
        CHECK_EQ(s->cmds[1].edit, 0);
        CHECK_EQ(s->cmds[2].edit, 0);
    }
    nvn_cmdset_free(c->x[0]);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferFinalize, cb, 0, 0, 0), RET);
}

TEST(nvn_large_recordings_keep_their_storage_until_replay_releases_it)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x400;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    const nvn_cmdset *first = NULL;
    for (unsigned pass = 0; pass < 2; pass++) {
        CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 0x10000), RET);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
        rl_st64(t_mem(), heap, 1234 + pass);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, heap, 0xf), RET);
        for (unsigned i = 1; i < 1024; i++)
            CHECK_EQ(call(c, nvnh_nvnCommandBufferSetStencilRef, cb, i + pass, 0x80, 0), RET);
        const nvn_cmd *storage = nvn_recording_storage(cb);
        CHECK(storage != NULL);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
        const nvn_cmdset *s = nvn_cmdset_of(c->x[0]);
        CHECK(s != NULL);
        CHECK(s->cmds == storage);
        if (!pass)
            first = nvn_cmdset_acquire(c->x[0]);
        else {
            CHECK(first != NULL && first->cmds != storage);
            nvn_cmdset_free(c->x[0]);
        }
    }
    CHECK_EQ(call(c, nvnh_nvnCommandBufferFinalize, cb, 0, 0, 0), RET);
    CHECK_EQ(first->cmds[1023].x[1], 1023);
    const void *color = nvn_cmd_bytes(first, first->cmds[0].x[2]);
    CHECK(color != NULL);
    uint64_t value;
    memcpy(&value, color, sizeof value);
    CHECK_EQ(value, 1234);
    nvn_cmdset_release(first);
}

TEST(nvn_a_command_set_ends_when_a_later_recording_writes_over_its_bytes)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t cb = heap + 0x400, other = heap + 0x500;
    uint64_t live0, bytes0, made0, over0, live, bytes, made, over;
    nvn_cmdset_stats(&live0, &bytes0, &made0, &over0);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, other, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0x10000, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, other, heap, 0x20000, 0x4000), RET);
    /* two recordings in one added memory sit one after the other: the second does not write over the first */
    uint64_t h0 = record_one(c, cb, 1), h1 = record_one(c, cb, 2), h2 = record_one(c, other, 3);
    CHECK(nvn_cmdset_of(h0) != NULL && nvn_cmdset_of(h1) != NULL && nvn_cmdset_of(h2) != NULL);
    nvn_cmdset_stats(&live, &bytes, &made, &over);
    CHECK_EQ(live, live0 + 3);
    CHECK_EQ(over, over0);
    /* adding the memory again writes nothing: the sets stay, as a game may still submit them */
    const nvn_cmdset *inflight = nvn_cmdset_acquire(h0);
    CHECK(inflight != NULL);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0x10000, 0x4000), RET);
    CHECK(nvn_cmdset_of(h0) != NULL && nvn_cmdset_of(h1) != NULL);
    /* recording again starts at the memory's start and writes over the first set (one command, 8 bytes), not the second */
    uint64_t h3 = record_one(c, cb, 7);
    CHECK(nvn_cmdset_of(h0) == NULL);
    CHECK(nvn_cmdset_of(h1) != NULL);
    CHECK(nvn_cmdset_of(h2) != NULL);
    CHECK(nvn_cmdset_of(h3) != NULL);
    /* a run in flight keeps what it replays */
    CHECK_EQ(inflight->n, 1);
    CHECK_EQ(inflight->cmds[0].x[2], 1);
    nvn_cmdset_stats(&live, &bytes, &made, &over);
    CHECK_EQ(over, over0 + 1);
    CHECK_EQ(live, live0 + 3);
    nvn_cmdset_release(inflight);
    /* the next recording writes over the second set */
    uint64_t h4 = record_one(c, cb, 8);
    CHECK(nvn_cmdset_of(h1) == NULL);
    CHECK(nvn_cmdset_of(h4) != NULL);
}

TEST(nvn_a_recording_ends_a_long_set_whose_last_page_it_writes_among_many_sets)
{
    rl_ctx *c = t_boot(NULL);
    nvn_cmdset_index_force(1);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t cb = heap + 0x400, other = heap + 0x500;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, other, heap, 0, 0), RET);
    /* many one-command sets elsewhere in the pool, so the lookup cannot be a scan that happens to be short */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, other, heap, 0x40000, 0x8000), RET);
    uint64_t many[300];
    for (int i = 0; i < 300; i++)
        many[i] = record_one(c, other, (uint64_t)i);
    /* a long set from 0x10000 over three pages (1100 commands of 8 bytes) */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0x10000, 0x4000), RET);
    call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0);
    for (int i = 0; i < 1100; i++)
        call(c, nvnh_nvnCommandBufferSetStencilRef, cb, 3, 0x80, 0);
    call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0);
    uint64_t lng = c->x[0];
    CHECK(nvn_cmdset_of(lng) != NULL);
    /* a recording into its last page only (0x12000, two pages after the page it starts on) ends it */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0x12000, 0x1000), RET);
    uint64_t h = record_one(c, cb, 9);
    CHECK(nvn_cmdset_of(lng) == NULL);
    CHECK(nvn_cmdset_of(h) != NULL);
    /* a recording just past its end ends nothing */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0x12600, 0x1000), RET);
    uint64_t h2 = record_one(c, cb, 10);
    CHECK(nvn_cmdset_of(h) != NULL && nvn_cmdset_of(h2) != NULL);
    for (int i = 0; i < 300; i++)
        CHECK(nvn_cmdset_of(many[i]) != NULL);
    /* the many sets end one by one as their bytes are written again */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, other, heap, 0x40000, 0x8000), RET);
    for (int i = 0; i < 300; i++) {
        record_one(c, other, 7);
        CHECK(nvn_cmdset_of(many[i]) == NULL);
        if (i + 1 < 300)
            CHECK(nvn_cmdset_of(many[i + 1]) != NULL);
    }
    nvn_cmdset_index_force(-1);
}

TEST(nvn_a_recording_past_a_full_buffers_memory_ends_no_set_there)
{
    rl_ctx *c = t_boot(NULL);
    nvn_cmdset_index_force(1);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t cb = heap + 0x400, other = heap + 0x500;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, other, heap, 0, 0), RET);
    /* Scarlet: 132 commands in a buffer given 0x400 bytes; its set holds those 0x400 bytes, not 132 * 16 */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0x20000, 0x400), RET);
    call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0);
    for (int i = 0; i < 132; i++)
        call(c, nvnh_nvnCommandBufferSetStencilRef, cb, 3, 0x80, 0);
    call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0);
    uint64_t full = c->x[0];
    CHECK(nvn_cmdset_of(full) != NULL);
    /* another buffer records 0x800 bytes on, past that memory: the set lives on */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, other, heap, 0x20800, 0x400), RET);
    uint64_t h = record_one(c, other, 4);
    CHECK(nvn_cmdset_of(h) != NULL);
    CHECK(nvn_cmdset_of(full) != NULL);
    /* a recording inside its memory ends it */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, other, heap, 0x20200, 0x400), RET);
    record_one(c, other, 5);
    CHECK(nvn_cmdset_of(full) == NULL);
    nvn_cmdset_index_force(-1);
}

/**
 * oot-ab 12/13 (31 stops): a call of a handle "recorded over its bytes" where the buffer that recorded over it wrote
 * 700 commands at 16 modelled bytes each (11200) and the called set's start lay inside that model but past the bytes
 * the driver writes (stencil setters are 4 bytes a face). The set must live, and the caller must flatten.
 */
TEST(nvn_a_set_a_neighbours_modelled_span_reaches_but_its_packets_do_not_stays_callable)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t callee_cb = heap + 0x400, neighbour = heap + 0x500, caller_cb = heap + 0x600;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, callee_cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, neighbour, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, caller_cb, heap, 0, 0), RET);
    /* the callee sits 0x1000 bytes into the memory the neighbour is given */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, callee_cb, heap, 0x11000, 0x4000), RET);
    uint64_t callee = record_one(c, callee_cb, 1);
    /* the neighbour then records 700 one-face setters: 4 bytes each = 2800 bytes (0xaf0), but 11200 at 16 */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, neighbour, heap, 0x10000, 0x8000), RET);
    call(c, nvnh_nvnCommandBufferBeginRecording, neighbour, 0, 0, 0);
    for (int i = 0; i < 700; i++)
        call(c, nvnh_nvnCommandBufferSetStencilRef, neighbour, 1, 0x80, 0);
    call(c, nvnh_nvnCommandBufferEndRecording, neighbour, 0, 0, 0);
    uint64_t big = c->x[0];
    CHECK(nvn_cmdset_of(big) != NULL);
    CHECK(nvn_cmdset_of(callee) != NULL);
    /* a caller calls the callee, and is flattened for its submit */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, caller_cb, heap, 0x30000, 0x4000), RET);
    call(c, nvnh_nvnCommandBufferBeginRecording, caller_cb, 0, 0, 0);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCallCommand, caller_cb, callee, 0, 0), RET);
    call(c, nvnh_nvnCommandBufferEndRecording, caller_cb, 0, 0, 0);
    const nvn_cmdset *outer = nvn_cmdset_of(c->x[0]);
    CHECK(outer != NULL);
    nvn_sched_item *items;
    uint32_t n;
    uint64_t bad = 0;
    CHECK_EQ(nvn_sched_flatten(outer, &items, &n, &bad), 0);
    CHECK_EQ(n, 1);
    free(items);
    /* a recording over the callee's real bytes still ends it */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, neighbour, heap, 0x11000, 0x4000), RET);
    record_one(c, neighbour, 2);
    CHECK(nvn_cmdset_of(callee) == NULL);
}

TEST(nvn_empty_recordings_share_one_set)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t cb = heap + 0x400;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0x10000, 0x4000), RET);
    uint64_t live0, bytes0, made0, over0, live, bytes, made, over;
    nvn_cmdset_stats(&live0, &bytes0, &made0, &over0);
    uint64_t h[3];
    for (int i = 0; i < 3; i++) {
        call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0);
        call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0);
        h[i] = c->x[0];
    }
    nvn_cmdset_stats(&live, &bytes, &made, &over);
    CHECK_EQ(made, made0 + 3);
    CHECK_EQ(live, live0);
    CHECK_EQ(bytes, bytes0);
    CHECK(h[0] != h[1] && nvn_cmdset_of(h[0]) == nvn_cmdset_of(h[2]));
    CHECK_EQ(nvn_cmdset_of(h[1])->n, 0);
    nvn_cmdset_free(h[0]);
    CHECK(nvn_cmdset_of(h[0]) == NULL && nvn_cmdset_of(h[1]) != NULL);
}

TEST(nvn_a_set_called_from_another_buffer_is_written_over_only_by_a_recording)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t outer = heap + 0x400, inner = heap + 0x500;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, outer, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, inner, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, inner, heap, 0x30000, 0x4000), RET);
    uint64_t callee = record_one(c, inner, 3);
    /* the outer buffer is given the same range: no bytes change until it records */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, outer, heap, 0x30000, 0x4000), RET);
    CHECK(nvn_cmdset_of(callee) != NULL);
    /* its recording writes there, over the callee */
    uint64_t caller = record_one(c, outer, 5);
    CHECK(nvn_cmdset_of(callee) == NULL);
    CHECK(nvn_cmdset_of(caller) != NULL);
    /* a recording in memory elsewhere leaves it */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, inner, heap, 0x50000, 0x4000), RET);
    uint64_t apart = record_one(c, inner, 6);
    CHECK(nvn_cmdset_of(caller) != NULL && nvn_cmdset_of(apart) != NULL);
}

TEST(nvn_indirect_draws_are_recorded_with_their_arguments)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t cb = heap + 0x400;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    c->x[4] = 0x5000;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawElementsIndirect, cb, 4, 2, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArraysIndirect, cb, 4, 0x6000, 0), RET);
    c->x[4] = 8;
    c->x[5] = 32;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferMultiDrawArraysIndirectCount, cb, 4, 0x6000, 0x7000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    const nvn_cmdset *s = nvn_cmdset_of(c->x[0]);
    CHECK(s != NULL);
    CHECK_EQ(s->n, 3);
    CHECK_EQ(s->cmds[0].op, NVN_CMD_DRAW_ELEMENTS_INDIRECT);
    CHECK_EQ(s->cmds[0].x[2], 2);
    CHECK_EQ(s->cmds[0].x[4], 0x5000);
    CHECK_EQ(s->cmds[1].op, NVN_CMD_DRAW_ARRAYS_INDIRECT);
    CHECK_EQ(s->cmds[1].x[2], 0x6000);
    CHECK_EQ(s->cmds[2].op, NVN_CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT);
    CHECK_EQ(s->cmds[2].x[4], 8);
    CHECK_EQ(s->cmds[2].x[5], 32);
}

static unsigned refill_count[2];

/** A guest allocation callback: replacing command storage can itself require control storage. */
static uint64_t refill_memory(rl_ctx *c, uint8_t *mem)
{
    uint64_t cb = c->x[0], event = c->x[1], size = c->x[2], data = c->x[3];
    if (event > 1 || data != cb + 0x400 || size != (event ? 256 : 512))
        return c->x[30];
    refill_count[event]++;
    nvnh_nvnCommandBufferIsRecording(c, mem);
    if (c->x[0] != 1)
        return c->x[30];
    c->x[0] = cb;
    c->x[1] = data;
    c->x[2] = event ? size : 0;
    c->x[3] = size;
    c->v[0].d[0] = 42;
    return event ? nvnh_nvnCommandBufferAddControlMemory(c, mem) : nvnh_nvnCommandBufferAddCommandMemory(c, mem);
}

static void check_arena(rl_ctx *c, uint64_t cb, bool control, uint64_t size, uint64_t used)
{
    CHECK_EQ(call(c, control ? nvnh_nvnCommandBufferGetControlMemorySize : nvnh_nvnCommandBufferGetCommandMemorySize,
                  cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], size);
    CHECK_EQ(call(c, control ? nvnh_nvnCommandBufferGetControlMemoryUsed : nvnh_nvnCommandBufferGetCommandMemoryUsed,
                  cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], used);
    CHECK_EQ(call(c, control ? nvnh_nvnCommandBufferGetControlMemoryFree : nvnh_nvnCommandBufferGetCommandMemoryFree,
                  cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0] + used, size);
}

static uint64_t inline_source_handles[2];

static uint64_t refill_inline_copy(rl_ctx *c, uint8_t *mem)
{
    if (!c->x[1]) {
        nvn_cmdset_free(inline_source_handles[0]);
        nvn_cmdset_free(inline_source_handles[1]);
    }
    return refill_memory(c, mem);
}

TEST(nvn_inline_copy_owns_nested_views_after_source_retirement)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), src = heap + 0x400, dst = heap + 0x800;
    uint64_t handles = heap + 0x1800, view = heap + 0x1900, views = heap + 0x1a00, colors = heap + 0x1b00;
    uint64_t code_free = 0x9000000ull;
    uint8_t *mem = t_mem();
    c->sp = heap + 0x100000;
    t_guest_fns((const uint64_t[]){ t_code(0) }, (rl_fn[]){ refill_inline_copy }, 1);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, src, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, src, 0, 0, 0), RET);
    memset(mem + view, 0x65, NVN_VIEW_BYTES);
    rl_st64(mem, views, view);
    rl_st64(mem, colors, 0x12345678);
    c->x[4] = c->x[5] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderTargets, src, 1, colors, views), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, src, 0, 0, 0), RET);
    uint64_t inner = c->x[0];
    rl_st64(mem, handles, inner);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, src, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCallCommands, src, 1, handles, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetStencilRef, src, 1, 9, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, src, 0, 0, 0), RET);
    uint64_t outer = c->x[0];
    rl_st64(mem, handles, outer);
    memset(mem + view, 0x27, NVN_VIEW_BYTES);
    memset(mem + views, 0, 8);
    memset(mem + colors, 0, 8);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, dst, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddControlMemory, dst, heap + 0x1500, 16, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, dst, 0, 0, 0), RET);
    refill_count[0] = refill_count[1] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetMemoryCallback, dst, t_code(0), 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetMemoryCallbackData, dst, dst + 0x400, 0, 0), RET);
    inline_source_handles[0] = inner;
    inline_source_handles[1] = outer;
    CHECK_EQ(nvn_proc_call(c, mem, "nvnCommandBufferCopyCommands", (uint64_t[]){ dst, 1, handles }, 3, NULL), RL_OK);
    CHECK_EQ(refill_count[0], 1);
    CHECK(!nvn_cmdset_of(inner) && !nvn_cmdset_of(outer));
    CHECK_EQ(call(c, nvnh_nvnCommandBufferFinalize, src, 0, 0, 0), RET);
    memset(mem + handles, 0, 8);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, dst, 0, 0, 0), RET);
    const nvn_cmdset *set = nvn_cmdset_of(c->x[0]);
    CHECK(set && set->n == 2);
    nvn_sched_item *items;
    uint32_t n;
    uint64_t bad = 0;
    CHECK_EQ(nvn_sched_flatten(set, &items, &n, &bad), 0);
    CHECK_EQ(n, 2);
    CHECK_EQ(items[0].e->op, NVN_CMD_SET_RENDER_TARGETS);
    uint64_t kept_color = 0, kept_view = 0;
    const void *color_list = nvn_cmd_bytes(items[0].s, items[0].e->x[2]);
    const void *view_list = nvn_cmd_bytes(items[0].s, items[0].e->x[3]);
    CHECK(color_list && view_list);
    memcpy(&kept_color, color_list, sizeof kept_color);
    memcpy(&kept_view, view_list, sizeof kept_view);
    CHECK_EQ(kept_color, 0x12345678);
    const uint8_t *bytes = nvn_cmd_bytes(items[0].s, kept_view);
    CHECK(bytes);
    for (unsigned i = 0; i < NVN_VIEW_BYTES; i++)
        CHECK_EQ(bytes[i], 0x65);
    CHECK_EQ(items[1].e->op, NVN_CMD_SET_STENCIL_REF);
    CHECK_EQ(items[1].e->x[2], 9);
    nvn_sched_items_release(items, n);
    free(items);
    check_arena(c, dst, false, 512, 20);
    check_arena(c, dst, true, 256, 40);
    CHECK_EQ(refill_count[1], 1);
}

static uint64_t call_placed(rl_ctx *c, uint64_t (*fn)(rl_ctx *, uint8_t *), uint64_t a, uint64_t b, uint64_t d, uint64_t e)
{
    c->x[0] = a;
    c->x[1] = b;
    c->x[2] = d;
    c->x[3] = e;
    c->x[30] = RET;
    return fn(c, t_mem());
}

typedef struct placement_case {
    pthread_mutex_t lock;
    pthread_cond_t ready;
    uint64_t device, memory;
    void *page;
    bool entered, copied, early;
    uint64_t unmap_result;
} placement_case;

static VkResult placement_allocate(VkDevice dev, const VkMemoryAllocateInfo *info,
                                   const VkAllocationCallbacks *allocator, VkDeviceMemory *memory)
{
    (void)info;
    (void)allocator;
    *memory = (VkDeviceMemory)dev;
    return VK_SUCCESS;
}

static void placement_free(VkDevice dev, VkDeviceMemory memory, const VkAllocationCallbacks *allocator)
{
    (void)dev;
    (void)memory;
    (void)allocator;
}

static VkResult placement_map(VkDevice dev, const VkMemoryMapInfoKHR *info, void **ptr)
{
    const VkMemoryMapPlacedInfoEXT *placed = info->pNext;
    *ptr = ((placement_case *)dev)->page = placed->pPlacedAddress;
    return VK_SUCCESS;
}

static VkResult placement_unmap(VkDevice dev, const VkMemoryUnmapInfoKHR *info)
{
    placement_case *p = (placement_case *)dev;
    if (!(info->flags & VK_MEMORY_UNMAP_RESERVE_BIT_EXT))
        return VK_ERROR_UNKNOWN;
    struct timespec until;
    timespec_get(&until, TIME_UTC);
    until.tv_sec++;
    pthread_mutex_lock(&p->lock);
    p->entered = true;
    pthread_cond_broadcast(&p->ready);
    while (!p->copied && !pthread_cond_timedwait(&p->ready, &p->lock, &until)) {}
    p->early = p->copied;
    pthread_mutex_unlock(&p->lock);
    return VK_SUCCESS;
}

static int placement_vm_set(void *user, uint64_t addr, uint64_t size, uint32_t perm, int content)
{
    (void)user;
    return rl_hos_reserved_set(addr, size, perm, content);
}

static void *placement_retire(void *arg)
{
    placement_case *p = arg;
    rl_ctx c = { 0 };
    p->unmap_result = call_placed(&c, vkh_vkUnmapMemory, p->device, p->memory, 0, 0);
    return NULL;
}

TEST(nvn_inline_copy_waits_for_forwarded_placed_unmap_to_publish_permissions)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x400, code_free = 0x9000000ull;
    uint8_t *mem = t_mem();
    const rl_switch_hook *h = rl_nvn_switch_hook();
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    uint64_t source = record_one(c, cb, 7);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    placement_case p = { .lock = PTHREAD_MUTEX_INITIALIZER, .ready = PTHREAD_COND_INITIALIZER };
    vkf_dev d = { .lock = PTHREAD_MUTEX_INITIALIZER, .mems = vkf_map_new(), .map_mode = RL_VK_MAP_PLACED };
    d.type_flags[0] = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    d.fns.f[VKG_vkAllocateMemory] = (void (*)(void))placement_allocate;
    d.fns.f[VKG_vkFreeMemory] = (void (*)(void))placement_free;
    d.fns.f[VKG_vkMapMemory2KHR] = (void (*)(void))placement_map;
    d.fns.f[VKG_vkUnmapMemory2KHR] = (void (*)(void))placement_unmap;
    vkf_obj *obj = vkf_obj_add(VKG_KIND_VkDevice, &p, NULL, &d.fns);
    CHECK(obj);
    obj->dev = &d;
    p.device = vkf_id(obj);
    rl_vk_config saved = vkf.cfg;
    vkf.cfg = (rl_vk_config){ .vm = &hos.vm, .vm_set = placement_vm_set,
                              .map_base = heap + 0x10000, .map_size = 0x10000 };
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 4096 };
    memcpy(mem + heap + 0x1000, &ai, sizeof ai);
    CHECK_EQ(call_placed(c, vkh_vkAllocateMemory, p.device, heap + 0x1000, 0, heap + 0x2000), RET);
    CHECK_EQ(c->x[0], VK_SUCCESS);
    p.memory = rl_ld64(mem, heap + 0x2000);
    c->x[5] = heap + 0x2000;
    CHECK_EQ(call_placed(c, vkh_vkMapMemory, p.device, p.memory, 0, VK_WHOLE_SIZE), RET);
    CHECK_EQ(c->x[0], VK_SUCCESS);
    uint64_t list = rl_ld64(mem, heap + 0x2000);
    rl_st64(mem, list, source);
    pthread_t retire;
    CHECK_EQ(pthread_create(&retire, NULL, placement_retire, &p), 0);
    pthread_mutex_lock(&p.lock);
    while (!p.entered)
        pthread_cond_wait(&p.ready, &p.lock);
    pthread_mutex_unlock(&p.lock);
    uint64_t result = call(c, nvnh_nvnCommandBufferCopyCommands, cb, 1, list, 0);
    pthread_mutex_lock(&p.lock);
    p.copied = true;
    pthread_cond_broadcast(&p.ready);
    pthread_mutex_unlock(&p.lock);
    CHECK_EQ(pthread_join(retire, NULL), 0);
    rl_ctx cleanup = { 0 };
    CHECK_EQ(call_placed(&cleanup, vkh_vkFreeMemory, p.device, p.memory, 0, 0), RET);
    vkf.cfg = saved;
    vkf_obj_remove(obj);
    vkf_map_free(d.mems);
    pthread_mutex_destroy(&d.lock);
    pthread_cond_destroy(&p.ready);
    pthread_mutex_destroy(&p.lock);
    CHECK_EQ(p.unmap_result, RET);
    CHECK(!p.early);
    CHECK_EQ(result, RL_PENDING);
}

TEST(nvn_command_buffer_refills_and_resumes_the_interrupted_command)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x400;
    t_guest_fns((const uint64_t[]){ t_code(0) }, (rl_fn[]){ refill_memory }, 1);
    refill_count[0] = refill_count[1] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetMemoryCallback, cb, t_code(0), 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetMemoryCallbackData, cb, cb + 0x400, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddControlMemory, cb, heap, 32, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 8), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetStencilRef, cb, 3, 5, 0), RET);
    CHECK_EQ(refill_count[0] + refill_count[1], 0);
    c->v[0].d[0] = 99;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetStencilRef, cb, 1, 7, 0), RET);
    CHECK_EQ(refill_count[0], 1);
    CHECK_EQ(refill_count[1], 1);
    check_arena(c, cb, false, 512, 4);
    check_arena(c, cb, true, 256, 32);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    const nvn_cmdset *set = nvn_cmdset_of(c->x[0]);
    CHECK(set && set->n == 2);
    CHECK_EQ(set->cmds[1].x[2], 7);
    CHECK_EQ(set->cmds[1].d[0], 99);
    check_arena(c, cb, true, 256, 64);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    check_arena(c, cb, false, 512, 4);
    check_arena(c, cb, true, 256, 80);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    check_arena(c, cb, true, 256, 88);
}

TEST(nvn_command_buffer_callback_enables_are_independent)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x400;
    t_guest_fns((const uint64_t[]){ t_code(0) }, (rl_fn[]){ refill_memory }, 1);
    refill_count[0] = refill_count[1] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetMemoryCallback, cb, t_code(0), 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetMemoryCallbackData, cb, cb + 0x400, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCommandMemoryCallbackEnabled, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 0, 3), RET);
    CHECK_EQ(refill_count[0], 0);
    CHECK_EQ(refill_count[1], 1);
    check_arena(c, cb, false, 0, 0);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetControlMemoryCallbackEnabled, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCommandMemoryCallbackEnabled, cb, 1, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddControlMemory, cb, heap, 16, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 0, 3), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(refill_count[0], 1);
    CHECK_EQ(refill_count[1], 1);
    check_arena(c, cb, false, 512, 16);
    check_arena(c, cb, true, 16, 16);
}

TEST(nvn_subpixel_bias_accounts_for_sixteen_method_words)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x400;
    static const struct rl_nvn_driver driver = { .generation = 1 };
    rl_nvn_set_driver(&driver);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddControlMemory, cb, heap, 256, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 256), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetSubpixelPrecisionBias, cb, 3, 7, 0), RET);
    check_arena(c, cb, false, 256, 64);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    const nvn_cmdset *set = nvn_cmdset_of(c->x[0]);
    CHECK(set);
    CHECK_EQ(set->n, 1u);
    CHECK_EQ(set->cmds[0].x[1], 3u);
    CHECK_EQ(set->cmds[0].x[2], 7u);
    rl_nvn_set_driver(NULL);
}

TEST(nvn_command_buffer_counts_generation_specific_clear_and_compute_packets)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x400;
    static const struct rl_nvn_driver first = { .generation = 1 };
    rl_nvn_set_driver(&first);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddControlMemory, cb, heap, 256, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 128), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, heap, 15), RET);
    rl_nvn_set_driver(NULL);
    check_arena(c, cb, false, 128, 48);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferDispatchCompute, cb, 1, 1, 1), RET);
    check_arena(c, cb, false, 128, 48);
    check_arena(c, cb, true, 256, 64);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    check_arena(c, cb, true, 256, 72);
}

TEST(nvn_command_buffer_memory_used_follows_the_recording)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t cb = heap + 0x400;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 0x40), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetCommandMemoryUsed, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    for (int i = 0; i < 6; i++)
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetStencilRef, cb, 3, 0x80, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetCommandMemoryUsed, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 48);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetCommandMemoryFree, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 16);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetCommandMemoryUsed, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 48);
}

TEST(nvn_command_buffer_getters_read_the_layers_state)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t cb = heap + 0x400;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetMemoryCallback, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddControlMemory, cb, heap, 256, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetMemoryCallback, cb, 0x1234, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetMemoryCallbackData, cb, 0x5678, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetMemoryCallback, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0x1234);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetMemoryCallbackData, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0x5678);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferIsRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferIsRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 1);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferIsRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferFinalize, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferIsRecording, cb, 0, 0, 0), RL_PENDING);
}

TEST(nvn_copy_strides_are_command_buffer_state_each_copy_keeps)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t cb = heap + 0x400, region = heap + 0x600;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetCopyRowStride, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyRowStride, cb, 256, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    c->x[4] = region;
    c->x[5] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToTexture, cb, 0x1000, heap + 0x800, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyImageStride, cb, 0x4000, 0, 0), RET);
    c->x[4] = region;
    c->x[5] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToTexture, cb, 0x1000, heap + 0x800, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    const nvn_cmdset *s = nvn_cmdset_of(c->x[0]);
    CHECK(s != NULL);
    CHECK_EQ(s->n, 2);
    CHECK_EQ(s->cmds[0].x[NVN_COPY_ROW_STRIDE_ARG], 256);
    CHECK_EQ(s->cmds[0].x[NVN_COPY_IMAGE_STRIDE_ARG], 0);
    CHECK_EQ(s->cmds[1].x[NVN_COPY_IMAGE_STRIDE_ARG], 0x4000);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferGetCopyImageStride, cb, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0x4000);
}

TEST(nvn_texels_land_in_gobs)
{
    nvn_tex_desc d = { .target = 1, .format = 0x25, .width = 64, .height = 64, .levels = 1 };
    CHECK(nvn_tex_layout(&d));
    static uint8_t storage[64 * 64 * 4], in[64 * 64 * 4], out[64 * 64 * 4];
    for (unsigned i = 0; i < sizeof in; i++)
        in[i] = (uint8_t)(i * 7 + i / 251);
    nvn_region all = { 0, 0, 0, 64, 64, 1 };
    CHECK(nvn_tex_copy(&d, storage, 0, 0, &all, in, true));
    CHECK_EQ(storage[16], in[256 * 1]);
    CHECK_EQ(storage[48], in[256 * 3]);
    CHECK_EQ(storage[64], in[16]);
    CHECK_EQ(storage[64 + 16], in[256 * 1 + 16]);
    CHECK_EQ(storage[128], in[256 * 4]);
    CHECK_EQ(storage[192 + 16 * 3 + 5], in[256 * 7 + 16 + 5]);
    CHECK_EQ(storage[256], in[32]);
    CHECK_EQ(storage[256 + 64 + 128], in[256 * 4 + 48]);
    CHECK_EQ(storage[512 * 8], in[256 * 64 / 4 * 0 + 64 * 4 * 0 + 64]);
    CHECK(nvn_tex_copy(&d, storage, 0, 0, &all, out, false));
    CHECK(memcmp(in, out, sizeof in) == 0);
    nvn_region part = { 8, 4, 0, 16, 8, 1 };
    uint8_t small[16 * 8 * 4];
    CHECK(nvn_tex_copy(&d, storage, 0, 0, &part, small, false));
    CHECK_EQ(small[0], in[(4 * 64 + 8) * 4]);
    CHECK_EQ(small[16 * 4 * 7 + 4 * 15 + 3], in[(11 * 64 + 23) * 4 + 3]);
    nvn_region outside = { 60, 0, 0, 8, 1, 1 };
    CHECK(!nvn_tex_copy(&d, storage, 0, 0, &outside, small, false));
}

/** @brief A texel write that the guest VM rejects must not report a successful copy. */
TEST(nvn_texel_writeback_reports_an_out_of_range_destination)
{
    static uint8_t mem[512];
    nvn_test_guest_memory(mem, sizeof mem - 1);
    nvn_region one = { 0, 0, 0, 1, 1, 1 };
    uint8_t red[2] = { 0, 0xf8 };
    for (unsigned tiled = 0; tiled < 2; tiled++) {
        nvn_tex_desc d = { .format = 0x95, .width = 1, .height = 1, .depth = 1,
                           .block_h = tiled, .block_d = tiled, .stride = 2 };
        memset(mem, 0, sizeof mem);
        CHECK(nvn_tex_guest_copy(&d, mem, 0, 0, 0, &one, red, true));
        CHECK_EQ(mem[1], 0xf8);
        CHECK(!nvn_tex_guest_copy(&d, mem, sizeof mem - sizeof red, 0, 0, &one, red, true));
        CHECK_EQ(mem[sizeof mem - 1], 0);
    }
}

/** @brief Where the driver's viewport puts clip-space y, as a memory row: rows counted from the bottom in lower-left mode. */
static float driver_row(uint32_t origin, float rows, const float v[4], float ndc_y)
{
    float scale = origin == NVN_ORIGIN_UPPER_LEFT ? -v[3] / 2 : v[3] / 2;
    float window = ndc_y * scale + v[1] + v[3] / 2;
    return origin == NVN_ORIGIN_UPPER_LEFT ? window : rows - window;
}

/** @brief Where a host viewport (x, y, width, height) puts clip-space y, as a framebuffer row (Vulkan's rule). */
static float host_row(const float vp[4], float ndc_y) { return ndc_y * vp[3] / 2 + vp[1] + vp[3] / 2; }

TEST(nvn_viewport_matches_driver_rows)
{
    static const float views[][4] = { { 0, 0, 1920, 1080 }, { 100, 40, 300, 200 }, { 0, 600, 800, 480 } };
    for (uint32_t origin = 0; origin < 2; origin++)
        for (unsigned i = 0; i < 3; i++)
            for (float y = -1; y <= 1; y += 0.5f) {
                float vp[4];
                nvn_window_viewport(origin, 1080, views[i], vp);
                CHECK_EQ((int64_t)(host_row(vp, y) * 4), (int64_t)(driver_row(origin, 1080, views[i], y) * 4));
            }
    float full[4];
    nvn_window_viewport(NVN_ORIGIN_UPPER_LEFT, 1080, views[0], full);
    CHECK_EQ((int64_t)host_row(full, 1), 0);
    CHECK_EQ((int64_t)host_row(full, -1), 1080);
    CHECK_EQ(nvn_window_top(NVN_ORIGIN_UPPER_LEFT, 1080, 40, 200), 40);
    CHECK_EQ(nvn_window_top(NVN_ORIGIN_LOWER_LEFT, 1080, 40, 200), 840);
}

static void put_le(uint8_t *p, uint64_t v, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static int rm_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

/** One module of three words, stored as a zstd frame with one raw block. */
static const uint32_t table_words[3] = { 0x07230203u, 0x00010600u, 0xdeadbeefu };

static void table_key(char key[65])
{
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0xa0 + i);
}

/** Writes dir/table.rlspv with one translation, keyed by table_key. */
static bool write_table(const char *dir)
{
    uint8_t frame[4 + 2 + 3 + sizeof table_words] = { 0x28, 0xb5, 0x2f, 0xfd, 0x20, sizeof table_words };
    put_le(frame + 6, (sizeof table_words << 3) | 1, 3);
    memcpy(frame + 9, table_words, sizeof table_words);
    uint8_t table[12 + 48 + sizeof frame + 4];
    memset(table, 0, sizeof table);
    memcpy(table, "RLSPV002", 8);
    put_le(table + 8, 1, 4);
    for (int i = 0; i < 32; i++)
        table[12 + i] = (uint8_t)(0xa0 + i);
    put_le(table + 44, 60, 8);
    put_le(table + 52, sizeof frame, 4);
    put_le(table + 56, 3, 4);
    memcpy(table + 60, frame, sizeof frame);
    char path[PATH_MAX + 16];
    snprintf(path, sizeof path, "%s/table.rlspv", dir);
    FILE *f = fopen(path, "wb");
    if (!f)
        return false;
    bool ok = fwrite(table, 1, sizeof table, f) == sizeof table;
    return fclose(f) == 0 && ok;
}

static bool make_scratch(char dir[PATH_MAX])
{
    const char *base = getenv("TMPDIR");
    int size = snprintf(dir, PATH_MAX, "%s/relift-rlspv-XXXXXX", base && *base ? base : "/tmp");
    return size >= 0 && size < PATH_MAX && mkdtemp(dir) != NULL;
}

TEST(nvn_reads_compressed_translation_table)
{
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    CHECK(write_table(dir));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    char key[65];
    table_key(key);
    size_t n = 0;
    uint32_t *got = nvn_shader_spirv(key, &n);
    CHECK(got != NULL);
    CHECK_EQ(n, 3);
    CHECK(got && memcmp(got, table_words, sizeof table_words) == 0);
    free(got);
    key[0] = 'b';
    CHECK(nvn_shader_spirv(key, &n) == NULL);
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

/** @brief Interface records in the test table: more than the 48 a program could hold before. */
#define IFACE_RECS 60u

/** Writes dir/table.rlspi with one program of IFACE_RECS records, keyed by table_key; record i holds i to i + 3. */
static bool write_iface_table(const char *dir)
{
    size_t len = 12 + 40 + 16 * IFACE_RECS;
    uint8_t *t = calloc(1, len);
    if (!t)
        return false;
    memcpy(t, "RLSPI006", 8);
    put_le(t + 8, 1, 4);
    for (int i = 0; i < 32; i++)
        t[12 + i] = (uint8_t)(0xa0 + i);
    put_le(t + 44, 0, 4);
    put_le(t + 48, IFACE_RECS, 4);
    for (uint32_t i = 0; i < IFACE_RECS; i++)
        for (uint32_t w = 0; w < 4; w++)
            put_le(t + 52 + 16 * i + 4 * w, i + w, 4);
    char path[PATH_MAX + 16];
    snprintf(path, sizeof path, "%s/table.rlspi", dir);
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite(t, 1, len, f) == len;
    free(t);
    return f && fclose(f) == 0 && ok;
}

/** Child of nvn_iface_keeps_every_record: the shader tables are read once per process. */
static int iface_child(const char *dir)
{
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    char key[65];
    table_key(key);
    if (nvn_shader_iface(key, NULL, 0) != IFACE_RECS)
        return 1;
    nvn_iface_rec recs[IFACE_RECS + 1];
    memset(recs, 0xff, sizeof recs);
    if (nvn_shader_iface(key, recs, IFACE_RECS) != IFACE_RECS)
        return 2;
    for (uint32_t i = 0; i < IFACE_RECS; i++)
        if (recs[i].kind != i || recs[i].bank != i + 1 || recs[i].offset != i + 2 || recs[i].spec != i + 3)
            return 3;
    if (recs[IFACE_RECS].kind != 0xffffffffu)
        return 4;
    if (nvn_shader_iface(key, recs, 10) != IFACE_RECS)
        return 5;
    return 0;
}

TEST(nvn_kernel_names_match_beyond_the_hash)
{
    char dir[PATH_MAX], path[PATH_MAX + 16];
    CHECK(make_scratch(dir));
    snprintf(path, sizeof path, "%s/table.rlspi", dir);
    const char *long_name = "synthetic_kernel_long_name";
    const char *names[] = { "costarring", "liquid", "costarring", "synthetic_kernel_long_xame", long_name };
    const char *hash_names[] = { "costarring", "liquid", "costarring", long_name, long_name };
    uint8_t t[12 + 5 * 40 + 14 * 16] = "RLSPI006";
    put_le(t + 8, 5, 4);
    size_t first = 0;
    for (unsigned i = 0; i < 5; ++i) {
        const size_t len = strlen(names[i]);
        const size_t chunks = (len + 11) / 12;
        uint8_t *entry = t + 12 + i * 40;
        entry[0] = (uint8_t)(1 + i);
        put_le(entry + 32, first, 4);
        put_le(entry + 36, 1 + chunks, 4);
        uint8_t *r = t + 12 + 5 * 40 + first * 16;
        put_le(r, NVN_IFACE_KERNEL_NAME, 4);
        put_le(r + 4, nvn_kernel_name_hash(hash_names[i]), 4);
        put_le(r + 8, len, 4);
        put_le(r + 12, 1, 4);
        for (size_t k = 0; k < chunks; ++k) {
            size_t left = len - k * 12;
            uint8_t *part = r + (k + 1) * 16;
            put_le(part, NVN_IFACE_KERNEL_BYTES, 4);
            memcpy(part + 4, names[i] + k * 12, left < 12 ? left : 12);
        }
        first += 1 + chunks;
    }
    CHECK_EQ(sizeof t, 12 + 5 * 40 + first * 16);
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(t, 1, sizeof t, f) == sizeof t && fclose(f) == 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        setenv("RELIFT_NVN_TABLES", dir, 1);
        nvn_shader_tables_reopen();
        char key[65];
        if (!nvn_shader_find_kernel("liquid", key) || strncmp(key, "02", 2))
            _exit(1);
        if (nvn_shader_find_kernel("costarring", key))
            _exit(2);
        if (!nvn_shader_find_kernel(long_name, key) || strncmp(key, "05", 2))
            _exit(3);
        _exit(0);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_iface_keeps_every_record)
{
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    CHECK(write_iface_table(dir));
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0)
        _exit(iface_child(dir));
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

/**
 * The child of nvn_shader_tables_follow_the_executable: it runs from a copy of the test program and says whether
 * the table beside that copy is found (RL_SHADER_EXPECT=found) or not (missing). Without the variable it is a test
 * that passes.
 */
TEST(nvn_shader_tables_child)
{
    const char *want = getenv("RL_SHADER_EXPECT");
    if (!T_PREREQUISITE("RL_SHADER_EXPECT is set", want != NULL))
        return;
    /* This child alone exercises the executable-relative default. The general
     * constructor always scrubs inherited paths, even on re-exec. */
    CHECK_EQ(unsetenv("RELIFT_NVN_SHADERS"), 0);
    CHECK_EQ(unsetenv("RELIFT_NVN_TABLES"), 0);
    char key[65];
    table_key(key);
    size_t n = 0;
    uint32_t *got = nvn_shader_spirv(key, &n);
    if (!strcmp(want, "found")) {
        CHECK(got != NULL);
        CHECK_EQ(n, 3);
        CHECK(got && memcmp(got, table_words, sizeof table_words) == 0);
    } else {
        CHECK(got == NULL);
    }
    free(got);
}

static bool copy_file(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb"), *out = fopen(to, "wb");
    bool ok = in && out;
    char buf[1 << 16];
    size_t got;
    while (ok && (got = fread(buf, 1, sizeof buf, in)) > 0)
        ok = fwrite(buf, 1, got, out) == got;
    if (in)
        fclose(in);
    if (out)
        ok = fclose(out) == 0 && ok;
    return ok && chmod(to, 0755) == 0;
}

/** Runs the copy of the test program at exe from the folder cwd and tells whether its child test passed. */
static bool run_copy(const char *exe, const char *cwd, const char *expect)
{
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0)
        return false;
    if (pid == 0) {
        unsetenv("RELIFT_NVN_SHADERS");
        unsetenv("RELIFT_NVN_TABLES");
        setenv("RELIFT_TEST_ONE", "nvn_shader_tables_child", 1);
        setenv("RL_SHADER_EXPECT", expect, 1);
        if (chdir(cwd) != 0)
            _exit(125);
        char *argv[] = { (char *)exe, NULL };
        execv(exe, argv);
        _exit(126);
    }
    int st = 0;
    return waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

TEST(nvn_shader_tables_follow_the_executable)
{
    char root[PATH_MAX], built[PATH_MAX + 32], moved[PATH_MAX + 32], elsewhere[PATH_MAX + 32], from[PATH_MAX], exe[PATH_MAX + 64];
    char shaders[PATH_MAX + 64], bare[PATH_MAX + 32];
    CHECK(make_scratch(root));
    CHECK(rl_exe_self(from, sizeof from));
    snprintf(built, sizeof built, "%s/built", root);
    snprintf(moved, sizeof moved, "%s/moved", root);
    snprintf(elsewhere, sizeof elsewhere, "%s/elsewhere", root);
    snprintf(bare, sizeof bare, "%s/bare", root);
    snprintf(shaders, sizeof shaders, "%s/shaders", built);
    CHECK(mkdir(built, 0755) == 0 && mkdir(shaders, 0755) == 0 && mkdir(elsewhere, 0755) == 0 && mkdir(bare, 0755) == 0);
    CHECK(write_table(shaders));
    snprintf(exe, sizeof exe, "%s/game", built);
    CHECK(copy_file(from, exe));
    CHECK(run_copy(exe, elsewhere, "found"));
    CHECK(rename(built, moved) == 0);
    snprintf(exe, sizeof exe, "%s/game", moved);
    {
        struct stat st;
        CHECK(stat(built, &st) != 0);
    }
    CHECK(run_copy(exe, elsewhere, "found"));
    snprintf(exe, sizeof exe, "%s/game", bare);
    CHECK(copy_file(from, exe));
    CHECK(run_copy(exe, moved, "missing"));
    nftw(root, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

#if defined(__linux__) && !defined(__ANDROID__)
static void legacy_shader_cache(const char *home, const char *device)
{
    const char *legacy = nvn_shader_table_dir();
    char dir[PATH_MAX], path[PATH_MAX + 64], key[65];
    char expected[PATH_MAX], writable[PATH_MAX];
    CHECK(snprintf(path, sizeof path, "%s/install/shaders", home) < (int)sizeof path);
    CHECK(realpath(path, expected));
    CHECK(realpath(legacy, dir));
    CHECK(realpath(nvn_shader_dir(), writable));
    CHECK(!strcmp(dir, expected) && strcmp(dir, writable));
    for (int i = 0; i < 32; i++)
        snprintf(key + 2 * i, 3, "%02x", 0xa0 + i);
    const char *stamp = "0123456789abcdef";
#ifdef RL_NVN_XLATE
    stamp = rlx_stamp();
#endif
    rl_nvn_set_table_stamp(stamp);
    for (int i = 0; i < 2; i++) {
        snprintf(dir, sizeof dir, "%s/%s", legacy, i ? "tables" : "added");
        CHECK(!mkdir(dir, 0755));
        if (!i) {
            snprintf(dir, sizeof dir, "%s/added/%s", legacy, key);
            CHECK(!mkdir(dir, 0755));
        }
        CHECK(write_table(dir) && write_iface_table(dir));
        snprintf(path, sizeof path, "%s/table.stamp", dir);
        FILE *f = fopen(path, "w");
        CHECK(f && fprintf(f, "%s\n", stamp) > 0 && !fclose(f));
        snprintf(path, sizeof path, "%s/table.device", dir);
        CHECK(copy_file(device, path));
    }
    t_legacy_pipeline_cache(legacy);
    nvn_xlate_added_reset();
    CHECK(nvn_shader_added_has(key));
#ifdef RL_NVN_XLATE
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(!strcmp(nvn_shader_table_dir(), dir));
#endif
}

#if defined(RL_DEBUG_STUB)
static void mesh_gate_message(void *user, const char *tag, const char *message)
{
    if (!strcmp(tag, "nvn") && strstr(message, "mesh shaders off: RADV Mesa 26.3.1-arch1.1"))
        *(bool *)user = true;
}
#endif

TEST(nvn_device_json_child)
{
    const char *home = getenv("RL_TEST_SHADER_HOME");
    if (!T_PREREQUISITE("RL_TEST_SHADER_HOME is set for the child fixture", home != NULL))
        return;
    const char *mode = getenv("RL_TEST_SHADER_MODE");
    CHECK(mode != NULL);
    CHECK_EQ(setenv("HOME", home, 1), 0);
    CHECK_EQ(unsetenv("XDG_DATA_HOME"), 0);
    CHECK_EQ(unsetenv("RELIFT_NVN_SHADERS"), 0);
    CHECK_EQ(unsetenv("RELIFT_NVN_TABLES"), 0);
    char *args[] = { "/games/unnamed", NULL };
    if (strcmp(mode, "no-id"))
        rl_settings_set_game("shader-test");
    CHECK_EQ(rl_settings_args(1, args), 0);
    char root[PATH_MAX], path[PATH_MAX];
    if (!strcmp(mode, "no-id")) {
        CHECK(rl_settings_game() && !strcmp(rl_settings_game(), "unnamed"));
        CHECK(snprintf(root, sizeof root, "%s/.local/share/relift/switch/shaders", home) < (int)sizeof root);
    } else if (!strcmp(mode, "home") || !strcmp(mode, "legacy")) {
        CHECK(snprintf(root, sizeof root, "%s/.local/share/relift/shader-test/shaders", home) < (int)sizeof root);
    } else if (!strcmp(mode, "xdg")) {
        CHECK(snprintf(root, sizeof root, "%s/xdg", home) < (int)sizeof root);
        CHECK_EQ(setenv("XDG_DATA_HOME", root, 1), 0);
        CHECK(snprintf(root, sizeof root, "%s/xdg/relift/shader-test/shaders", home) < (int)sizeof root);
    } else {
        CHECK(snprintf(root, sizeof root, "%s/override", home) < (int)sizeof root);
        CHECK_EQ(setenv("RELIFT_NVN_SHADERS", root, 1), 0);
    }
    bool gated = !strcmp(mode, "mesh-gated"), fixed = !strcmp(mode, "mesh-fixed");
#if defined(RL_DEBUG_STUB)
    bool warned = false;
#endif
    if (gated || fixed) {
        nvn_vk_test_driver(3, (26u << 22) | (3u << 12) | (gated ? 1u : 2u),
                           gated ? "Mesa 26.3.1-arch1.1" : "Mesa 26.3.2-arch1.1");
#if defined(RL_DEBUG_STUB)
        rl_log_tee(mesh_gate_message, &warned);
#endif
    }
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    CHECK(snprintf(path, sizeof path, "%s/device.json", root) < (int)sizeof path);
    CHECK(access(path, R_OK) == 0);
    if (gated || fixed) {
#if defined(RL_DEBUG_STUB)
        rl_log_tee(NULL, NULL);
#endif
        const rlvk_dev *dev = rl_vkdev();
        CHECK(dev != NULL);
        bool enabled = false;
        for (uint32_t i = 0; i < dev->ndevice_exts; i++)
            enabled |= !strcmp(dev->device_exts[i], "VK_EXT_mesh_shader");
        if (gated || strstr(dev->name, "llvmpipe")) {
            CHECK_EQ(enabled, fixed);
            CHECK_EQ(nvn_vk_mesh_native(), fixed);
        }
#if defined(RL_DEBUG_STUB)
        CHECK_EQ(warned, gated);
#endif
        FILE *f = fopen(path, "rb");
        CHECK(f != NULL);
        char *json = calloc(1, 1 << 20);
        CHECK(json && fread(json, 1, (1 << 20) - 1, f) && feof(f));
        fclose(f);
        CHECK(strstr(json, "VkPhysicalDeviceVulkan12Properties") != NULL);
        CHECK_EQ(strstr(json, "VK_EXT_mesh_shader") != NULL, nvn_vk_mesh_native());
        CHECK_EQ(strstr(json, "VkPhysicalDeviceMeshShaderFeaturesEXT") != NULL, nvn_vk_mesh_native());
        CHECK_EQ(strstr(json, "VkPhysicalDeviceMeshShaderPropertiesEXT") != NULL, nvn_vk_mesh_native());
        if (gated) {
            CHECK(!strstr(json, "VK_SHADER_STAGE_TASK_BIT_EXT"));
            CHECK(!strstr(json, "VK_SHADER_STAGE_MESH_BIT_EXT"));
        }
        free(json);
    }
    if (!strcmp(mode, "legacy"))
        legacy_shader_cache(home, path);
}

static void device_json_from_readonly_install(const char *mode)
{
    char root[PATH_MAX], install[PATH_MAX + 16], exe[PATH_MAX + 32], from[PATH_MAX];
    char legacy[PATH_MAX + 48], cwd_output[PATH_MAX + 32];
    CHECK(make_scratch(root));
    snprintf(install, sizeof install, "%s/install", root);
    snprintf(exe, sizeof exe, "%s/game", install);
    snprintf(legacy, sizeof legacy, "%s/shaders/device.json", install);
    snprintf(cwd_output, sizeof cwd_output, "%s/shaders/device.json", root);
    char shaders[PATH_MAX + 32];
    snprintf(shaders, sizeof shaders, "%s/shaders", install);
    bool ok = rl_exe_self(from, sizeof from) && mkdir(install, 0755) == 0 && copy_file(from, exe) &&
              (strcmp(mode, "legacy") || mkdir(shaders, 0755) == 0) && chmod(install, 0555) == 0;
    int st = -1;
    if (ok) {
        fflush(NULL);
        pid_t pid = fork();
        if (pid == 0) {
            unsetenv("RELIFT_NVN_SHADERS");
            unsetenv("RELIFT_NVN_TABLES");
            setenv("RL_TEST_SHADER_HOME", root, 1);
            setenv("RL_TEST_SHADER_MODE", mode, 1);
            setenv("RELIFT_TEST_ONE", "nvn_device_json_child", 1);
            if (chdir(root) != 0)
                _exit(125);
            char *argv[] = { exe, NULL };
            execv(exe, argv);
            _exit(126);
        }
        if (pid < 0 || waitpid(pid, &st, 0) != pid)
            st = -1;
        ok = access(legacy, F_OK) != 0 && access(cwd_output, F_OK) != 0;
    }
    chmod(install, 0755);
    nftw(root, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
    CHECK(ok);
    T_CHECK_CHILD(st, "read-only shader cache fixture");
}

TEST(nvn_device_json_radv_mesh_gate) { device_json_from_readonly_install("mesh-gated"); }
TEST(nvn_device_json_radv_mesh_fixed) { device_json_from_readonly_install("mesh-fixed"); }

TEST(nvn_direct_launch_reads_legacy_shader_caches)
{
    device_json_from_readonly_install("legacy");
}

TEST(nvn_device_json_defaults_to_user_data)
{
    device_json_from_readonly_install("home");
}

TEST(nvn_device_json_ignores_argv_game_id)
{
    device_json_from_readonly_install("no-id");
}

TEST(nvn_device_json_prefers_xdg_data)
{
    device_json_from_readonly_install("xdg");
}

TEST(nvn_device_json_honors_shader_override)
{
    device_json_from_readonly_install("override");
}

#if defined(RL_DEBUG_STUB)
static void count_device_json_failure(void *user, const char *tag, const char *msg)
{
    if (!strcmp(tag, "nvn") && strstr(msg, "cannot write") && strstr(msg, "device.json"))
        ++*(unsigned *)user;
}
#endif

TEST(nvn_device_json_write_failure_preserves_probes)
{
    char dir[PATH_MAX], blocked[PATH_MAX + 16], good[PATH_MAX + 16];
    CHECK(make_scratch(dir));
    int blocked_len = snprintf(blocked, sizeof blocked, "%s/not-a-dir", dir);
    int good_len = snprintf(good, sizeof good, "%s/writable", dir);
    CHECK(blocked_len >= 0 && (size_t)blocked_len < sizeof blocked);
    CHECK(good_len >= 0 && (size_t)good_len < sizeof good);
    FILE *f = fopen(blocked, "wb");
    CHECK(f != NULL && fclose(f) == 0);
    int fd[2];
    CHECK(pipe(fd) == 0);
    struct {
        nvn_probes probes;
        unsigned failures;
        bool ready;
    } bad = { 0 };
    CHECK_EQ(fflush(NULL), 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        if (close(fd[0]) != 0 || setenv("RELIFT_NVN_SHADERS", blocked, 1) != 0)
            _exit(1);
#if defined(RL_DEBUG_STUB)
        rl_log_tee(count_device_json_failure, &bad.failures);
#endif
        bad.ready = nvn_vk_probes(&bad.probes);
        _exit(write(fd[1], &bad, sizeof bad) == sizeof bad ? 0 : 1);
    }
    CHECK_EQ(close(fd[1]), 0);
    ssize_t n = read(fd[0], &bad, sizeof bad);
    CHECK_EQ(close(fd[0]), 0);
    int st;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK_EQ(n, sizeof bad);
    CHECK_EQ(setenv("RELIFT_NVN_SHADERS", good, 1), 0);
    nvn_probes expected;
    int probe_status = nvn_vk_probe_status(&expected);
    CHECK_EQ(nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS), 0);
    if (!T_NEED_VK(probe_status))
        return;
    CHECK(bad.ready);
#if defined(RL_DEBUG_STUB)
    CHECK_EQ(bad.failures, 1);
#endif
    CHECK_EQ(bad.probes.denorm_mul_fix, expected.denorm_mul_fix);
    CHECK_EQ(bad.probes.denorm32, expected.denorm32);
    CHECK_EQ(bad.probes.canonical_nan32, expected.canonical_nan32);
    CHECK_EQ(bad.probes.glsl_fma32, expected.glsl_fma32);
    CHECK_EQ(bad.probes.exact_f16, expected.exact_f16);
    CHECK_EQ(bad.probes.hmma_coop, expected.hmma_coop);
    CHECK_EQ(bad.probes.denorm_add_flush, expected.denorm_add_flush);
    CHECK_EQ(bad.probes.denorm_preserve_mode32, expected.denorm_preserve_mode32);
    CHECK_EQ(bad.probes.denorm_flush_mode32, expected.denorm_flush_mode32);
}
#endif

TEST(nvn_presents_count_guest_frames)
{
    uint64_t f0 = vi_guest_frames();
    nvn_frame_presented(1);
    nvn_frame_presented(2);
    CHECK_EQ(vi_guest_frames(), f0 + 2);
}

TEST(nvn_presents_show_the_window_crop)
{
    uint32_t r[4];
    static const int32_t none[4] = { 0, 0, 0, 0 };
    CHECK(nvn_crop_rect(none, 3840, 2160, r));
    CHECK(r[0] == 0 && r[1] == 0 && r[2] == 3840 && r[3] == 2160);
    static const int32_t hd[4] = { 0, 0, 1920, 1080 };
    CHECK(nvn_crop_rect(hd, 3840, 2160, r));
    CHECK(r[0] == 0 && r[1] == 0 && r[2] == 1920 && r[3] == 1080);
    static const int32_t past[4] = { -8, 100, 4000, 3000 };
    CHECK(nvn_crop_rect(past, 3840, 2160, r));
    CHECK(r[0] == 0 && r[1] == 100 && r[2] == 3840 && r[3] == 2060);
    static const int32_t outside[4] = { 3840, 0, 16, 16 };
    CHECK(!nvn_crop_rect(outside, 3840, 2160, r));
}

static nvn_tex_desc sample_texture(void)
{
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 64, .height = 32, .depth = 1, .levels = 3, .samples = 0,
                       .flags = 0, .swizzle = { 4, 3, 2, 1 }, .ds_mode = 2, .pool = 0x1000, .offset = 0x200 };
    return d;
}

TEST(nvn_sparse_layout_requires_all_four_words)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t tex = t_heap(c, 0x200000), out = tex + 0x800;
    nvn_tex_desc d = sample_texture(); /* non-sparse: four zero words */
    CHECK(nvn_texture_record(tex, &d, NULL));
    memset(t_mem() + out, 0xaa, 24);
    uint64_t saved = hos.vm.size;
    hos.vm.size = out + 8;
    uint64_t rc = call(c, nvnh_nvnTextureGetSparseTileLayout, tex, out, 0, 0);
    hos.vm.size = saved;
    CHECK_EQ(rc, RET);
    CHECK_EQ(rl_ld64(t_mem(), out), UINT64_C(0xaaaaaaaaaaaaaaaa));
    CHECK_EQ(call(c, nvnh_nvnTextureGetSparseTileLayout, tex, out, 0, 0), RET);
    CHECK_EQ(rl_ld64(t_mem(), out), 0u);
    CHECK_EQ(rl_ld64(t_mem(), out + 8), 0u);
    CHECK_EQ(rl_ld64(t_mem(), out + 16), UINT64_C(0xaaaaaaaaaaaaaaaa));
}

TEST(nvn_texture_getters_answer_from_the_builders_values)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t tex = heap + 0x400, out = heap + 0x800;
    nvn_tex_desc d = sample_texture();
    CHECK(nvn_texture_record(tex, &d, NULL));
    c->x[4] = out + 12;
    c->x[0] = tex;
    c->x[1] = out;
    c->x[2] = out + 4;
    c->x[3] = out + 8;
    c->x[30] = RET;
    CHECK_EQ(nvnh_nvnTextureGetSwizzle(c, t_mem()), RET);
    for (uint32_t i = 0; i < 4; i++)
        CHECK_EQ(rl_ld32(t_mem(), out + 4 * i), 4 - i);
    CHECK_EQ(call(c, nvnh_nvnTextureGetDepthStencilMode, tex, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 2);
    CHECK_EQ(call(c, nvnh_nvnTextureGetDepthStencilMode, tex + 8, 0, 0, 0), RL_PENDING);
}

TEST(nvn_texture_compare_follows_the_values_a_texture_was_built_from)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t a = heap + 0x400, b = heap + 0x500, e = heap + 0x600;
    nvn_tex_desc d = sample_texture();
    CHECK(nvn_texture_record(a, &d, NULL));
    CHECK(nvn_texture_record(b, &d, NULL));
    CHECK_EQ(call(c, nvnh_nvnTextureCompare, a, b, 0, 0), RET);
    CHECK_EQ(c->x[0], 1);
    d.offset += 0x100;
    CHECK(nvn_texture_record(e, &d, NULL));
    CHECK_EQ(call(c, nvnh_nvnTextureCompare, a, e, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    d = sample_texture();
    d.swizzle[3] = 5;
    CHECK(nvn_texture_record(e, &d, NULL));
    CHECK_EQ(call(c, nvnh_nvnTextureCompare, a, e, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    d = sample_texture();
    d.stride = 4096;
    CHECK(nvn_texture_record(e, &d, NULL));
    CHECK_EQ(call(c, nvnh_nvnTextureCompare, a, e, 0, 0), RET);
    CHECK_EQ(c->x[0], 1);
    d.flags = 16;
    CHECK(nvn_texture_record(e, &d, NULL));
    CHECK_EQ(call(c, nvnh_nvnTextureCompare, a, e, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
}

TEST(nvn_texture_storage_class_needs_the_builder_it_was_made_from)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    nvn_tex_desc d = sample_texture();
    rl_nvn_set_layout(NULL);
    CHECK(nvn_texture_record(heap + 0x400, &d, NULL));
    CHECK_EQ(call(c, nvnh_nvnTextureGetStorageClass, heap + 0x400, 0, 0, 0), RL_PENDING);
}

TEST(nvn_texture_storage_class_needs_the_drivers_layout_too)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    nvn_tex_desc d = sample_texture();
    uint8_t builder[NVN_TEXTURE_BUILDER_BYTES] = { 0 };
    rl_nvn_set_layout(NULL);
    CHECK(nvn_texture_record(heap + 0x400, &d, builder));
    c->sp = heap + 0x100000;
    CHECK_EQ(call(c, nvnh_nvnTextureGetStorageClass, heap + 0x400, 0, 0, 0), RL_PENDING);
}

TEST(nvn_zcull_texture_query_stays_with_the_driver_only_on_driver_initialized_textures)
{
    CHECK(nvn_driver_index("nvnTextureGetZCullStorageSize") >= 0);
    CHECK(nvn_driver_reads_texture("nvnTextureGetZCullStorageSize"));
}

TEST(nvn_zcull_storage_size_needs_the_drivers_layout)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    rl_nvn_set_layout(NULL);
    CHECK_EQ(call(c, nvnh_nvnTextureBuilderGetZCullStorageSize, heap, 0, 0, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
}

TEST(nvn_storage_class_needs_the_drivers_layout)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    rl_nvn_set_layout(NULL);
    CHECK_EQ(call(c, nvnh_nvnTextureBuilderGetStorageClass, heap, 0, 0, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
}

TEST(nvn_device_integers_come_from_the_drivers_table)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    static const int32_t ints[] = { 231, 40, 0, 7 };
    static const uint8_t device[] = { 0, 0, 1, 0 };
    static const struct rl_nvn_layout l = { .nints = 4, .ints = ints, .int_device = device };
    rl_nvn_set_layout(&l);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetInteger, heap, 1, heap + 0x100, 0), RET);
    CHECK_EQ(rl_ld32(t_mem(), heap + 0x100), 40);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetInteger, heap, 2, heap + 0x100, 0), RET);
    CHECK_EQ(rl_ld32(t_mem(), heap + 0x100), 14);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetInteger, heap, 4, heap + 0x100, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    rl_nvn_set_layout(NULL);
}

static void map_req(uint64_t r, uint64_t phys, uint64_t poff, uint64_t voff, uint64_t size, uint32_t cls)
{
    rl_st64(t_mem(), r, phys);
    rl_st64(t_mem(), r + 8, poff);
    rl_st64(t_mem(), r + 16, voff);
    rl_st64(t_mem(), r + 24, size);
    rl_st32(t_mem(), r + 32, cls);
}

TEST(nvn_physical_finalize_detaches_virtual_mirror_aliases)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    nvn_mirror_keep_force(0);
    uint64_t heap = t_heap(c, 0x200000);
    static const int32_t ints[] = { 7, 0x10000 };
    static const uint8_t device[] = { 0, 0 };
    static const struct rl_nvn_field fields[] = { { 0 } };
    static const struct rl_nvn_layout l = { .nints = 2, .ints = ints, .int_device = device, .pool_page_info = 1,
                                            .pool_fields = fields, .pool_gpu = 0x30 };
    rl_nvn_set_layout(&l);
    uint64_t phys = heap, virt = heap + 0x100, req = heap + 0x400, storage = heap + 0x100000;
    CHECK(nvn_pool_make(phys, storage, 0x80000, 0x18c));
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    CHECK(nvn_pool_gpu(phys) != storage);
    map_req(req, phys, 0x10000, 0, 0x20000, 0x100);
    for (unsigned i = 0; i < 3; i++) {
        uint64_t alias = virt + i * 0x100;
        CHECK(nvn_pool_make(alias, 0, 0x20000, 0x2a1));
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, alias, 1, req, 0), RET);
        CHECK_EQ(c->x[0], 1);
        CHECK_EQ(rl_ld64(t_mem(), alias + 0x30), nvn_pool_gpu(phys) + 0x10000);
    }
    uint64_t gpu = nvn_pool_gpu(virt);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, virt + 0x100, 0, 0, 0), RET);
    CHECK(nvn_gpu_mapped(gpu, 0x20000));
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, phys, 0, 0, 0), RET);
    CHECK(!nvn_gpu_mapped(gpu, 1));
    for (unsigned i = 0; i < 3; i += 2) {
        uint64_t alias = virt + i * 0x100;
        CHECK_EQ(nvn_pool_gpu(alias), 0);
        CHECK_EQ(nvn_pool_memory(alias, NULL), 0);
        CHECK_EQ(rl_ld64(t_mem(), alias + 0x30), 0);
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, alias, 0, 0, 0), RET);
    }
    rl_nvn_set_layout(NULL);
}

TEST(nvn_virtual_pools_reach_the_mapped_pages_through_an_import_of_their_own)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    static const int32_t ints[] = { 7, 0x10000 };
    static const uint8_t device[] = { 0, 0 };
    static const struct rl_nvn_layout l = { .nints = 2, .ints = ints, .int_device = device, .pool_page_info = 1 };
    rl_nvn_set_layout(&l);
    uint64_t phys = heap, virt = heap + 0x100, req = heap + 0x400, storage = heap + 0x100000;
    CHECK(nvn_pool_make(phys, storage, 0x80000, 0x18c));
    CHECK(nvn_pool_make(virt, 0, 0x40000, 0x2a1));
    map_req(req, phys, 0x10000, 0, 0x10000, 0x100);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, phys, 1, req, 0), RET);
    CHECK_EQ(c->x[0], 0);
    map_req(req, phys, 0x10000, 0, 0x10000, 0x100);
    map_req(req + 0x28, phys, 0x20000, 0x10000, 0x20000, 0x108);
    map_req(req + 0x50, 0, 0, 0x30000, 0x10000, 0);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, virt, 3, req, 0), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(nvn_pool_gpu(virt), 0);
    map_req(req + 0x50, phys, 0x40000, 0x30000, 0x10000, 0);
    uint64_t phys_gpu = nvn_pool_gpu(phys);
    if (phys_gpu == storage) {
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, virt, 3, req, 0), RL_PENDING);
        CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
        rl_nvn_set_layout(NULL);
        if (!T_NEED_VK(test_device_probe()))
            return;
        CHECK(phys_gpu != storage);
    }
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, virt, 3, req, 0), RET);
    CHECK_EQ(c->x[0], 1);
    uint64_t size = 0, gpu = nvn_pool_gpu(virt);
    CHECK_EQ(nvn_pool_memory(virt, &size), storage + 0x10000);
    CHECK_EQ(size, 0x40000);
    CHECK(gpu + 0x40000 <= phys_gpu || gpu >= phys_gpu + 0x80000 || gpu == phys_gpu + 0x10000);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x20), storage + 0x10020);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x3fff0), storage + 0x4fff0);
    CHECK_EQ(nvn_gpu_guest(phys_gpu + 0x8), storage + 0x8);
    CHECK_EQ(nvn_gpu_guest(phys_gpu + 0x60000), storage + 0x60000);
    map_req(req, phys, 0, 0, 0x10000, 0x100);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, virt, 1, req, 0), RET);
    CHECK_EQ(c->x[0], 1);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x20), storage + 0x20);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x10020), storage + 0x20020);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, virt, 0, 0, 0), RET);
    CHECK_EQ(nvn_gpu_guest(phys_gpu + 0x20020), storage + 0x20020);
    rl_nvn_set_layout(NULL);
}

static bool has_span(uint64_t gpu, uint64_t size, uint64_t memory)
{
    nvn_span v[512];
    uint32_t n = 0;
    (void)nvn_pool_spans(v, 512, &n);
    for (uint32_t i = 0; i < n && i < 512; i++)
        if (v[i].gpu == gpu && v[i].size == size && v[i].memory == memory)
            return true;
    return false;
}

TEST(nvn_virtual_map_validates_the_entire_batch_and_detaches_on_physical_finalize)
{
    rl_ctx *c = t_boot(NULL);
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    uint64_t heap = t_heap(c, 0x400000);
    static const int32_t ints[] = { 7, 0x10000 };
    static const uint8_t device[] = { 0, 0 };
    static const struct rl_nvn_layout l = { .nints = 2, .ints = ints, .int_device = device, .pool_page_info = 1 };
    rl_nvn_set_layout(&l);
    uint64_t pa = heap, virt = heap + 0x200, req = heap + 0x400, sa = heap + 0x100000;
    CHECK(nvn_pool_make(pa, sa, 0x80000, 0x18c));
    CHECK(nvn_pool_make(virt, 0, 0x40000, 0x2a1));
    map_req(req, pa, 0x10000, 0, 0x40000, 0x100);
    map_req(req + 0x28, pa, 0, 1, 0x10000, 0x100);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, virt, 2, req, 0), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(nvn_pool_gpu(virt), 0);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, virt, -1, req, 0), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, virt, 1, UINT64_MAX - 8, 0), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, virt, 1, req, 0), RET);
    CHECK_EQ(c->x[0], 1);
    CHECK(nvn_pool_gpu(virt));
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pa, 0, 0, 0), RET);
    CHECK_EQ(nvn_pool_gpu(virt), 0);
    CHECK_EQ(nvn_pool_memory(virt, NULL), 0);
    nvn_tex_desc d = { .pool = virt, .offset = 32, .size = 16 };
    CHECK_EQ(nvn_tex_storage(&d), 0);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, virt, 0, 0, 0), RET);
    rl_nvn_set_layout(NULL);
}

TEST(nvn_virtual_pools_remap_pages_across_pools_and_unmap)
{
    rl_ctx *c = t_boot(NULL);
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    uint64_t heap = t_heap(c, 0x400000);
    static const int32_t ints[] = { 7, 0x10000 };
    static const uint8_t device[] = { 0, 0 };
    static const struct rl_nvn_layout l = { .nints = 2, .ints = ints, .int_device = device, .pool_page_info = 1 };
    rl_nvn_set_layout(&l);
    uint64_t pa = heap, pb = heap + 0x100, virt = heap + 0x200, req = heap + 0x400;
    uint64_t sa = heap + 0x100000, sb = heap + 0x200000;
    CHECK(nvn_pool_make(pa, sa, 0x80000, 0x18c));
    CHECK(nvn_pool_make(pb, sb, 0x80000, 0x18c));
    CHECK(nvn_pool_make(virt, 0, 0x40000, 0x2a1));
    uint64_t pa_gpu = nvn_pool_gpu(pa);
    CHECK(pa_gpu && pa_gpu != sa);
    rl_st32(t_mem(), sa + 0x10020, 0x21400001);
    rl_st32(t_mem(), sb + 0x30020, 0x21400002);
    rl_st32(t_mem(), sa + 0x50020, 0x21400003);
    map_req(req, pa, 0x10000, 0, 0x10000, 0x100);
    map_req(req + 0x28, pb, 0x30000, 0x10000, 0x10000, 0x100);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, virt, 2, req, 0), RET);
    CHECK_EQ(c->x[0], 1);
    uint64_t gpu = nvn_pool_gpu(virt);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x20), sa + 0x10020);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x10020), sb + 0x30020);
    CHECK_EQ(rl_ld32(t_mem(), nvn_gpu_guest(gpu + 0x20)), 0x21400001);
    CHECK_EQ(rl_ld32(t_mem(), nvn_gpu_guest(gpu + 0x10020)), 0x21400002);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x1fff0), sb + 0x3fff0);
    CHECK(has_span(gpu, 0x10000, sa + 0x10000));
    CHECK(has_span(gpu + 0x10000, 0x10000, sb + 0x30000));
    map_req(req, pa, 0x50000, 0x10000, 0x10000, 0x100);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, virt, 1, req, 0), RET);
    CHECK_EQ(c->x[0], 1);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x20), sa + 0x10020);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x10020), sa + 0x50020);
    CHECK_EQ(rl_ld32(t_mem(), nvn_gpu_guest(gpu + 0x20)), 0x21400001);
    CHECK_EQ(rl_ld32(t_mem(), nvn_gpu_guest(gpu + 0x10020)), 0x21400003);
    CHECK(!has_span(gpu + 0x10000, 0x10000, sb + 0x30000));
    CHECK(has_span(gpu + 0x10000, 0x10000, sa + 0x50000));
    map_req(req, 0, 0, 0, 0x10000, 0);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, virt, 1, req, 0), RET);
    CHECK_EQ(c->x[0], 1);
    CHECK(!has_span(gpu, 0x10000, sa + 0x10000));
    CHECK(has_span(gpu + 0x10000, 0x10000, sa + 0x50000));
    CHECK_EQ(nvn_gpu_guest(gpu + 0x10020), sa + 0x50020);
    nvn_tex_desc mapped = { .pool = virt, .offset = 0x10020, .size = 16 };
    CHECK_EQ(nvn_tex_storage(&mapped), sa + 0x50020);
    mapped.offset = 0x20;
    CHECK_EQ(nvn_tex_storage(&mapped), 0);
    CHECK(nvn_texture_record(heap + 0x800, &mapped, NULL));
    CHECK_EQ(call(c, nvnh_nvnTextureGetTextureAddress, heap + 0x800, 0, 0, 0), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, virt, 0, 0, 0), RET);
    CHECK(!has_span(gpu + 0x10000, 0x10000, sa + 0x50000));
    CHECK_EQ(nvn_gpu_guest(pa_gpu + 0x20), sa + 0x20);
    rl_nvn_set_layout(NULL);
}

TEST(nvn_a_pool_made_again_over_the_same_bytes_gets_its_old_address_back)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t pool = heap, again = heap + 0x100, other = heap + 0x200, storage = heap + 0x100000;
    CHECK(nvn_pool_make(pool, storage, 0x40000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(pool);
    if (!T_NEED_VK(test_device_probe()) || !T_NEED_FEATURE("address replay", nvn_vk_address_replay())) {
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
        return;
    }
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    CHECK(nvn_gpu_mapped(gpu + 0x20, 0x100));
    CHECK(nvn_pool_make(again, storage, 0x40000, 0x18c));
    CHECK_EQ(nvn_pool_gpu(again), gpu);
    CHECK(nvn_gpu_mapped(gpu + 0x20, 0x40000 - 0x20));
    CHECK_EQ(nvn_gpu_guest(gpu + 0x20), storage + 0x20);
    CHECK(nvn_pool_make(other, storage + 0x40000, 0x40000, 0x18c));
    CHECK(nvn_pool_gpu(other) != gpu);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, again, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, other, 0, 0, 0), RET);
}

TEST(nvn_a_pool_made_again_keeps_its_import_and_address)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t pool = heap, other = heap + 0x100, storage = heap + 0x100000;
    CHECK(nvn_pool_make(pool, storage, 0x40000, 0x24));
    uint64_t gpu = nvn_pool_gpu(pool);
    if (!T_NEED_VK(test_device_probe())) {
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
        return;
    }
    CHECK(gpu && gpu != storage);
    for (int round = 0; round < 3; round++) {
        uint32_t kept = nvn_pools_kept();
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
        CHECK_EQ(nvn_pools_kept(), kept + 1);
        CHECK(nvn_gpu_mapped(gpu, 0x40000));
        CHECK(nvn_pool_make(other, storage + 0x100000, 0x40000, 0x24));
        kept = nvn_pools_kept();
        CHECK(nvn_pool_make(pool, storage, 0x40000, 0x24));
        CHECK_EQ(nvn_pools_kept(), kept - 1);
        CHECK_EQ(nvn_pool_gpu(pool), gpu);
        CHECK_EQ(nvn_gpu_guest(gpu + 0x1230), storage + 0x1230);
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, other, 0, 0, 0), RET);
    }
    /* A pool over part of a kept import with another range frees it and imports anew. */
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    uint32_t before = nvn_pools_kept();
    CHECK(nvn_pool_make(pool, storage + 0x10000, 0x40000, 0x24));
    CHECK(nvn_pools_kept() < before);
    CHECK_EQ(nvn_gpu_guest(nvn_pool_gpu(pool) + 0x20), storage + 0x10020);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    /* The guest discarding the pages frees the import kept over them. */
    before = nvn_pools_kept();
    CHECK_EQ(rl_vm_set(&hos.vm, storage, 0x80000, RL_VM_RW, 0, RL_VM_DISCARD), 0);
    CHECK(nvn_pools_kept() < before);
}

/**
 * @brief Makes and finalizes 2 x 8 pools of 256 KiB over distinct ranges (two scenes) with the revalidating-host
 * predicate forced to revalidates and a 1 MiB kept bound; sets grew to the growth of live host-import bytes, or -1 when
 * this host gives pools no import. With bound, each first-scene pool made again gets its old address back.
 */
static void kept_scene_change(bool revalidates, int64_t *grew)
{
    *grew = -1;
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x600000);
    uint64_t storage = heap + 0x100000;
    uint64_t gpu[16];
    uint64_t n0, b0, n1, b1;
    nvn_import_revalidates_force(revalidates);
    if (!T_NEED_VK(test_device_probe()) || !T_NEED_FEATURE("guest memory import", nvn_vk_can_import())) {
        nvn_import_revalidates_force(-1);
        return;
    }
    nvn_kept_max_force(0x100000);
    nvn_vk_imports_live(&n0, &b0);
    for (int i = 0; i < 16; i++) {
        uint64_t pool = heap + (uint64_t)i * 0x100, mem = storage + (uint64_t)i * 0x40000;
        CHECK(nvn_pool_make(pool, mem, 0x40000, 0x24));
        gpu[i] = nvn_pool_gpu(pool);
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
        CHECK(gpu[i] != mem);
    }
    nvn_vk_imports_live(&n1, &b1);
    /* Scene 1 made again: every pool keeps its device address, kept import or kept copy (mr4/mr5). */
    for (int i = 0; i < 8; i++) {
        uint64_t pool = heap + (uint64_t)i * 0x100, mem = storage + (uint64_t)i * 0x40000;
        CHECK(nvn_pool_make(pool, mem, 0x40000, 0x24));
        CHECK_EQ(nvn_pool_gpu(pool), gpu[i]);
        CHECK_EQ(nvn_gpu_guest(gpu[i] + 0x20), mem + 0x20);
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    }
    nvn_import_revalidates_force(-1);
    nvn_kept_max_force(-1);
    *grew = (int64_t)(b1 - b0);
}

/*
 * Imported pages are watched by write marks only on a host whose driver checks every page of a userptr import at each
 * submission (amdgpu, nvn_vk_import_revalidates): elsewhere they keep fault-protected watches, whose collection does
 * not scan the imports' marks at every draw (Hyrule Field on an RTX 3090: 21 of 38 ms a frame in that scan).
 */
TEST(nvn_imported_pool_pages_are_watched_by_marks_only_on_a_revalidating_host)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000), storage = heap + 0x100000;
    uint64_t n0, b0, n1, b1, w0[3], w1[3];
    nvn_import_revalidates_force(0);
    nvn_import_watch_force(-1);
    nvn_vk_imports_live(&n0, &b0);
    nvn_watch_import_counts(w0);
    CHECK(nvn_pool_make(heap, storage, 0x40000, 0x24));
    nvn_vk_imports_live(&n1, &b1);
    nvn_watch_import_counts(w1);
    if (T_NEED_VK(test_device_probe()) && T_NEED_FEATURE("guest memory import", nvn_vk_can_import())) {
        CHECK(n1 > n0);
        CHECK_EQ(w1[0], w0[0]);
    }
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, heap, 0, 0, 0), RET);
    nvn_import_revalidates_force(-1);
}

TEST(nvn_kept_imports_stay_bounded_across_a_scene_change_on_a_revalidating_host)
{
    int64_t grew;
    kept_scene_change(true, &grew);
    if (!T_FIXTURE(grew >= 0))
        return;
    CHECK(grew <= 0x100000);
}

TEST(nvn_kept_imports_are_not_bounded_on_a_host_that_does_not_revalidate)
{
    int64_t grew;
    kept_scene_change(false, &grew);
    if (!T_FIXTURE(grew >= 0))
        return;
    CHECK_EQ(grew, 16 * 0x40000);
}

/**
 * @brief Makes 64 live pools (a Scarlet scene keeps ~3600, each a userptr BO RADV revalidates per submit) and gives
 * how many host imports they added (-1 when a check failed). replay forces pool_back's view of capture replay (RADV has it, llvmpipe not).
 */
static void live_pool_imports(bool revalidates, int replay, int64_t *added)
{
    *added = -1;
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x1200000);
    uint64_t storage = heap + 0x100000;
    uint64_t n0, b0, n1, b1;
    nvn_import_revalidates_force(revalidates);
    nvn_pool_replay_force(replay);
    nvn_vk_imports_live(&n0, &b0);
    for (int i = 0; i < 64; i++) {
        uint64_t pool = heap + (uint64_t)i * 0x100, mem = storage + (uint64_t)i * 0x40000;
        CHECK(nvn_pool_make(pool, mem, 0x40000, 0x24));
        CHECK(nvn_pool_gpu(pool) != 0);
    }
    nvn_vk_imports_live(&n1, &b1);
    for (int i = 0; i < 64; i++)
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, heap + (uint64_t)i * 0x100, 0, 0, 0), RET);
    nvn_import_revalidates_force(-1);
    nvn_pool_replay_force(-1);
    *added = (int64_t)(n1 - n0);
}

TEST(nvn_live_pools_add_no_host_imports_on_a_revalidating_host_with_address_replay)
{
    if (!T_NEED_VK(test_device_probe()))
        return;
    int64_t added;
    live_pool_imports(true, 1, &added);
    CHECK_EQ(added, 0);
}

TEST(nvn_live_pools_are_imported_on_a_host_that_does_not_revalidate)
{
    if (!T_NEED_VK(test_device_probe()) || !T_NEED_FEATURE("guest memory import", nvn_vk_can_import())) {
        return;
    }
    int64_t added;
    live_pool_imports(false, 1, &added);
    CHECK_EQ(added, 64);
}

/**
 * @brief A texture keeps the address it was initialized at, not its pool object: after the game finalizes the pool
 * object, the texture still reads its bytes while the pool's kept import (or a pool made again over the same range)
 * covers them, and has no storage once the guest discards the pages, where the console's GPU would read unmapped
 * memory.
 */
TEST(nvn_a_texture_outlives_its_finalized_pool_object)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t pool = heap, again = heap + 0x100, tex = heap + 0x800, region = heap + 0x1000, data = heap + 0x2000;
    uint64_t storage = heap + 0x100000;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, storage, 0x40000, 0x24));
    bool imported = nvn_pool_gpu(pool) != storage;
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0x1000 };
    CHECK(nvn_tex_layout(&d));
    d.storage = storage + 0x1000;
    CHECK(nvn_texture_record(tex, &d, NULL));
    for (uint32_t i = 0; i < 256; i++)
        m[storage + 0x1000 + i] = (uint8_t)(i * 7 + 1);
    CHECK_EQ(nvn_tex_storage(&d), storage + 0x1000);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    if (!imported) {
        /* Without an import nothing keeps the span: there is no storage, as on unmapped memory. */
        CHECK_EQ(nvn_tex_storage(&d), 0);
        if (T_NEED_VK(test_device_probe()))
            CHECK(!nvn_vk_can_import());
    } else {
        CHECK_EQ(nvn_tex_storage(&d), storage + 0x1000);
        int32_t box[6] = { 0, 0, 0, 8, 8, 1 };
        memcpy(m + region, box, sizeof box);
        memset(m + data, 0, 256);
        CHECK_EQ(call(c, nvnh_nvnTextureReadTexels, tex, 0, region, data), RET);
        CHECK(memcmp(m + data, m + storage + 0x1000, 256) == 0);
        CHECK(nvn_pool_make(again, storage, 0x40000, 0x24));
        CHECK_EQ(nvn_tex_storage(&d), storage + 0x1000);
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, again, 0, 0, 0), RET);
        CHECK_EQ(nvn_tex_storage(&d), storage + 0x1000);
        CHECK_EQ(rl_vm_set(&hos.vm, storage, 0x40000, RL_VM_RW, 0, RL_VM_DISCARD), 0);
        CHECK_EQ(nvn_tex_storage(&d), 0);
    }
}

/**
 * @brief With RELIFT_NVN_GEN_CUTS the key kept texture checks are valid for stays when a pool is made where none was
 * (it only adds storage), and moves when a pool is freed and another made at the same object address over different
 * storage before the next present, so the textures over the old pool are checked again; a texture id registered
 * again with the same object and view leaves it, and with another view moves it.
 */
TEST(nvn_valid_key_moves_only_on_what_can_make_a_kept_check_false)
{
    nvn_gen_cuts_set(1);
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t pool = heap, other = heap + 0x100, tex = heap + 0x800;
    uint64_t storage = heap + 0x100000, storage2 = heap + 0x200000, storage3 = heap + 0x300000;
    CHECK(nvn_pool_make(pool, storage, 0x40000, 0x24));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0x1000 };
    CHECK(nvn_tex_layout(&d));
    d.storage = storage + 0x1000;
    CHECK(nvn_texture_record(tex, &d, NULL));
    uint64_t k0 = nvn_valid_key();
    /* a pool made where none was: nothing kept can turn false */
    CHECK(nvn_pool_make(other, storage3, 0x40000, 0x24));
    CHECK_EQ(nvn_valid_key(), k0);
    /* the texture's pool freed and a new pool made at the same address over other storage, in one present */
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    CHECK(nvn_pool_make(pool, storage2, 0x40000, 0x24));
    CHECK(nvn_valid_key() != k0);
    /* the texture initialized again exactly as it is: unchanged */
    uint64_t k2 = nvn_valid_key();
    CHECK(nvn_texture_record(tex, &d, NULL));
    CHECK_EQ(nvn_valid_key(), k2);
    nvn_tex_desc d2 = d;
    d2.width = 16;
    CHECK(nvn_texture_record(tex, &d2, NULL));
    CHECK(nvn_valid_key() != k2);
    CHECK(nvn_texture_record(tex, &d, NULL));
    /* a texture id registered again with the same texture object and view: unchanged; with another view: moved */
    uint64_t texpool = heap + 0x1800, view = heap + 0x1900;
    memset(t_mem() + view, 0, 16);
    CHECK_EQ(call(c, nvnh_nvnTexturePoolRegisterTexture, texpool, 7, tex, view), RET);
    uint64_t k1 = nvn_valid_key();
    CHECK_EQ(call(c, nvnh_nvnTexturePoolRegisterTexture, texpool, 7, tex, view), RET);
    CHECK_EQ(nvn_valid_key(), k1);
    t_mem()[view] = 1;
    CHECK_EQ(call(c, nvnh_nvnTexturePoolRegisterTexture, texpool, 7, tex, view), RET);
    CHECK(nvn_valid_key() != k1);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, other, 0, 0, 0), RET);
    nvn_gen_cuts_set(-1);
}

TEST(nvn_pool_mappings_take_a_textures_page_kind)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t pool = heap, params = heap + 0x200, storage = heap + 0x100000;
    CHECK(nvn_pool_make(pool, storage, 0x38000, 0xa2));
    rl_st32(t_mem(), params, 0xdb);
    CHECK_EQ(call(c, nvnh_NvRmGpuMappingModify, pool, 0x10000, 0x30000, params), RET);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(call(c, nvnh_NvRmGpuMappingModify, pool, 0, 0x10000, 0), RET);
    CHECK_EQ(c->x[0], 4);
    CHECK_EQ(call(c, nvnh_NvRmGpuMappingModify, pool, 0x10000, 0x40000, params), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(call(c, nvnh_NvRmGpuMappingModify, params, 0, 0x10000, params), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
}

TEST(nvn_render_targets_reach_every_level_layer_and_slice)
{
    nvn_tex_desc arr = { .target = 4, .format = 0x25, .width = 64, .height = 64, .depth = 24, .levels = 7 };
    CHECK(nvn_vk_rt_inside(&arr, 6, 23));
    CHECK(!nvn_vk_rt_inside(&arr, 7, 0));
    CHECK(!nvn_vk_rt_inside(&arr, 0, 24));
    nvn_tex_desc vol = { .target = 2, .format = 0x25, .width = 32, .height = 32, .depth = 16, .levels = 3 };
    CHECK(nvn_vk_rt_inside(&vol, 0, 15));
    CHECK(nvn_vk_rt_inside(&vol, 2, 3));
    CHECK(!nvn_vk_rt_inside(&vol, 2, 4));
    nvn_tex_desc cube = { .target = 8, .format = 0x25, .width = 16, .height = 16, .levels = 5 };
    CHECK(nvn_vk_rt_inside(&cube, 4, 5));
    CHECK(!nvn_vk_rt_inside(&cube, 0, 6));
}

static uint32_t f32_bits(float x)
{
    uint32_t v;
    memcpy(&v, &x, sizeof v);
    return v;
}

static float f32_of(uint32_t v)
{
    float x;
    memcpy(&x, &v, sizeof x);
    return x;
}

/** @brief Writes the NaN probe's outputs as a device would whose NaNs are canonical when canon, kept payloads otherwise. */
static void nan_device(uint32_t *w, bool canon)
{
    uint32_t rows = nvn_probe_nan_rows();
    for (uint32_t i = 0; i < rows; i++) {
        float a = f32_of(w[3 * i]), b = f32_of(w[3 * i + 1]), c = f32_of(w[3 * i + 2]);
        uint32_t r[5] = { f32_bits(a + b), f32_bits(a * b), f32_bits(fmaf(a, b, c)), f32_bits(fminf(a, b)),
                          f32_bits(fmaxf(a, b)) };
        for (int k = 0; k < 5; k++) {
            if (isnan(f32_of(r[k])) && canon)
                r[k] = 0x7fffffffu;
            w[3 * rows + 5 * i + k] = r[k];
        }
    }
}

TEST(nvn_probe_checks_a_fused_multiply_add_by_every_row)
{
    uint32_t rows = nvn_probe_gfma_rows();
    uint32_t *w = calloc(4, rows * 4ull);
    CHECK(w != NULL);
    nvn_probe_gfma_input(w);
    for (uint32_t i = 0; i < rows; i++) {
        float a, b, c, f;
        memcpy(&a, w + 3 * i, 4);
        memcpy(&b, w + 3 * i + 1, 4);
        memcpy(&c, w + 3 * i + 2, 4);
        f = fmaf(a, b, c);
        memcpy(w + 3 * rows + i, &f, 4);
    }
    CHECK(nvn_probe_gfma_check(w));
    /* A device that flushes the sign of a zero, or gives a number for 0 * inf + c, is not fused-exact. */
    for (uint32_t i = 0; i < rows; i++) {
        float a, b, c;
        memcpy(&a, w + 3 * i, 4);
        memcpy(&b, w + 3 * i + 1, 4);
        memcpy(&c, w + 3 * i + 2, 4);
        if (isnan(fmaf(a, b, c))) {
            uint32_t n = 0x3f800000u;
            memcpy(w + 3 * rows + i, &n, 4);
            CHECK(!nvn_probe_gfma_check(w));
            float f = fmaf(a, b, c);
            memcpy(w + 3 * rows + i, &f, 4);
            break;
        }
    }
    CHECK(nvn_probe_gfma_check(w));
    /* A multiply rounded before the add is what an unfused device gives, and the inputs tell it from the fused result. */
    for (uint32_t i = 0; i < rows; i++) {
        float a, b, c;
        memcpy(&a, w + 3 * i, 4);
        memcpy(&b, w + 3 * i + 1, 4);
        memcpy(&c, w + 3 * i + 2, 4);
        volatile float p = a * b;
        float f = p + c;
        memcpy(w + 3 * rows + i, &f, 4);
    }
    CHECK(!nvn_probe_gfma_check(w));
    free(w);
}

TEST(nvn_probe_checks_nan_results)
{
    uint32_t rows = nvn_probe_nan_rows();
    uint32_t *w = calloc(8 * rows, sizeof *w);
    CHECK(w != NULL);
    nvn_probe_nan_input(w);
    nan_device(w, true);
    CHECK(nvn_probe_nan_check(w));
    nan_device(w, false);
    CHECK(!nvn_probe_nan_check(w));
    nan_device(w, true);
    for (uint32_t i = 0; i < rows; i++)
        if (w[3 * i] == 0x7fc00000u && w[3 * i + 1] == 0x00000000u)
            w[3 * rows + 5 * i] = 0x00000000u;
    CHECK(!nvn_probe_nan_check(w));
    memset(w + 3 * rows, 0, 5 * rows * sizeof *w);
    CHECK(!nvn_probe_nan_check(w));
    free(w);
}

TEST(nvn_half_rounding_reference)
{
    CHECK_EQ(nvn_half_of(1.0), 0x3c00);
    CHECK_EQ(nvn_half_of(-2.0), 0xc000);
    CHECK_EQ(nvn_half_of(65504.0), 0x7bff);
    CHECK_EQ(nvn_half_of(65519.99), 0x7bff);
    CHECK_EQ(nvn_half_of(65520.0), 0x7c00);
    CHECK_EQ(nvn_half_of(ldexp(1.0, -25)), 0x0000);
    CHECK_EQ(nvn_half_of(ldexp(3.0, -26)), 0x0001);
    CHECK_EQ(nvn_half_of(ldexp(3.0, -25)), 0x0002);
    CHECK_EQ(nvn_half_of(ldexp(1023.5, -24)), 0x0400);
    CHECK_EQ(nvn_half_of(1.0 + ldexp(1.0, -11)), 0x3c00);
    CHECK_EQ(nvn_half_of(1.0 + ldexp(3.0, -11)), 0x3c02);
    CHECK_EQ(nvn_half_of(-0.0), 0x8000);
    CHECK(nvn_half_value(0x0001) == ldexp(1.0, -24));
    CHECK(nvn_half_value(0x7bff) == 65504.0);
    CHECK(isinf(nvn_half_value(0xfc00)) && nvn_half_value(0xfc00) < 0);
    CHECK(isnan(nvn_half_value(0x7c01)));
    for (uint32_t h = 0; h < 0x10000; h++)
        if ((h & 0x7fff) <= 0x7c00)
            CHECK_EQ(nvn_half_of(nvn_half_value((uint16_t)h)), h);
}

/** @brief Writes the half probe's outputs as an exact binary16 device would, or one that flushes subnormal results. */
static void half_device(uint32_t *w, bool flush)
{
    uint32_t n = nvn_probe_f16_rows(), m = nvn_probe_f16_convs();
    for (uint32_t i = 0; i < 2 * n; i++) {
        unsigned sh = (i & 1) * 16;
        double x = nvn_half_value((uint16_t)(w[3 * (i / 2)] >> sh));
        double y = nvn_half_value((uint16_t)(w[3 * (i / 2) + 1] >> sh));
        double z = nvn_half_value((uint16_t)(w[3 * (i / 2) + 2] >> sh));
        double r[3] = { x + y, x * y, fma(x, y, z) };
        for (int k = 0; k < 3; k++) {
            uint16_t h = nvn_half_of(r[k]);
            if (flush && (h & 0x7c00) == 0)
                h &= 0x8000;
            uint32_t *o = &w[3 * n + 3 * (i / 2) + k];
            *o = (*o & ~(0xffffu << sh)) | (uint32_t)h << sh;
        }
    }
    for (uint32_t i = 0; i < m; i++)
        w[6 * n + m + i] = nvn_half_of((double)f32_of(w[6 * n + i]));
    for (uint32_t h = 0; h < 65536; h++) {
        double v = nvn_half_value((uint16_t)h);
        w[6 * n + 2 * m + 32768 + h] = isnan(v) ? 0x7fc00000u : f32_bits((float)v);
    }
}

TEST(nvn_probe_checks_half_results)
{
    uint32_t *w = calloc(nvn_probe_f16_words(), sizeof *w);
    CHECK(w != NULL);
    nvn_probe_f16_input(w);
    half_device(w, false);
    CHECK_EQ(nvn_probe_f16_check(w), 0);
    half_device(w, true);
    CHECK(nvn_probe_f16_check(w) > 0);
    half_device(w, false);
    uint32_t n = nvn_probe_f16_rows(), m = nvn_probe_f16_convs();
    w[6 * n + 2 * m + 32768 + 1] = 0;
    CHECK_EQ(nvn_probe_f16_check(w), 1);
    free(w);
}

/**
 * @brief One workgroup of the hmma case of gpus/sm86/tests/kat/compute.txt: a 16x16 A, 16x8 B and 16x8 C, row-major
 * packed halves, as the NVIDIA device read them.
 */
static const uint32_t hmma_kat_in[256] = {
    0x2a3a2107, 0x6b01a1c1, 0xb09490b8, 0x6b0404f2, 0xa28f5b37, 0x48007596, 0x7aa6540d, 0xd7e11b1b,
    0x374cb756, 0xfd5e5ee3, 0xcaea0518, 0x79827b7a, 0xcecf8a17, 0xf69542b8, 0x8330550f, 0x2eff2f12,
    0x814d31e8, 0x870d6796, 0x3c6e3096, 0xc9d4d020, 0x00d0722d, 0x039d74ed, 0x5efcea76, 0xeeca8c28,
    0x95da5109, 0x6d9deeee, 0x11bb55f8, 0x25199d60, 0xcb33444b, 0xc056855f, 0x3b74e9fb, 0xebe718df,
    0x3b91e572, 0xb1a4a4f9, 0x0ad67e72, 0x6fd5ca04, 0xff602bda, 0xfed0c435, 0xbd1aa3f1, 0xc54cb0e4,
    0xe0029715, 0x682204bb, 0x9daaf919, 0x711c718a, 0x08b8d0a0, 0xf4ee9a03, 0x5434b6b5, 0x8a473a6a,
    0x7f5f96b6, 0xb1a470b6, 0x1da5b627, 0xa618d143, 0xf3b3eb97, 0xf01aea92, 0x5e5284e4, 0x05f204ab,
    0x27a1d402, 0xbdb39a62, 0xd1484c93, 0x16a591f4, 0x1ff7f212, 0xcf014130, 0xed8dbab6, 0x05013278,
    0x74002b8e, 0x293dc206, 0x8d500f76, 0xba7c3a75, 0x57c9b2c0, 0x66be6e54, 0x7c1589b4, 0x26ae54ee,
    0x2fd940bb, 0xaa448655, 0x0981fa59, 0x784e1ea4, 0xddaaad70, 0xd1f4fb87, 0x3c202fb0, 0x131a83dc,
    0xc7bf13aa, 0x3287533d, 0x35645553, 0xac7dc96b, 0xf8013ebb, 0xcd8bbe9c, 0xe4daf1c3, 0xa87266a2,
    0xc13a13f3, 0xf305be92, 0xc34660fc, 0xe5bb876a, 0x94ad0fa3, 0xfd234065, 0xbad1612a, 0x122842b4,
    0x1f5ab5ad, 0x8f643855, 0x79f075e6, 0x8f16dc8b, 0xd3b7750f, 0x6354951f, 0x3379f0ee, 0x575aec6a,
    0xec54b3b3, 0x256a28b4, 0xe3371d01, 0x892bb303, 0x68dba816, 0x4abfadfd, 0x5d7f17ea, 0xf45aa8b6,
    0x7389d071, 0x805e5007, 0x62c25387, 0x51654acd, 0xfeae0341, 0x7c0513a4, 0x62f7c6f9, 0x44053836,
    0x06deb3b1, 0xd588ee38, 0x17e00db8, 0x28b08946, 0xb7d4ea02, 0xb74ba47d, 0xfe29acbe, 0xfb7e0776,
    0x7efa8fd2, 0x00b998ee, 0x7dd58a3f, 0x11f329f0, 0x8ce90a07, 0x9970d71d, 0xbf8876b4, 0x85ad1e9f,
    0x38d727ff, 0x924f0814, 0x9be0f62c, 0x51927773, 0x8e75ee98, 0xfae0f5e0, 0x9f6433ff, 0x1cda89e2,
    0x2e40df04, 0xab6fe701, 0x2b8b23a4, 0xa0621cba, 0x59241c90, 0xd56aa653, 0xed54b226, 0x5516bcc2,
    0x58bba837, 0xc308bd98, 0x98e47ee9, 0xee010ee0, 0x4e7e4092, 0x3eea7b74, 0x1a701d5a, 0x2b2f6d0a,
    0x10ce0a84, 0xec523b81, 0xd04e5ef4, 0x2c8c7375, 0xc6eab0aa, 0x6dc04993, 0x5ff7d829, 0x28ee3a6d,
    0xaef024b2, 0x0964ffa7, 0xad07e625, 0x85089ee2, 0xe6110c52, 0xa8716492, 0xf551d892, 0x3dd66ac8,
    0x68321cc1, 0xeaf3e110, 0xfd3649f4, 0x29c0047c, 0xf62042d7, 0xbdea967e, 0x972c3d70, 0x03a6b983,
    0xe2176811, 0x58bb65bb, 0x7dac664c, 0x8191fdec, 0x6024b5b0, 0xaabc5427, 0x3f49026e, 0xefb088c3,
    0xe04b034c, 0x3ef177ca, 0x298c0166, 0x8fd338ea, 0x11bff2d9, 0x707198b5, 0xce26f256, 0x684f8cd3,
    0xc61f665b, 0xbdcd3cdc, 0x7bb1388a, 0x0eb3cb7b, 0xd6458ddb, 0x49b91be1, 0x0d5b4027, 0xda7256f3,
    0x420ac140, 0xa88e9f61, 0x4a3539c7, 0x08e6209d, 0x6b67b77c, 0x3fa3e42d, 0x2bae62e1, 0x64ff9bd8,
    0x11c78edf, 0xded197d4, 0x568c912d, 0xa53b4250, 0xe62e615a, 0x2567c523, 0xfbc32fdb, 0x26b4f734,
    0xbeefe067, 0xba7d1aab, 0x7a9dfcc1, 0x0ca59ddf, 0x40912637, 0x23bc15b4, 0xf578ff92, 0xa676ce40,
    0x868f8b23, 0xe95478a4, 0xba861635, 0x7aa41c0e, 0x073ea193, 0xf3ec9c22, 0x364ba0c0, 0xe641a0d0,
    0xd69874da, 0x5da0239a, 0xcb936d5a, 0x276229bc, 0xe1a6e407, 0x5e66f3ce, 0x99f273db, 0xc5d3d13c,
    0x6d13be18, 0x7c05794b, 0x94c58f0a, 0xe7100e9c, 0xd96e7b10, 0x7a12c8e3, 0x4ed7994c, 0x23881349,
};
/** @brief The 16x8 D that device's HMMA gave for hmma_kat_in, then for it with every word ANDed with 0xbfffbfff. */
static const uint32_t hmma_kat_out[128] = {
    0x7ffffc00, 0xfc007fff, 0x7fff7fff, 0x7c007fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff,
    0x7fff6dd1, 0xfc007fff, 0x7fff7fff, 0x7c007fff, 0x7ffffc00, 0xfc007fff, 0x7fff7fff, 0xfc007fff,
    0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7c00, 0xfc007fff, 0x7fff7fff, 0xfc007fff,
    0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7ffff422, 0x7c007fff, 0x7fff7fff, 0xec427fff,
    0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7c00, 0x7c007fff, 0x7fff7fff, 0x687d7fff,
    0x7fff7c00, 0xfc007fff, 0x7fff7fff, 0x7c007fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff,
    0x7ffffc00, 0xfc007fff, 0x7fff7fff, 0x7c007fff, 0x7fff6dc8, 0x7c007fff, 0x7fff7fff, 0xfc007fff,
    0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff, 0x7fff7fff,
    0xb5ac1932, 0x386db0a3, 0xaa8c3cc0, 0x19f3323b, 0xba43b086, 0x40fab1c1, 0xbc1b3d1c, 0xb915b0ad,
    0x35172ca9, 0xbde63a35, 0x3bf43590, 0x2666bd06, 0xb6cb20be, 0xbda69ad8, 0xa9e43d48, 0x1c40b98c,
    0x391c3452, 0x400330db, 0xbd6eb8fc, 0xc11fb6e1, 0xa5e2b72f, 0x4075ad43, 0x3f48354d, 0xb735bcc4,
    0x2b0e2b9b, 0x2e512db2, 0xc2e53961, 0xb309b0b9, 0xa6223113, 0x3dbe35c4, 0x35cdb55d, 0xa816b9d3,
    0xc010aa07, 0xc37dc092, 0x377f3ecd, 0xae6bba88, 0xb5dc24b6, 0xb7e34080, 0xb999b6d8, 0x209eb984,
    0x31e2288e, 0xb753452c, 0xb8162300, 0x3b64b6d1, 0xb912a921, 0x3cd4285d, 0x3a8eb8b0, 0xbf9bb420,
    0xb5933516, 0xb60734ad, 0xb78f2a80, 0x2c0db8af, 0xb66f2d0a, 0x90c53283, 0xba23b118, 0x2abc2e26,
    0x2990bd0d, 0x3a693983, 0xa9f9301c, 0x3d7fc02e, 0x2f243d22, 0x424224ca, 0xbf3ac01d, 0xb87e38a0,
};

/** @brief Half `col` of row-major packed halves with `stride` words a row. */
static uint32_t kat_half(const uint32_t *s, int stride, int row, int col)
{
    return s[stride * row + col / 2] >> (16 * (col & 1)) & 0xffff;
}

TEST(nvn_hmma_model_matches_the_recorded_device)
{
    for (int pass = 0; pass < 2; pass++) {
        uint32_t s[256], a[128], b[64], c[64], d[64];
        for (int k = 0; k < 256; k++)
            s[k] = pass ? hmma_kat_in[k] & 0xbfffbfffu : hmma_kat_in[k];
        for (int l = 0; l < 32; l++) {
            int g = l >> 2, q = l & 3;
            a[4 * l] = s[8 * g + q];
            a[4 * l + 1] = s[8 * (g + 8) + q];
            a[4 * l + 2] = s[8 * g + q + 4];
            a[4 * l + 3] = s[8 * (g + 8) + q + 4];
            for (int r = 0; r < 2; r++)
                b[2 * l + r] = kat_half(s + 128, 4, 2 * q + 8 * r, g) | kat_half(s + 128, 4, 2 * q + 8 * r + 1, g) << 16;
            c[2 * l] = s[192 + 4 * g + q];
            c[2 * l + 1] = s[192 + 4 * (g + 8) + q];
        }
        nvn_hmma_warp(true, a, b, c, d);
        const uint32_t *o = hmma_kat_out + 64 * pass;
        for (int l = 0; l < 32; l++) {
            int g = l >> 2, q = l & 3;
            CHECK_EQ(d[2 * l], o[4 * g + q]);
            CHECK_EQ(d[2 * l + 1], o[4 * (g + 8) + q]);
        }
    }
}

TEST(nvn_hmma_step_specials)
{
    uint16_t one[8] = { 0x3c00, 0, 0, 0, 0, 0, 0, 0 }, inf[8] = { 0x7c00, 0, 0, 0, 0, 0, 0, 0 };
    uint16_t zero[8] = { 0 }, nan[8] = { 0x7e01, 0, 0, 0, 0, 0, 0, 0 }, two[8] = { 0x4000, 0, 0, 0, 0, 0, 0, 0 };
    CHECK_EQ(nvn_hmma_step(0x3c00, one, two), 0x4200);
    CHECK_EQ(nvn_hmma_step(0x8000, zero, zero), 0x0000);
    CHECK_EQ(nvn_hmma_step(0x0000, inf, two), 0x7c00);
    CHECK_EQ(nvn_hmma_step(0xfc00, inf, two), 0x7fff);
    CHECK_EQ(nvn_hmma_step(0x0000, inf, zero), 0x7fff);
    CHECK_EQ(nvn_hmma_step(0x3c00, nan, one), 0x7fff);
    uint16_t sixteen[8] = { 0x4c00, 0, 0, 0, 0, 0, 0, 0 };
    CHECK_EQ(nvn_hmma_step(0x7bff, one, one), 0x7bff);
    CHECK_EQ(nvn_hmma_step(0x7bff, one, sixteen), 0x7c00);
}

/** @brief Writes the HMMA probe's outputs as nvn_hmma_warp gives them. */
static void hmma_probe_answer(uint32_t *w)
{
    uint32_t tiles = nvn_probe_hmma_tiles();
    for (uint32_t t = 0; t < 2 * tiles; t++) {
        bool k16 = t < tiles;
        uint32_t per = k16 ? 8 : 5;
        const uint32_t *in = w + (k16 ? 256 * t : 256 * tiles + 160 * (t - tiles));
        uint32_t a[128] = { 0 }, b[64], c[64];
        for (int l = 0; l < 32; l++) {
            const uint32_t *x = in + per * l;
            for (int r = 0; r < (k16 ? 4 : 2); r++)
                a[4 * l + r] = x[r];
            b[2 * l] = x[k16 ? 4 : 2];
            b[2 * l + 1] = k16 ? x[5] : 0;
            c[2 * l] = x[k16 ? 6 : 3];
            c[2 * l + 1] = x[k16 ? 7 : 4];
        }
        nvn_hmma_warp(k16, a, b, c, w + 256 * tiles + 160 * tiles + 64 * t);
    }
}

TEST(nvn_probe_checks_hmma_results)
{
    uint32_t words = nvn_probe_hmma_words(), tiles = nvn_probe_hmma_tiles();
    uint32_t *w = calloc(words, sizeof *w);
    CHECK(w != NULL);
    nvn_probe_hmma_input(w);
    hmma_probe_answer(w);
    CHECK_EQ(nvn_probe_hmma_check(w), 0);
    w[256 * tiles + 160 * tiles + 5] ^= 1;
    CHECK_EQ(nvn_probe_hmma_check(w), 1);
    for (uint32_t l = 0; l < 32; l++) {
        uint32_t t = w[8 * l + 1];
        w[8 * l + 1] = w[8 * l + 2];
        w[8 * l + 2] = t;
    }
    hmma_probe_answer(w);
    for (uint32_t l = 0; l < 32; l++) {
        uint32_t t = w[8 * l + 1];
        w[8 * l + 1] = w[8 * l + 2];
        w[8 * l + 2] = t;
    }
    CHECK(nvn_probe_hmma_check(w) >= 60);
    free(w);
}

TEST(nvn_probes_reach_device_json)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    const char *dir = nvn_shader_dir();
    CHECK(dir != NULL);
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/device.json", dir);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    static char text[1 << 16];
    size_t len = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[len] = 0;
    char want[256];
    snprintf(want, sizeof want,
             "\"canonicalNan32\": %s, \"exactFloat16\": %s, \"hmmaCooperativeMatrix\": %s, \"denormDefault32\": %u, "
             "\"denormPreserveMode32\": %s, \"denormAddFlush32\": %s, \"denormMulFix32\": %u",
             p.canonical_nan32 ? "true" : "false", p.exact_f16 ? "true" : "false", p.hmma_coop ? "true" : "false",
             p.denorm32, p.denorm_preserve_mode32 ? "true" : "false", p.denorm_add_flush ? "true" : "false",
             p.denorm_mul_fix);
    CHECK(strstr(text, want) != NULL);
    t_note("nvn_probes_reach_device_json: %s\n", want);
    CHECK(strstr(text, "\"rdna3Wave32Matrix\": true") || strstr(text, "\"rdna3Wave32Matrix\": false"));
    CHECK(strstr(text, "\"standardSampleLocations\": true, \"framebufferColorSampleCounts\": ") ||
          strstr(text, "\"standardSampleLocations\": false, \"framebufferColorSampleCounts\": "));
    /* A device made with transform feedback says so, or the translation declares no captured vertex outputs. */
    bool xfb = strstr(text, "\"VK_EXT_transform_feedback\": ") &&
               strstr(text, "\"VkPhysicalDeviceTransformFeedbackFeaturesEXT\": { \"transformFeedback\": true }");
    CHECK_EQ(xfb, p.transform_feedback);
    t_note("nvn_probes_reach_device_json: transform feedback %d\n", (int)xfb);
}

TEST(nvn_denorm_probe_holds_on_millions_of_random_rows)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    nvn_denorm_class big;
    for (uint32_t seed = 1; seed <= 2; seed++) {
        CHECK(nvn_vk_denorm_stress(4000000, seed, &big));
        t_note("denorm stress seed %u: add models %u, mul models %u, mul fix %u\n", seed, big.add_models,
                big.mul_models, big.mul_fix);
        CHECK((big.add_models & 1) == (uint32_t)p.denorm_add_flush);
        CHECK(p.denorm_mul_fix == 255 ? big.mul_fix_ok == 0 : (big.mul_fix_ok >> p.denorm_mul_fix & 1) != 0);
    }
}

TEST(nvn_deferred_counter_reports_read_what_the_waiting_path_read)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap != 0);
    CHECK_EQ(nvn_counters_order_check(t_mem(), heap + 0x1000), 0);
}

TEST(nvn_a_conditional_render_waits_only_for_a_report_or_write_still_due_at_its_counters)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_FEATURE("counter queries", p.counter_queries)) {
        /* MoltenVK has no pipeline statistics queries: the host device counts nothing, with or without this change. */
        return;
    }
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap != 0);
    CHECK_EQ(nvn_counters_cond_check(t_mem(), heap + 0x2000), 0);
}

TEST(nvn_a_lost_device_ends_in_a_stop_not_a_read_of_the_failed_batch)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap != 0);
    CHECK_EQ(nvn_counters_lost_check(c, t_mem(), heap + 0x4000), 0);
}

TEST(nvn_a_conditional_render_on_the_device_decides_as_the_waiting_path)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap != 0);
    CHECK_EQ(setenv("RELIFT_NVN_COND_GPU", "1", 1), 0);
    if (!T_NEED_FEATURE("conditional rendering and counter queries", p.conditional_rendering && p.counter_queries))
        return;
    CHECK_EQ(nvn_counters_cond_gpu_exact_check(t_mem(), heap + 0x3000), 0);
}

TEST(nvn_reports_past_a_full_event_list_go_with_a_submit_and_land_in_order)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK_EQ(nvn_counters_many_check(t_mem(), heap + 0x4000), 0);
}

TEST(nvn_timestamp_reports_land_once_the_gpu_ran_them_without_a_wait)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap != 0);
    CHECK_EQ(nvn_counters_async_check(t_mem(), heap + 0x100), 0);
    t_note("  timestamps %s\n", nvn_vk_calibrated() ? "calibrated" : "on the fallback (no calibrated pair)");
}

TEST(nvn_the_next_batch_is_recorded_while_one_runs_and_writers_are_waited_for)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    CHECK_EQ(nvn_vk_ring_check(), 0);
}

TEST(nvn_a_submit_never_waits_for_an_old_batch_while_a_slot_can_be_made)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    CHECK_EQ(nvn_vk_grow_check(), 0);
}

TEST(nvn_only_old_turnip_on_kgsl_needs_fence_retirement)
{
    /* Vulkan driver IDs and packed major.minor.patch. The probe can miss a blocked KGSL queue. */
    const uint32_t turnip = 18, qualcomm = 8;
    const uint32_t mesa26 = 26u << 22, mesa263 = mesa26 | (3u << 12);
    CHECK(nvn_vk_timeline_needs_fences(turnip, mesa26, true));
    CHECK(nvn_vk_timeline_needs_fences(turnip, mesa263 - 1, true));
    CHECK(!nvn_vk_timeline_needs_fences(turnip, mesa263, true));
    CHECK(!nvn_vk_timeline_needs_fences(turnip, mesa26, false));
    CHECK(!nvn_vk_timeline_needs_fences(qualcomm, mesa26, true));
}

TEST(nvn_radv_mesh_uses_compute_only_for_affected_mesa_releases)
{
    const uint32_t radv = 3, nvidia = 4;
    const uint32_t mesa26 = 26u << 22;
    const uint32_t mesa262 = mesa26 | (2u << 12), mesa263 = mesa26 | (3u << 12);
    const struct { uint32_t driver, version; const char *info; bool fallback; } cases[] = {
        { radv, mesa262 - 1, NULL, false },
        { radv, mesa262, NULL, true },
        { radv, mesa262 + 7, "Mesa 26.2", true },
        { radv, mesa262 + 8, NULL, false },
        { radv, mesa263, NULL, true },
        { radv, mesa263 + 1, "Mesa 26.3.1-arch1.1", true },
        { radv, mesa263 + 2, NULL, false },
        { radv, mesa262 + 9, "Mesa 26.3.0-devel", true },
        { radv, mesa263, "Mesa 26.3.2", false },
        { radv, mesa262, "Mesa 26.2.264", false },
        { nvidia, mesa262, "Mesa 26.2.0", false },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        bool fallback = nvn_vk_mesh_needs_fallback(cases[i].driver, cases[i].version, cases[i].info);
        CHECK_EQ(fallback, cases[i].fallback);
    }
}

TEST(nvn_a_host_signaled_timeline_value_never_comes_before_its_fence)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    CHECK_EQ(nvn_vk_timeline_check(), 0);
}

TEST(nvn_a_batch_reads_done_by_its_fence_and_its_writes_are_visible_after)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    CHECK_EQ(nvn_vk_done_word_check(), 0);
}

TEST(nvn_a_submit_returns_before_the_device_finished_and_a_settle_sees_its_results)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    CHECK_EQ(nvn_vk_async_check(), 0);
}

TEST(nvn_long_wide_depth_pass_bounds_turnip_tile_replay)
{
    CHECK(nvn_vk_tile_chunk(true, 5, true, 384));
    CHECK(!nvn_vk_tile_chunk(true, 5, true, 383));
    CHECK(!nvn_vk_tile_chunk(true, 4, true, 561));
    CHECK(!nvn_vk_tile_chunk(true, 5, false, 561));
    CHECK(!nvn_vk_tile_chunk(false, 5, true, 561));
}

TEST(nvn_a_chunk_is_due_only_at_a_pass_boundary_after_its_time)
{
    CHECK(!nvn_vk_chunk_due(9000000, false, false, 0, false));
    CHECK(!nvn_vk_chunk_due(1000000, false, false, 2000000, false));
    CHECK(!nvn_vk_chunk_due(3000000, true, false, 2000000, false));
    CHECK(!nvn_vk_chunk_due(3000000, false, true, 2000000, false));
    CHECK(nvn_vk_chunk_due(2000000, false, false, 2000000, false));
}

TEST(nvn_a_chunk_is_not_handed_over_while_the_device_has_queued_work)
{
    CHECK(!nvn_vk_chunk_due(9000000, false, false, 2000000, true));
    CHECK(nvn_vk_chunk_due(9000000, false, false, 2000000, false));
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("timeline semaphores", probes.timelines))
        return;
    CHECK_EQ(nvn_vk_chunk_idle_check(), 0);
}

TEST(nvn_chunks_of_one_command_set_run_in_order_each_as_its_own_batch)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    CHECK_EQ(nvn_vk_chunk_check(), 0);
}

TEST(nvn_a_fence_wait_in_a_pump_lets_another_thread_take_the_lock_with_the_same_bytes)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    CHECK_EQ(nvn_vk_lock_poll_check(), 0);
}

TEST(nvn_a_read_of_bytes_the_open_batch_writes_waits_for_it)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    CHECK_EQ(nvn_vk_open_write_check(), 0);
}

TEST(nvn_a_staging_buffer_kept_for_its_batch_serves_the_copy_without_a_wait)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    CHECK_EQ(nvn_vk_keep_check(), 0);
}

/**
 * The block-linear address of block (bx, by) of layer k of a BC7 array (16-byte blocks) of wb x hb blocks, computed from the
 * console's rules alone: GOBs of 64 bytes by 8 rows, laid out gob_h GOBs tall per block, the blocks in rows across the
 * width, the layer stride the layer's size rounded to a whole block. in_gob is the in-GOB offset of byte x of row y.
 */
static uint64_t independent_address(uint32_t bx, uint32_t by, uint32_t k, uint32_t wb, uint32_t hb, uint32_t gob_h,
                                    uint32_t (*in_gob)(uint32_t, uint32_t))
{
    uint64_t gobs_wide = ((uint64_t)wb * 16 + 63) / 64;
    uint64_t gob_rows = (hb + 7) / 8;
    uint64_t block_rows = (gob_rows + gob_h - 1) / gob_h;
    uint64_t layer_bytes = block_rows * gobs_wide * 512ull * gob_h;
    uint64_t stride = (layer_bytes + 512ull * gob_h - 1) / (512ull * gob_h) * 512ull * gob_h;
    uint64_t xbyte = (uint64_t)bx * 16;
    uint64_t block = (by / 8) / gob_h * gobs_wide + xbyte / 64;
    return stride * k + block * 512ull * gob_h + ((by / 8) % gob_h) * 512ull + in_gob((uint32_t)(xbyte % 64), by % 8);
}

TEST(nvn_a_three_layer_bc7_array_of_the_rock_size_lands_where_the_console_puts_it)
{
    static const uint32_t heights[] = { 1, 2, 4, 16 };
    for (uint32_t hi = 0; hi < 4; hi++) {
        nvn_tex_desc d = { .target = 4, .format = 77, .width = 3056, .height = 868, .depth = 3, .levels = 1 };
        CHECK(nvn_tex_layout_block(&d, heights[hi]));
        uint32_t wb = 764, hb = 217;
        CHECK_EQ(d.block_h, heights[hi]);
        /* the layer stride and size are the layer rounded up to the block, three of them */
        uint64_t want_stride = independent_address(0, 0, 1, wb, hb, heights[hi], nvn_gob_offset);
        CHECK_EQ(d.layer_stride, want_stride);
        CHECK_EQ(d.size, want_stride * 3);
        uint8_t *store = calloc(1, d.size);
        CHECK(store != NULL);
        if (!store)
            return;
        /* write every block (its own marker) through relift's copy, read it back through the independent address */
        uint32_t bad = 0, lost = 0;
        uint8_t *row = malloc((size_t)wb * 16);
        for (uint32_t k = 0; k < 3; k++)
            for (uint32_t by = 0; by < hb; by++) {
                for (uint32_t bx = 0; bx < wb; bx++) {
                    uint32_t id = (k * hb + by) * wb + bx + 1;
                    memset(row + bx * 16, 0, 16);
                    memcpy(row + bx * 16, &id, 4);
                    row[bx * 16 + 15] = (uint8_t)(id * 7);
                }
                nvn_region rg = { 0, (int32_t)(by * 4), 0, 3056, 4, 1 };
                lost += !nvn_tex_copy(&d, store, 0, k, &rg, row, true);
            }
        for (uint32_t k = 0; k < 3; k++)
            for (uint32_t by = 0; by < hb; by++)
                for (uint32_t bx = 0; bx < wb; bx++) {
                    uint32_t id = (k * hb + by) * wb + bx + 1, got;
                    /* the console keeps each 16-byte block whole, in one line of its GOB */
                    uint64_t at = independent_address(bx, by, k, wb, hb, heights[hi], nvn_gob_offset);
                    memcpy(&got, store + at, 4);
                    bad += got != id || store[at + 15] != (uint8_t)(id * 7);
                }
        CHECK_EQ(lost, 0u);
        CHECK_EQ(bad, 0u);
        free(row);
        free(store);
    }
}

TEST(nvn_a_packaged_layout_byte_sets_the_block_height_the_size_cannot_tell)
{
    /* 217 block rows are 28 GOB rows: block heights 1, 2 and 4 all make 2,738,176 bytes a layer, 8 and 16 more */
    uint64_t sizes[6];
    for (uint32_t lh = 0; lh <= 5; lh++) {
        nvn_tex_desc d = { .target = 4, .format = 77, .width = 3056, .height = 868, .depth = 3, .levels = 1 };
        CHECK(nvn_tex_layout_packaged(&d, (uint8_t)lh));
        CHECK_EQ(d.block_h, 1u << lh);
        sizes[lh] = d.layer_stride;
    }
    CHECK_EQ(sizes[0], 2738176u);
    CHECK_EQ(sizes[1], sizes[0]);
    CHECK_EQ(sizes[2], sizes[0]);
    CHECK(sizes[3] > sizes[0]);
    /* the high nibble is the block depth: it does not change a 2D array's height, and a block over 32 GOBs is held to 32 */
    nvn_tex_desc d = { .target = 4, .format = 77, .width = 3056, .height = 868, .depth = 3, .levels = 1 };
    CHECK(nvn_tex_layout_packaged(&d, 0x2f));
    CHECK_EQ(d.block_h, 32u);
    /* the automatic choice (no packaged layout) is the tallest block with the driver's size: here 4, not the 1 the game used */
    nvn_tex_desc a = { .target = 4, .format = 77, .width = 3056, .height = 868, .depth = 3, .levels = 1 };
    CHECK(nvn_tex_layout_block(&a, 4));
    CHECK_EQ(a.size, sizes[0] * 3);
}

TEST(nvn_gpu_texel_moves_match_the_cpu_layout_both_ways)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p)) {
        return;
    }
    for (uint32_t seed = 1; seed <= 2; seed++)
        CHECK_EQ(nvn_untile_check(seed), 0);
    /* the depth cases went through the color twin both ways, not around it */
    uint64_t dup, dwb;
    nvn_untile_depth_moves(&dup, &dwb);
    CHECK_EQ(dup, 10);
    CHECK_EQ(dwb, 10);
    /* the packed uploads were cut from slabs that later batches reused: far fewer slabs than uploads, none a device allocation each */
    uint64_t made, cut;
    nvn_untile_arena_stats(&made, &cut);
    CHECK(cut >= 8);
    CHECK(made * 2 <= cut);
}

#define OBJ_ADDRS 8u
#define OBJ_ROUNDS 100000u

typedef struct held_obj {
    nvn_obj o;
    uint32_t w, h;
    uint32_t *drops;
} held_obj;

typedef struct obj_hammer {
    uint64_t base;
    bool done;
    uint32_t bad, drops, made;
} obj_hammer;

static uint64_t obj_addr(const obj_hammer *h, uint32_t i) { return h->base + 0x100ull * i; }

static void held_drop(nvn_obj *o)
{
    held_obj *h = (held_obj *)o;
    h->w = 1;
    h->h = 7;
    __atomic_add_fetch(h->drops, 1, __ATOMIC_RELAXED);
}

static void held_make(obj_hammer *h, uint32_t i, uint32_t n)
{
    held_obj *o = (held_obj *)nvn_obj_new(obj_addr(h, i), NVN_EVENT, sizeof *o);
    if (!o)
        return;
    o->h = 1 + n % 97;
    o->w = 2 * o->h;
    o->drops = &h->drops;
    o->o.drop = held_drop;
    __atomic_add_fetch(&h->made, 1, __ATOMIC_RELAXED);
    CHECK(nvn_obj_publish(&o->o) == &o->o);
}

static void *obj_writer(void *arg)
{
    obj_hammer *h = arg;
    for (uint32_t n = 0; n < OBJ_ROUNDS; n++) {
        held_make(h, n % OBJ_ADDRS, n);
        if (n % 5 == 0)
            nvn_obj_free(nvn_obj_get(obj_addr(h, (n + 3) % OBJ_ADDRS), 0));
        if (n % 8 == 0)
            usleep(20);
    }
    __atomic_store_n(&h->done, true, __ATOMIC_RELEASE);
    return NULL;
}

static void *obj_reader(void *arg)
{
    obj_hammer *h = arg;
    for (uint32_t n = 0; !__atomic_load_n(&h->done, __ATOMIC_ACQUIRE); n++) {
        held_obj *o = (held_obj *)nvn_obj_acquire(obj_addr(h, n % OBJ_ADDRS), NVN_EVENT);
        if (!o)
            continue;
        if (o->w != 2 * o->h)
            __atomic_add_fetch(&h->bad, 1, __ATOMIC_RELAXED);
        if (n % 16 == 0) {
            usleep(200);
            if (o->w != 2 * o->h)
                __atomic_add_fetch(&h->bad, 1, __ATOMIC_RELAXED);
        }
        nvn_obj_release(&o->o);
    }
    return NULL;
}

TEST(nvn_objects_survive_create_finalize_and_lookup_from_several_threads)
{
    obj_hammer h = { .base = 0x60000000ull };
    pthread_t w, r[3];
    for (uint32_t i = 0; i < OBJ_ADDRS; i++)
        held_make(&h, i, i);
    for (uint32_t i = 0; i < 3; i++)
        CHECK_EQ(pthread_create(&r[i], NULL, obj_reader, &h), 0);
    CHECK_EQ(pthread_create(&w, NULL, obj_writer, &h), 0);
    pthread_join(w, NULL);
    for (uint32_t i = 0; i < 3; i++)
        pthread_join(r[i], NULL);
    CHECK_EQ(h.bad, 0u);
    for (uint32_t i = 0; i < OBJ_ADDRS; i++)
        nvn_obj_free(nvn_obj_get(obj_addr(&h, i), 0));
    CHECK_EQ(h.drops, h.made);
}

typedef struct look {
    obj_hammer *h;
    uint32_t *missing;
} look;

static void *obj_look(void *arg)
{
    look *l = arg;
    while (!__atomic_load_n(&l->h->done, __ATOMIC_ACQUIRE)) {
        nvn_obj *o = nvn_obj_acquire(l->h->base, NVN_EVENT);
        if (!o)
            __atomic_add_fetch(l->missing, 1, __ATOMIC_RELAXED);
        nvn_obj_release(o);
    }
    return NULL;
}

TEST(nvn_a_replaced_object_is_never_missing_from_a_lookup)
{
    obj_hammer h = { .base = 0x61000000ull };
    held_make(&h, 0, 0);
    pthread_t r;
    uint32_t missing = 0;
    look lk = { &h, &missing };
    CHECK_EQ(pthread_create(&r, NULL, obj_look, &lk), 0);
    for (uint32_t n = 0; n < 50000; n++)
        held_make(&h, 0, n);
    __atomic_store_n(&h.done, true, __ATOMIC_RELEASE);
    pthread_join(r, NULL);
    CHECK_EQ(missing, 0u);
    nvn_obj_free(nvn_obj_get(h.base, 0));
}

TEST(nvn_objects_made_and_finalized_every_frame_keep_the_table_small)
{
    uint64_t base = 0x7a0000000000ull;
    uint32_t before = nvn_obj_table_slots();
    for (uint32_t n = 0; n < 200000; n++) {
        uint64_t addr = base + 0x40ull * n;
        nvn_obj *o = nvn_obj_publish(nvn_obj_new(addr, NVN_BUFFER, sizeof(nvn_obj)));
        CHECK(o != NULL);
        CHECK(nvn_obj_get(addr, NVN_BUFFER) == o);
        nvn_obj_free(o);
        if (n % 1000 == 0)
            CHECK(nvn_obj_get(addr, NVN_BUFFER) == NULL);
    }
    uint32_t after = nvn_obj_table_slots();
    CHECK(after <= (before > 1024 ? before * 2 : 2048));
}

TEST(nvn_gpu_describe_names_the_live_and_the_freed_pool_that_held_an_address)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t pool = heap, storage = heap + 0x100000;
    CHECK(nvn_pool_make(pool, storage, 0x40000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(pool);
    if (!T_NEED_VK(test_device_probe()))
        return;
    char where[512];
    nvn_gpu_describe(gpu + 0x20, where, sizeof where);
    CHECK(strstr(where, "in pool span") != NULL);
    CHECK(strstr(where, "offset 0x20") != NULL);
    nvn_gpu_describe(gpu + 0x40010, where, sizeof where);
    CHECK(strstr(where, "0x10 past the span") != NULL);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    /* The finalized pool's import is kept (its span stays) until the guest discards the pages. */
    nvn_gpu_describe(gpu + 0x20, where, sizeof where);
    CHECK(strstr(where, "in pool span") != NULL);
    CHECK_EQ(rl_vm_set(&hos.vm, storage, 0x40000, RL_VM_RW, 0, RL_VM_DISCARD), 0);
    nvn_gpu_describe(gpu + 0x20, where, sizeof where);
    CHECK(strstr(where, "in pool span") == NULL);
    CHECK(strstr(where, "in FREED pool span") != NULL);
    CHECK(strstr(where, "0 frees ago") != NULL);
}

TEST(nvn_device_json_names_the_task_and_mesh_subgroup_stages)
{
    CHECK_EQ(strcmp(nvn_vk_stage_flag_name(0), "VK_SHADER_STAGE_VERTEX_BIT"), 0);
    CHECK_EQ(strcmp(nvn_vk_stage_flag_name(5), "VK_SHADER_STAGE_COMPUTE_BIT"), 0);
    CHECK_EQ(strcmp(nvn_vk_stage_flag_name(6), "VK_SHADER_STAGE_TASK_BIT_EXT"), 0);
    CHECK_EQ(strcmp(nvn_vk_stage_flag_name(7), "VK_SHADER_STAGE_MESH_BIT_EXT"), 0);
    CHECK(nvn_vk_stage_flag_name(8) == NULL);
}

/**
 * @brief A counter report's timestamp word holds ticks of the console's 19.2 MHz GPU timer, as its GPU writes it, and
 * nvnDeviceGetTimestampInNanoseconds converts them: 19,200,000 ticks are one second.
 */
TEST(nvn_counter_timestamps_are_gpu_ticks_and_convert_to_nanoseconds)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), data = heap + 0x100;
    rl_st64(t_mem(), data, 0);
    rl_st64(t_mem(), data + 8, 19200000ull * 3 + 12);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetTimestampInNanoseconds, heap, data, 0, 0), RET);
    CHECK_EQ(c->x[0], 3000000000ull + 625);
    CHECK_EQ(nvn_gpu_ticks(1000000000ull), 19200000ull);
    CHECK_EQ(nvn_gpu_ns(nvn_gpu_ticks(77000000ull)), 77000000ull);
}

static uint64_t track_pages_seen;

static void count_run(void *user, uint64_t addr, uint64_t size, bool fresh)
{
    (void)user;
    (void)addr;
    if (!fresh)
        track_pages_seen += size / hos.vm.host_page;
}

/** @brief Pages the tracker gives for one write at page 5 after it was armed, or ~0 if the write faulted. */
static uint64_t pages_after_one_write(uint64_t at, uint64_t hp, int single)
{
    nvn_track_page_force(single);
    nvn_track_collect(count_run, NULL);
    track_pages_seen = 0;
    if (t_write(at + 5 * hp + 8, 3).faulted)
        return ~0ull;
    nvn_track_collect(count_run, NULL);
    return track_pages_seen;
}

TEST(nvn_a_captured_page_opens_alone_when_written_and_its_group_stays_armed)
{
    rl_ctx *c = t_boot(NULL);
    (void)c;
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    CHECK(nvn_track_add(at, 32 * hp));
    /* grouped: one write takes its whole 16-page group */
    CHECK_EQ(pages_after_one_write(at, hp, 0), 16u);
    /* single pages: only the page written, and a later write to another page of the group still faults and counts */
    CHECK_EQ(pages_after_one_write(at, hp, 1), 1u);
    track_pages_seen = 0;
    CHECK(!t_write(at + 9 * hp, 4).faulted);
    nvn_track_collect(count_run, NULL);
    CHECK_EQ(track_pages_seen, 1u);
    nvn_track_remove(at, 32 * hp);
    nvn_track_page_force(-1);
}

static double now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

/**
 * @brief Arms pages tracked pages from at, then writes one byte at offset 8 of every stride-th page, and returns the
 * microseconds per write (each faults): with a shadow s over the pages (fresh address space, so its first touches are
 * counted as a mirror's are) or without (s NULL). Checks that every copy holds the page's bytes before its write.
 */
static double shadow_fault_us(uint64_t at, uint64_t pages, uint64_t stride, nvn_track_shadow *s, bool *ok)
{
    uint64_t hp = hos.vm.host_page;
    uint8_t *m = hos.vm.base;
    for (uint64_t i = 0; i < pages; i++)
        m[at + i * hp + 8] = (uint8_t)(i * 7 + 1);
    nvn_track_dirty_all(at, pages * hp);
    nvn_track_collect(count_run, NULL);
    if (s) {
        memset(s->state, 0, pages * hp / NVN_SHADOW_UNIT);
        s->bytes = mmap(NULL, pages * hp, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        s->held = 0;
        if (s->bytes == MAP_FAILED || !nvn_track_shadow_set(at, pages * hp, s)) {
            *ok = false;
            return 0;
        }
    }
    double t0 = now_us();
    uint64_t writes = 0;
    for (uint64_t i = 0; i < pages; i += stride, writes++)
        *ok = *ok && !t_write(at + i * hp + 8, 0xee).faulted;
    double t1 = now_us();
    if (s) {
        for (uint64_t i = 0; i < pages; i++)
            *ok = *ok && s->bytes[i * hp + 8] == (uint8_t)(i * 7 + 1) &&
                  s->state[i * hp / NVN_SHADOW_UNIT] == NVN_SHADOW_HELD;
        *ok = *ok && s->held == pages * hp;
        nvn_track_shadow_set(at, pages * hp, NULL);
        munmap(s->bytes, pages * hp);
    }
    return (t1 - t0) / (double)writes;
}

/**
 * The fault hook copies a tracked page with a shadow and no copy into it before the write lands (one page a fault with
 * single-page tracking, the 16 pages of its group otherwise), and only on the page's first write. Prints the cost per
 * fault with and without the copy.
 */
TEST(nvn_a_shadowed_tracked_page_is_copied_before_its_first_write_lands)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x1400000), hp = hos.vm.host_page, pages = 0x1000000 / hp;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    CHECK(nvn_track_add(at, pages * hp));
    nvn_track_shadow s = { .guest = at, .size = pages * hp, .state = calloc(pages * hp / NVN_SHADOW_UNIT, 1) };
    bool ok = s.state != NULL;
    /* A second write to a copied page copies nothing: the unit stays as its first fault left it. */
    s.bytes = mmap(NULL, pages * hp, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(s.bytes != MAP_FAILED && nvn_track_shadow_set(at, pages * hp, &s));
    nvn_track_page_force(1);
    hos.vm.base[at + 8] = 0x31;
    nvn_track_dirty_all(at, hp);
    nvn_track_collect(count_run, NULL);
    uint64_t copies = nvn_track_shadow_copies();
    CHECK(!t_write(at + 8, 0x32).faulted);
    CHECK_EQ(nvn_track_shadow_copies(), copies + hp / NVN_SHADOW_UNIT);
    CHECK_EQ(s.bytes[8], 0x31u);
    nvn_track_collect(count_run, NULL);
    CHECK(!t_write(at + 8, 0x33).faulted);
    CHECK_EQ(nvn_track_shadow_copies(), copies + hp / NVN_SHADOW_UNIT);
    CHECK_EQ(s.bytes[8], 0x31u);
    nvn_track_shadow_set(at, pages * hp, NULL);
    munmap(s.bytes, pages * hp);
    /* Taken away, the hook copies nothing. */
    nvn_track_collect(count_run, NULL);
    CHECK(!t_write(at + hp + 8, 0x34).faulted);
    CHECK_EQ(nvn_track_shadow_copies(), copies + hp / NVN_SHADOW_UNIT);
    double best[2][2] = { { 1e9, 1e9 }, { 1e9, 1e9 } };
    for (int single = 1; single >= 0; single--) {
        nvn_track_page_force(single);
        for (int round = 0; round < 5; round++) {
            double without = shadow_fault_us(at, pages, single ? 1 : 16, NULL, &ok);
            double with = shadow_fault_us(at, pages, single ? 1 : 16, &s, &ok);
            best[single][0] = without < best[single][0] ? without : best[single][0];
            best[single][1] = with < best[single][1] ? with : best[single][1];
        }
    }
    CHECK(ok);
    t_note("  fault hook per fault (%llu-byte host pages, best of 5): one page opened %.2f us, with its copy %.2f us; "
           "a group of 16 opened %.2f us, with their copies %.2f us\n",
           (unsigned long long)hp, best[1][0], best[1][1], best[0][0], best[0][1]);
    nvn_track_page_force(-1);
    nvn_track_remove(at, pages * hp);
    free(s.state);
}

static uint64_t rw_faults(void)
{
    uint64_t f, s;
    nvn_watch_stats(&f, &s);
    return f;
}

/** @brief The byte at guest a as the replay of take reads it. */
static uint8_t rw_read(uint64_t take, uint64_t a)
{
    uint8_t b;
    nvn_capture_read(take, hos.vm.base, a, &b, 1);
    return b;
}

/**
 * @brief 32 host pages of a fresh heap, every byte 0xa1, tracked with grouped faults, taken by take *t1 and armed;
 * captures on. Returns their address (0 when they could not be tracked).
 */
static uint64_t rw_setup(uint64_t *t1)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    memset(hos.vm.base + at, 0xa1, 32 * hp);
    nvn_capture_force(1);
    nvn_track_page_force(0);
    if (t_mem() != hos.vm.base || !nvn_track_add(at, 32 * hp))
        return 0;
    *t1 = nvn_capture_take(hos.vm.base);
    return at;
}

static void rw_done(uint64_t at)
{
    nvn_track_remove(at, 32 * hos.vm.host_page);
    nvn_capture_replay_begin(0);
    nvn_replay_writes_force(-1);
    nvn_track_page_force(-1);
    nvn_capture_force(0);
}

TEST(nvn_a_replay_write_keeps_its_page_armed_so_a_later_guest_write_faults_and_is_captured)
{
    uint64_t t1 = 0, at = rw_setup(&t1), hp = hos.vm.host_page, p = at + 3 * hp;
    CHECK(at != 0);
    uint8_t *m = hos.vm.base, w[8];
    memset(w, 0x5a, sizeof w);
    uint64_t s0[8], s1[8], f0 = rw_faults();
    nvn_replay_write_stats(s0);
    nvn_replay_writes_force(1);
    nvn_capture_replay_begin(t1);
    nvn_replay_write(NVN_RW_COPY, nvn_guest(m), p + 16, w, sizeof w);
    /* written without a fault, the page armed and not taken for a guest write */
    CHECK_EQ(m[p + 16], 0x5a);
    CHECK_EQ(m[p + 23], 0x5a);
    CHECK_EQ(rw_faults(), f0);
    CHECK(!nvn_track_page_dirty(p));
    nvn_replay_write_stats(s1);
    CHECK_EQ(s1[0] - s0[0], 1u);
    CHECK_EQ(s1[1] - s0[1], 8u);
    CHECK_EQ(s1[2] - s0[2], 1u);
    CHECK_EQ(s1[4] - s0[4], 0u);
    /* the guest's write after it, on the same page and on another of its group, faults */
    CHECK(!t_write(p + 100, 0xb2).faulted);
    CHECK_EQ(rw_faults(), f0 + 1);
    CHECK(nvn_track_page_dirty(p));
    CHECK(!t_write(at + 7 * hp, 0xb3).faulted);
    uint64_t t2 = nvn_capture_take(m);
    /* the guest goes on after take 2; take 2 holds its first writes and the replay's */
    CHECK(!t_write(p + 100, 0xc3).faulted);
    CHECK(!t_write(at + 7 * hp, 0xc4).faulted);
    CHECK_EQ(rw_faults(), f0 + 2);
    CHECK_EQ(rw_read(t2, p + 100), 0xb2);
    CHECK_EQ(rw_read(t2, at + 7 * hp), 0xb3);
    CHECK_EQ(rw_read(t2, p + 16), 0x5a);
    CHECK_EQ(rw_read(t2, p + 200), 0xa1);
    rw_done(at);
}

TEST(nvn_replays_of_the_writing_take_and_later_ones_read_a_replay_write_and_their_take_elsewhere)
{
    uint64_t t1 = 0, at = rw_setup(&t1), hp = hos.vm.host_page, p = at + 5 * hp, q = at + 20 * hp;
    CHECK(at != 0);
    uint8_t *m = hos.vm.base, w[8];
    memset(w, 0x5a, sizeof w);
    uint64_t late0, late, b, t, ns;
    nvn_capture_stats(&late0, &b, &t, &ns);
    /* the guest writes page p before take 2 and again after it */
    CHECK(!t_write(p + 100, 0xb2).faulted);
    uint64_t t2 = nvn_capture_take(m);
    CHECK(!t_write(p + 200, 0xc3).faulted);
    /* the replay of take 1 then writes p (open, written since take 2) and q (armed, unwritten since take 1) */
    nvn_replay_writes_force(1);
    nvn_capture_replay_begin(t1);
    nvn_replay_write(NVN_RW_REPORT, nvn_guest(m), p + 16, w, sizeof w);
    nvn_replay_write(NVN_RW_REPORT, nvn_guest(m), q + 16, w, sizeof w);
    CHECK_EQ(m[p + 16], 0x5a);
    CHECK_EQ(m[p + 100], 0xb2);
    CHECK_EQ(m[p + 200], 0xc3);
    /* take 1's replay: its own bytes where it wrote, take 1's bytes elsewhere on the page */
    CHECK_EQ(rw_read(t1, p + 16), 0x5a);
    CHECK_EQ(rw_read(t1, p + 23), 0x5a);
    CHECK_EQ(rw_read(t1, p + 100), 0xa1);
    CHECK_EQ(rw_read(t1, p + 200), 0xa1);
    /* take 2's replay (later in the stream): the write, and take 2's bytes elsewhere */
    CHECK_EQ(rw_read(t2, p + 16), 0x5a);
    CHECK_EQ(rw_read(t2, p + 100), 0xb2);
    CHECK_EQ(rw_read(t2, p + 200), 0xa1);
    /* take 3 copies p from live memory, the write with it */
    uint64_t t3 = nvn_capture_take(m);
    CHECK_EQ(rw_read(t3, p + 16), 0x5a);
    CHECK_EQ(rw_read(t3, p + 200), 0xc3);
    /* q stayed armed: read live by every take, and a guest write after the replay's still faults and is kept apart */
    CHECK(!nvn_track_page_dirty(q));
    CHECK_EQ(rw_read(t1, q + 16), 0x5a);
    CHECK_EQ(rw_read(t2, q + 16), 0x5a);
    uint64_t f0 = rw_faults();
    CHECK(!t_write(q + 300, 0xd5).faulted);
    CHECK_EQ(rw_faults(), f0 + 1);
    CHECK_EQ(rw_read(t1, q + 16), 0x5a);
    CHECK_EQ(rw_read(t1, q + 300), 0xa1);
    CHECK_EQ(rw_read(t3, q + 16), 0x5a);
    CHECK_EQ(rw_read(t3, q + 300), 0xa1);
    nvn_capture_stats(&late, &b, &t, &ns);
    CHECK_EQ(late, late0);
    rw_done(at);
}

/** @brief What the test's guest writes while a replay write has the page open: a byte outside the write. */
static void rw_window_write(uint64_t page) { hos.vm.base[page + 500] = 0x77; }

TEST(nvn_a_guest_write_while_a_replay_write_has_the_page_open_dirties_it)
{
    uint64_t t1 = 0, at = rw_setup(&t1), hp = hos.vm.host_page, p = at + 9 * hp;
    CHECK(at != 0);
    uint8_t *m = hos.vm.base, w[8];
    memset(w, 0x5a, sizeof w);
    uint64_t s0[8], s1[8];
    nvn_replay_write_stats(s0);
    nvn_replay_writes_force(1);
    nvn_capture_replay_begin(t1);
    nvn_track_write_window_hook(rw_window_write);
    nvn_replay_write(NVN_RW_FILL, nvn_guest(m), p + 16, w, sizeof w);
    nvn_track_write_window_hook(NULL);
    nvn_replay_write_stats(s1);
    CHECK_EQ(s1[4] - s0[4], 1u);
    /* the page counts as written: take 1's replay reads take 1's byte there, and the next take holds the write */
    CHECK(nvn_track_page_dirty(p));
    CHECK_EQ(rw_read(t1, p + 500), 0xa1);
    CHECK_EQ(rw_read(t1, p + 16), 0x5a);
    uint64_t t2 = nvn_capture_take(m);
    CHECK(!t_write(p + 500, 0x88).faulted);
    CHECK_EQ(rw_read(t2, p + 500), 0x77);
    CHECK_EQ(rw_read(t2, p + 16), 0x5a);
    rw_done(at);
}

TEST(nvn_a_replay_write_with_replay_writes_off_faults_as_a_guest_write)
{
    uint64_t t1 = 0, at = rw_setup(&t1), hp = hos.vm.host_page, p = at + 11 * hp;
    CHECK(at != 0);
    uint8_t *m = hos.vm.base, w[8];
    memset(w, 0x5a, sizeof w);
    uint64_t s0[8], s1[8], f0 = rw_faults();
    nvn_replay_write_stats(s0);
    nvn_replay_writes_force(0);
    nvn_capture_replay_begin(t1);
    nvn_replay_write(NVN_RW_COPY, nvn_guest(m), p + 16, w, sizeof w);
    CHECK_EQ(m[p + 16], 0x5a);
    CHECK_EQ(rw_faults(), f0 + 1);
    CHECK(nvn_track_page_dirty(p));
    nvn_replay_write_stats(s1);
    CHECK_EQ(s1[0], s0[0]);
    /* the page is taken for written since take 1, so take 1's replay reads take 1's bytes, not the write (as before) */
    CHECK_EQ(rw_read(t1, p + 16), 0xa1);
    rw_done(at);
}

TEST(nvn_a_released_watch_over_a_captured_page_leaves_it_to_the_next_take)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x80000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    CHECK(nvn_track_add(at, 4 * hp));
    nvn_track_collect(count_run, NULL);
    nvn_watch w;
    CHECK(nvn_watch_start(&w, at, 4 * hp));
    nvn_watch_release(at, 4 * hp);
    /* the release opened the pages; a guest write now does not fault, so the take must still copy them */
    CHECK(!t_write(at + hp + 4, 7).faulted);
    track_pages_seen = 0;
    nvn_track_collect(count_run, NULL);
    CHECK(track_pages_seen >= 1);
    /* and they are armed again: the next write faults and counts */
    track_pages_seen = 0;
    CHECK(!t_write(at + 2 * hp, 1).faulted);
    nvn_track_collect(count_run, NULL);
    CHECK(track_pages_seen >= 1);
    nvn_track_remove(at, 4 * hp);
}

TEST(nvn_a_replay_write_to_an_untracked_page_goes_straight_and_a_tracked_one_does_not)
{
    uint64_t t1 = 0, at = rw_setup(&t1), hp = hos.vm.host_page;
    CHECK(at != 0);
    uint8_t *m = hos.vm.base, w[8];
    memset(w, 0x6c, sizeof w);
    uint64_t far = at + 64 * hp, s0[8], s1[8];
    CHECK(!nvn_track_any(far, 8));
    CHECK(nvn_track_any(at + 3 * hp, 8));
    nvn_replay_writes_force(1);
    nvn_capture_replay_begin(t1);
    nvn_replay_write_stats(s0);
    /* an untracked page: written, and not counted among the locked writes */
    nvn_replay_write(NVN_RW_COPY, nvn_guest(m), far + 8, w, sizeof w);
    CHECK_EQ(m[far + 8], 0x6c);
    nvn_replay_write_stats(s1);
    CHECK_EQ(s1[0] - s0[0], 0u);
    /* a tracked page still takes the locked path */
    nvn_replay_write(NVN_RW_COPY, nvn_guest(m), at + 3 * hp + 8, w, sizeof w);
    nvn_replay_write_stats(s1);
    CHECK_EQ(s1[0] - s0[0], 1u);
    CHECK(!nvn_track_page_dirty(at + 3 * hp));
    rw_done(at);
}
