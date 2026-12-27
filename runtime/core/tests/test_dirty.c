/**
 * @file test_dirty.c
 * @brief Write marks (relift/abi_core.h, RL_DIRTY_SHIFT): the table a space with marks reserves, the marks lifted code
 * and the runtime set, and the collector, including a store racing the collector on other threads.
 */
#include "runner.h"
#include "vm_init.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief A context the core only sizes. */
struct rl_ctx {
    uint64_t r[4];
    rl_ctx_common k;
};

static const rl_cpu_desc dirty_cpu = {
    .name = "dirty",
    .ctx_size = sizeof(struct rl_ctx),
    .ctx_align = 8,
    .common_offset = offsetof(struct rl_ctx, k),
    .code_shift = 2,
};

static const rl_guest_desc marked_guest = {
    .name = "marked",
    .page_size = 0x1000,
    .address_bits = 36,
    .tick_hz = 1000000,
    .write_marks = true,
};

static const rl_guest_desc plain_guest = {
    .name = "plain",
    .page_size = 0x1000,
    .address_bits = 36,
    .tick_hz = 1000000,
};

/** @brief A 2^bits space of a guest that declares marks (or not), with its pages from 0 to 64 MiB mapped. */
static int boot(rl_vm *vm, bool marks, unsigned bits)
{
    if (rl_core_init(marks ? &marked_guest : &plain_guest, &dirty_cpu) != 0 || rl_vm_init(vm, bits, 0) != 0)
        return -1;
    return rl_vm_set(vm, 0, 64u << 20, RL_VM_R | RL_VM_W, 0, RL_VM_FRESH);
}

/** @brief A lifted store of n bytes of v at a with its marks, as the emitter writes one. */
static void store(uint8_t *mem, uint64_t a, unsigned n, uint64_t v)
{
    memcpy(mem + a, &v, n);
    rl_dirty_lifted(mem, a, n);
}

static size_t take_all(rl_vm *vm, uint64_t lo, uint64_t hi, rl_dirty_run *out, size_t max)
{
    uint64_t next = 0;
    return rl_dirty_take(vm, lo, hi, out, max, &next);
}

static bool blocks_requested;

static void *fail_blocks(size_t count, size_t size)
{
    blocks_requested = count && size;
    return NULL;
}

TEST(vm_block_allocation_failure_releases_the_reservation_and_preserves_dirty_marks)
{
    rl_vm live, failed;
    CHECK_EQ(boot(&live, true, 32), 0);
    blocks_requested = false;
    CHECK_EQ(rl_vm_init_alloc(&failed, 0, 1ull << 32, 0, fail_blocks), -1);
    CHECK(blocks_requested);
    CHECK(!failed.map_start && !failed.base && !failed.dirty && !failed.map_len);
    rl_dirty_mark(0x1000, 1);
    CHECK(rl_dirty_any(&live, 0x1000, 0x2000));
    rl_vm_destroy(&failed);
    rl_vm_destroy(&live);
}

#if defined(RL_NATIVE_EXEC)
TEST(vm_identity_candidate_store_keeps_required_write_marks)
{
    const uint64_t lo = 1ull << 31, addr = lo + 0x1000;
    rl_vm vm;
    CHECK_EQ(rl_core_init(&marked_guest, &dirty_cpu), 0);
    if (rl_vm_init_direct(&vm, lo, 1ull << 32) != 0)
        CHECK_EQ(rl_vm_init(&vm, 32, 0), 0);
    CHECK_EQ(rl_vm_set(&vm, addr, 0x1000, RL_VM_RW, 1, RL_VM_FRESH), 0);
    if (vm.native_exec)
        *(volatile uint64_t *)(uintptr_t)addr = 42;
    else
        store(vm.base, addr, 8, 42);
    CHECK(rl_dirty_any(&vm, addr, addr + 8));
    CHECK(!vm.native_exec);
    rl_vm_destroy(&vm);
}

