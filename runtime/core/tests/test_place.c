/**
 * @file test_place.c
 * @brief The render thread's core (place.h): which core is kept on SMT,
 * big.LITTLE and hybrid CPUs, none with few cores, and the sysfs reading.
 */
#include "place.h"
#include "runner.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ftw.h>
#include <sys/stat.h>
#include <unistd.h>

/** @brief n cores of one or two logical processors (second = first + smt when smt), capacity caps[i] (1024 when NULL). */
static int cores_of(rl_place_core *c, int n, int smt, const uint32_t *caps)
{
    for (int i = 0; i < n; i++) {
        memset(&c[i], 0, sizeof c[i]);
        c[i].cpu[c[i].n++] = (uint16_t)i;
        if (smt)
            c[i].cpu[c[i].n++] = (uint16_t)(i + smt);
        c[i].capacity = caps ? caps[i] : 1024;
        c[i].allowed = true;
    }
    return n;
}

TEST(place_role_affinity_uses_fast_allowed_cpus_with_both_smt_lanes)
{
    const uint32_t caps[] = {512, 825, 1024, 2048};
    rl_place_core c[4];
    cores_of(c, 4, 4, caps);
    c[3].allowed = false;
    const uint64_t allowed[RL_PLACE_CPUS / 64] = {0x77};
    uint64_t fast[RL_PLACE_CPUS / 64];
    CHECK_EQ(rl_place_role_plan(c, 4, allowed, fast), 641);
    CHECK_EQ(fast[0], 0x66);
}

TEST(place_keeps_legacy_policy_on_uniform_or_disabled_topology)
{
    rl_place_core c[4];
    const uint64_t allowed[RL_PLACE_CPUS / 64] = {0xff};
    uint64_t fast[RL_PLACE_CPUS / 64];
    CHECK_EQ(rl_place_role_plan(c, cores_of(c, 4, 4, NULL), allowed, fast), 0);
    CHECK_EQ(fast[0], 0);
    CHECK_EQ(rl_place_role_arms(0), 0);
    CHECK_EQ(rl_place_role_arms(5), 0);
    CHECK_EQ(rl_place_role_arms(4), RL_PLACE_AFFINITY | RL_PLACE_UCLAMP | RL_PLACE_HINT);
}

TEST(place_retires_only_a_globally_unsupported_clamp)
{
    CHECK(rl_place_clamp_unavailable(EOPNOTSUPP));
    CHECK(rl_place_clamp_unavailable(ENOSYS));
    CHECK(rl_place_clamp_unavailable(EINVAL));
    CHECK(rl_place_clamp_unavailable(EPERM));
    CHECK(!rl_place_clamp_unavailable(ESRCH));
    CHECK(!rl_place_clamp_unavailable(EINTR));
    CHECK(!rl_place_clamp_unavailable(0));
}

TEST(place_keeps_the_last_core_with_its_smt_sibling)
{
    rl_place_core c[16];
    /* A 7950X: 16 cores, siblings n and n+16. */
    CHECK_EQ(rl_place_pick(c, cores_of(c, 16, 16, NULL)), 15);
    CHECK_EQ(c[15].cpu[1], 31);
    /* An 8-core: core 7 (logical 7 and 15). */
    CHECK_EQ(rl_place_pick(c, cores_of(c, 8, 8, NULL)), 7);
}

TEST(place_keeps_nothing_below_four_cores)
{
    rl_place_core c[4];
    CHECK_EQ(rl_place_pick(c, cores_of(c, 3, 3, NULL)), -1);
    CHECK_EQ(rl_place_pick(c, cores_of(c, 4, 0, NULL)), 3);
    CHECK_EQ(rl_place_pick(c, 0), -1);
}

TEST(place_picks_a_big_core_on_big_little)
{
    rl_place_core c[8];
    /* Snapdragon 8 Gen 2 (the Thor): 3 little, 4 big, 1 prime. */
    const uint32_t thor[8] = { 325, 325, 325, 825, 825, 825, 825, 1024 };
    CHECK_EQ(rl_place_pick(c, cores_of(c, 8, 0, thor)), 7);
    /* Prime first in numbering: still the prime. */
    const uint32_t first[8] = { 1024, 825, 825, 825, 825, 325, 325, 325 };
    CHECK_EQ(rl_place_pick(c, cores_of(c, 8, 0, first)), 0);
    /* 2 big and 6 little: too few big cores to give one away. */
    const uint32_t two[8] = { 400, 400, 400, 400, 400, 400, 1024, 1024 };
    CHECK_EQ(rl_place_pick(c, cores_of(c, 8, 0, two)), -1);
}

