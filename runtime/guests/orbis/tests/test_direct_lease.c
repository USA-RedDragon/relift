#include "orbis_int.h"
#include "runner.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const uint64_t base = UINT64_C(0x200010000), page = RL_ORBIS_PAGE;

static int attach(uint64_t out, unsigned va, unsigned pages, unsigned offset, uint32_t prot)
{
    uint64_t addr = base + va * page;
    if (!rl_orbis_write(out, &addr, sizeof addr))
        return -1;
    return rl_orbis_direct_map2_inferred(out, pages * page, prot, RL_ORBIS_MAP_FIXED, (1 + offset) * page, page);
}

static uint64_t setup_span(void)
{
    rl_orbis_set_bits(34);
    if (rl_orbis_init_ps5_space(NULL, false, 0))
        return 0;
    uint64_t out = rl_orbis_kernel_alloc(page);
    if (!out || rl_orbis_direct_allocate(page, 9 * page, 8 * page, page, 12, out) || attach(out, 0, 4, 0, 0x30))
        return 0;
    return out;
}

TEST(orbis_direct_lease_admission)
{
    uint64_t out = setup_span();
    CHECK(out);
    rl_orbis_direct_run runs[4];
    size_t n;
    uint64_t token = 0;
    CHECK_EQ(rl_orbis_direct_pin(base, 0, runs, 4, &n, &token), RL_DIRECT_RANGE);
    CHECK_EQ(rl_orbis_direct_pin(base, 5 * page, runs, 4, &n, &token), RL_DIRECT_NOT_DIRECT);
    CHECK_EQ(attach(out, 4, 1, 4, 0x10), 0);
    CHECK_EQ(rl_orbis_direct_pin(base, 5 * page, runs, 4, &n, &token), RL_DIRECT_RIGHTS);
    CHECK_EQ(rl_orbis_munmap(base + 4 * page, page), 0);
    CHECK_EQ(attach(out, 4, 1, 2, 0x30), 0);
    CHECK_EQ(rl_orbis_direct_pin(base, 5 * page, runs, 4, &n, &token), RL_DIRECT_FRAGMENTED);
    CHECK_EQ(rl_orbis_direct_pin(base + 2 * page, 1, runs, 4, &n, &token), RL_DIRECT_ALIAS);
    CHECK_EQ(rl_orbis_munmap(base + 4 * page, page), 0);
    CHECK_EQ(attach(out, 4, 1, 4, 0x30), 0);
    CHECK_EQ(rl_orbis_direct_pin(base, 5 * page, runs, 1, &n, &token), RL_DIRECT_CAPACITY);
    CHECK_EQ(n, 0);
    CHECK_EQ(token, 0);
    CHECK_EQ(rl_orbis_direct_pin(base + 1, 5 * page - 2, runs, 2, &n, &token), RL_DIRECT_OK);
    CHECK_EQ(n, 2);
    CHECK_EQ(runs[0].offset, 1);
    CHECK_EQ(runs[1].offset, 4 * page);
    CHECK_EQ(runs[0].lifetime, runs[1].lifetime);
    CHECK(runs[0].lifetime && runs[0].view != runs[1].view);
    CHECK(rl_orbis_direct_unpin(token));
}

static bool imported(uint64_t addr, uint64_t size)
{
    return addr == base && size == page;
}

TEST(orbis_direct_lease_observer)
{
    CHECK(setup_span());
    rl_orbis_direct_run run;
    size_t n;
    uint64_t token;
    rl_vm *vm = rl_orbis_vm();
    __atomic_store_n(&vm->host_import_hook, imported, __ATOMIC_RELEASE);
    CHECK_EQ(rl_orbis_direct_pin(base, page, &run, 1, &n, &token), RL_DIRECT_OBSERVER);
    __atomic_store_n(&vm->host_import_hook, NULL, __ATOMIC_RELEASE);
    CHECK_EQ(rl_orbis_direct_pin(base, page, &run, 1, &n, &token), RL_DIRECT_OK);
    CHECK(rl_orbis_direct_unpin(token));
}

TEST(orbis_direct_lease_snapshot)
{
    CHECK(setup_span());
    rl_orbis_direct_run runs[2];
    size_t n;
    uint64_t token;
    CHECK_EQ(rl_orbis_direct_pin(base, page, runs, 2, &n, &token), RL_DIRECT_OK);
    uint64_t view = runs[0].view;
    CHECK_EQ(rl_orbis_direct_identity(base, page, runs, 2, &n), RL_DIRECT_OK);
    CHECK_EQ(n, 1);
    CHECK_EQ(runs[0].view, view);
    CHECK(rl_orbis_direct_unpin(token));
}