TEST(vm_identity_block_allocation_failure_releases_the_reservation)
{
    rl_vm failed;
    rl_guest_desc identity_guest = plain_guest;
    identity_guest.address_bits = 40;
    CHECK_EQ(rl_core_init(&identity_guest, &dirty_cpu), 0);
    blocks_requested = false;
    for (uint64_t lo = 1ull << 39; !blocks_requested && lo < (1ull << 40); lo += 1ull << 32)
        CHECK_EQ(rl_vm_init_alloc(&failed, lo, lo + (1ull << 20), 0, fail_blocks), -1);
    CHECK(blocks_requested);
    CHECK(!failed.map_start && !failed.map_len && !failed.native_exec);
    rl_vm_destroy(&failed);
}
#endif

TEST(dirty_space_with_marks_has_a_table_below_it)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm, true, 36), 0);
    CHECK(rl_dirty_on(&vm));
    CHECK(vm.dirty == vm.base - RL_DIRTY_OFF);
    CHECK(!rl_dirty_any(&vm, 0, vm.size));
    CHECK_EQ(vm.dirty[(vm.size >> RL_DIRTY_SHIFT) - 1u], 0);
    rl_vm_destroy(&vm);

    CHECK_EQ(boot(&vm, false, 36), 0);
    CHECK(!rl_dirty_on(&vm));
    rl_dirty_mark(0x1000, 16);
    rl_dirty_run r[2];
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 2), 0u);
    rl_vm_destroy(&vm);
}

TEST(dirty_store_marks_its_page_and_take_clears_it)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm, true, 36), 0);
    int was = rl_dirty_test_rule(RL_DIRTY_ORDERED); /* one take clears a page; RL_DIRTY_LINGER owes a second */
    store(vm.base, 0x5008, 8, 1);
    CHECK(rl_dirty_any(&vm, 0x5000, 0x6000));
    CHECK(!rl_dirty_any(&vm, 0x6000, 0x7000));
    rl_dirty_run r[4];
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
    CHECK_EQ(r[0].addr, 0x5000u);
    CHECK_EQ(r[0].size, RL_DIRTY_PAGE);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 0u);
    rl_dirty_test_rule(was);
    rl_vm_destroy(&vm);
}

TEST(dirty_unaligned_store_across_a_page_marks_both)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm, true, 36), 0);
    int was = rl_dirty_test_rule(RL_DIRTY_ORDERED); /* one take clears a page; RL_DIRTY_LINGER owes a second */
    rl_dirty_run r[4];
    for (unsigned n = 2; n <= 16; n *= 2) {
        uint64_t a = 0x20000 - n / 2u;
        uint8_t v[16];
        memset(v, 0xa5, sizeof v);
        memcpy(vm.base + a, v, n);
        rl_dirty_lifted(vm.base, a, n);
        CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
        CHECK_EQ(r[0].addr, 0x1f000u);
        CHECK_EQ(r[0].size, 2u * RL_DIRTY_PAGE);
    }
    store(vm.base, 0x1fff8, 8, 7);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
    CHECK_EQ(r[0].size, RL_DIRTY_PAGE);
    store(vm.base, 0x1ffff, 1, 7);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
    CHECK_EQ(r[0].addr, 0x1f000u);
    CHECK_EQ(r[0].size, RL_DIRTY_PAGE);
    rl_dirty_test_rule(was);
    rl_vm_destroy(&vm);
}