TEST(place_picks_a_performance_core_on_a_hybrid_cpu)
{
    rl_place_core c[20];
    /* An i7-13700K: 8 P cores with SMT (0-15), 12 E cores (16-27); E cores listed last. */
    for (int i = 0; i < 20; i++) {
        memset(&c[i], 0, sizeof c[i]);
        c[i].allowed = true;
        if (i < 8) {
            c[i].cpu[c[i].n++] = (uint16_t)(2 * i);
            c[i].cpu[c[i].n++] = (uint16_t)(2 * i + 1);
            c[i].capacity = 1024;
        } else {
            c[i].cpu[c[i].n++] = (uint16_t)(8 + i);
            c[i].capacity = 512;
        }
    }
    CHECK_EQ(rl_place_pick(c, 20), 7);
}

TEST(place_only_counts_cores_the_process_may_run_on_wholly)
{
    rl_place_core c[16];
    cores_of(c, 16, 16, NULL);
    /* Kept off logical 31 (taskset): core 15 is not wholly allowed, core 14 is kept. */
    c[15].allowed = false;
    CHECK_EQ(rl_place_pick(c, 16), 14);
    /* Kept to 3 cores: none. */
    for (int i = 3; i < 16; i++)
        c[i].allowed = false;
    CHECK_EQ(rl_place_pick(c, 16), -1);
}

#define W (RL_PLACE_CPUS / 64)

/** @brief Whether the guest_cores sets are pairwise disjoint and each lies within allowed and outside avoid. */
static bool sets_disjoint(const uint64_t *sets, int guest_cores, const uint64_t *allowed, const uint64_t *avoid)
{
    for (int w = 0; w < W; w++) {
        uint64_t seen = 0;
        for (int g = 0; g < guest_cores; g++) {
            uint64_t s = sets[g * W + w];
            if ((s & seen) || (s & ~allowed[w]) || (avoid && (s & avoid[w])))
                return false;
            seen |= s;
        }
    }
    return true;
}

TEST(place_core_plan_gives_each_guest_core_its_own_physical_cores)
{
    rl_place_core c[16];
    cores_of(c, 16, 16, NULL);
    const uint64_t allowed[W] = { 0xffffffffull };
    uint64_t sets[3 * W];
    CHECK_EQ(rl_place_core_plan(c, 16, allowed, NULL, 3, sets), 3);
    CHECK(sets_disjoint(sets, 3, allowed, NULL));
    CHECK_EQ(sets[0], 0x92499249ull);
    CHECK_EQ(sets[W], 0x24922492ull);
    CHECK_EQ(sets[2 * W], 0x49244924ull);
    CHECK_EQ(sets[0] | sets[W] | sets[2 * W], allowed[0]);
}

TEST(place_core_plan_keeps_guest_cores_off_the_render_core)
{
    rl_place_core c[16];
    cores_of(c, 16, 16, NULL);
    const uint64_t allowed[W] = { 0xffffffffull };
    const uint64_t render[W] = { (1ull << 15) | (1ull << 31) };
    uint64_t sets[3 * W];
    CHECK_EQ(rl_place_core_plan(c, 16, allowed, render, 3, sets), 3);
    CHECK(sets_disjoint(sets, 3, allowed, render));
    CHECK_EQ(sets[0] | sets[W] | sets[2 * W], allowed[0] & ~render[0]);
}

TEST(place_core_plan_gives_every_guest_core_a_fast_core_on_big_little)
{
    rl_place_core c[8];
    const uint32_t thor[8] = { 325, 325, 325, 825, 825, 825, 825, 1024 };
    cores_of(c, 8, 0, thor);
    const uint64_t allowed[W] = { 0xff };
    const uint64_t render[W] = { 0x80 };
    uint64_t sets[3 * W];
    CHECK_EQ(rl_place_core_plan(c, 8, allowed, render, 3, sets), 3);
    CHECK(sets_disjoint(sets, 3, allowed, render));
    for (int g = 0; g < 3; g++)
        CHECK(sets[g * W] & 0x78);
    CHECK_EQ(sets[0] | sets[W] | sets[2 * W], 0x7f);
}

