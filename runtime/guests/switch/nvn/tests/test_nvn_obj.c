/**
 * @file test_nvn_obj.c
 * @brief The object table under threads that look objects up while another finalizes and makes them again at the
 * same addresses: a lookup finds only an object made at its address and no older than the last make or finalize
 * that finished before the lookup began, and every object is dropped exactly once.
 */
#include "nvn_priv.h"
#include "../nvn_obj_test_hook.h"
#include "runner.h"
#include "tests/t.h"

#include <pthread.h>
#include <string.h>

#define OBJ_ADDRS 16u
#define OBJ_BASE 0x7a0000000ull
#define OBJ_READERS 6

typedef struct test_obj {
    nvn_obj o;
    uint64_t made_at, gen;
} test_obj;

static uint64_t drops, gens, bad_obj, bad_stale;
static volatile int stop;
/** @brief Per address, the oldest object a lookup that starts now may return: the last made, or past the last freed. */
static uint64_t floor_of[OBJ_ADDRS];

static void count_drop(nvn_obj *o)
{
    ((test_obj *)o)->made_at = 0;
    __atomic_add_fetch(&drops, 1, __ATOMIC_RELAXED);
}

static uint64_t addr_of(uint32_t i) { return OBJ_BASE + 0x100ull * i; }

static uint64_t make(uint32_t i)
{
    test_obj *t = (test_obj *)nvn_obj_new(addr_of(i), NVN_SYNC, sizeof *t);
    t->made_at = addr_of(i);
    t->gen = ++gens;
    t->o.drop = count_drop;
    if (!nvn_obj_publish(&t->o))
        return 0;
    __atomic_store_n(&floor_of[i], gens, __ATOMIC_RELEASE);
    return 1;
}

static void finalize(uint32_t i)
{
    test_obj *t = (test_obj *)nvn_obj_get(addr_of(i), NVN_SYNC);
    if (!t)
        return;
    uint64_t g = t->gen;
    nvn_obj_free(&t->o);
    __atomic_store_n(&floor_of[i], g + 1, __ATOMIC_RELEASE);
}

static void *reader(void *arg)
{
    uint32_t x = (uint32_t)(uintptr_t)arg * 2654435761u + 1;
    while (!__atomic_load_n(&stop, __ATOMIC_RELAXED)) {
        x = x * 1103515245u + 12345u;
        uint32_t i = (x >> 8) % OBJ_ADDRS;
        uint64_t f = __atomic_load_n(&floor_of[i], __ATOMIC_ACQUIRE);
        test_obj *t = (test_obj *)nvn_obj_acquire(addr_of(i), NVN_SYNC);
        if (t) {
            if (t->made_at != addr_of(i) || t->o.addr != addr_of(i) || t->o.kind != NVN_SYNC || !__atomic_load_n(&t->o.refs, __ATOMIC_RELAXED))
                __atomic_add_fetch(&bad_obj, 1, __ATOMIC_RELAXED);
            if (t->gen < f)
                __atomic_add_fetch(&bad_stale, 1, __ATOMIC_RELAXED);
            nvn_obj_release(&t->o);
        }
        if (nvn_obj_get(addr_of(i), NVN_BUFFER))
            __atomic_add_fetch(&bad_obj, 1, __ATOMIC_RELAXED);
    }
    return NULL;
}

TEST(nvn_objects_looked_up_while_finalized_and_made_again_are_found_whole_current_and_dropped_once)
{
    drops = gens = bad_obj = bad_stale = 0;
    stop = 0;
    memset(floor_of, 0, sizeof floor_of);
    uint64_t made = 0;
    for (uint32_t i = 0; i < OBJ_ADDRS; i++)
        made += make(i);
    pthread_t th[OBJ_READERS];
    for (uintptr_t i = 0; i < OBJ_READERS; i++)
        pthread_create(&th[i], NULL, reader, (void *)i);
    uint32_t x = 7;
    for (uint32_t round = 0; round < 100000; round++) {
        x = x * 1103515245u + 12345u;
        uint32_t i = (x >> 8) % OBJ_ADDRS;
        switch ((x >> 20) % 3) {
        case 0: made += make(i); break;
        case 1: finalize(i); break;
        default: finalize(i); made += make(i); break;
        }
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < OBJ_READERS; i++)
        pthread_join(th[i], NULL);
    for (uint32_t i = 0; i < OBJ_ADDRS; i++)
        finalize(i);
    CHECK_EQ(bad_obj, 0);
    CHECK_EQ(bad_stale, 0);
    CHECK_EQ(drops, made);
}

static _Thread_local uint64_t watched_pool;
static _Thread_local unsigned watched_lookups;

void nvn_obj_lookup_for_test(uint64_t addr, uint32_t kind)
{
    if (watched_pool && watched_pool == addr && kind == NVN_POOL)
        ++watched_lookups;
}

