#include "orbis_int.h"
#include "runner.h"

#include <pthread.h>
#include <stdatomic.h>

static const uint64_t base = UINT64_C(0x200010000), page = RL_ORBIS_PAGE;

enum { PAGES = 24, PHYSICAL = 8 };

static int map_pages(uint64_t out, unsigned i, unsigned n, unsigned offset, uint32_t prot)
{
    uint64_t addr = base + i * page;
    if (!rl_orbis_write(out, &addr, sizeof addr))
        return -1;
    return rl_orbis_direct_map2_inferred(out, n * page, prot, RL_ORBIS_MAP_FIXED, (1 + offset) * page, page);
}

TEST(orbis_direct_identity_clips_and_reuse)
{
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t out = rl_orbis_kernel_alloc(page);
    CHECK(out);
    rl_orbis_direct_run runs[4];
    size_t count = 99;
    CHECK_EQ(rl_orbis_direct_identity(base, 0, runs, 4, &count), RL_DIRECT_RANGE);
    CHECK_EQ(count, 0);
    CHECK_EQ(rl_orbis_direct_identity(UINT64_MAX - 1, 3, runs, 4, &count), RL_DIRECT_RANGE);
    CHECK_EQ(rl_orbis_direct_identity(out, 1, runs, 4, &count), RL_DIRECT_NOT_DIRECT);
    CHECK_EQ(rl_orbis_direct_allocate(page, 6 * page, 4 * page, page, 12, out), 0);
    CHECK_EQ(map_pages(out, 0, 4, 0, 0x30), 0);
    CHECK_EQ(map_pages(out, 6, 2, 1, 3), 0);
    CHECK_EQ(rl_orbis_direct_identity(base + page - 1, page + 4, runs, 4, &count), RL_DIRECT_OK);
    CHECK_EQ(count, 2);
    CHECK_EQ(runs[0].addr, base + page - 1);
    CHECK_EQ(runs[0].offset, page - 1);
    CHECK_EQ(runs[0].size, page + 4);
    CHECK(runs[0].gpu_only && !runs[0].perm && runs[0].protection == 0x30);
    CHECK_EQ(runs[1].addr, base + 6 * page);
    CHECK_EQ(runs[1].offset, page);
    CHECK_EQ(runs[1].size, page + 3);
    CHECK(!runs[1].gpu_only && runs[1].perm == RL_VM_RW && runs[1].protection == 3);
    uint64_t id = runs[0].lifetime, view = runs[0].view;
    CHECK(id && id == runs[1].lifetime && view && view != runs[1].view);
    CHECK_EQ(rl_orbis_direct_identity(base, 4 * page, runs, 1, &count), RL_DIRECT_CAPACITY);
    CHECK_EQ(count, 0);
    CHECK_EQ(rl_orbis_direct_identity(base, 4 * page + 1, runs, 4, &count), RL_DIRECT_NOT_DIRECT);
    CHECK_EQ(count, 0);
    CHECK_EQ(rl_orbis_munmap(base, 4 * page), 0);
    CHECK_EQ(map_pages(out, 0, 4, 0, 3), 0);
    CHECK_EQ(rl_orbis_direct_identity(base, page, runs, 4, &count), RL_DIRECT_OK);
    CHECK_EQ(count, 1);
    CHECK(runs[0].lifetime == id && runs[0].view != view);
    CHECK_EQ(rl_orbis_protect(base + page, page, 1), 0);
    CHECK_EQ(rl_orbis_direct_identity(base, 4 * page, runs, 4, &count), RL_DIRECT_OK);
    CHECK_EQ(count, 4);
    CHECK_EQ(runs[1].perm, RL_VM_R);
    CHECK_EQ(runs[1].protection, 3);
    CHECK_EQ(rl_orbis_munmap(base, 4 * page), 0);
    CHECK_EQ(rl_orbis_munmap(base + 6 * page, 2 * page), 0);
    CHECK_EQ(rl_orbis_direct_release(page, 4 * page), 0);
    CHECK_EQ(rl_orbis_direct_allocate(page, 6 * page, 4 * page, page, 12, out), 0);
    CHECK_EQ(map_pages(out, 0, 4, 0, 3), 0);
    CHECK_EQ(rl_orbis_direct_identity(base, 1, runs, 4, &count), RL_DIRECT_OK);
    CHECK(runs[0].lifetime && runs[0].lifetime != id);
    id = runs[0].lifetime;
    rl_orbis_direct_reset();
    CHECK_EQ(rl_orbis_direct_allocate(page, 6 * page, 4 * page, page, 12, out), 0);
    CHECK_EQ(map_pages(out, 0, 4, 0, 3), 0);
    CHECK_EQ(rl_orbis_direct_identity(base, 1, runs, 4, &count), RL_DIRECT_OK);
    CHECK(runs[0].lifetime && runs[0].lifetime != id);
}