TEST(place_core_plan_never_uses_cpus_the_process_may_not_run_on)
{
    rl_place_core c[8];
    cores_of(c, 8, 0, NULL);
    const uint64_t allowed[W] = { 0x37 };
    for (int i = 0; i < 8; i++)
        c[i].allowed = (allowed[0] >> i) & 1;
    uint64_t sets[3 * W];
    CHECK_EQ(rl_place_core_plan(c, 8, allowed, NULL, 3, sets), 3);
    CHECK(sets_disjoint(sets, 3, allowed, NULL));
    CHECK_EQ(sets[0] | sets[W] | sets[2 * W], allowed[0]);
    c[3].allowed = true;
    CHECK_EQ(rl_place_core_plan(c, 8, allowed, NULL, 3, sets), 3);
    CHECK_EQ((sets[0] | sets[W] | sets[2 * W]) & 0x8, 0);
}

TEST(place_core_plan_shares_the_cpus_when_too_few_cores_remain)
{
    rl_place_core c[4];
    cores_of(c, 4, 4, NULL);
    const uint64_t allowed[W] = { 0xff };
    const uint64_t render[W] = { 0x88 };
    uint64_t sets[4 * W];
    memset(sets, 0xa5, sizeof sets);
    CHECK_EQ(rl_place_core_plan(c, 4, allowed, render, 4, sets), 0);
    for (int i = 0; i < 4 * W; i++)
        CHECK_EQ(sets[i], 0);
    CHECK_EQ(rl_place_core_plan(c, 4, allowed, render, 3, sets), 3);
    CHECK(sets_disjoint(sets, 3, allowed, render));
    CHECK_EQ(rl_place_core_plan(c, 4, allowed, NULL, 1, sets), 0);
    CHECK_EQ(sets[0], 0);
    CHECK_EQ(rl_place_core_plan(c, 4, allowed, NULL, 0, sets), 0);
}

TEST(place_core_plan_is_a_no_op_on_hosts_without_topology)
{
    rl_place_core c[1];
    const uint64_t allowed[W] = { 0xff };
    uint64_t sets[3 * W];
    memset(sets, 0xa5, sizeof sets);
    CHECK_EQ(rl_place_core_plan(c, 0, allowed, NULL, 3, sets), 0);
    for (int i = 0; i < 3 * W; i++)
        CHECK_EQ(sets[i], 0);
}

/** @brief 64 cores in two Windows processor groups of 32 SMT cores each: core i in group i / 32, siblings 2k, 2k+1. */
static void two_groups(rl_place_core *c)
{
    for (int i = 0; i < 64; i++) {
        memset(&c[i], 0, sizeof c[i]);
        unsigned base = (unsigned)(i / 32) * 64u + (unsigned)(i % 32) * 2u;
        c[i].cpu[c[i].n++] = (uint16_t)base;
        c[i].cpu[c[i].n++] = (uint16_t)(base + 1u);
        c[i].capacity = 1024;
        c[i].allowed = true;
    }
}

TEST(place_core_group_names_the_group_holding_most_of_a_set)
{
    uint64_t set[W] = { 0 };
    uint16_t group = 9;
    uint64_t mask = 9;
    CHECK(!rl_place_core_group(set, &group, &mask));
    set[0] = 0x3;
    set[1] = 0xf0;
    CHECK(rl_place_core_group(set, &group, &mask));
    CHECK_EQ(group, 1);
    CHECK_EQ(mask, 0xf0);
    set[0] = 0xff;
    CHECK(rl_place_core_group(set, &group, &mask));
    CHECK_EQ(group, 0);
    CHECK_EQ(mask, 0xff);
}

TEST(place_grouped_plan_gives_every_core_a_whole_set_in_one_processor_group)
{
    rl_place_core c[64];
    two_groups(c);
    const uint64_t allowed[W] = { ~0ull, ~0ull };
    const uint64_t render[W] = { 0x3ull << 62 };
    uint64_t sets[3 * W];
    CHECK_EQ(rl_place_core_plan_grouped(c, 64, allowed, render, 3, sets), 3);
    CHECK(sets_disjoint(sets, 3, allowed, render));
    for (int g = 0; g < 3; g++) {
        uint16_t group = 9;
        uint64_t mask = 0;
        CHECK(rl_place_core_group(&sets[g * W], &group, &mask));
        CHECK(mask != 0);
        int words = 0;
        for (int w = 0; w < W; w++)
            words += sets[g * W + w] != 0;
        CHECK_EQ(words, 1);
        CHECK_EQ(mask, sets[g * W + group]);
    }
}