TEST(dirty_take_merges_runs_and_keeps_marks_outside_its_range)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm, true, 36), 0);
    int was = rl_dirty_test_rule(RL_DIRTY_ORDERED); /* one take clears a page; RL_DIRTY_LINGER owes a second */
    uint64_t pages[] = { 3, 4, 5, 9, 16, 17, 23, 24, 31, 40, 63, 64, 65 };
    for (size_t i = 0; i < sizeof pages / sizeof pages[0]; i++)
        store(vm.base, pages[i] << RL_DIRTY_SHIFT, 4, i);
    rl_dirty_run r[16];
    uint64_t next = 0;
    size_t n = rl_dirty_take(&vm, 4u << RL_DIRTY_SHIFT, (64u << RL_DIRTY_SHIFT) + 1u, r, 16, &next);
    CHECK_EQ(n, 7u);
    CHECK_EQ(next, (64u << RL_DIRTY_SHIFT) + 1u);
    CHECK_EQ(r[0].addr, 4u << RL_DIRTY_SHIFT);
    CHECK_EQ(r[0].size, 2u << RL_DIRTY_SHIFT);
    CHECK_EQ(r[1].addr, 9u << RL_DIRTY_SHIFT);
    CHECK_EQ(r[2].addr, 16u << RL_DIRTY_SHIFT);
    CHECK_EQ(r[2].size, 2u << RL_DIRTY_SHIFT);
    CHECK_EQ(r[3].addr, 23u << RL_DIRTY_SHIFT);
    CHECK_EQ(r[3].size, 2u << RL_DIRTY_SHIFT);
    CHECK_EQ(r[4].addr, 31u << RL_DIRTY_SHIFT);
    CHECK_EQ(r[5].addr, 40u << RL_DIRTY_SHIFT);
    CHECK_EQ(r[6].addr, 63u << RL_DIRTY_SHIFT);
    CHECK_EQ(r[6].size, 2u << RL_DIRTY_SHIFT);
    CHECK_EQ(take_all(&vm, 63u << RL_DIRTY_SHIFT, 65u << RL_DIRTY_SHIFT, r, 16), 0u);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 16), 2u);
    CHECK_EQ(r[0].addr, 3u << RL_DIRTY_SHIFT);
    CHECK_EQ(r[1].addr, 65u << RL_DIRTY_SHIFT);
    CHECK_EQ(r[1].size, RL_DIRTY_PAGE);
    rl_dirty_test_rule(was);
    rl_vm_destroy(&vm);
}

TEST(dirty_take_stops_when_out_fills_and_resumes)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm, true, 36), 0);
    int was = rl_dirty_test_rule(RL_DIRTY_ORDERED); /* one take clears a page; RL_DIRTY_LINGER owes a second */
    for (uint64_t p = 0; p < 40; p += 2)
        store(vm.base, p << RL_DIRTY_SHIFT, 1, 1);
    store(vm.base, 1u << RL_DIRTY_SHIFT, 1, 1);
    rl_dirty_run r[3];
    uint64_t lo = 0, next = 0;
    size_t total = 0, runs = 0;
    for (int guard = 0; guard < 100 && lo < (40u << RL_DIRTY_SHIFT); guard++) {
        size_t n = rl_dirty_take(&vm, lo, 40u << RL_DIRTY_SHIFT, r, 3, &next);
        CHECK(n <= 3u);
        for (size_t i = 0; i < n; i++)
            total += r[i].size >> RL_DIRTY_SHIFT;
        runs += n;
        CHECK(next > lo || n == 0);
        lo = next;
    }
    CHECK_EQ(total, 21u);
    CHECK_EQ(runs, 19u);
    CHECK(!rl_dirty_any(&vm, 0, vm.size));
    rl_dirty_test_rule(was);
    rl_vm_destroy(&vm);
}

TEST(dirty_runtime_writes_mark)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm, true, 36), 0);
    int was = rl_dirty_test_rule(RL_DIRTY_ORDERED); /* one take clears a page; RL_DIRTY_LINGER owes a second */
    rl_dirty_run r[4];
    uint8_t buf[0x2001];
    memset(buf, 3, sizeof buf);
    rl_vm_kernel_write(&vm, 0x10fff, buf, sizeof buf);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
    CHECK_EQ(r[0].addr, 0x10000u);
    CHECK_EQ(r[0].size, 3u * RL_DIRTY_PAGE);
    rl_vm_kernel_copy(&vm, 0x40000, 0x10fff, 0x10);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
    CHECK_EQ(r[0].addr, 0x40000u);
    rl_dirty_mark(0x7000, 1);
    rl_dirty_mark(0x9000, 0);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
    CHECK_EQ(r[0].addr, 0x7000u);
    CHECK_EQ(rl_vm_set(&vm, 0x100000, 0x3000, RL_VM_R | RL_VM_W, 0, RL_VM_DISCARD), 0);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
    CHECK_EQ(r[0].addr, 0x100000u);
    CHECK_EQ(r[0].size, 3u * RL_DIRTY_PAGE);
    rl_dirty_test_rule(was);
    rl_vm_destroy(&vm);
}