static uint64_t buffer_builder_getter(rl_ctx *c, uint8_t *mem)
{
    size_t word = c->pc == t_code(2) ? 1 : c->pc == t_code(3) ? 2 : 0;
    c->x[0] = rl_ld64(mem, c->x[0] + 8 * word);
    return c->x[30];
}

static uint64_t buffer_builder_loader(rl_ctx *c, uint8_t *mem)
{
    static const char *const getters[] = { "nvnBufferBuilderGetMemoryPool", "nvnBufferBuilderGetMemoryOffset",
                                           "nvnBufferBuilderGetSize" };
    const char *name = (const char *)(mem + c->x[0]);
    c->x[0] = 0;
    for (unsigned i = 0; i < 3; ++i)
        if (!strcmp(name, getters[i]))
            c->x[0] = t_code(i + 1);
    return c->x[30];
}

TEST(nvn_buffer_initialize_resolves_one_pool_for_both_addresses)
{
    rl_ctx *c = t_boot(NULL);
    uint8_t *mem = t_mem();
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap != 0);
    uint64_t pool = heap + 0x100, builder = heap + 0x300, storage = (heap + 0x1ffff) & ~0xffffull;
    uint64_t addrs[] = { t_code(0), t_code(1), t_code(2), t_code(3) };
    rl_fn fns[] = { buffer_builder_loader, buffer_builder_getter, buffer_builder_getter, buffer_builder_getter };
    t_guest_fns(addrs, fns, 4);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(0));
    c->sp = heap + 0x3f000;
    CHECK(nvn_pool_make(pool, storage, 0x10000, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    const uint64_t offset = 64;
    rl_st64(mem, builder + 8, offset);
    rl_st64(mem, builder + 16, 32);
    unsigned counts[2];
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t backing = pool + i * 0x100, buf = heap + 0x400 + i * 0x100, result = 0;
        rl_st64(mem, builder, backing);
        watched_pool = backing;
        watched_lookups = 0;
        int status = nvn_proc_call(c, mem, "nvnBufferInitialize", (uint64_t[]){buf, builder}, 2, &result);
        counts[i] = watched_lookups;
        watched_pool = 0;
        CHECK_EQ(status, RL_OK);
        CHECK_EQ(result, 1);
        CHECK_EQ(nvn_proc_call(c, mem, "nvnBufferMap", &buf, 1, &result), RL_OK);
        CHECK_EQ(result, i ? 0 : storage + offset);
        CHECK_EQ(nvn_proc_call(c, mem, "nvnBufferGetAddress", &buf, 1, &result), RL_OK);
        CHECK_EQ(result, i ? 0 : gpu + offset);
        CHECK_EQ(nvn_proc_call(c, mem, "nvnBufferFinalize", &buf, 1, NULL), RL_OK);
        CHECK(nvn_obj_get(buf, NVN_BUFFER) == NULL);
    }
    CHECK_EQ(nvn_pool_gpu(pool), gpu);
    CHECK_EQ(watched_lookups, counts[1]);
    CHECK_EQ(counts[0], 1);
    CHECK_EQ(counts[1], 1);
}

static _Thread_local nvn_obj *pending_replacement;

static void *publish_replacement(void *arg) { return nvn_obj_publish(arg); }

void nvn_obj_before_acquire_ref_for_test(void)
{
    nvn_obj *replacement = pending_replacement;
    if (!replacement)
        return;
    pending_replacement = NULL;

    /* Park this lookup until the writer has published and dropped the old table reference. */
    pthread_t writer;
    void *published;
    CHECK_EQ(pthread_create(&writer, NULL, publish_replacement, replacement), 0);
    CHECK_EQ(pthread_join(writer, &published), 0);
    CHECK(published == replacement);
}

TEST(nvn_an_object_replaced_while_looked_up_is_found_as_its_replacement)
{
    drops = 0;
    uint64_t addr = addr_of(0);
    test_obj *original = (test_obj *)nvn_obj_new(addr, NVN_SYNC, sizeof *original);
    CHECK(original);
    original->o.drop = count_drop;
    CHECK(nvn_obj_publish(&original->o));

    test_obj *replacement = (test_obj *)nvn_obj_new(addr, NVN_SYNC, sizeof *replacement);
    CHECK(replacement);
    replacement->o.drop = count_drop;
    uint64_t retries = nvn_obj_lookup_retries();
    pending_replacement = &replacement->o;
    nvn_obj *found = nvn_obj_acquire(addr, NVN_SYNC);
    pending_replacement = NULL;

    CHECK(found == &replacement->o);
    CHECK_EQ(nvn_obj_lookup_retries() - retries, 1);
    CHECK_EQ(drops, 1);
    nvn_obj_release(found);
    nvn_obj_free(&replacement->o);
    CHECK_EQ(drops, 2);
}