TEST(place_flat_plan_spreads_a_core_over_both_processor_groups)
{
    rl_place_core c[64];
    two_groups(c);
    const uint64_t allowed[W] = { ~0ull, ~0ull };
    uint64_t sets[3 * W];
    CHECK_EQ(rl_place_core_plan(c, 64, allowed, NULL, 3, sets), 3);
    CHECK(sets[0] != 0 && sets[1] != 0);
}

TEST(place_grouped_plan_uses_the_group_with_most_usable_cores)
{
    rl_place_core c[64];
    two_groups(c);
    const uint64_t allowed[W] = { 0xf, ~0ull };
    for (int i = 2; i < 32; i++)
        c[i].allowed = false;
    uint64_t sets[3 * W];
    CHECK_EQ(rl_place_core_plan_grouped(c, 64, allowed, NULL, 3, sets), 3);
    for (int g = 0; g < 3; g++) {
        uint16_t group = 9;
        uint64_t mask = 0;
        CHECK(rl_place_core_group(&sets[g * W], &group, &mask));
        CHECK_EQ(group, 1);
        CHECK(mask != 0);
        CHECK_EQ(sets[g * W], 0);
    }
    CHECK_EQ(sets[W + 1] | sets[1] | sets[2 * W + 1], allowed[1]);
}

TEST(place_grouped_plan_shares_when_no_group_has_enough_cores)
{
    rl_place_core c[64];
    two_groups(c);
    const uint64_t allowed[W] = { 0xf, 0xf };
    for (int i = 0; i < 64; i++)
        c[i].allowed = i % 32 < 2;
    uint64_t sets[3 * W];
    memset(sets, 0xa5, sizeof sets);
    CHECK_EQ(rl_place_core_plan_grouped(c, 64, allowed, NULL, 3, sets), 0);
    for (int i = 0; i < 3 * W; i++)
        CHECK_EQ(sets[i], 0);
}

TEST(place_parses_cpu_lists)
{
    uint64_t b[RL_PLACE_CPUS / 64];
    CHECK(rl_place_parse_list("0-3,8,10-11\n", b));
    CHECK_EQ(b[0], 0xd0full);
    CHECK(rl_place_parse_list("64", b));
    CHECK_EQ(b[1], 1ull);
    CHECK(!rl_place_parse_list("3-1", b));
    CHECK(!rl_place_parse_list("x", b));
}

static void put_file(const char *root, const char *rel, const char *text)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", root, rel);
    for (char *p = path + strlen(root) + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            mkdir(path, 0700);
            *p = '/';
        }
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    fputs(text, f);
    fclose(f);
}

static int remove_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static void sysfs_checks(const char *root)
{
    /* 4 cores, SMT pairs n and n+4, core 1 faster; cpu 3 and 7 use the older file name. */
    put_file(root, "devices/system/cpu/possible", "0-7\n");
    for (int i = 0; i < 8; i++) {
        char rel[128], list[16];
        snprintf(rel, sizeof rel, "devices/system/cpu/cpu%d/topology/%s", i,
                 i % 4 == 3 ? "thread_siblings_list" : "core_cpus_list");
        snprintf(list, sizeof list, "%d,%d\n", i % 4, i % 4 + 4);
        put_file(root, rel, list);
        snprintf(rel, sizeof rel, "devices/system/cpu/cpu%d/cpu_capacity", i);
        put_file(root, rel, i % 4 == 1 ? "1024\n" : "900\n");
    }
    uint64_t allowed[RL_PLACE_CPUS / 64] = { 0xff };
    rl_place_core c[8];
    int n = rl_place_read_sysfs(root, allowed, c, 8);
    CHECK_EQ(n, 4);
    CHECK_EQ(c[3].n, 2);
    CHECK_EQ(c[3].cpu[1], 7);
    CHECK_EQ(c[1].capacity, 1024u);
    CHECK_EQ(rl_place_pick(c, n), 1);
    /* Logical 5 not allowed: core 1 is out, the last core of the rest is kept. */
    allowed[0] = 0xdf;
    n = rl_place_read_sysfs(root, allowed, c, 8);
    CHECK(!c[1].allowed);
    CHECK_EQ(rl_place_pick(c, n), -1);
    /* Intel hybrid: cpu_core/cpus marks the performance cores over cpu_capacity. */
    allowed[0] = 0xff;
    put_file(root, "devices/cpu_core/cpus", "0,2-4,6-7\n");
    n = rl_place_read_sysfs(root, allowed, c, 8);
    CHECK_EQ(c[1].capacity, 512u);
    CHECK_EQ(c[3].capacity, 1024u);
}

