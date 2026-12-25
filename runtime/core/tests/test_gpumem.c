/**
 * @file test_gpumem.c
 * @brief The GPU memory report's accounting: a known set of bindings and times gives the exact table.
 */
#include "gpumem.h"
#include "runner.h"

#include <relift/settings.h>

#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

typedef struct lines {
    char text[64][640];
    int n;
} lines;

static void take(void *ctx, const char *line)
{
    lines *l = ctx;
    if (l->n < 64)
        snprintf(l->text[l->n++], sizeof l->text[0], "%s", line);
}

static bool has(const lines *l, const char *needle)
{
    for (int i = 0; i < l->n; i++)
        if (strstr(l->text[i], needle))
            return true;
    return false;
}

static void start(void)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_settings_set("gpu.profile", "true");
    rl_settings_set("gpu.profile_memory", "true");
    rl_gpumem_reset();
}

/** @brief One interval: a command binding the given pools, then the mark and its time. */
static void interval(const char *label, double ns, int nb, const uint64_t *key, const char *const *name,
                     const rl_gpumem_where *where, const uint32_t *use)
{
    rl_gpumem_command();
    for (int i = 0; i < nb; i++)
        rl_gpumem_bind(key[i], name[i], where[i], 1u << 20, 4096, use[i]);
    rl_gpumem_time(label, rl_gpumem_mark(label), ns);
}

TEST(gpumem_is_off_unless_both_settings_are_set)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_gpumem_reset();
    CHECK(!rl_gpumem_on());
    rl_settings_set("gpu.profile_memory", "true");
    rl_gpumem_reset();
    CHECK(!rl_gpumem_on());
    rl_settings_set("gpu.profile", "true");
    rl_gpumem_reset();
    CHECK(rl_gpumem_on());
    rl_settings_set("gpu.profile", "false");
    rl_gpumem_reset();
    CHECK_EQ(rl_gpumem_mark("x"), 0);
    lines l = { .n = 0 };
    rl_gpumem_report(1, take, &l);
    CHECK_EQ(l.n, 0);
}

TEST(gpumem_splits_time_by_where_the_memory_lives)
{
    start();
    uint64_t k[2] = { 0x1000, 0x2000 };
    const char *nm[2] = { "pool A", "pool B" };
    rl_gpumem_where host2[2] = { RL_GPUMEM_HOST, RL_GPUMEM_MIRROR };
    uint32_t atom[2] = { RL_GPUMEM_ATOMIC | RL_GPUMEM_LOAD, RL_GPUMEM_LOAD };
    interval("cs aaaa", 2.6e6, 2, k, nm, host2, atom);
    uint32_t ld[2] = { RL_GPUMEM_LOAD, RL_GPUMEM_STORE };
    interval("cs bbbb", 1.0e6, 2, k, nm, host2, ld);
    rl_gpumem_where dev[2] = { RL_GPUMEM_MIRROR, RL_GPUMEM_DEVICE };
    uint64_t k2[2] = { 0x3000, 0x4000 };
    const char *nm2[2] = { "pool C", "pool D" };
    interval("pass 1", 4.0e6, 2, k2, nm2, dev, ld);
    lines l = { .n = 0 };
    rl_gpumem_report(2, take, &l);
    CHECK(has(&l, "not frame time): host memory with stores or atomics 1.30 ms, host memory loads only 0.50 ms, device memory only 2.00 ms"));
    CHECK(has(&l, "GPU memory per present: 3.80 ms summed over the timed intervals"));
    CHECK(has(&l, "  2.00 ms    0.5 per present  pass 1: device memory only"));
    CHECK(has(&l, "  1.30 ms    0.5 per present  cs aaaa: host memory with stores or atomics"));
    CHECK(has(&l, "pool A (host, 1.0 MiB): 4.0 KiB bound, load+atomic"));
    CHECK(has(&l, "pool B (device mirror, 1.0 MiB): 4.0 KiB bound, load"));
    CHECK(has(&l, "pool D (device-local, 1.0 MiB): 4.0 KiB bound, store"));
}

