#include "fragment_projection.h"
#include "runner.h"
#include "surface_gfx10.h"

#include <pthread.h>
#include <stdlib.h>

typedef rl_orbis_direct_run run;
enum { GPU_RW = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE };

static rl_fragment_region piece(uint64_t va, uint64_t size, uint64_t id, uint64_t offset)
{
    return (rl_fragment_region){ { va, size, id, offset, 1, RL_VM_NONE, GPU_RW, true }, 1u << 30, 1u << 30, true, true, true };
}

TEST(orbis_fragment_projection_injective)
{
    rl_fragment_projection *p = malloc(sizeof *p);
    CHECK(p);
    rl_fragment_span plane[] = { { 64, 16 }, { 128, 4 } };
    rl_fragment_region vm[] = { piece(72, 8, 1, 7), piece(64, 8, 1, 0), piece(128, 4, 2, 0) };
    CHECK_EQ(rl_fragment_project(p, plane, vm, 3, 1, true), RL_FRAG_BACKING_ALIAS);
    CHECK(!p->epoch);
    vm[0].mapping.offset = 8;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 3, 1, true), RL_FRAG_OK);
    vm[2].mapping.lifetime = 1;
    vm[2].mapping.offset = 15;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 3, 1, true), RL_FRAG_BACKING_ALIAS);
    CHECK(!p->epoch && !p->count[0] && !p->inverse[1]);
    vm[2].mapping.offset = 16;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 3, 1, true), RL_FRAG_OK);
    plane[1].addr = 79;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 3, 1, true), RL_FRAG_VA_OVERLAP);
    free(p);
}

TEST(orbis_fragment_projection_padding)
{
    rl_orbis_color c = { .image = { 65536, 129, 131, 1024, 4, RL_ORBIS_64KB_R_X, 0xcf, 256 },
                         .dcc_base = 524288, .dcc_bytes = 4096 };
    rl_fragment_span plane[2];
    CHECK_EQ(rl_fragment_surface(&c, plane), RL_FRAG_OK);
    CHECK_EQ(plane[0].size, 262144);
    rl_fragment_projection *p = malloc(sizeof *p);
    CHECK(p);
    rl_fragment_region vm[] = { piece(65535, 262146, 1, 0), piece(524288, 4096, 2, 0), piece(8, 2, 1, 262144) };
    CHECK_EQ(rl_fragment_project(p, plane, vm, 3, 1, true), RL_FRAG_OK);
    CHECK_EQ(p->count[0], 2);
    CHECK_EQ(p->inverse[0][0].size, 1);
    CHECK_EQ(p->inverse[0][1].offset, 1);
    CHECK_EQ(p->inverse[0][1].size, 262144);
    CHECK_EQ(p->inverse[1][0].size, 4096);
    vm[0].mapping.size -= 2;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 3, 1, true), RL_FRAG_INCOMPLETE);
    vm[0].mapping.size += 2;
    --vm[1].mapping.size;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 3, 1, true), RL_FRAG_INCOMPLETE);
    ++vm[1].mapping.size;
    vm[1].mapping.protection = 0;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 3, 1, true), RL_FRAG_UNKNOWN_RIGHTS);
    c.dcc_bytes--;
    CHECK_EQ(rl_fragment_surface(&c, plane), RL_FRAG_BAD_LAYOUT);
    c.dcc_base = c.dcc_bytes = 0;
    CHECK_EQ(rl_fragment_surface(&c, plane), RL_FRAG_OK);
    CHECK_EQ(rl_fragment_project(p, plane, vm, 3, 1, true), RL_FRAG_OK);
    CHECK(!p->inverse[1] && !p->count[1]);
    c.image.pitch += 512;
    CHECK_EQ(rl_fragment_surface(&c, plane), RL_FRAG_BAD_LAYOUT);
    c.image.pitch -= 512;
    c.image.storage_rows += 128;
    CHECK_EQ(rl_fragment_surface(&c, plane), RL_FRAG_BAD_LAYOUT);
    c.image.storage_rows -= 128;
    c.image.address = UINT64_MAX - 65535;
    CHECK_EQ(rl_fragment_surface(&c, plane), RL_FRAG_BAD_RANGE);
    free(p);
}