TEST(place_reads_no_cores_from_empty_sysfs)
{
    char root[256];
    int len = snprintf(root, sizeof root, "%s/rl-place-XXXXXX", t_tmpdir());
    if (!T_CHECK_SETUP(len > 0 && (size_t)len < sizeof root && mkdtemp(root)))
        return;
    uint64_t allowed[RL_PLACE_CPUS / 64] = { 0xff };
    rl_place_core core;
    int n = rl_place_read_sysfs(root, allowed, &core, 1);
    nftw(root, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    CHECK_EQ(n, 0);
}

TEST(place_reads_sysfs_smt_and_capacity)
{
    char root[256];
    snprintf(root, sizeof root, "%s/rl-place-XXXXXX", t_tmpdir());
    CHECK(mkdtemp(root) != NULL);
    sysfs_checks(root);
    nftw(root, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
}

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <sys/syscall.h>
#include <unistd.h>

static void *warm_worker_affinity(void *out)
{
    rl_place_compile_thread();
    return (void *)(intptr_t)sched_getaffinity(0, sizeof(cpu_set_t), out);
}

TEST(place_compile_worker_can_escape_the_inherited_render_core)
{
    if (rl_place_impure(true) < 0)
        return;
    cpu_set_t all, kept, rest, actual;
    CHECK_EQ(sched_getaffinity(0, sizeof all, &all), 0);
    rl_place_render_tick(true, 0);
    CHECK_EQ(sched_getaffinity(0, sizeof kept, &kept), 0);
    CPU_XOR(&rest, &all, &kept);
    pthread_t worker;
    if (T_CHECK_SETUP(pthread_create(&worker, NULL, warm_worker_affinity, &actual) == 0)) {
        void *result;
        CHECK_EQ(pthread_join(worker, &result), 0);
        CHECK_EQ((intptr_t)result, 0);
        CHECK(CPU_EQUAL(&actual, &rest));
    }
    rl_place_render_tick(false, 1);
}

static sem_t g_ready, g_go;
static volatile pid_t g_child_tid;

static void *child_main(void *a)
{
    (void)a;
    g_child_tid = (pid_t)syscall(SYS_gettid);
    sem_post(&g_ready);
    sem_wait(&g_go);
    return NULL;
}

TEST(place_keeps_each_ab_arm_pure_when_threads_start_mid_arm)
{
    if (rl_place_impure(true) < 0) {
        fprintf(stderr, "place: this host keeps no core (fewer than 4 big cores); the arm check does not apply\n");
        return;
    }
    sem_init(&g_ready, 0, 0);
    sem_init(&g_go, 0, 0);
    rl_place_render_tick(true, 0);
    cpu_set_t kept;
    CHECK(sched_getaffinity(0, sizeof kept, &kept) == 0);
    pthread_t t;
    CHECK(pthread_create(&t, NULL, child_main, NULL) == 0); /* inherits the kept core, as a driver worker does */
    sem_wait(&g_ready);
    CHECK_EQ(rl_place_impure(true), 1);
    rl_place_render_tick(true, 60);
    CHECK_EQ(rl_place_impure(true), 0);
    rl_place_render_tick(false, 61);
    CHECK_EQ(rl_place_impure(false), 0);
    /* A thread started during the off flip's pass keeps the mask without the core: the off arm's own passes fix it. */
    cpu_set_t all, rest;
    CHECK(sched_getaffinity(0, sizeof all, &all) == 0);
    CPU_XOR(&rest, &all, &kept);
    CHECK(sched_setaffinity(g_child_tid, sizeof rest, &rest) == 0);
    CHECK_EQ(rl_place_impure(false), 1);
    rl_place_render_tick(false, 121);
    CHECK_EQ(rl_place_impure(false), 0);
    sem_post(&g_go);
    pthread_join(t, NULL);
}
#endif

#if defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>

static struct {
    qos_class_t q[16];
    int rel[16];
    int n;
} g_qos;

static void qos_note(void)
{
    qos_class_t q = QOS_CLASS_UNSPECIFIED;
    int rel = 0;
    pthread_get_qos_class_np(pthread_self(), &q, &rel);
    if (g_qos.n < 16) {
        g_qos.q[g_qos.n] = q;
        g_qos.rel[g_qos.n++] = rel;
    }
}

static void *core_holder_main(void *a)
{
    (void)a;
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, -3);
    qos_note();
    rl_place_guest_thread();
    qos_note();
    for (int r = 0; r < 3; r++) {
        rl_place_guest_core(r % 3, 3);
        qos_note();
        rl_place_guest_core_release();
        qos_note();
    }
    return NULL;
}

TEST(place_raises_only_an_emulated_cores_holder_to_user_interactive_on_apple)
{
    pthread_t t;
    memset(&g_qos, 0, sizeof g_qos);
    CHECK(pthread_create(&t, NULL, core_holder_main, NULL) == 0);
    pthread_join(t, NULL);
    CHECK_EQ(g_qos.n, 8);
    CHECK_EQ(g_qos.q[0], QOS_CLASS_UTILITY);
    CHECK_EQ(g_qos.rel[0], -3);
    CHECK_EQ(g_qos.q[1], QOS_CLASS_UTILITY);
    CHECK_EQ(g_qos.rel[1], -3);
    for (int r = 0; r < 3; r++) {
        CHECK_EQ(g_qos.q[2 + 2 * r], QOS_CLASS_USER_INTERACTIVE);
        CHECK_EQ(g_qos.q[3 + 2 * r], QOS_CLASS_UTILITY);
        CHECK_EQ(g_qos.rel[3 + 2 * r], -3);
    }
}

static void *refused_main(void *a)
{
    (void)a;
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, -3);
    rl_place_test_fail_qos(1);
    rl_place_guest_core(0, 3);
    qos_note();
    rl_place_guest_core_release();
    qos_note();
    rl_place_guest_core(1, 3);
    qos_note();
    rl_place_test_fail_qos(1);
    rl_place_guest_core_release();
    qos_note();
    rl_place_guest_core_release();
    qos_note();
    return NULL;
}