/** @brief The store-against-collector race: words the writers store, pages apart, and the collector's copy of them. */
#define RACE_SLOTS 64u
#define RACE_WRITERS 3u

typedef struct race {
    rl_vm *vm;
    uint64_t rounds;
    unsigned id;
    int done;
} race;

static uint64_t slot_addr(unsigned w, unsigned s)
{
    return 0x200000u + ((uint64_t)(w * RACE_SLOTS + s) << RL_DIRTY_SHIFT) + (s & 1u ? 0xffcu : 16u + 8u * (s & 7u));
}

static void *race_writer(void *p)
{
    race *r = p;
    uint8_t *mem = r->vm->base;
    for (uint64_t k = 1; k <= r->rounds; k++)
        for (unsigned s = 0; s < RACE_SLOTS; s++) {
            uint64_t a = slot_addr(r->id, s);
            if (s & 2u) {
                __atomic_store_n((uint64_t *)(void *)(mem + (a & ~7ull)), k, __ATOMIC_RELAXED);
                rl_dirty_lifted(mem, a & ~7ull, 8);
            } else {
                store(mem, a, 8, k);
            }
        }
    __atomic_store_n(&r->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/** @brief Copies what a take reports into shadow, as a consumer of the marks does. */
static void race_collect(rl_vm *vm, uint8_t *shadow, uint64_t lo, uint64_t hi)
{
    rl_dirty_run r[16];
    uint64_t at = lo, next;
    do {
        size_t n = rl_dirty_take(vm, at, hi, r, 16, &next);
        rl_dirty_sync();
        for (size_t i = 0; i < n; i++)
            memcpy(shadow + (r[i].addr - lo), vm->base + r[i].addr, r[i].size);
        at = next;
    } while (at < hi);
}

TEST(dirty_linger_reports_a_page_to_two_takes)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm, true, 36), 0);
    int was = rl_dirty_test_rule(RL_DIRTY_LINGER);
    rl_dirty_run r[4];
    store(vm.base, 0x3000, 4, 1);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
    CHECK_EQ(r[0].addr, 0x3000u);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
    CHECK_EQ(r[0].addr, 0x3000u);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 0u);
    store(vm.base, 0x3000, 4, 1);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
    store(vm.base, 0x3000, 4, 2);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 1u);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 0u);
    store(vm.base, 0x5000, 4, 1);
    CHECK_EQ(take_all(&vm, 0x5000, 0x6000, r, 4), 1u);
    CHECK_EQ(take_all(&vm, 0x4000, 0x5000, r, 4), 0u);
    CHECK_EQ(take_all(&vm, 0x5000, 0x6000, r, 4), 1u);
    CHECK_EQ(take_all(&vm, 0, vm.size, r, 4), 0u);
    rl_dirty_test_rule(was);
    rl_vm_destroy(&vm);
}

TEST(dirty_rule_is_chosen_and_logged_once)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm, true, 36), 0);
    int r = rl_dirty_rule();
#if defined(__aarch64__)
    CHECK(r == RL_DIRTY_BARRIER || r == RL_DIRTY_LINGER);
#else
    CHECK_EQ(r, RL_DIRTY_ORDERED);
#endif
    rl_vm_destroy(&vm);
}