TEST(orbis_fragment_projection_refusals)
{
    rl_fragment_projection *p = malloc(sizeof *p);
    CHECK(p);
    rl_fragment_span plane[] = { { 8, 8 }, { 0, 0 } };
    rl_fragment_region vm[] = { piece(8, 8, 1, 0), piece(40, 1, 1, 7) };
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, 1, false), RL_FRAG_INCOMPLETE);
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, 0, true), RL_FRAG_INCOMPLETE);
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, UINT64_MAX, true), RL_FRAG_INCOMPLETE);
    CHECK_EQ(rl_fragment_project(p, plane, vm, RL_FRAG_LIMIT + 1, 1, true), RL_FRAG_CAPACITY);
    vm[1].mapping.addr = 15;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, 1, true), RL_FRAG_VA_OVERLAP);
    vm[1].mapping.addr = 40;
    vm[1].mapping.view = 0;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, 1, true), RL_FRAG_UNKNOWN_ID);
    vm[1].mapping.view = 1;
    vm[1].mapping.gpu_only = false;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, 1, true), RL_FRAG_CPU_VISIBLE_ALIAS);
    vm[1].mapping.gpu_only = true;
    vm[1].mapping.protection |= 1;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, 1, true), RL_FRAG_UNKNOWN_RIGHTS);
    vm[1].mapping.protection = GPU_RW;
    vm[1].isolated = false;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, 1, true), RL_FRAG_SHARED_EDGE);
    vm[1].isolated = true;
    vm[1].unobserved = false;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, 1, true), RL_FRAG_OBSERVER);
    vm[1].unobserved = true;
    vm[0].delta_view_size = 7;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, 1, true), RL_FRAG_FALLIBLE_READ);
    CHECK(!p->count[0] && !p->epoch);
    vm[0].allocation_size = 7;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, 1, true), RL_FRAG_BAD_RANGE);
    vm[0].mapping.offset = UINT64_MAX;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, 1, true), RL_FRAG_BAD_RANGE);
    plane[0].addr = UINT64_MAX - 7;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2, 1, true), RL_FRAG_BAD_RANGE);
    free(p);
}

TEST(orbis_fragment_projection_split_and_remap)
{
    rl_fragment_projection *a = malloc(sizeof *a), *b = malloc(sizeof *b);
    CHECK(a && b);
    rl_fragment_span plane[] = { { 32, 8 }, { 0, 0 } };
    rl_fragment_region vm[] = { piece(32, 8, 1, 0), piece(64, 4, 1, 4), piece(68, 4, 1, 0), piece(36, 4, 1, 4) };
    CHECK_EQ(rl_fragment_project(a, plane, vm, 3, 7, true), RL_FRAG_OK);
    vm[0].mapping.size = 4;
    CHECK_EQ(rl_fragment_project(b, plane, vm, 4, 7, true), RL_FRAG_OK);
    CHECK(rl_fragment_identical(a, b));
    CHECK_EQ(rl_fragment_project(b, plane, vm, 4, 8, true), RL_FRAG_OK);
    CHECK(!rl_fragment_identical(a, b));
    vm[3].mapping.view++;
    CHECK_EQ(rl_fragment_project(b, plane, vm, 4, 7, true), RL_FRAG_OK);
    CHECK(!rl_fragment_identical(a, b));
    vm[3].mapping.view--;
    vm[3].mapping.offset = 0;
    vm[0].mapping.offset = 4;
    CHECK_EQ(rl_fragment_project(b, plane, vm, 4, 7, true), RL_FRAG_OK);
    CHECK(!rl_fragment_identical(a, b));
    vm[3].mapping.offset = 4;
    vm[0].mapping.offset = 0;
    vm[1].mapping.addr++;
    CHECK_EQ(rl_fragment_project(b, plane, vm, 4, 7, true), RL_FRAG_VA_OVERLAP);
    vm[1].mapping.addr -= 2;
    CHECK_EQ(rl_fragment_project(b, plane, vm, 4, 7, true), RL_FRAG_OK);
    CHECK(!rl_fragment_identical(a, b));
    vm[1].mapping.addr++;
    for (size_t i = 0; i < 4; ++i)
        vm[i].mapping.lifetime++;
    CHECK_EQ(rl_fragment_project(b, plane, vm, 4, 7, true), RL_FRAG_OK);
    CHECK(!rl_fragment_identical(a, b));
    free(b);
    free(a);
}