TEST(place_keeps_a_holders_own_class_when_the_host_refuses_a_change_on_apple)
{
    pthread_t t;
    memset(&g_qos, 0, sizeof g_qos);
    CHECK(pthread_create(&t, NULL, refused_main, NULL) == 0);
    pthread_join(t, NULL);
    rl_place_test_fail_qos(0);
    CHECK_EQ(g_qos.n, 5);
    CHECK_EQ(g_qos.q[0], QOS_CLASS_UTILITY);
    CHECK_EQ(g_qos.rel[0], -3);
    CHECK_EQ(g_qos.q[1], QOS_CLASS_UTILITY);
    CHECK_EQ(g_qos.rel[1], -3);
    CHECK_EQ(g_qos.q[2], QOS_CLASS_USER_INTERACTIVE);
    CHECK_EQ(g_qos.q[3], QOS_CLASS_USER_INTERACTIVE);
    CHECK_EQ(g_qos.q[4], QOS_CLASS_UTILITY);
    CHECK_EQ(g_qos.rel[4], -3);
}
#endif

#if defined(__linux__)
#include <sys/wait.h>

TEST(place_batch_policy_replaces_only_the_normal_policy)
{
    CHECK_EQ(rl_place_batch_policy(SCHED_OTHER), SCHED_BATCH);
    CHECK_EQ(rl_place_batch_policy(SCHED_BATCH), SCHED_BATCH);
    CHECK_EQ(rl_place_batch_policy(SCHED_IDLE), SCHED_IDLE);
    CHECK_EQ(rl_place_batch_policy(SCHED_FIFO), SCHED_FIFO);
    CHECK_EQ(rl_place_batch_policy(SCHED_RR), SCHED_RR);
    CHECK_EQ(rl_place_batch_policy(6), 6);
}

enum { POLICY_BATCH = 1, POLICY_OTHER = 2, POLICY_IDLE = 3, POLICY_ELSE = 4, PLACED = 8, CHILD_AFFINITY = 40,
       CHILD_IDLE = 41 };

/**
 * @brief Run as a new process with RL_PLACE_POLICY_CHILD set to its CPU count (0: all allowed; at most the allowed
 * ones, so 1 on a one-CPU host) and RL_PLACE_POLICY_IDLE
 * when it starts in SCHED_IDLE: places itself on emulated core 0 of 3 and exits with its policy, plus PLACED when the
 * plan gave the emulated cores CPUs of their own; CHILD_AFFINITY or CHILD_IDLE when its setup failed. Elsewhere a test
 * that passes.
 */
