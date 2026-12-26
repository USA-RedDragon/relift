/**
 * @file test_ramcode.c
 * @brief RAM code dispatch (relift/ramcode.h) on synthetic memories: two
 * versions at one address, banks of two sources at one CPU address, an
 * operand patched under a live mask staying one version, generation
 * counters invalidating a cached match only through rl_rc_store, two CPUs
 * sharing one memory's state, and the miss text.
 */
#include <relift/ramcode.h>

#include <stdio.h>
#include <string.h>

#include "runner.h"

/** @brief Two RAM sources of 1 KiB; CPU addresses $0000-$03FF show source `bank`. */
typedef struct mem {
    uint8_t ram[2][0x400];
    uint16_t bank;
} mem;

static int place(void *opaque, uint64_t addr, uint16_t *src, uint64_t *off)
{
    mem *m = opaque;
    if (addr >= 0x400)
        return 0;
    *src = m->bank;
    *off = addr;
    return 1;
}

static int byte(void *opaque, uint16_t src, uint64_t off)
{
    mem *m = opaque;
    return src < 2 && off < 0x400 ? m->ram[src][off] : -1;
}

static uint64_t fn_a(rl_ctx *c, uint8_t *m)
{
    (void)c;
    (void)m;
    return 0xA;
}

static uint64_t fn_b(rl_ctx *c, uint8_t *m)
{
    (void)c;
    (void)m;
    return 0xB;
}

static uint64_t fn_c(rl_ctx *c, uint8_t *m)
{
    (void)c;
    (void)m;
    return 0xC;
}

static const rl_fn_entry fns_a[] = {{0x300, 4, RL_FN_RANGE, fn_a}};
static const rl_fn_entry fns_b[] = {{0x300, 2, RL_FN_RANGE, fn_b}};
static const rl_fn_entry fns_c[] = {{0x300, 1, 0, fn_c}};
static const rl_unit unit_a = {.fn_count = 1, .fns = fns_a, .name = "a"};
static const rl_unit unit_b = {.fn_count = 1, .fns = fns_b, .name = "b"};
static const rl_unit unit_c = {.fn_count = 1, .fns = fns_c, .name = "c"};

/** @brief Version A: LDA $2000 with only the opcode matched (live operands), then RTS; version B: LDA #imm; version C in source 1: RTS. */
static const uint8_t a0_b[] = {0xAD, 0x00, 0x20}, a0_m[] = {1, 0, 0};
static const uint8_t a1_b[] = {0x60}, a1_m[] = {1};
static const rl_rc_insn a_insns[] = {{0x300, 3, a0_b, a0_m}, {0x303, 1, a1_b, a1_m}};
static const uint8_t b0_b[] = {0xA9, 0x05}, b0_m[] = {1, 0};
static const rl_rc_insn b_insns[] = {{0x300, 2, b0_b, b0_m}};
static const uint8_t c0_b[] = {0x60}, c0_m[] = {1};
static const rl_rc_insn c_insns[] = {{0x300, 1, c0_b, c0_m}};

static const rl_rc_version versions[] = {
    {0, 0, 0x300, 0x300, 0x1111, a_insns, 2, &unit_a},
    {0, 0, 0x300, 0x300, 0x2222, b_insns, 1, &unit_b},
    {1, 0, 0x300, 0x300, 0x3333, c_insns, 1, &unit_c},
};
static const rl_rc_table table = {versions, 3};

static mem M;
static const rl_rc_view view = {&M, place, byte};

static void put(uint16_t src, uint16_t off, const uint8_t *b, size_t n, rl_rc_ctx *x)
{
    for (size_t i = 0; i < n; i++) {
        M.ram[src][off + i] = b[i];
        if (x)
            rl_rc_store(x, src, off + i);
    }
}

TEST(ramcode_two_versions_at_one_address_are_picked_by_content)
{
    memset(&M, 0, sizeof M);
    rl_rc_ctx *x = rl_rc_new(&table, &view);
    CHECK(x != NULL);
    put(0, 0x300, (const uint8_t[]){0xAD, 0x10, 0x20, 0x60}, 4, x);
    CHECK(rl_rc_find(x, 0x300, 0) == fn_a);
    CHECK(rl_rc_find(x, 0x303, 0) == fn_a);
    CHECK_EQ(rl_rc_last(x)->hash, 0x1111u);
    put(0, 0x300, (const uint8_t[]){0xA9, 0x07}, 2, x);
    CHECK(rl_rc_find(x, 0x300, 0) == fn_b);
    CHECK(rl_rc_find(x, 0x300, 1) == NULL);
    rl_rc_free(x);
}