TEST(orbis_fragment_projection_cache)
{
    rl_fragment_cache *cache = calloc(1, sizeof *cache);
    CHECK(cache);
    rl_orbis_color c = { .image = { 65536, 128, 128, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 },
                         .dcc_base = 262144, .dcc_bytes = 4096 };
    rl_fragment_region vm[] = { piece(65536, 65536, 1, 0), piece(262144, 4096, 2, 0), piece(32, 1, 2, 4095) };
    CHECK_EQ(rl_fragment_rebuild(cache, &c, vm, 3, 4, false), RL_FRAG_INCOMPLETE);
    CHECK_EQ(rl_fragment_rebuild(cache, &c, vm, 3, 4, true), RL_FRAG_OK);
    CHECK(rl_fragment_lookup(cache, &c, 4) == &cache->value);
    CHECK(!rl_fragment_lookup(cache, &c, 5));
    c.image.pipe_bank_xor = 1;
    CHECK(!rl_fragment_lookup(cache, &c, 4));
    c.image.pipe_bank_xor = 0;
    c.dcc_base += 4096;
    CHECK(!rl_fragment_lookup(cache, &c, 4));
    c.dcc_base -= 4096;
    vm[2].mapping.perm = RL_VM_R;
    CHECK_EQ(rl_fragment_rebuild(cache, &c, vm, 3, 5, true), RL_FRAG_CPU_VISIBLE_ALIAS);
    CHECK(!rl_fragment_lookup(cache, &c, 4) && !rl_fragment_lookup(cache, &c, 5));
    free(cache);
}

enum { SPACE = 128 };

static bool byte_oracle(const rl_fragment_region *vm, size_t n, const rl_fragment_span plane[2],
                        const rl_fragment_projection *p, rl_fragment_result result)
{
    const run *at[SPACE] = { 0 };
    unsigned target[SPACE] = { 0 };
    uint64_t offset[SPACE] = { 0 };
    for (size_t i = 0; i < n; ++i) {
        const run *r = &vm[i].mapping;
        for (unsigned j = 0; j < r->size; ++j) {
            at[r->addr + j] = r;
            offset[r->addr + j] = r->offset + j;
        }
    }
    for (unsigned k = 0; k < 2; ++k) {
        for (unsigned j = 0; j < plane[k].size; ++j) {
            unsigned va = plane[k].addr + j;
            if (!at[va])
                return result == RL_FRAG_INCOMPLETE;
            target[va] = k + 1;
        }
    }
    for (unsigned i = 0; i < SPACE; ++i) {
        if (!target[i])
            continue;
        for (unsigned j = 0; j < i; ++j)
            if (target[j] && at[j]->lifetime == at[i]->lifetime && offset[j] == offset[i])
                return result == RL_FRAG_BACKING_ALIAS;
    }
    if (result != RL_FRAG_OK)
        return false;
    for (unsigned k = 0; k < 2; ++k) {
        size_t row = 0;
        uint64_t consumed = 0;
        for (unsigned i = 0; i < SPACE; ++i) {
            if (!at[i])
                continue;
            for (unsigned j = 0; j < SPACE; ++j) {
                if (target[j] != k + 1 || at[j]->lifetime != at[i]->lifetime || offset[j] != offset[i])
                    continue;
                if (row >= p->count[k])
                    return false;
                const run *r = &p->inverse[k][row];
                if (r->addr + consumed != i || r->offset + consumed != offset[i] ||
                    r->lifetime != at[i]->lifetime || r->view != at[i]->view || r->gpu_only != at[i]->gpu_only ||
                    r->perm != at[i]->perm || r->protection != at[i]->protection)
                    return false;
                if (++consumed == r->size) {
                    ++row;
                    consumed = 0;
                }
            }
        }
        if (row != p->count[k] || consumed)
            return false;
    }
    return true;
}