/** @brief One run of the race under the collector's rule (-1: the host's own). */
static void race_rule(int rule)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm, true, 36), 0);
    int was = rl_dirty_test_rule(rule < 0 ? rl_dirty_rule() : rule);
    uint64_t lo = 0x200000u, hi = lo + ((uint64_t)RACE_WRITERS * RACE_SLOTS << RL_DIRTY_SHIFT) + RL_DIRTY_PAGE;
    uint8_t *shadow = calloc(1, hi - lo);
    CHECK(shadow != NULL);
    for (int iter = 0; iter < 100; iter++) {
        race rs[RACE_WRITERS];
        pthread_t th[RACE_WRITERS];
        for (unsigned w = 0; w < RACE_WRITERS; w++) {
            rs[w] = (race){ &vm, 1000u + (uint64_t)iter, w, 0 };
            pthread_create(&th[w], NULL, race_writer, &rs[w]);
        }
        for (;;) {
            bool all = true;
            for (unsigned w = 0; w < RACE_WRITERS; w++)
                all = all && __atomic_load_n(&rs[w].done, __ATOMIC_ACQUIRE);
            race_collect(&vm, shadow, lo, hi);
            if (all)
                break;
        }
        for (unsigned w = 0; w < RACE_WRITERS; w++)
            pthread_join(th[w], NULL);
        race_collect(&vm, shadow, lo, hi);
        CHECK(memcmp(shadow, vm.base + lo, hi - lo) == 0);
        for (unsigned w = 0; w < RACE_WRITERS; w++)
            for (unsigned s = 0; s < RACE_SLOTS; s++) {
                uint64_t a = slot_addr(w, s), got;
                if (s & 2u)
                    a &= ~7ull;
                memcpy(&got, shadow + (a - lo), 8);
                CHECK_EQ(got, 1000u + (uint64_t)iter);
            }
    }
    free(shadow);
    rl_dirty_test_rule(was);
    rl_vm_destroy(&vm);
}

TEST(dirty_take_then_copy_never_misses_a_store)
{
    race_rule(-1);
}

TEST(dirty_take_then_copy_never_misses_a_store_with_a_barrier)
{
    race_rule(RL_DIRTY_BARRIER);
}

TEST(dirty_take_then_copy_never_misses_a_store_with_linger)
{
    race_rule(RL_DIRTY_LINGER);
}

#if defined(__linux__)
static int asks_huge_pages(const void *p)
{
    FILE *f = fopen("/proc/self/smaps", "r");
    if (!f)
        return -1;
    char line[512];
    bool within = false;
    int result = -1;
    while (fgets(line, sizeof line, f)) {
        unsigned long lo, hi;
        if (sscanf(line, "%lx-%lx", &lo, &hi) == 2) {
            within = (uintptr_t)p >= lo && (uintptr_t)p < hi;
        } else if (within && strncmp(line, "VmFlags:", 8) == 0) {
            result = strstr(line, " hg ") != NULL || strstr(line, " hg\n") != NULL;
            break;
        }
    }
    fclose(f);
    return result;
}

TEST(guest_space_never_asks_for_huge_pages_that_faults_compact)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm, true, 36), 0);
    CHECK_EQ(asks_huge_pages(vm.base + 0x300000), 0);
    CHECK_EQ(asks_huge_pages(vm.dirty), 0);
    CHECK_EQ(rl_vm_set(&vm, 0x200000, 0x400000, RL_VM_R | RL_VM_W, 0, RL_VM_DISCARD), 0);
    CHECK_EQ(asks_huge_pages(vm.base + 0x300000), 0);
    vm.base[0x300000] = 1;
    CHECK_EQ(asks_huge_pages(vm.base + 0x300000), 0);
    CHECK_EQ(rl_vm_set(&vm, 0x200000, 0x400000, RL_VM_NONE, 0, RL_VM_DISCARD), 0);
    CHECK_EQ(asks_huge_pages(vm.base + 0x300000), 0);
    rl_vm_destroy(&vm);
}
#else
TEST(guest_space_never_asks_for_huge_pages_that_faults_compact)
{
    t_skip("needs Linux /proc/self/smaps VmFlags to see madvise(MADV_HUGEPAGE)");
}
#endif