TEST(gpumem_reports_counted_zero_duration_commands_once)
{
    start();
    uint64_t key = 1;
    const char *name = "device buffer";
    rl_gpumem_where where = RL_GPUMEM_DEVICE;
    uint32_t use = RL_GPUMEM_LOAD;
    interval("zero interval", 0, 1, &key, &name, &where, &use);
    interval("zero interval", 0, 1, &key, &name, &where, &use);
    interval("timed interval", 3e6, 1, &key, &name, &where, &use);
    lines l = { 0 };
    rl_gpumem_report(2, take, &l);
    CHECK(has(&l, "0.00 ms    1.0 per present  zero interval:"));
    CHECK(has(&l, "1.50 ms    0.5 per present  timed interval:"));
    unsigned seen = 0;
    for (int i = 0; i < l.n; i++)
        seen += strstr(l.text[i], "zero interval:") != NULL;
    CHECK_EQ(seen, 1);
    l.n = 0;
    interval("zero interval", 0, 1, &key, &name, &where, &use);
    rl_gpumem_report(2, take, &l);
    CHECK(has(&l, "0.00 ms    0.5 per present  zero interval:"));
}

TEST(gpumem_disabled_timestamps_drop_state_and_stop_collection)
{
    start();
    rl_gpumem_bind(3, "old", RL_GPUMEM_HOST, 4096, 4, RL_GPUMEM_LOAD);
    CHECK(rl_gpumem_mark("old"));
    rl_gpumem_set_ready(false);
    CHECK(!rl_gpumem_on());
    for (unsigned i = 0; i < 8192; i++) {
        rl_gpumem_command();
        rl_gpumem_bind(42, "off", RL_GPUMEM_DEVICE, 4096 + i % 2, 4, RL_GPUMEM_LOAD);
    }
    CHECK_EQ(rl_gpumem_mark("off"), 0);
    rl_gpumem_set_ready(true);
    CHECK(rl_gpumem_on());
    CHECK_EQ(rl_gpumem_mark("restart"), 0);
    lines l = { 0 };
    rl_gpumem_report(1, take, &l);
    CHECK(!has(&l, "GPU memory pool"));
}

TEST(gpumem_failed_queries_release_handles_without_charging_time)
{
    start();
    rl_gpumem_bind(1, "pending", RL_GPUMEM_HOST, 4096, 4, RL_GPUMEM_LOAD);
    uint32_t pending = rl_gpumem_mark("pending");
    for (unsigned i = 0; i < 8192; i++) {
        rl_gpumem_bind(1, "lost", RL_GPUMEM_DEVICE, 4096 + i % 2, 4, RL_GPUMEM_LOAD);
        uint32_t id = rl_gpumem_mark("lost");
        CHECK(id && id != pending);
        rl_gpumem_discard(id);
        rl_gpumem_time("discarded", id, 1e6);
    }
    lines l = { 0 };
    rl_gpumem_report(1, take, &l);
    CHECK(has(&l, "8192 intervals dropped"));
    CHECK(has(&l, "0.00 ms summed"));
    l.n = 0;
    rl_gpumem_bind_anywhere(RL_GPUMEM_STORE);
    rl_gpumem_time("kept", rl_gpumem_mark_live("kept", true), 2e6);
    rl_gpumem_cpu_pages(1, "removed", RL_GPUMEM_HOST, 4096, 1);
    rl_gpumem_bind_anywhere(RL_GPUMEM_STORE);
    rl_gpumem_time("gone", rl_gpumem_mark_live("gone", false), 3e6);
    rl_gpumem_time("pending", pending, 1e6);
    rl_gpumem_report(1, take, &l);
    CHECK(has(&l, "host memory with stores or atomics 2.00 ms, host memory loads only 1.00 ms, device memory only 3.00 ms"));
    CHECK(has(&l, "pending (host,"));
    CHECK(!has(&l, "intervals dropped"));
}