static unsigned pick(uint32_t *seed, unsigned n)
{
    *seed = *seed * 1664525u + 1013904223u;
    return (*seed >> 8) % n;
}

TEST(orbis_fragment_projection_differential)
{
    rl_fragment_projection *p = malloc(sizeof *p);
    CHECK(p);
    uint32_t seed = 20937;
    unsigned accepted = 0, holes = 0, aliases = 0;
    for (unsigned trial = 0; trial < 3000; ++trial) {
        rl_fragment_region vm[SPACE];
        size_t n = 0;
        for (unsigned va = 0; va < SPACE;) {
            unsigned size = 1 + pick(&seed, 6);
            if (size > SPACE - va)
                size = SPACE - va;
            if (pick(&seed, 20)) {
                vm[n] = piece(va, size, 1 + pick(&seed, 4), pick(&seed, 48));
                vm[n].mapping.view = 1 + pick(&seed, 3);
                ++n;
            }
            va += size;
        }
        rl_fragment_span plane[] = { { pick(&seed, 32), 1 + pick(&seed, 24) }, { 64 + pick(&seed, 32), 1 + pick(&seed, 12) } };
        rl_fragment_result result = rl_fragment_project(p, plane, vm, n, 1, true);
        CHECK(byte_oracle(vm, n, plane, p, result));
        accepted += result == RL_FRAG_OK;
        holes += result == RL_FRAG_INCOMPLETE;
        aliases += result == RL_FRAG_BACKING_ALIAS;
    }
    CHECK(accepted > 100 && holes > 100 && aliases > 100);
    free(p);
}

static void *read_projection(void *arg)
{
    const rl_fragment_projection *p = arg;
    for (unsigned pass = 0; pass < 32; ++pass) {
        for (size_t i = 0; i < p->count[0]; ++i) {
            const run *r = &p->inverse[0][i];
            if (r->addr != i * RL_ORBIS_PAGE || r->size != RL_ORBIS_PAGE || r->lifetime != 1 + i % 3 ||
                r->offset != (2047 - i) * RL_ORBIS_PAGE)
                return arg;
        }
    }
    return NULL;
}

TEST(orbis_fragment_projection_concurrent)
{
    rl_fragment_projection *p = malloc(sizeof *p);
    rl_fragment_region *vm = malloc(2048 * sizeof *vm);
    CHECK(p && vm);
    for (size_t i = 0; i < 2048; ++i)
        vm[i] = piece(i * RL_ORBIS_PAGE, RL_ORBIS_PAGE, 1 + i % 3, (2047 - i) * RL_ORBIS_PAGE);
    rl_fragment_span plane[] = { { 0, 2048 * RL_ORBIS_PAGE }, { 0, 0 } };
    CHECK_EQ(rl_fragment_project(p, plane, vm, 2048, 7, true), RL_FRAG_OK);
    free(vm);
    CHECK_EQ(p->count[0], 2048);
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, read_projection, p), 0);
    void *other = NULL, *local = read_projection(p);
    CHECK_EQ(pthread_join(thread, &other), 0);
    CHECK(!local && !other);
    free(p);
}

