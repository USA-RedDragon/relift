#include "orbis_int.h"
#include "runner.h"
#include "ps_refill.h"
#include "hle_handlers.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <inttypes.h>
#include <time.h>

enum { ACCESS_WORKERS = 8, ACCESS_ROUNDS = 32 };

typedef struct {
    atomic_uint *turn;
    unsigned index, completed;
    uint64_t stack;
} access_worker;

static void *access_run(void *arg)
{
    access_worker *w = arg;
    rl_orbis_call call = {0};
    for (unsigned i = 0; i < ACCESS_ROUNDS; i++) {
        unsigned ticket = i * ACCESS_WORKERS + w->index;
        while (atomic_load(w->turn) < ticket) {
            if (h_scePthreadYield(&call))
                goto fail;
        }
        if (atomic_load(w->turn) != ticket || !rl_orbis_guest_accessible(w->stack, 8, RL_VM_R) ||
            rl_orbis_guest_accessible(w->stack, 8, RL_VM_X) || h_scePthreadYield(&call))
            goto fail;
        if (!atomic_compare_exchange_strong(w->turn, &ticket, ticket + 1))
            goto fail;
        ++w->completed;
    }
    return NULL;
fail:
    atomic_store(w->turn, ACCESS_WORKERS * ACCESS_ROUNDS + 1);
    return arg;
}

TEST(orbis_guest_access_yield_progress)
{
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t stack = rl_orbis_stack_alloc(RL_ORBIS_PAGE);
    CHECK(stack);
    atomic_uint turn = 0;
    access_worker workers[ACCESS_WORKERS];
    pthread_t thread[ACCESS_WORKERS];
    unsigned started = 0;
    for (; started < ACCESS_WORKERS; started++) {
        workers[started] = (access_worker){ &turn, started, 0, stack };
        if (pthread_create(&thread[started], NULL, access_run, &workers[started])) {
            atomic_store(&turn, ACCESS_WORKERS * ACCESS_ROUNDS + 1);
            break;
        }
    }
    for (unsigned i = 0; i < started; i++)
        CHECK_EQ(pthread_join(thread[i], NULL), 0);
    CHECK_EQ(started, ACCESS_WORKERS);
    CHECK_EQ(atomic_load(&turn), ACCESS_WORKERS * ACCESS_ROUNDS);
    for (unsigned i = 0; i < started; i++)
        CHECK_EQ(workers[i].completed, ACCESS_ROUNDS);
}

static _Thread_local size_t *page_queries;
_Thread_local void (*rl_test_on_vm_query)(void);
rl_vm_block __real_rl_vm_query(const rl_vm *vm, uint64_t addr);
rl_vm_block __wrap_rl_vm_query(const rl_vm *vm, uint64_t addr);

rl_vm_block __wrap_rl_vm_query(const rl_vm *vm, uint64_t addr)
{
    if (rl_test_on_vm_query) {
        void (*once)(void) = rl_test_on_vm_query;
        rl_test_on_vm_query = NULL;
        once();
    }
    if (page_queries)
        ++*page_queries;
    return __real_rl_vm_query(vm, addr);
}