TEST(gpumem_report_releases_completed_keys)
{
    start();
    lines l = { 0 };
    for (unsigned i = 0; i < 8192; i++) {
        rl_gpumem_command();
        rl_gpumem_bind(i, "expired", RL_GPUMEM_DEVICE, 4096, 4, RL_GPUMEM_LOAD);
        rl_gpumem_time("x", rl_gpumem_mark("x"), 1e6);
        if (i % 128 == 127)
            rl_gpumem_report(1, take, &l);
    }
    l.n = 0;
    rl_gpumem_command();
    rl_gpumem_bind(0, "fresh", RL_GPUMEM_DEVICE, 4096, 4, RL_GPUMEM_LOAD);
    rl_gpumem_time("x", rl_gpumem_mark("x"), 1e6);
    rl_gpumem_report(1, take, &l);
    CHECK(has(&l, "fresh (device-local"));
    CHECK(!has(&l, "expired"));
}

TEST(gpumem_pending_bindings_survive_pool_pressure)
{
    start();
    for (uint64_t i = 1; i <= 511; i++)
        rl_gpumem_cpu_pages(i, "filler", RL_GPUMEM_DEVICE, 4096, 1);
    rl_gpumem_command();
    rl_gpumem_bind(512, "original", RL_GPUMEM_HOST, 4096, 4096, RL_GPUMEM_STORE);
    uint32_t old = rl_gpumem_mark("old");
    CHECK(old);
    rl_gpumem_cpu_pages(513, "unrelated", RL_GPUMEM_DEVICE, 8192, 1);
    rl_gpumem_time("old", old, 1e6);
    lines first = { 0 };
    rl_gpumem_report(1, take, &first);
    CHECK(has(&first, "host memory with stores or atomics 1.00 ms, host memory loads only 0.00 ms, device memory only 0.00 ms"));
    CHECK(has(&first, "original (host, 4.0 KiB): 4.0 KiB bound, store"));
    CHECK(has(&first, "pool original (host): GPU reads 0.0 (0 B bound), GPU writes 1.0 (4.0 KiB bound)"));
    CHECK(has(&first, "512 pools, CPU pages written 512.0"));
}

TEST(gpumem_retired_pool_survives_a_report_and_out_of_order_timestamps)
{
    start();
    rl_gpumem_command();
    rl_gpumem_bind(512, "original", RL_GPUMEM_HOST, 4096, 4096, RL_GPUMEM_STORE);
    uint32_t old = rl_gpumem_mark("old");
    CHECK(old);
    rl_gpumem_cpu_pages(512, "replacement", RL_GPUMEM_DEVICE, 8192, 1);
    lines first = { 0 };
    rl_gpumem_report(1, take, &first);
    CHECK(has(&first, "pool original (host): GPU reads 0.0 (0 B bound), GPU writes 1.0 (4.0 KiB bound)"));
    CHECK(has(&first, "1 pools, CPU pages written 1.0"));
    rl_gpumem_command();
    rl_gpumem_bind(512, "replacement", RL_GPUMEM_DEVICE, 8192, 8192, RL_GPUMEM_LOAD);
    rl_gpumem_time("new", rl_gpumem_mark("new"), 2e6);
    rl_gpumem_time("old", old, 1e6);
    rl_gpumem_cpu_pages(512, "resized", RL_GPUMEM_DEVICE, 16384, 1);
    lines second = { 0 };
    rl_gpumem_report(1, take, &second);
    CHECK(has(&second, "host memory with stores or atomics 1.00 ms, host memory loads only 0.00 ms, device memory only 2.00 ms"));
    CHECK(has(&second, "original (host, 4.0 KiB): 4.0 KiB bound, store"));
    CHECK(has(&second, "replacement (device-local, 8.0 KiB): 8.0 KiB bound, load"));
    CHECK(!has(&second, "resized"));
}