TEST(orbis_direct_lease_hidden_cpu)
{
    uint64_t out = setup_span();
    CHECK(out);
    CHECK_EQ(attach(out, 8, 1, 3, 3), 0);
    CHECK_EQ(attach(out, 6, 1, 7, 0x30), 0);
    rl_orbis_direct_run runs[2];
    size_t n;
    uint64_t token = 0;
    CHECK_EQ(rl_orbis_direct_pin(base, 3 * page + 1, runs, 1, &n, &token), RL_DIRECT_CAPACITY);
    CHECK_EQ(rl_orbis_direct_pin(base, 3 * page + 1, runs, 2, &n, &token), RL_DIRECT_CPU);
    CHECK_EQ(rl_orbis_flex_protect(base + 8 * page, page, 0), 0);
    CHECK_EQ(rl_orbis_direct_pin(base, 4 * page, runs, 2, &n, &token), RL_DIRECT_CPU);
    CHECK_EQ(n, 0);
    CHECK_EQ(token, 0);
    CHECK_EQ(rl_orbis_direct_pin(base, 3 * page, runs, 1, &n, &token), RL_DIRECT_OK);
    CHECK_EQ(attach(out, 10, 3, 4, 3), 0);
    CHECK_EQ(rl_orbis_munmap(base + 11 * page, page), 0);
    CHECK(!rl_orbis_mapped(base + 11 * page, page));
    CHECK(rl_orbis_mapped(base + 10 * page, page));
    CHECK(rl_orbis_mapped(base + 12 * page, page));
    CHECK(rl_orbis_direct_unpin(token));
}

#ifdef __linux__
extern _Thread_local size_t test_orbis_reject_delta;

static void *publish_while_pinned(void *arg)
{
    const uint8_t before = 0, after = 9;
    const char **reason = arg;
    *reason = rl_orbis_compute_publish(base + 3 * page, &before, &after, 1, false);
    return NULL;
}

TEST(orbis_direct_lease_copyback)
{
    uint64_t out = setup_span();
    CHECK(out);
    CHECK_EQ(rl_orbis_direct_allocate(9 * page, 10 * page, page, page, 12, out), 0);
    CHECK_EQ(attach(out, 4, 1, 8, 0x30), 0);
    rl_orbis_direct_run run;
    uint64_t token, next;
    size_t n;
    CHECK_EQ(rl_orbis_direct_pin(base, page, &run, 1, &n, &token), RL_DIRECT_OK);
    pthread_t worker;
    const char *reason = NULL;
    CHECK_EQ(pthread_create(&worker, NULL, publish_while_pinned, &reason), 0);
    CHECK_EQ(pthread_join(worker, NULL), 0);
    CHECK(reason && !strcmp(reason, "GPU copyback pinned allocation"));
    uint8_t before = 0, after = 17, got = 0;
    CHECK(rl_orbis_agc_read(base + 3 * page, &got, 1));
    CHECK_EQ(got, 0);
    CHECK(!rl_orbis_draw_publish(base, &before, &before, 1, false));
    CHECK(!rl_orbis_draw_publish(base + 4 * page, &before, &after, 1, false));
    CHECK(rl_orbis_agc_read(base + 4 * page, &got, 1));
    CHECK_EQ(got, after);
    CHECK(rl_orbis_direct_unpin(token));
    CHECK_EQ(rl_orbis_direct_pin(base, page, &run, 1, &n, &next), RL_DIRECT_OK);
    CHECK(!rl_orbis_direct_unpin(token));
    uint64_t start;
    size_t bytes;
    CHECK(!rl_orbis_compute_view_lock(base, &start, &bytes));
    test_orbis_reject_delta = 8 * page;
    reason = rl_orbis_draw_publish(base, &before, &after, 1, true);
    rl_orbis_compute_view_unlock();
    CHECK(reason && !strcmp(reason, "GPU copyback pinned allocation"));
    CHECK_EQ(test_orbis_reject_delta, 8 * page);
    CHECK(rl_orbis_agc_read(base, &got, 1));
    CHECK_EQ(got, 0);
    CHECK(rl_orbis_direct_unpin(next));
    CHECK(!rl_orbis_draw_publish(base, &before, &after, 1, false));
    CHECK_EQ(test_orbis_reject_delta, 0);
    CHECK(rl_orbis_agc_read(base, &got, 1));
    CHECK_EQ(got, after);
    CHECK_EQ(rl_orbis_direct_pin(base, page, &run, 1, &n, &token), RL_DIRECT_OK);
    CHECK(rl_orbis_direct_unpin(token));
}