TEST(place_guest_core_policy_child)
{
    const char *n = getenv("RL_PLACE_POLICY_CHILD");
    if (!n)
        return;
    int cpus = atoi(n);
    cpu_set_t m, x;
    if (cpus > 0) {
        if (sched_getaffinity(0, sizeof m, &m) != 0 || CPU_COUNT(&m) == 0)
            _exit(CHILD_AFFINITY);
        int want = CPU_COUNT(&m) < cpus ? CPU_COUNT(&m) : cpus;
        CPU_ZERO(&x);
        for (int i = 0, k = 0; i < CPU_SETSIZE && k < want; i++)
            if (CPU_ISSET(i, &m)) {
                CPU_SET(i, &x);
                k++;
            }
        if (CPU_COUNT(&x) != want || sched_setaffinity(0, sizeof x, &x) != 0)
            _exit(CHILD_AFFINITY);
    }
    if (getenv("RL_PLACE_POLICY_IDLE")) {
        struct sched_param sp = { 0 };
        if (sched_setscheduler(0, SCHED_IDLE, &sp) != 0)
            _exit(CHILD_IDLE);
    }
    rl_place_guest_core(0, 3);
    uint64_t set[RL_PLACE_CPUS / 64];
    int placed = rl_place_guest_core_set(0, 3, set) ? PLACED : 0;
    int p = sched_getscheduler(0);
    _exit(placed + (p == SCHED_BATCH  ? POLICY_BATCH
                    : p == SCHED_OTHER ? POLICY_OTHER
                    : p == SCHED_IDLE  ? POLICY_IDLE
                                       : POLICY_ELSE));
}

/** @brief Runs this test program again as place_guest_core_policy_child on the first cpus allowed CPUs (all when 0),
 * in SCHED_IDLE when idle; its exit code, or -1. */
static int policy_with_cpus(int cpus, bool idle)
{
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        char n[16];
        snprintf(n, sizeof n, "%d", cpus);
        setenv("RELIFT_TEST_ONE", "place_guest_core_policy_child", 1);
        setenv("RL_PLACE_POLICY_CHILD", n, 1);
        if (idle)
            setenv("RL_PLACE_POLICY_IDLE", "1", 1);
        else
            unsetenv("RL_PLACE_POLICY_IDLE");
        char *argv[] = { "/proc/self/exe", NULL };
        execv("/proc/self/exe", argv);
        _exit(126);
    }
    int st = 0;
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st))
        return -1;
    return WEXITSTATUS(st);
}

/** @brief Whether this host shows a CPU topology the plan can read (without one the cores share CPUs and no policy
 * changes). */
static bool has_topology(void)
{
    uint64_t allowed[RL_PLACE_CPUS / 64];
    memset(allowed, 0xff, sizeof allowed);
    rl_place_core c[RL_PLACE_CPUS];
    return rl_place_read_sysfs("/sys", allowed, c, RL_PLACE_CPUS) > 0;
}

TEST(place_guest_threads_run_as_batch_when_the_cores_share_cpus)
{
    if (!has_topology())
        return;
    int r = policy_with_cpus(2, false);
    CHECK(r != CHILD_AFFINITY);
    CHECK_EQ(r & PLACED, 0);
    CHECK_EQ(r, POLICY_BATCH);
}

TEST(place_guest_threads_keep_an_idle_policy_when_the_cores_share_cpus)
{
    if (!has_topology())
        return;
    int r = policy_with_cpus(2, true);
    CHECK(r != CHILD_AFFINITY && r != CHILD_IDLE);
    CHECK_EQ(r & PLACED, 0);
    CHECK_EQ(r, POLICY_IDLE);
}

TEST(place_guest_threads_take_batch_exactly_when_the_plan_shares_cpus)
{
    if (!has_topology())
        return;
    int r = policy_with_cpus(0, false);
    CHECK(r > 0 && r < CHILD_AFFINITY);
    t_note("all allowed CPUs: the plan %s", r & PLACED ? "gave each emulated core its own CPUs" : "shares CPUs");
    CHECK_EQ(r & ~PLACED, (r & PLACED) ? POLICY_OTHER : POLICY_BATCH);
}
#endif