TEST(gpumem_class_is_fixed_at_mark_even_when_binding_details_are_full)
{
    start();
    rl_gpumem_command();
    rl_gpumem_bind_anywhere(RL_GPUMEM_STORE);
    uint32_t device = rl_gpumem_mark("device");
    rl_gpumem_command();
    for (uint64_t i = 0; i < 24; i++)
        rl_gpumem_bind(i, "filler", RL_GPUMEM_DEVICE, 4096, 4096, RL_GPUMEM_LOAD);
    rl_gpumem_bind(24, "moving", RL_GPUMEM_HOST, 4096, 4096, RL_GPUMEM_LOAD);
    uint32_t host = rl_gpumem_mark("host");
    rl_gpumem_time("device", device, 2e6);
    rl_gpumem_cpu_pages(24, "moving", RL_GPUMEM_DEVICE, 4096, 1);
    rl_gpumem_bind_anywhere(RL_GPUMEM_STORE);
    rl_gpumem_time("migrated", rl_gpumem_mark("migrated"), 3e6);
    rl_gpumem_time("host", host, 1e6);
    lines l = { 0 };
    rl_gpumem_report(1, take, &l);
    CHECK(has(&l, "host memory with stores or atomics 0.00 ms, host memory loads only 1.00 ms, device memory only 5.00 ms"));
    CHECK(has(&l, "and 1 more bindings"));
}

TEST(gpumem_counts_reads_and_writes_per_command_and_cpu_pages)
{
    start();
    rl_gpumem_command();
    rl_gpumem_bind(7, "pool Z", RL_GPUMEM_HOST, 1 << 20, 4096, RL_GPUMEM_LOAD);
    rl_gpumem_bind(7, "pool Z", RL_GPUMEM_HOST, 1 << 20, 4096, RL_GPUMEM_LOAD | RL_GPUMEM_STORE);
    rl_gpumem_command();
    rl_gpumem_bind(7, "pool Z", RL_GPUMEM_HOST, 1 << 20, 8192, RL_GPUMEM_STORE);
    rl_gpumem_command();
    rl_gpumem_bind(7, "pool Z", RL_GPUMEM_HOST, 1 << 20, 4096, RL_GPUMEM_LOAD);
    rl_gpumem_cpu_pages(7, "pool Z", RL_GPUMEM_HOST, 1 << 20, 6);
    rl_gpumem_cpu_pages(8, "pool Q", RL_GPUMEM_HOST, 4096, 5);
    rl_gpumem_time("cs z", rl_gpumem_mark("cs z"), 1e6);
    lines l = { .n = 0 };
    rl_gpumem_report(2, take, &l);
    CHECK(has(&l, "GPU memory pool pool Z (host): GPU reads 1.0 (12.0 KiB bound), GPU writes 1.0 (12.0 KiB bound), CPU pages written 3.0 per present"));
    CHECK(has(&l, "GPU memory pools not listed: 1 pools, CPU pages written 2.5 per present"));
    lines m = { .n = 0 };
    rl_gpumem_report(2, take, &m);
    CHECK(!has(&m, "GPU memory pool"));
}

TEST(gpumem_counts_transfers_and_fallbacks_per_present)
{
    start();
    rl_gpumem_count(RL_GPUMEM_UPLOAD_BYTES, 3u << 20);
    rl_gpumem_count(RL_GPUMEM_READBACK_BYTES, 1u << 20);
    rl_gpumem_count(RL_GPUMEM_MIRROR_UPLOAD_BYTES, 512u << 10);
    rl_gpumem_count(RL_GPUMEM_FALLBACK_ALL_STORE, 4);
    rl_gpumem_count(RL_GPUMEM_FALLBACK_UNMARKED, 2);
    rl_gpumem_count(RL_GPUMEM_FALLBACK_DEVICE, 1);
    lines l = { .n = 0 };
    rl_gpumem_report(2, take, &l);
    CHECK(has(&l, "uploads 1.5 MiB, readbacks 512.0 KiB, mirror uploads 256.0 KiB; full-readback fallbacks: all-store 2.00, "
                  "unmarked store 1.00, write ranges lost 0.00, device may write 0.50"));
}