typedef struct model_page {
    unsigned mapping, offset, prot;
    bool gpu_only;
} model_page;

static unsigned pick(uint32_t *seed, unsigned limit)
{
    *seed = *seed * 1664525u + 1013904223u;
    return (*seed >> 8) % limit;
}

static void compare_pages(const model_page *model, unsigned start, unsigned length, uint64_t id)
{
    bool included[PHYSICAL] = { false };
    rl_orbis_direct_run runs[PAGES];
    size_t count = 0;
    rl_orbis_direct_result status = rl_orbis_direct_identity(base + start * page, length * page, runs, PAGES, &count);
    for (unsigned i = start; i < start + length; ++i) {
        if (!model[i].mapping) {
            CHECK_EQ(status, RL_DIRECT_NOT_DIRECT);
            CHECK_EQ(count, 0);
            return;
        }
        included[model[i].offset] = true;
    }
    CHECK_EQ(status, RL_DIRECT_OK);
    size_t j = 0;
    for (unsigned i = 0; i < PAGES;) {
        const model_page *m = &model[i];
        if (!m->mapping || !included[m->offset]) {
            ++i;
            continue;
        }
        unsigned end = i + 1;
        while (end < PAGES && model[end].mapping == m->mapping && model[end].prot == m->prot && included[model[end].offset])
            ++end;
        CHECK(j < count);
        CHECK_EQ(runs[j].addr, base + i * page);
        CHECK_EQ(runs[j].size, (end - i) * page);
        CHECK_EQ(runs[j].lifetime, id);
        CHECK_EQ(runs[j].offset, m->offset * page);
        CHECK_EQ(runs[j].protection, m->prot);
        CHECK_EQ(runs[j].perm, m->gpu_only ? RL_VM_NONE : m->prot == 1 ? RL_VM_R : RL_VM_RW);
        CHECK_EQ(runs[j].gpu_only, m->gpu_only);
        ++j;
        i = end;
    }
    CHECK_EQ(j, count);
}

TEST(orbis_direct_identity_page_oracle)
{
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t out = rl_orbis_kernel_alloc(page);
    CHECK(out);
    CHECK_EQ(rl_orbis_direct_allocate(page, (1 + PHYSICAL) * page, PHYSICAL * page, page, 12, out), 0);
    CHECK_EQ(map_pages(out, 0, PHYSICAL, 0, 3), 0);
    model_page model[PAGES] = { 0 };
    for (unsigned i = 0; i < PHYSICAL; ++i)
        model[i] = (model_page){ 1, i, 3, false };
    rl_orbis_direct_run run;
    size_t count;
    CHECK_EQ(rl_orbis_direct_identity(base, PHYSICAL * page, &run, 1, &count), RL_DIRECT_OK);
    CHECK_EQ(count, 1);
    uint32_t seed = 0xa48f231d;
    for (unsigned step = 0; step < 1000; ++step) {
        unsigned i = step ? pick(&seed, PAGES) : 3;
        if (!model[i].mapping) {
            unsigned n = 1 + pick(&seed, 4);
            while (n > 1 && i + n > PAGES)
                --n;
            for (unsigned k = 1; k < n; ++k)
                if (model[i + k].mapping)
                    n = k;
            unsigned off = pick(&seed, PHYSICAL + 1 - n);
            unsigned prot = pick(&seed, 2) ? 3 : 0x30;
            CHECK_EQ(map_pages(out, i, n, off, prot), 0);
            for (unsigned k = 0; k < n; ++k)
                model[i + k] = (model_page){ step + 2, off + k, prot, prot == 0x30 };
        } else if (step && !model[i].gpu_only && pick(&seed, 2)) {
            const char *reason = NULL, *kind = NULL;
            unsigned prot = pick(&seed, 2) ? 1 : 3;
            CHECK_EQ(rl_orbis_ps5_mprotect(base + i * page, page, prot, &kind, &reason), 0);
            model[i].prot = prot;
        } else {
            unsigned lo = i, hi = i + 1;
            while (lo && model[lo - 1].mapping == model[i].mapping)
                --lo;
            while (hi < PAGES && model[hi].mapping == model[i].mapping)
                ++hi;
            if (!model[i].gpu_only) {
                CHECK_EQ(rl_orbis_flex_protect(base + lo * page, (hi - lo) * page, 3), 0);
                for (unsigned k = lo; k < hi; ++k)
                    model[k].prot = 3;
                lo = i;
                hi = i + 1;
            }
            CHECK_EQ(rl_orbis_munmap(base + lo * page, (hi - lo) * page), 0);
            memset(model + lo, 0, (hi - lo) * sizeof *model);
        }
        compare_pages(model, i, 1, run.lifetime);
        unsigned start = pick(&seed, PAGES);
        compare_pages(model, start, 1 + pick(&seed, PAGES - start), run.lifetime);
    }
}