TEST(orbis_fragment_projection_inverse_capacity)
{
    rl_fragment_projection *p = malloc(sizeof *p);
    rl_fragment_region *vm = malloc(256 * sizeof *vm);
    CHECK(p && vm);
    for (unsigned i = 0; i < 128; ++i) {
        vm[i] = piece(i, 1, 1, i * 2);
        vm[128 + i] = piece(256 + i * 256, 256, 1, 0);
    }
    rl_fragment_span plane[] = { { 0, 128 }, { 0, 0 } };
    CHECK_EQ(rl_fragment_project(p, plane, vm, 256, 1, true), RL_FRAG_CAPACITY);
    CHECK(!p->count[0] && !p->inverse[0] && !p->epoch);
    free(vm);
    free(p);
}

TEST(orbis_fragment_projection_direct_views)
{
    const uint64_t base = UINT64_C(0x200010000), page = RL_ORBIS_PAGE;
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t out = rl_orbis_kernel_alloc(page);
    CHECK(out);
    CHECK_EQ(rl_orbis_direct_allocate(page, 7 * page, 5 * page, page, 12, out), 0);
    unsigned offsets[] = { 2, 0, 3, 1, 4, 3, 4 };
    for (unsigned i = 0; i < 7; ++i) {
        uint64_t addr = base + i * page;
        CHECK(rl_orbis_write(out, &addr, sizeof addr));
        CHECK_EQ(rl_orbis_direct_map2_inferred(out, page, GPU_RW, RL_ORBIS_MAP_FIXED,
                                               (1 + offsets[i]) * page, page), 0);
    }
    run all[7];
    size_t count;
    CHECK_EQ(rl_orbis_direct_identity(base, 5 * page, all, 7, &count), RL_DIRECT_OK);
    CHECK_EQ(count, 7);
    rl_fragment_region vm[7];
    for (size_t i = 0; i < count; ++i)
        vm[i] = (rl_fragment_region){ all[i], 5 * page, 0, true, true, true };
    rl_fragment_projection *p = malloc(sizeof *p);
    CHECK(p);
    rl_fragment_span plane[] = { { base, 4 * page }, { base + 4 * page, 4096 } };
    CHECK_EQ(rl_fragment_project(p, plane, vm, 7, 1, true), RL_FRAG_FALLIBLE_READ);
    for (size_t i = 0; i < count; ++i)
        vm[i].delta_view_size = 5 * page;
    CHECK_EQ(rl_fragment_project(p, plane, vm, 7, 1, true), RL_FRAG_OK);
    for (unsigned k = 0; k < 2; ++k) {
        run expected[7];
        CHECK_EQ(rl_orbis_direct_identity(plane[k].addr, plane[k].size, expected, 7, &count), RL_DIRECT_OK);
        CHECK_EQ(p->count[k], count);
        for (size_t i = 0; i < count; ++i) {
            const run *r = &p->inverse[k][i];
            CHECK_EQ(r->lifetime, expected[i].lifetime);
            CHECK_EQ(r->view, expected[i].view);
            CHECK_EQ(r->perm, expected[i].perm);
            CHECK_EQ(r->protection, expected[i].protection);
            CHECK_EQ(r->gpu_only, expected[i].gpu_only);
            CHECK_EQ(r->addr, expected[i].addr);
            CHECK_EQ(r->size, expected[i].size);
            CHECK_EQ(r->offset, expected[i].offset);
        }
    }
    CHECK_EQ(rl_orbis_munmap(base + page, page), 0);
    CHECK_EQ(rl_orbis_direct_identity(base, 5 * page, all, 7, &count), RL_DIRECT_NOT_DIRECT);
    uint64_t addr = base + page;
    CHECK(rl_orbis_write(out, &addr, sizeof addr));
    CHECK_EQ(rl_orbis_direct_map2_inferred(out, page, GPU_RW, RL_ORBIS_MAP_FIXED, 3 * page, page), 0);
    CHECK_EQ(rl_orbis_direct_identity(base, 5 * page, all, 7, &count), RL_DIRECT_OK);
    CHECK_EQ(count, 7);
    for (size_t i = 0; i < count; ++i)
        vm[i].mapping = all[i];
    CHECK_EQ(rl_fragment_project(p, plane, vm, 7, 2, true), RL_FRAG_BACKING_ALIAS);
    free(p);
}