TEST(orbis_direct_lease_resident)
{
    uint64_t out = setup_span();
    CHECK(out);
    uint8_t before = 0, after = 1, got = 0;
    CHECK(!rl_orbis_draw_publish(base + 3 * page, &before, &after, 1, false));
    CHECK(rl_orbis_agc_read(base + 3 * page, &got, 1));
    CHECK_EQ(got, after);
    rl_orbis_direct_run run;
    uint64_t token;
    size_t n;
    CHECK(rl_orbis_direct_pin(base, page, &run, 1, &n, &token) == RL_DIRECT_ALIAS);
    CHECK_EQ(token, 0);
    CHECK_EQ(n, 0);
    CHECK_EQ(rl_orbis_munmap(base, 4 * page), 0);
    CHECK_EQ(rl_orbis_direct_release(page, 8 * page), 0);
    CHECK_EQ(rl_orbis_direct_allocate(page, 9 * page, 8 * page, page, 12, out), 0);
    CHECK_EQ(attach(out, 0, 4, 0, 0x30), 0);
    CHECK_EQ(rl_orbis_direct_pin(base, page, &run, 1, &n, &token), RL_DIRECT_OK);
    CHECK(rl_orbis_direct_unpin(token));
}
#endif

typedef enum mutation {
    ATTACH, FIXED, REPLACE, SPLIT, REBIND, PROTECT, TYPE_PROTECT, FLEX_PROTECT, CPU_PROTECT,
    RELEASE, RESET, AMM_GIVE, AMM_TRANSACTION, CANCEL
} mutation;

typedef struct mutator {
    mutation op;
    uint64_t out;
    atomic_bool done;
    int rc;
} mutator;

static void *mutate(void *arg)
{
    mutator *m = arg;
    const char *kind = NULL, *reason = NULL;
    const rl_prt_op ops[] = { { RL_AMM_START, page, 0, 0 }, { RL_AMM_START, page, 12, 0x30 } };
    switch (m->op) {
    case ATTACH:
    case CANCEL:
        m->rc = attach(m->out, 8, 2, 0, 3);
        break;
    case FIXED:
        m->rc = attach(m->out, 1, 1, 6, 3);
        break;
    case REPLACE: {
        uint64_t addr;
        m->rc = rl_orbis_mmap(base, 4 * page, 3, RL_ORBIS_MAP_FIXED | RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON,
                              -1, 0, &addr);
        break;
    }
    case CPU_PROTECT:
        m->rc = rl_orbis_protect(base + page, page, 3);
        break;
    case SPLIT:
        m->rc = rl_orbis_munmap(base + page, page);
        break;
    case REBIND:
        m->rc = rl_orbis_munmap(base, 4 * page) || rl_orbis_direct_release(page, 8 * page) ||
                rl_orbis_direct_allocate(page, 9 * page, 8 * page, page, 12, m->out) || attach(m->out, 0, 4, 0, 0x30);
        break;
    case PROTECT:
        m->rc = rl_orbis_ps5_mprotect(base + page - 1, 2, 0x30, &kind, &reason);
        break;
    case TYPE_PROTECT:
        m->rc = rl_orbis_ps5_mtypeprotect(base + page, page, 12, 3, false, &reason);
        break;
    case FLEX_PROTECT:
        m->rc = rl_orbis_flex_protect(base, 4 * page, 3);
        break;
    case RELEASE:
        m->rc = rl_orbis_direct_release(page, 8 * page);
        break;
    case RESET:
        rl_orbis_direct_reset();
        break;
    case AMM_GIVE:
        m->rc = rl_orbis_amm_give(32 * page, page, page, m->out);
        break;
    case AMM_TRANSACTION:
        m->rc = !rl_orbis_prt_apply(ops, 2);
        break;
    }
    atomic_store(&m->done, true);
    return NULL;
}