TEST(orbis_guest_access_queries_each_block_once)
{
    const uint64_t pc = RL_ORBIS_IMAGE_BASE, stack = pc + RL_ORBIS_PAGE;
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    CHECK_EQ(rl_orbis_map_fixed(pc, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC), 0);
    CHECK_EQ(rl_orbis_map_fixed(stack, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    size_t queries = 0;
    page_queries = &queries;
    bool entry = rl_orbis_guest_accessible(pc, 1, RL_VM_X);
    bool slot = rl_orbis_guest_accessible(stack, 8, RL_VM_R);
    bool split = rl_orbis_guest_accessible(stack - 4, 8, RL_VM_R);
    page_queries = NULL;
    CHECK(entry && slot && split);
    CHECK_EQ(queries, 4);
    CHECK(!rl_orbis_guest_accessible(stack - 4, 8, RL_VM_W));
    CHECK(!rl_orbis_guest_accessible(stack - 4, 8, RL_VM_X));
    CHECK(!rl_orbis_guest_accessible(stack + RL_ORBIS_PAGE - 4, 8, RL_VM_R));
    CHECK(!rl_orbis_guest_accessible(UINT64_MAX, 8, RL_VM_R));
    CHECK(rl_orbis_guest_accessible(UINT64_MAX, 0, RL_VM_R));
    CHECK_EQ(rl_orbis_protect(stack, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK(!rl_orbis_guest_accessible(stack, 8, RL_VM_W));
    CHECK(rl_orbis_guest_accessible(stack, 8, RL_VM_R));
}
#endif

static const uint64_t page_bytes = RL_ORBIS_PAGE;
static const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE |
                           RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
static const uint32_t ro = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_GPU_READ;

static bool map_view(uint64_t io, uint64_t at, unsigned pages, uint32_t prot)
{
    return rl_orbis_write(io, &at, sizeof at) &&
           !rl_orbis_direct_map(io, pages * page_bytes, prot, RL_ORBIS_MAP_FIXED, 0, page_bytes);
}

static bool alloc_views(uint64_t *io, unsigned max_pages)
{
    if (rl_orbis_init(NULL))
        return false;
    *io = rl_orbis_kernel_alloc(page_bytes);
    return *io && !rl_orbis_direct_allocate(0, max_pages * page_bytes, max_pages * page_bytes,
                                             page_bytes, RL_ORBIS_DIRECT_CACHED_SHARED, *io);
}

static bool same_reason(const char *a, const char *b)
{
    return a && b ? !strcmp(a, b) : a == b;
}

static const uint64_t ps_gpu = UINT64_C(0x200010000);

static int ps_map(uint64_t io, uint64_t addr, uint64_t offset, unsigned pages, uint32_t prot)
{
    if (!rl_orbis_write(io, &addr, sizeof addr))
        return -1;
    return rl_orbis_direct_map2_inferred(io, pages * page_bytes, prot, RL_ORBIS_MAP_FIXED, offset, page_bytes);
}

static uint64_t ps_setup(void)
{
    rl_orbis_set_bits(34);
    if (rl_orbis_init_ps5_space(NULL, false, 0))
        return 0;
    uint64_t io = rl_orbis_kernel_alloc(page_bytes);
    if (!io || rl_orbis_direct_allocate(page_bytes, 5 * page_bytes, 4 * page_bytes, page_bytes, 12, io) ||
        ps_map(io, ps_gpu, 2 * page_bytes, 2, RL_ORBIS_PROT_GPU_READ))
        return 0;
    return io;
}

static bool ps_refused(uint64_t addr, size_t bytes, rl_orbis_direct_result expected)
{
    const rl_orbis_ps_read_span sentinel = { 11, 22, 33, 44 };
    rl_orbis_ps_read_span got = sentinel;
    return rl_orbis_ps_read_span_locked(addr, bytes, &got) == expected && !memcmp(&got, &sentinel, sizeof got);
}

TEST(orbis_ps_read_span_edges)
{
    uint64_t io = ps_setup();
    CHECK(io);
    uint64_t base, last = ps_gpu + 2 * page_bytes - 4;
    size_t bytes;
    rl_orbis_ps_read_span first, next;
    CHECK(!rl_orbis_compute_view_lock(ps_gpu, &base, &bytes));
    CHECK_EQ(rl_orbis_ps_read_span_locked(last, 4, &first), RL_DIRECT_OK);
    CHECK(first.lifetime && first.view);
    CHECK_EQ(first.offset, 3 * page_bytes - 4);
    CHECK_EQ(first.bytes, 4);
    CHECK(ps_refused(last, 8, RL_DIRECT_UNMAPPED));
    CHECK(ps_refused(last + 4, 4, RL_DIRECT_UNMAPPED));
    CHECK(ps_refused(ps_gpu + 2, 4, RL_DIRECT_RANGE));
    CHECK(ps_refused(ps_gpu, 0, RL_DIRECT_RANGE));
    CHECK(ps_refused(ps_gpu, 12, RL_DIRECT_RANGE));
    CHECK(ps_refused(ps_gpu, 128, RL_DIRECT_RANGE));
    CHECK(ps_refused(UINT64_MAX - 3, 8, RL_DIRECT_RANGE));
    CHECK(ps_refused((UINT64_C(1) << 48) - 4, 8, RL_DIRECT_RANGE));
    CHECK_EQ(rl_orbis_ps_read_span_locked(ps_gpu, 4, NULL), RL_DIRECT_RANGE);
    for (size_t width = 8; width <= 64; width *= 2) {
        CHECK_EQ(rl_orbis_ps_read_span_locked(ps_gpu + page_bytes - 4, width, &next), RL_DIRECT_OK);
        CHECK_EQ(next.offset, 2 * page_bytes - 4);
        CHECK_EQ(next.bytes, width);
        CHECK_EQ(next.view, first.view);
        CHECK_EQ(next.lifetime, first.lifetime);
    }
    rl_orbis_compute_view_unlock();
    CHECK_EQ(rl_orbis_munmap(ps_gpu, 2 * page_bytes), 0);
    CHECK_EQ(ps_map(io, ps_gpu, 2 * page_bytes, 2, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK(!rl_orbis_compute_view_lock(ps_gpu, &base, &bytes));
    CHECK_EQ(rl_orbis_ps_read_span_locked(last, 4, &next), RL_DIRECT_OK);
    CHECK(next.view != first.view && next.lifetime == first.lifetime);
    rl_orbis_compute_view_unlock();
    CHECK_EQ(rl_orbis_munmap(ps_gpu, 2 * page_bytes), 0);
    CHECK_EQ(rl_orbis_direct_release(page_bytes, 4 * page_bytes), 0);
    CHECK_EQ(rl_orbis_direct_allocate(page_bytes, 5 * page_bytes, 4 * page_bytes, page_bytes, 12, io), 0);
    CHECK_EQ(ps_map(io, ps_gpu, 2 * page_bytes, 2, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK(!rl_orbis_compute_view_lock(ps_gpu, &base, &bytes));
    CHECK_EQ(rl_orbis_ps_read_span_locked(last, 4, &next), RL_DIRECT_OK);
    CHECK(next.lifetime != first.lifetime && next.view != first.view);
    rl_orbis_compute_view_unlock();
}

static bool ps_import(uint64_t addr, uint64_t bytes)
{
    return addr == ps_gpu && bytes == 4;
}

static void *ps_attach_alias(void *arg)
{
    uint64_t io = *(uint64_t *)arg;
    return ps_map(io, ps_gpu + 4 * page_bytes, 3 * page_bytes, 1, rw) ? arg : NULL;
}

TEST(orbis_ps_read_span_isolation)
{
    uint64_t io = ps_setup();
    CHECK(io);
    uint64_t base, end = ps_gpu + 2 * page_bytes, cpu = end + page_bytes;
    size_t bytes;
    CHECK_EQ(ps_map(io, end, 4 * page_bytes, 1, RL_ORBIS_PROT_GPU_WRITE), 0);
    CHECK_EQ(ps_map(io, cpu, page_bytes, 1, rw), 0);
    CHECK_EQ(ps_map(io, cpu + page_bytes, 3 * page_bytes, 1, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK(!rl_orbis_compute_view_lock(ps_gpu, &base, &bytes));
    CHECK(ps_refused(end, 4, RL_DIRECT_RIGHTS));
    CHECK(ps_refused(end - 4, 8, RL_DIRECT_FRAGMENTED));
    CHECK(ps_refused(cpu, 4, RL_DIRECT_CPU));
    CHECK(ps_refused(ps_gpu + page_bytes - 4, 8, RL_DIRECT_ALIAS));
    rl_orbis_ps_read_span got;
    CHECK_EQ(rl_orbis_ps_read_span_locked(ps_gpu, 4, &got), RL_DIRECT_OK);
    rl_vm *vm = rl_orbis_vm();
    __atomic_store_n(&vm->host_import_hook, ps_import, __ATOMIC_RELEASE);
    CHECK(ps_refused(ps_gpu, 4, RL_DIRECT_OBSERVER));
    __atomic_store_n(&vm->host_import_hook, NULL, __ATOMIC_RELEASE);
    rl_orbis_compute_view_unlock();
    CHECK_EQ(rl_orbis_munmap(cpu + page_bytes, page_bytes), 0);
    CHECK(!rl_orbis_compute_view_lock(ps_gpu, &base, &bytes));
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, ps_attach_alias, &io), 0);
    rl_orbis_direct_result before = rl_orbis_ps_read_span_locked(ps_gpu + page_bytes - 4, 8, &got);
    rl_orbis_compute_view_unlock();
    void *result;
    CHECK_EQ(pthread_join(worker, &result), 0);
    CHECK(!result);
    CHECK_EQ(before, RL_DIRECT_OK);
    CHECK(!rl_orbis_compute_view_lock(ps_gpu, &base, &bytes));
    CHECK(ps_refused(ps_gpu + page_bytes - 4, 8, RL_DIRECT_ALIAS));
    rl_orbis_compute_view_unlock();
}

TEST(orbis_ps_read_span_blocks)
{
    uint64_t io = ps_setup(), base, second = ps_gpu + page_bytes, other = second + page_bytes;
    size_t bytes;
    CHECK(io);
    CHECK_EQ(ps_map(io, other, 4 * page_bytes, 1, RL_ORBIS_PROT_GPU_READ), 0);
    rl_vm *vm = rl_orbis_vm();
    rl_vm_block b = rl_vm_query(vm, other);
    CHECK_EQ(rl_vm_set(vm, second, page_bytes, b.perm, b.tag, RL_VM_KEEP), 0);
    CHECK(!rl_orbis_compute_view_lock(ps_gpu, &base, &bytes));
    CHECK(ps_refused(second - 4, 8, RL_DIRECT_FRAGMENTED));
    rl_orbis_compute_view_unlock();
    CHECK_EQ(rl_vm_set(vm, second, page_bytes, RL_VM_NONE, 0, RL_VM_KEEP), 0);
    CHECK(!rl_orbis_compute_view_lock(ps_gpu, &base, &bytes));
    CHECK(ps_refused(second - 4, 8, RL_DIRECT_UNMAPPED));
    rl_orbis_compute_view_unlock();
}

TEST(orbis_ps_read_span_amm)
{
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAmprAmmGetVirtualAddressRanges", 1), 0);
    uint64_t io = ps_setup(), base;
    size_t bytes;
    CHECK(io);
    CHECK_EQ(rl_orbis_amm_give(32 * page_bytes, page_bytes, page_bytes, io), 0);
    const rl_prt_op ops[] = { { RL_AMM_START, page_bytes, 0, 0 }, { RL_AMM_START, page_bytes, 12, 0x30 } };
    CHECK(rl_orbis_prt_apply(ops, 2));
    CHECK(!rl_orbis_compute_view_lock(ps_gpu, &base, &bytes));
    CHECK(ps_refused(RL_AMM_START, 4, RL_DIRECT_AMM));
    rl_orbis_compute_view_unlock();
}

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
#include "unchanged.h"
#include "videoout_ranges.h"

static uint64_t ps_refill_setup(void)
{
    uint64_t io = ps_setup();
    rl_orbis_versions_enable(true);
    return io;
}

static const uint32_t ps_clean;
static const rl_ps_request ps_empty;

static rl_ps_site ps_site(uint32_t offset, uint32_t words)
{
    return (rl_ps_site){ .base = ps_gpu, .extent = 3 * RL_ORBIS_PAGE, .root = 7, .version = 5,
                         .offset = offset, .words = words };
}

static rl_ps_request ps_request(const rl_ps_refill *r, unsigned site)
{
    const rl_ps_site *s = &r->sites[site];
    uint64_t va = s->base + s->offset;
    return (rl_ps_request){ .claimed = 1, .kind = RL_PS_NEED_BYTES, .epoch_lo = (uint32_t)r->epoch,
                            .epoch_hi = (uint32_t)(r->epoch >> 32), .attempt = r->count, .site = site,
                            .root = s->root, .version = s->version, .offset = s->offset,
                            .lo = (uint32_t)va, .hi = (uint32_t)(va >> 32), .words = s->words };
}

static const char *ps_begin(rl_ps_refill *r, const rl_ps_site *sites, unsigned count)
{
    return rl_ps_refill_begin(r, RL_PS_ISOLATED_FIXTURE, sites, count, ps_gpu + 128, 32);
}

static bool ps_stop(rl_ps_refill *r, const rl_ps_request *q, const uint32_t *fault, const char *why)
{
    rl_ps_refill before = *r;
    bool ok = rl_ps_refill_step(r, q, fault) == RL_PS_STOP && same_reason(r->stop, why) &&
              r->count == before.count && r->bytes == before.bytes &&
              !memcmp(r->entries, before.entries, sizeof r->entries) &&
              rl_ps_refill_step(r, &ps_empty, &ps_clean) == RL_PS_STOP && same_reason(r->stop, why);
    rl_ps_refill_end();
    return ok;
}

TEST(orbis_ps_refill_fields)
{
    CHECK(ps_refill_setup());
    rl_ps_refill r;
    rl_ps_site s = ps_site(4, 2);
    CHECK(same_reason(rl_ps_refill_begin(&r, RL_PS_UNPROVEN, &s, 1, ps_gpu, 4), "PS retry writers"));
    CHECK(same_reason(rl_ps_refill_begin(&r, RL_PS_ISOLATED_FIXTURE, &s, 1, ps_gpu, UINT64_MAX),
                      "PS retry target"));
    CHECK(!ps_begin(&r, &s, 1));
    rl_ps_request q = ps_request(&r, 0);
    q.words = UINT32_MAX;
    CHECK(ps_stop(&r, &q, &ps_clean, "PS retry count"));
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    ++q.epoch_lo;
    CHECK(ps_stop(&r, &q, &ps_clean, "PS retry stale"));
    for (size_t i = 0; i < sizeof q / sizeof(uint32_t); ++i) {
        CHECK(!ps_begin(&r, &s, 1));
        q = ps_request(&r, 0);
        uint32_t wire[12];
        memcpy(wire, &q, sizeof q);
        wire[i] ^= 0x80000000u;
        memcpy(&q, wire, sizeof q);
        bool refused = rl_ps_refill_step(&r, &q, &ps_clean) == RL_PS_STOP && r.stop && !r.count && !r.bytes;
        rl_ps_refill_end();
        CHECK(refused);
    }
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    q.kind = RL_PS_NEED_DESCRIPTOR;
    CHECK(ps_stop(&r, &q, &ps_clean, "PS retry descriptor unsupported"));
}

TEST(orbis_ps_refill_spans)
{
    uint64_t io = ps_refill_setup();
    CHECK(io);
    rl_ps_refill r;
    rl_ps_site s = ps_site(2 * RL_ORBIS_PAGE - 4, 2);
    CHECK(!ps_begin(&r, &s, 1));
    rl_ps_request q = ps_request(&r, 0);
    CHECK(ps_stop(&r, &q, &ps_clean, "PS read unmapped"));
    CHECK(!ps_begin(&r, &s, 1));
    CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_COMPLETE);
    CHECK_EQ(r.bytes, 0);
    rl_ps_refill_end();
    s.words = 1;
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
    CHECK_EQ(r.bytes, 4);
    rl_ps_refill_end();
    s = ps_site(4, 2);
    s.base = UINT64_MAX - 3;
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    CHECK(ps_stop(&r, &q, &ps_clean, "PS read wrap"));
    s.base = (UINT64_C(1) << 48) - 8;
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    CHECK(ps_stop(&r, &q, &ps_clean, "PS read wrap"));
    s = ps_site(4, 2);
    s.extent = 11;
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    CHECK(ps_stop(&r, &q, &ps_clean, "PS read bounds"));
    s = ps_site(124, 2);
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    CHECK(ps_stop(&r, &q, &ps_clean, "PS read target alias"));
    s = ps_site(124, 1);
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
    rl_ps_refill_end();
    CHECK_EQ(ps_map(io, ps_gpu + 4 * page_bytes, 4 * page_bytes, 1,
                    RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE), 0);
    s = ps_site(0, 1);
    s.base = ps_gpu + 4 * page_bytes;
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    CHECK(ps_stop(&r, &q, &ps_clean, "PS retry writers"));
}

TEST(orbis_ps_refill_terminal)
{
    CHECK(ps_refill_setup());
    rl_ps_refill r;
    rl_ps_site s = ps_site(0, 1);
    CHECK(!ps_begin(&r, &s, 1));
    rl_ps_request q = ps_request(&r, 0);
    CHECK(ps_stop(&r, &q, NULL, "PS retry missing terminal"));
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    uint32_t fault = 1;
    CHECK(ps_stop(&r, &q, &fault, "PS read shader fault"));
    CHECK(!ps_begin(&r, &s, 1));
    CHECK(ps_stop(&r, NULL, &ps_clean, "PS retry missing request"));
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    q.claimed = 0;
    CHECK(ps_stop(&r, &q, &ps_clean, "PS retry malformed"));
    CHECK(!ps_begin(&r, &s, 1));
    q = ps_request(&r, 0);
    CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
    CHECK_EQ(r.entries[0].data[0], 0);
    q = ps_request(&r, 0);
    CHECK(ps_stop(&r, &q, &ps_clean, "PS retry no progress"));
}

TEST(orbis_ps_refill_limits)
{
    CHECK(ps_refill_setup());
    rl_ps_refill r;
    rl_ps_site sites[33];
    for (unsigned i = 0; i < 33; ++i)
        sites[i] = ps_site(256 + 64 * i, 16);
    for (unsigned over = 0; over < 2; ++over) {
        CHECK(!ps_begin(&r, sites, 33));
        for (unsigned i = 0; i < 32; ++i) {
            rl_ps_request q = ps_request(&r, i);
            CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
            CHECK_EQ(r.count, i + 1);
            CHECK_EQ(r.bytes, (i + 1) * 64);
        }
        CHECK_EQ(r.bytes, 2048);
        if (over) {
            rl_ps_request q = ps_request(&r, 32);
            CHECK(ps_stop(&r, &q, &ps_clean, "PS retry limit 32"));
        } else {
            CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_COMPLETE);
            CHECK(ps_stop(&r, &ps_empty, &ps_clean, "PS retry finished"));
        }
    }
}

typedef struct ps_writer {
    uint64_t io;
    uint32_t value[3];
} ps_writer;

static void *ps_write_alias(void *arg)
{
    ps_writer *w = arg;
    uint64_t alias = ps_gpu + 4 * page_bytes;
    if (ps_map(w->io, alias, 2 * page_bytes, 2, rw) ||
        !rl_orbis_write(alias + page_bytes - 4, w->value, sizeof w->value) ||
        rl_orbis_munmap(alias, 2 * page_bytes))
        return arg;
    return NULL;
}

#include "fast_run_test.h"
#include "ps_read_versions_test.h"
#include "ps_draw_owner_test.h"
#include "compute_image_check_test.h"
#include "compute_image_run_test.h"
#include "compute_image_publish_test.h"
#include "ps_draw_submit_test.h"
#include "ps_holders_test.h"
#ifdef RL_ORBIS_TEST_LIVE_OWNER
#include "ps_external_test.h"
#endif
#include "ps_refill_test.h"
#include "ps_answer_test.h"
#ifdef RL_ORBIS_TEST_PIX1_INPUTSET
#include "pix1_inputset_test.h"
#endif
#include "ps_colors_test.h"

TEST(orbis_ps_refill_epoch)
{
    ps_writer w = { ps_refill_setup(), { 11, 22, 33 } };
    CHECK(w.io && !ps_write_alias(&w));
    rl_ps_site sites[] = { ps_site(RL_ORBIS_PAGE - 4, 2), ps_site(RL_ORBIS_PAGE + 4, 1) };
    rl_ps_refill r, fresh;
    CHECK(!ps_begin(&r, sites, 2));
    pthread_t writer;
    w.value[0] = 77;
    rl_ps_request q = ps_request(&r, 0);
    CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
    CHECK_EQ(r.bytes, 8);
    CHECK_EQ(r.entries[0].data[0], 11);
    CHECK_EQ(r.entries[0].data[1], 22);
    CHECK_EQ(r.entries[0].data[2], 0);
    CHECK_EQ(r.entries[0].span.bytes, 8);
    CHECK_EQ(pthread_create(&writer, NULL, ps_write_alias, &w), 0);
    q = ps_request(&r, 1);
    rl_ps_refill_end();
    void *result;
    CHECK_EQ(pthread_join(writer, &result), 0);
    CHECK(!result);
    CHECK(!ps_begin(&fresh, sites, 2));
    CHECK(fresh.epoch != r.epoch);
    CHECK(ps_stop(&r, &q, &ps_clean, "PS retry epoch lost"));
    CHECK(!ps_begin(&r, sites, 2));
    q = ps_request(&r, 0);
    CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
    CHECK_EQ(r.entries[0].data[0], 77);
    q = ps_request(&r, 1);
    CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
    CHECK_EQ(r.entries[1].data[0], 33);
    CHECK_EQ(r.bytes, 12);
    CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_COMPLETE);
    rl_ps_refill_end();
}

TEST(orbis_ps_refill_remap)
{
    uint64_t io = ps_refill_setup();
    CHECK(io);
    CHECK_EQ(rl_orbis_munmap(ps_gpu, 2 * page_bytes), 0);
    CHECK_EQ(ps_map(io, ps_gpu, 2 * page_bytes, 1, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK_EQ(ps_map(io, ps_gpu + page_bytes, 3 * page_bytes, 1, RL_ORBIS_PROT_GPU_READ), 0);
    rl_ps_site sites[] = { ps_site(RL_ORBIS_PAGE, 1), ps_site(0, 1) };
    for (unsigned remap = 0; remap < 2; ++remap) {
        rl_ps_refill r, fresh;
        CHECK(!ps_begin(&r, sites, 2));
        rl_ps_request q = ps_request(&r, 0);
        CHECK_EQ(rl_ps_refill_step(&r, &q, &ps_clean), RL_PS_REPEAT);
        q = ps_request(&r, 1);
        rl_ps_refill_end();
        CHECK_EQ(rl_orbis_munmap(ps_gpu + page_bytes, page_bytes), 0);
        if (remap)
            CHECK_EQ(ps_map(io, ps_gpu + page_bytes, 3 * page_bytes, 1, RL_ORBIS_PROT_GPU_READ), 0);
        CHECK(!ps_begin(&fresh, sites, 2));
        CHECK(ps_stop(&r, &q, &ps_clean, "PS retry epoch lost"));
        if (!remap)
            CHECK_EQ(ps_map(io, ps_gpu + page_bytes, 3 * page_bytes, 1, RL_ORBIS_PROT_GPU_READ), 0);
    }
}

#else
TEST(orbis_ps_refill_unavailable)
{
    rl_ps_refill r;
    rl_ps_site s = {0};
    CHECK(ps_setup());
    CHECK(same_reason(rl_ps_refill_begin(&r, RL_PS_ISOLATED_FIXTURE, &s, 1, ps_gpu, 4), "PS retry writers"));
}
#endif

TEST(orbis_compute_gpu_only_live_view)
{
    const uint64_t tile = 65536, gpu = UINT64_C(0x200010000), cpu = gpu - tile, input = gpu + tile;
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    const uint64_t io = rl_orbis_kernel_alloc(page_bytes);
    CHECK(io);
    CHECK_EQ(rl_orbis_direct_allocate(0, 3 * tile, 3 * tile, tile, 12, io), 0);
    CHECK(map_view(io, cpu, tile / page_bytes, rw));
    CHECK(rl_orbis_write(io, &gpu, sizeof gpu));
    CHECK_EQ(rl_orbis_reserve_range(io, tile, true, false, 0), 0);
    CHECK_EQ(rl_orbis_direct_map_gpu(io, tile), 0);
    CHECK(rl_orbis_write(io, &input, sizeof input));
    CHECK_EQ(rl_orbis_direct_map(io, tile, ro, RL_ORBIS_MAP_FIXED, 2 * tile, tile), 0);
    const uint64_t alias = input + tile;
    CHECK(rl_orbis_write(io, &alias, sizeof alias));
    CHECK_EQ(rl_orbis_direct_map(io, 2 * tile, rw, RL_ORBIS_MAP_FIXED, tile, tile), 0);
    uint8_t got[4] = {0};
    const uint8_t seed[] = { 1, 2, 3, 4 }, next[] = { 5, 2, 3, 6 };
    CHECK(rl_orbis_write(alias + tile - 2, seed, sizeof seed));
    CHECK(!rl_orbis_guest_accessible(gpu, 1, RL_VM_R));
    CHECK(!rl_orbis_guest_accessible(gpu, 1, RL_VM_W));
    CHECK(!rl_orbis_read(gpu, got, sizeof got));
    CHECK(!rl_orbis_write(gpu, seed, sizeof seed));
    uint64_t base, end;
    size_t bytes;
    uint32_t writable;
    CHECK(!rl_orbis_compute_view_lock(gpu + 7, &base, &bytes));
    CHECK_EQ(base, gpu);
    CHECK_EQ(bytes, tile);
    const rl_vm_block first = rl_vm_query(rl_orbis_vm(), gpu);
    CHECK_EQ(first.perm, RL_VM_NONE);
    CHECK(!rl_orbis_compute_page_run_locked(&first, gpu, &end, &writable));
    CHECK_EQ(end, input);
    CHECK_EQ(writable, 1);
    CHECK(!rl_orbis_compute_page(gpu, input, &writable));
    CHECK_EQ(writable, 0);
    CHECK(!rl_orbis_compute_view_aliases_locked(cpu, 3 * tile));
    CHECK(rl_orbis_compute_view_aliases_locked(cpu, 3 * tile + 1));
    CHECK(rl_orbis_compute_view_read_locked(input - 2, got, sizeof got));
    CHECK(!memcmp(got, seed, sizeof got));
    CHECK(!rl_orbis_compute_view_writable_locked(input - 2, sizeof got));
    CHECK(!rl_orbis_compute_view_write_locked(input - 2, next, sizeof next));
    CHECK(rl_orbis_compute_publish(input - 2, seed, next, sizeof seed, true));
    CHECK(rl_orbis_read(alias + tile - 2, got, sizeof got));
    CHECK(!memcmp(got, seed, sizeof got));
    CHECK(!rl_orbis_compute_publish(input - 2, seed, (uint8_t[]){ 9, 2, 3, 4 }, sizeof seed, true));
    CHECK(rl_orbis_compute_view_readable_locked(gpu - 2, sizeof got));
    CHECK(rl_orbis_compute_view_writable_locked(gpu - 2, sizeof got));
    CHECK(rl_orbis_compute_view_write_locked(gpu - 2, seed, sizeof seed));
    CHECK(rl_orbis_compute_view_read_locked(gpu - 2, got, sizeof got));
    CHECK(!memcmp(got, seed, sizeof got));
    CHECK(rl_orbis_write(alias, (uint8_t[]){ 8 }, 1));
    CHECK(!rl_orbis_compute_publish(gpu - 2, seed, next, sizeof seed, true));
    rl_orbis_compute_view_unlock();
    CHECK(rl_orbis_agc_read(gpu - 2, got, sizeof got));
    CHECK(!memcmp(got, (uint8_t[]){ 5, 2, 8, 6 }, sizeof got));
    CHECK(rl_orbis_read(alias + tile - 2, got, sizeof got));
    CHECK(!memcmp(got, (uint8_t[]){ 9, 2, 3, 4 }, sizeof got));
    CHECK(!rl_orbis_read(gpu, got, sizeof got));
    CHECK(!rl_orbis_write(gpu, seed, sizeof seed));
    uint8_t old[30] = { 0 }, updated[30] = { 0 }, merged[30], actual[30];
    memset(merged, 0x7a, sizeof merged);
    CHECK(rl_orbis_agc_write(gpu - 13, merged, sizeof merged));
    for (unsigned i = 0; i < sizeof updated; i += 2)
        merged[i] = updated[i] = (uint8_t)(0x80 + i);
    CHECK(!rl_orbis_draw_publish(gpu - 13, old, updated, sizeof updated, false));
    CHECK(rl_orbis_agc_read(gpu - 13, actual, sizeof actual));
    CHECK(!memcmp(actual, merged, sizeof actual));
    CHECK(rl_orbis_draw_publish(input - 2, seed, next, sizeof seed, false));
    CHECK(rl_orbis_read(alias + tile - 2, got, sizeof got));
    CHECK(!memcmp(got, (uint8_t[]){ 9, 2, 3, 4 }, sizeof got));
}

typedef struct {
    uint8_t *neighbor;
    atomic_bool ready, done;
    uint8_t last;
} byte_writer;

static void *write_adjacent_byte(void *arg)
{
    byte_writer *w = arg;
    do {
        __atomic_store_n(w->neighbor, ++w->last, __ATOMIC_RELAXED);
        atomic_store(&w->ready, true);
    } while (!atomic_load(&w->done));
    return NULL;
}

TEST(orbis_compute_publish_disjoint_writers)
{
    const uint64_t tile = 65536, gpu = UINT64_C(0x200010000), cpu = gpu - tile;
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    const uint64_t io = rl_orbis_kernel_alloc(page_bytes);
    CHECK(io);
    CHECK_EQ(rl_orbis_direct_allocate(0, 2 * tile, 2 * tile, tile, 12, io), 0);
    CHECK(map_view(io, cpu, tile / page_bytes, rw));
    CHECK(rl_orbis_write(io, &gpu, sizeof gpu));
    CHECK_EQ(rl_orbis_reserve_range(io, tile, true, false, 0), 0);
    CHECK_EQ(rl_orbis_direct_map_gpu(io, tile), 0);
    const uint64_t alias = gpu + tile;
    CHECK(rl_orbis_write(io, &alias, sizeof alias));
    CHECK_EQ(rl_orbis_direct_map(io, tile, rw, RL_ORBIS_MAP_FIXED, tile, tile), 0);
    for (unsigned pass = 0; pass < 8; ++pass) {
        const unsigned offset = pass < 4 ? 0 : 3;
        const size_t bytes = pass < 4 ? 25 : 279;
        const uint64_t dst = (pass & 1 ? gpu : cpu) + offset, visible = (pass & 1 ? alias : cpu) + offset;
        uint8_t before[279] = { 0 }, after[279], got[279];
        memset(after, 0xad, sizeof after);
        after[1] = after[7] = after[19] = 0;
        for (unsigned i = 64; i < 128; ++i) {
            if (i % 4 == 3)
                after[i] = 0;
            else
                after[i + 64] = 0;
        }
        after[256] = after[278] = 0;
        memset(got, 0xba, sizeof got);
        CHECK(rl_orbis_write(visible, got, sizeof got));
        byte_writer w = { .neighbor = rl_orbis_mem() + visible + 1 };
        pthread_t writer;
        CHECK_EQ(pthread_create(&writer, NULL, write_adjacent_byte, &w), 0);
        while (!atomic_load(&w.ready))
            sched_yield();
        const char *reason = NULL;
        for (unsigned i = 0; i < 512 && !reason; ++i)
            reason = pass & 2 ? rl_orbis_draw_publish(dst, before, after, bytes, false)
                              : rl_orbis_compute_publish(dst, before, after, bytes, false);
        atomic_store(&w.done, true);
        CHECK_EQ(pthread_join(writer, NULL), 0);
        if (reason)
            fprintf(stderr, "disjoint byte publication: %s\n", reason);
        CHECK(!reason);
        CHECK(rl_orbis_read(visible, got, sizeof got));
        for (unsigned i = 0; i < sizeof after; ++i)
            if (!after[i])
                after[i] = 0xba;
        after[1] = w.last;
        CHECK(!memcmp(got, after, bytes));
        for (size_t i = bytes; i < sizeof got; ++i)
            CHECK_EQ(got[i], 0xba);
    }
}

TEST(orbis_compute_publish_requires_snapshot_access)
{
    uint64_t io;
    CHECK(alloc_views(&io, 2));
    const uint64_t base = rl_orbis_mmap_lo(), tail = base + page_bytes;
    CHECK(map_view(io, base, 1, RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE));
    CHECK(rl_orbis_write(io, &tail, sizeof tail));
    CHECK_EQ(rl_orbis_direct_map(io, page_bytes, RL_ORBIS_PROT_GPU_WRITE, RL_ORBIS_MAP_FIXED, page_bytes, page_bytes), 0);
    const uint8_t before[] = { 1, 2 }, after[] = { 3, 4 };
    CHECK(rl_orbis_agc_write(tail - 1, before, sizeof before));
    uint8_t got;
    CHECK(!rl_orbis_agc_read(tail, &got, 1));
    CHECK(rl_orbis_compute_publish(tail - 1, before, after, sizeof before, false));
    CHECK(rl_orbis_agc_read(tail - 1, &got, 1));
    CHECK_EQ(got, before[0]);
    CHECK(!rl_orbis_guest_accessible(tail, 1, RL_VM_W));
    CHECK_EQ(rl_orbis_munmap(tail, page_bytes), 0);
    CHECK(rl_orbis_write(io, &tail, sizeof tail));
    CHECK_EQ(rl_orbis_direct_map(io, page_bytes, RL_ORBIS_PROT_GPU_READ, RL_ORBIS_MAP_FIXED, page_bytes, page_bytes), 0);
    CHECK(rl_orbis_agc_read(tail, &got, 1));
    CHECK_EQ(got, before[1]);
    CHECK(!rl_orbis_agc_write(tail, after + 1, 1));
    CHECK(rl_orbis_compute_publish(tail - 1, before, after, sizeof before, false));
    CHECK(rl_orbis_agc_read(tail - 1, &got, 1));
    CHECK_EQ(got, before[0]);
}

TEST(orbis_compute_pages_respect_view_and_protection_boundaries)
{
    uint64_t io;
    CHECK(alloc_views(&io, 4));
    const uint64_t a = rl_orbis_mmap_lo();
    CHECK(map_view(io, a, 4, rw));
    CHECK(map_view(io, a + 4 * page_bytes, 2, ro));
    CHECK_EQ(rl_orbis_munmap(a + page_bytes, page_bytes), RL_ORBIS_EOPNOTSUPP);
    CHECK_EQ(rl_orbis_protect(a + 2 * page_bytes, page_bytes, RL_ORBIS_PROT_READ), 0);
    CHECK(map_view(io, a + 7 * page_bytes, 2, rw));
    CHECK_EQ(rl_orbis_munmap(a + 7 * page_bytes, 2 * page_bytes), 0);
    CHECK(map_view(io, a + 8 * page_bytes, 1, ro));

    uint64_t base, end[9] = {0};
    size_t bytes;
    uint32_t writable[9] = {0};
    const char *why[9];
    CHECK(!rl_orbis_compute_view_lock(a, &base, &bytes));
    const rl_vm_block first = rl_vm_query(rl_orbis_vm(), a);
    for (unsigned i = 0; i < 9; ++i)
        why[i] = rl_orbis_compute_page_run_locked(&first, a + i * page_bytes, &end[i], &writable[i]);
    rl_orbis_compute_view_unlock();

    CHECK(!why[0]);
    CHECK_EQ(end[0], a + 2 * page_bytes);
    CHECK_EQ(writable[0], 1);
    CHECK(!why[2]);
    CHECK_EQ(end[2], a + 3 * page_bytes);
    CHECK_EQ(writable[2], 0);
    CHECK(!why[3]);
    CHECK_EQ(end[3], a + 4 * page_bytes);
    CHECK_EQ(writable[3], 1);
    CHECK(!why[4]);
    CHECK_EQ(end[4], a + 6 * page_bytes);
    CHECK_EQ(writable[4], 0);
    CHECK(same_reason(why[6], "compute live view needs a mapped CPU-readable span"));
    CHECK(same_reason(why[7], why[6]));
    CHECK(!why[8]);
    CHECK_EQ(end[8], a + 9 * page_bytes);
    CHECK_EQ(writable[8], 0);
}

TEST(orbis_compute_pages_clip_coalesced_vm_blocks_to_each_direct_view)
{
    uint64_t io;
    CHECK(alloc_views(&io, 2));
    const uint64_t a = rl_orbis_mmap_lo(), b = a + 2 * page_bytes, c = b + 2 * page_bytes;
    CHECK(map_view(io, a, 2, rw));
    CHECK(map_view(io, b, 2, rw));
    CHECK_EQ(rl_orbis_map_fixed(c, page_bytes, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_vm *vm = rl_orbis_vm();
    const rl_vm_block mapped = rl_vm_query(vm, a);
    CHECK_EQ(rl_vm_set(vm, b, 3 * page_bytes, mapped.perm, mapped.tag, RL_VM_KEEP), 0);
    CHECK_EQ(rl_vm_query(vm, a).size, 5 * page_bytes);

    uint64_t base, end[2] = {0};
    size_t bytes;
    uint32_t writable[2];
    CHECK(!rl_orbis_compute_view_lock(a + page_bytes, &base, &bytes));
    const char *first = rl_orbis_compute_page_run_locked(&mapped, a, &end[0], &writable[0]);
    const char *second = rl_orbis_compute_page_run_locked(&mapped, b, &end[1], &writable[1]);
    uint64_t refused_end = 42;
    uint32_t refused_write = 42;
    const char *partial = rl_orbis_compute_page_run_locked(&mapped, b - 1, &refused_end, &refused_write);
    const char *missing = rl_orbis_compute_page_run_locked(&mapped, c, &refused_end, &refused_write);
    rl_orbis_compute_view_unlock();

    CHECK_EQ(base, a);
    CHECK_EQ(bytes, b - a);
    CHECK(!first);
    CHECK(!second);
    CHECK_EQ(end[0], b);
    CHECK_EQ(end[1], c);
    CHECK_EQ(writable[0], 1);
    CHECK_EQ(writable[1], 1);
    CHECK(same_reason(partial, "compute live view requires whole mapped pages"));
    CHECK(same_reason(missing, "compute live view has no direct mapping record"));
    CHECK_EQ(refused_end, 42);
    CHECK_EQ(refused_write, 42);
}

static uint32_t next_random(uint32_t *state)
{
    uint32_t v = *state;
    v ^= v << 13;
    v ^= v >> 17;
    v ^= v << 5;
    return *state = v;
}

static bool range_matches_pages(uint64_t anchor, uint64_t lo, uint64_t hi)
{
    uint64_t base;
    size_t bytes;
    if (rl_orbis_compute_view_lock(anchor, &base, &bytes))
        return false;
    const rl_vm_block first = rl_vm_query(rl_orbis_vm(), anchor);
    uint64_t end = lo;
    uint32_t writable = 0;
    bool equal = true;
    for (uint64_t page = lo; equal && page < hi; page += page_bytes) {
        const char *reason = page < end ? NULL : rl_orbis_compute_page_run_locked(&first, page, &end, &writable);
        uint32_t expected = 0;
        const char *point = rl_orbis_compute_page(anchor, page, &expected);
        equal = same_reason(reason, point) && (reason || (writable == expected && end > page));
    }
    rl_orbis_compute_view_unlock();
    return equal;
}

TEST(orbis_compute_pages_match_point_answers_over_randomized_views)
{
    enum { slots = 64, stride = 5 };
    const uint32_t protection[] = {rw, ro, RL_ORBIS_PROT_READ, RL_ORBIS_PROT_GPU_READ};
    uint64_t io;
    CHECK(alloc_views(&io, 4));
    const uint64_t lo = rl_orbis_mmap_lo(), hi = lo + slots * stride * page_bytes;
    CHECK(map_view(io, lo, 4, rw));
    uint32_t state = 0x35be179au;
    for (unsigned i = 1; i < slots; ++i) {
        const uint32_t slot = (i * 61) % slots;
        const uint64_t at = lo + slot * stride * page_bytes;
        const unsigned n = 1 + next_random(&state) % 4;
        const uint32_t how = next_random(&state) % 8;
        if (how < 4) {
            CHECK(map_view(io, at, n, protection[how]));
            if (next_random(&state) % 7 == 0)
                CHECK_EQ(rl_orbis_munmap(at, n * page_bytes), 0);
        } else if (how == 4) {
            CHECK_EQ(rl_orbis_map_fixed(at, n * page_bytes, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
        } else if (how == 5) {
            CHECK(rl_orbis_write(io, &at, sizeof at));
            CHECK_EQ(rl_orbis_flex_map(io, n * page_bytes, rw, true, false, NULL), 0);
        }
    }
    const uint64_t image = hi + page_bytes;
    CHECK_EQ(rl_orbis_map_fixed(image, 2 * page_bytes, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(range_matches_pages(lo, lo, image + 2 * page_bytes));
    CHECK(range_matches_pages(image + page_bytes, lo, image + 2 * page_bytes));
}

TEST(orbis_compute_pages_keep_image_refusal_text_and_order)
{
    uint64_t io;
    CHECK(alloc_views(&io, 1));
    const uint64_t a = rl_orbis_mmap_lo();
    const uint64_t image = a + 2 * page_bytes, other = image + 3 * page_bytes;
    const uint32_t cpu_rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK(map_view(io, a, 1, rw));
    CHECK(map_view(io, a + page_bytes, 1, RL_ORBIS_PROT_READ));
    CHECK_EQ(rl_orbis_map_fixed(image, 2 * page_bytes, cpu_rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(other, page_bytes, cpu_rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(other + page_bytes, page_bytes, RL_ORBIS_PROT_READ), 0);

    uint64_t base, end = 0;
    size_t bytes;
    uint32_t writable = 0;
    CHECK(!rl_orbis_compute_view_lock(image + page_bytes, &base, &bytes));
    const rl_vm_block first = rl_vm_query(rl_orbis_vm(), image + page_bytes);
    const rl_vm_block ro_image = rl_vm_query(rl_orbis_vm(), other + page_bytes);
    const rl_vm_block device = rl_vm_query(rl_orbis_vm(), a);
    const char *good = rl_orbis_compute_page_run_locked(&first, image, &end, &writable);
    const char *to_device = rl_orbis_compute_page_run_locked(&first, a + page_bytes, &end, &writable);
    const char *to_image = rl_orbis_compute_page_run_locked(&device, image, &end, &writable);
    const char *image_block = rl_orbis_compute_page_run_locked(&first, other, &end, &writable);
    const char *image_ro = rl_orbis_compute_page_run_locked(&ro_image, other + page_bytes, &end, &writable);
    const char *device_ro = rl_orbis_compute_page_run_locked(&device, a + page_bytes, &end, &writable);
    rl_orbis_compute_view_unlock();

    CHECK(!good);
    CHECK_EQ(end, image + 2 * page_bytes);
    CHECK_EQ(writable, 1);
    CHECK(same_reason(to_device, "compute live view cannot mix image and device mappings"));
    CHECK(same_reason(to_image, to_device));
    CHECK(same_reason(image_block, "compute live view needs one writable image block"));
    CHECK(same_reason(image_ro, image_block));
    CHECK(same_reason(device_ro, "compute live view needs GPU read permission"));
}

#ifdef __linux__
static bool measure_pages(uint64_t lo, unsigned pages, unsigned repeat, bool point, size_t *queries)
{
    uint64_t base;
    size_t bytes;
    if (rl_orbis_compute_view_lock(lo, &base, &bytes))
        return false;
    page_queries = queries;
    uint64_t writes = 0;
    bool ok = true;
    for (unsigned r = 0; ok && r < repeat; ++r) {
        const rl_vm_block first = point ? (rl_vm_block){0} : rl_vm_query(rl_orbis_vm(), lo);
        uint64_t end = lo;
        uint32_t writable = 0;
        for (unsigned i = 0; i < pages; ++i) {
            const uint64_t page = lo + i * page_bytes;
            if ((point && rl_orbis_compute_page(lo, page, &writable)) ||
                (!point && page >= end && rl_orbis_compute_page_run_locked(&first, page, &end, &writable))) {
                ok = false;
                break;
            }
            writes += writable;
        }
    }
    page_queries = NULL;
    rl_orbis_compute_view_unlock();
    return ok && writes == (uint64_t)repeat * pages;
}

TEST(orbis_compute_pages_query_once_per_run_with_thousands_of_views)
{
    enum { views = 4096, per_run = 4096 };
    uint64_t io;
    CHECK(alloc_views(&io, per_run));
    const uint64_t a = rl_orbis_mmap_lo(), b = a + per_run * page_bytes;
    CHECK(map_view(io, a, per_run, rw));
    CHECK(map_view(io, b, per_run, rw));
    for (unsigned i = 2; i < views; ++i)
        CHECK(map_view(io, b + (per_run + i) * page_bytes, 1, ro));

    const char *bench = getenv("RELIFT_ORBIS_PAGE_BENCH");
    if (bench) {
        const unsigned repeat = 5;
        const bool point = !strcmp(bench, "point");
        struct timespec begin, end;
        CHECK_EQ(clock_gettime(CLOCK_MONOTONIC, &begin), 0);
        CHECK(measure_pages(a, 2 * per_run, repeat, point, NULL));
        CHECK_EQ(clock_gettime(CLOCK_MONOTONIC, &end), 0);
        const int64_t ns = (int64_t)(end.tv_sec - begin.tv_sec) * INT64_C(1000000000) + end.tv_nsec - begin.tv_nsec;
        fprintf(stderr, "page-bench mode=%s views=%u pages=%u repeats=%u ns_per_window=%" PRId64 "\n",
                point ? "point" : "range", (unsigned)views, 2u * per_run, repeat, ns / repeat);
        if (point)
            return;
    }

    size_t one = 0, one_run = 0, two_runs = 0;
    CHECK(measure_pages(a, 1, 1, false, &one));
    CHECK(measure_pages(a, per_run, 1, false, &one_run));
    CHECK(measure_pages(a, 2 * per_run, 1, false, &two_runs));
    CHECK_EQ(one, 2);
    CHECK_EQ(one_run, one);
    CHECK_EQ(two_runs, one_run + 1);
}
#endif