typedef struct race_state {
    atomic_bool started, stop;
    uint64_t id;
} race_state;

static void *query_aliases(void *arg)
{
    race_state *state = arg;
    do {
        rl_orbis_direct_run runs[3];
        size_t n;
        if (rl_orbis_direct_identity(base, 2 * page, runs, 3, &n) != RL_DIRECT_OK || !n || n > 2 ||
            runs[0].lifetime != state->id || runs[0].addr != base || runs[0].size != 2 * page || !runs[0].gpu_only ||
            (n == 2 && (runs[1].addr != base + 3 * page || runs[1].size != page || runs[1].offset > page ||
                        runs[1].lifetime != state->id || runs[1].gpu_only ||
                        !((runs[1].perm == RL_VM_R && runs[1].protection == 1) ||
                          (runs[1].perm == RL_VM_RW && runs[1].protection == 3))))) {
            atomic_store(&state->started, true);
            return state;
        }
        atomic_store(&state->started, true);
    } while (!atomic_load(&state->stop));
    return NULL;
}

TEST(orbis_direct_identity_concurrent)
{
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t out = rl_orbis_kernel_alloc(page);
    CHECK(out);
    CHECK_EQ(rl_orbis_direct_allocate(page, 3 * page, 2 * page, page, 12, out), 0);
    CHECK_EQ(map_pages(out, 0, 2, 0, 0x30), 0);
    rl_orbis_direct_run run;
    size_t count;
    CHECK_EQ(rl_orbis_direct_identity(base, 2 * page, &run, 1, &count), RL_DIRECT_OK);
    race_state state = { .id = run.lifetime };
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, query_aliases, &state), 0);
    while (!atomic_load(&state.started))
        ;
    int rc = 0;
    for (unsigned i = 0; !rc && i < 500; ++i)
        rc = map_pages(out, 3, 1, i % 2, 3) || rl_orbis_flex_protect(base + 3 * page, page, 1) ||
             rl_orbis_munmap(base + 3 * page, page);
    atomic_store(&state.stop, true);
    void *result;
    CHECK_EQ(pthread_join(thread, &result), 0);
    CHECK_EQ(rc, 0);
    CHECK(!result);
}

TEST(orbis_direct_identity_disjoint_edges)
{
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t out = rl_orbis_kernel_alloc(page);
    CHECK(out);
    CHECK_EQ(rl_orbis_direct_allocate(page, 4 * page, 3 * page, page, 12, out), 0);
    CHECK_EQ(rl_orbis_direct_allocate(4 * page, 5 * page, page, page, 12, out), 0);
    CHECK_EQ(map_pages(out, 0, 1, 0, 0x30), 0);
    CHECK_EQ(map_pages(out, 1, 1, 2, 0x30), 0);
    CHECK_EQ(map_pages(out, 2, 1, 3, 0x30), 0);
    CHECK_EQ(map_pages(out, 4, 3, 0, 1), 0);
    rl_orbis_direct_run runs[5];
    size_t count;
    CHECK_EQ(rl_orbis_direct_identity(base + 1, 3 * page - 1, runs, 5, &count), RL_DIRECT_OK);
    CHECK_EQ(count, 5);
    CHECK(runs[0].lifetime == runs[1].lifetime && runs[1].lifetime != runs[2].lifetime);
    CHECK_EQ(runs[2].offset, 0);
    CHECK_EQ(runs[3].addr, base + 4 * page + 1);
    CHECK_EQ(runs[3].size, page - 1);
    CHECK_EQ(runs[4].addr, base + 6 * page);
    CHECK_EQ(runs[4].size, page);
    CHECK_EQ(runs[3].view, runs[4].view);
    uint64_t guard = base + 3 * page;
    CHECK(rl_orbis_write(out, &guard, sizeof guard));
    CHECK_EQ(rl_orbis_reserve_range(out, page, true, false, 0), 0);
    CHECK_EQ(rl_orbis_direct_identity(guard - 1, page + 2, runs, 5, &count), RL_DIRECT_NOT_DIRECT);
    CHECK_EQ(count, 0);
}