TEST(gpumem_a_store_through_built_addresses_is_host_time_with_a_host_pool)
{
    start();
    rl_gpumem_command();
    rl_gpumem_bind_anywhere(RL_GPUMEM_STORE);
    rl_gpumem_time("cs q", rl_gpumem_mark("cs q"), 1e6);
    lines l = { .n = 0 };
    rl_gpumem_report(1, take, &l);
    CHECK(has(&l, "device memory only 1.00 ms"));
    CHECK(has(&l, "+ accesses outside the listed bindings: not attributed (stores through addresses the program builds: store)"));
    rl_gpumem_bind(1, "pool H", RL_GPUMEM_HOST, 4096, 4096, RL_GPUMEM_LOAD);
    rl_gpumem_time("cs r", rl_gpumem_mark("cs r"), 1e6);
    rl_gpumem_command();
    rl_gpumem_bind_anywhere(RL_GPUMEM_ATOMIC);
    rl_gpumem_time("cs q", rl_gpumem_mark("cs q"), 2e6);
    lines m = { .n = 0 };
    rl_gpumem_report(1, take, &m);
    CHECK(has(&m, "host memory with stores or atomics 2.00 ms, host memory loads only 1.00 ms"));
}

TEST(gpumem_a_pool_bound_twice_in_one_command_reads_once_and_sums_its_bytes)
{
    start();
    /* One command binds the pool in two slots (loads of 4096 and 8192 bytes): one read, 12 KiB bound. */
    rl_gpumem_command();
    rl_gpumem_bind(9, "pool Y", RL_GPUMEM_HOST, 1 << 20, 4096, RL_GPUMEM_LOAD);
    rl_gpumem_bind(9, "pool Y", RL_GPUMEM_HOST, 1 << 20, 8192, RL_GPUMEM_LOAD);
    rl_gpumem_time("cs y", rl_gpumem_mark("cs y"), 1e6);
    lines l = { .n = 0 };
    rl_gpumem_report(1, take, &l);
    CHECK(has(&l, "pool Y (host): GPU reads 1.0 (12.0 KiB bound), GPU writes 0.0 (0 B bound)"));
    /* The interval's own line merges the two slots too, capped by the pool's size. */
    CHECK(has(&l, "pool Y (host, 1.0 MiB): 12.0 KiB bound, load"));
}

#if !defined(_WIN32)
static void count_in_handler(int sig)
{
    (void)sig;
    rl_gpumem_count(RL_GPUMEM_UPLOAD_BYTES, 4096);
}

static void raise_in_sink(void *ctx, const char *line)
{
    (void)line;
    int *lines_seen = ctx;
    if (++*lines_seen == 2)
        raise(SIGUSR1);
}

#endif

#if defined(_WIN32)
TEST(gpumem_a_count_from_a_signal_handler_does_not_wait_for_the_report_lock)
{
    t_skip("needs a POSIX signal handler (SIGUSR1) to interrupt the report; Windows has no SIGUSR1");
}
#else
TEST(gpumem_a_count_from_a_signal_handler_does_not_wait_for_the_report_lock)
{
    start();
    CHECK(rl_gpumem_on());
    struct sigaction sa = { .sa_handler = count_in_handler }, old;
    sigemptyset(&sa.sa_mask);
    CHECK_EQ(sigaction(SIGUSR1, &sa, &old), 0);
    rl_gpumem_count(RL_GPUMEM_UPLOAD_BYTES, 4096);
    int lines_seen = 0;
    rl_gpumem_report(1, raise_in_sink, &lines_seen);
    CHECK(lines_seen >= 2);
    lines l = { .n = 0 };
    rl_gpumem_report(1, take, &l);
    CHECK(has(&l, "uploads 4.0 KiB,"));
    sigaction(SIGUSR1, &old, NULL);
}
#endif

enum { COUNTERS = 4, ADDS = 20000 };

static void *adder(void *arg)
{
    (void)arg;
    for (int i = 0; i < ADDS; i++)
        rl_gpumem_count(RL_GPUMEM_FALLBACK_UNMARKED, 1);
    return NULL;
}

TEST(gpumem_counts_from_many_threads_add_up_exactly)
{
    start();
    pthread_t th[COUNTERS];
    for (int i = 0; i < COUNTERS; i++)
        CHECK_EQ(pthread_create(&th[i], NULL, adder, NULL), 0);
    for (int i = 0; i < COUNTERS; i++)
        pthread_join(th[i], NULL);
    lines l = { .n = 0 };
    rl_gpumem_report(1, take, &l);
    CHECK(has(&l, "unmarked store 80000.00,"));
}