TEST(ramcode_banks_of_two_sources_at_one_cpu_address_are_kept_apart)
{
    memset(&M, 0, sizeof M);
    rl_rc_ctx *x = rl_rc_new(&table, &view);
    put(0, 0x300, (const uint8_t[]){0xA9, 0x00}, 2, x);
    put(1, 0x300, (const uint8_t[]){0x60}, 1, x);
    M.bank = 0;
    CHECK(rl_rc_find(x, 0x300, 0) == fn_b);
    M.bank = 1;
    CHECK(rl_rc_find(x, 0x300, 0) == fn_c);
    CHECK(rl_rc_watched(x, 1, 0x3FF));
    CHECK(!rl_rc_watched(x, 1, 0x200));
    rl_rc_free(x);
}

TEST(ramcode_a_patched_operand_stays_one_version)
{
    memset(&M, 0, sizeof M);
    rl_rc_ctx *x = rl_rc_new(&table, &view);
    put(0, 0x300, (const uint8_t[]){0xAD, 0x00, 0x20, 0x60}, 4, x);
    for (uint8_t lo = 0; lo < 16; lo++) {
        put(0, 0x301, &lo, 1, x);
        CHECK(rl_rc_find(x, 0x300, 0) == fn_a);
    }
    rl_rc_free(x);
}

TEST(ramcode_a_cached_match_is_rechecked_only_after_a_reported_store)
{
    memset(&M, 0, sizeof M);
    rl_rc_ctx *x = rl_rc_new(&table, &view);
    put(0, 0x300, (const uint8_t[]){0xA9, 0x01}, 2, x);
    CHECK(rl_rc_find(x, 0x300, 0) == fn_b);
    uint64_t checks = rl_rc_get_stats(x).checks;
    CHECK(rl_rc_find(x, 0x300, 0) == fn_b);
    CHECK_EQ(rl_rc_get_stats(x).checks, checks);
    M.ram[0][0x300] = 0x60;
    CHECK(rl_rc_find(x, 0x300, 0) == fn_b);
    rl_rc_store(x, 0, 0x300);
    CHECK(rl_rc_find(x, 0x300, 0) == NULL);
    CHECK(rl_rc_get_stats(x).checks > checks);
    rl_rc_free(x);
}

TEST(ramcode_two_cpus_sharing_a_memory_see_each_others_stores)
{
    memset(&M, 0, sizeof M);
    rl_rc_ctx *shared = rl_rc_new(&table, &view);
    put(0, 0x300, (const uint8_t[]){0xAD, 0x00, 0x20, 0x60}, 4, shared);
    rl_fn seen[2][3];
    for (int turn = 0; turn < 3; turn++) {
        for (int cpu = 0; cpu < 2; cpu++) {
            seen[cpu][turn] = rl_rc_find(shared, 0x300, 0);
            if (cpu == 0 && turn == 0)
                put(0, 0x300, (const uint8_t[]){0xA9, 0x09}, 2, shared);
            if (cpu == 0 && turn == 1)
                put(0, 0x300, (const uint8_t[]){0xEA}, 1, shared);
        }
    }
    CHECK(seen[0][0] == fn_a);
    CHECK(seen[1][0] == fn_b);
    CHECK(seen[0][1] == fn_b);
    CHECK(seen[1][1] == NULL);
    CHECK(seen[0][2] == NULL);
    rl_rc_free(shared);
}

TEST(ramcode_the_miss_text_names_the_place_bytes_hash_and_versions)
{
    memset(&M, 0, sizeof M);
    rl_rc_ctx *x = rl_rc_new(&table, &view);
    put(0, 0x300, (const uint8_t[]){0xEA, 0xEA, 0x60}, 3, x);
    CHECK(rl_rc_find(x, 0x300, 0) == NULL);
    const char *names[] = {"main", "aux"};
    char buf[512];
    rl_rc_describe(x, 0x300, 0, names, 2, buf, sizeof buf);
    CHECK(strstr(buf, "guest 0x300 (main+0x300, mode 0)") != NULL);
    CHECK(strstr(buf, "bytes ea ea 60") != NULL);
    CHECK(strstr(buf, "0000000000001111") != NULL);
    CHECK(strstr(buf, "0000000000002222") != NULL);
    char hash[32];
    snprintf(hash, sizeof hash, "hash %016llx", (unsigned long long)rl_rc_hash_at(x, 0, 0x300, 16));
    CHECK(strstr(buf, hash) != NULL);
    rl_rc_describe(x, 0x500, 0, names, 2, buf, sizeof buf);
    CHECK(strstr(buf, "not writable memory") != NULL);
    rl_rc_free(x);
}