static void check_mutation(mutation op, int expected)
{
    if (op == AMM_TRANSACTION)
        CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAmprAmmGetVirtualAddressRanges", 1), 0);
    mutator m = { .op = op, .out = setup_span() };
    CHECK(m.out);
    if (op == AMM_TRANSACTION)
        CHECK_EQ(rl_orbis_amm_give(32 * page, page, page, m.out), 0);
    rl_orbis_direct_run run;
    size_t n;
    uint64_t token, other;
    CHECK_EQ(rl_orbis_direct_pin(base + page, page, &run, 1, &n, &token), RL_DIRECT_OK);
    CHECK(token);
    uint64_t id = run.lifetime, view = run.view;
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, mutate, &m), 0);
    time_t deadline = time(NULL) + 5;
    while (!atomic_load(&m.done) && !rl_orbis_direct_closing(token) && time(NULL) < deadline)
        sched_yield();
    bool parked = rl_orbis_direct_closing(token) && !atomic_load(&m.done);
    if (parked) {
        CHECK_EQ(rl_orbis_direct_identity(base + page, page, &run, 1, &n), RL_DIRECT_OK);
        CHECK(run.lifetime == id && run.view == view && run.gpu_only);
        CHECK_EQ(rl_orbis_direct_pin(base, page, &run, 1, &n, &other), RL_DIRECT_BUSY);
        CHECK(!rl_orbis_direct_unpin(token + 1));
        CHECK(!atomic_load(&m.done));
    }
    void *result;
#if defined(__linux__) && !defined(__ANDROID__)
    if (op == CANCEL && parked) {
        CHECK_EQ(pthread_cancel(worker), 0);
        CHECK_EQ(pthread_join(worker, &result), 0);
        CHECK(result == PTHREAD_CANCELED);
        CHECK(!rl_orbis_direct_closing(token));
        CHECK(rl_orbis_direct_unpin(token));
        CHECK(!rl_orbis_mapped(base + 8 * page, page));
        return;
    }
#endif
    CHECK(rl_orbis_direct_unpin(token));
    CHECK_EQ(pthread_join(worker, &result), 0);
    CHECK(parked);
    CHECK_EQ(m.rc, expected);
    if (op == RESET) {
        CHECK(!rl_orbis_mapped(base, page));
        CHECK_EQ(rl_orbis_direct_allocate(page, 9 * page, 8 * page, page, 12, m.out), 0);
        CHECK_EQ(attach(m.out, 0, 4, 0, 0x30), 0);
    }
    if (op == ATTACH) {
        CHECK(rl_orbis_mapped(base + 8 * page, page));
        CHECK_EQ(rl_orbis_munmap(base + 8 * page, 2 * page), 0);
    }
    if (op == AMM_TRANSACTION)
        CHECK_EQ(rl_orbis_direct_pin(RL_AMM_START, page, &run, 1, &n, &other), RL_DIRECT_AMM);
    CHECK_EQ(rl_orbis_direct_pin(base + page, page, &run, 1, &n, &other), RL_DIRECT_OK);
    CHECK(other != token && !rl_orbis_direct_unpin(token));
    if (op == REBIND || op == RESET)
        CHECK(id != run.lifetime && view != run.view);
    else
        CHECK(id == run.lifetime && view == run.view);
    CHECK(rl_orbis_direct_unpin(other));
}

TEST(orbis_direct_lease_attach) { check_mutation(ATTACH, 0); }
TEST(orbis_direct_lease_fixed) { check_mutation(FIXED, RL_ORBIS_EOPNOTSUPP); }
TEST(orbis_direct_lease_replace) { check_mutation(REPLACE, RL_ORBIS_ENOMEM); }
TEST(orbis_direct_lease_cpu_protect) { check_mutation(CPU_PROTECT, RL_ORBIS_ENOMEM); }
TEST(orbis_direct_lease_split) { check_mutation(SPLIT, RL_ORBIS_EOPNOTSUPP); }
TEST(orbis_direct_lease_rebind) { check_mutation(REBIND, 0); }
TEST(orbis_direct_lease_protect) { check_mutation(PROTECT, 0); }
TEST(orbis_direct_lease_type) { check_mutation(TYPE_PROTECT, RL_ORBIS_EOPNOTSUPP); }
TEST(orbis_direct_lease_flex) { check_mutation(FLEX_PROTECT, RL_ORBIS_EOPNOTSUPP); }
TEST(orbis_direct_lease_release) { check_mutation(RELEASE, RL_ORBIS_EBUSY); }
TEST(orbis_direct_lease_reset) { check_mutation(RESET, 0); }
TEST(orbis_direct_lease_give) { check_mutation(AMM_GIVE, 0); }
TEST(orbis_direct_lease_transaction) { check_mutation(AMM_TRANSACTION, 0); }
#if defined(__linux__) && !defined(__ANDROID__)
TEST(orbis_direct_lease_cancel) { check_mutation(CANCEL, 0); }
#endif
