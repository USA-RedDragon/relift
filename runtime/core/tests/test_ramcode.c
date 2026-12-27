/**
 * @file test_ramcode.c
 * @brief RAM code dispatch (relift/ramcode.h) on synthetic memories: two
 * versions at one address, banks of two sources at one CPU address, an
 * operand patched under a skipped range staying one version, a cached match
 * rechecked only after a reported store, two CPUs with their own tables
 * sharing one memory's counters, a 1 MiB version cut from a program blob,
 * the watched lookup, block addresses with a mode, and the miss text.
 */
#include <relift/ramcode.h>

#include <stdio.h>
#include <stdlib.h>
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

static uint64_t fn_d(rl_ctx *c, uint8_t *m)
{
    (void)c;
    (void)m;
    return 0xD;
}

static const rl_fn_entry fns_a[] = {{0x300, 4, RL_FN_RANGE, fn_a}};
static const rl_fn_entry fns_b[] = {{0x300, 2, RL_FN_RANGE, fn_b}};
static const rl_fn_entry fns_c[] = {{0x300, 1, 0, fn_c}};
static const rl_fn_entry fns_d[] = {{0x0001000000000300ull, 1, 0, fn_d}};
static const rl_unit unit_a = {.fn_count = 1, .fns = fns_a, .name = "a"};
static const rl_unit unit_b = {.fn_count = 1, .fns = fns_b, .name = "b"};
static const rl_unit unit_c = {.fn_count = 1, .fns = fns_c, .name = "c"};
static const rl_unit unit_d = {.fn_count = 1, .fns = fns_d, .name = "d"};

/** @brief The blob of the table: version A is LDA $2000 (operand skipped, read live) then RTS; B is LDA #imm (immediate skipped); C and D are RTS. */
static const uint8_t blob[] = {0xAD, 0x00, 0x20, 0x60, 0xA9, 0x05, 0x60};
static const rl_rc_skip skip_a[] = {{1, 2}};
static const rl_rc_skip skip_b[] = {{1, 1}};

static const rl_rc_version versions[] = {
    {0, 0, 0x300, 0x300, 0x300, 4, 0x1111, blob + 0, skip_a, 1, &unit_a},
    {0, 0, 0x300, 0x300, 0x300, 2, 0x2222, blob + 4, skip_b, 1, &unit_b},
    {1, 0, 0x300, 0x300, 0x300, 1, 0x3333, blob + 6, NULL, 0, &unit_c},
    {0, 1, 0x300, 0x300, 0x0001000000000300ull, 1, 0x4444, blob + 6, NULL, 0, &unit_d},
};
static const rl_rc_table table = {versions, 4};
static const uint64_t sizes[] = {0x400, 0x400};

static mem M;
static const rl_rc_view view = {&M, place, byte};

static void put(uint16_t src, uint16_t off, const uint8_t *b, size_t n, rl_rc_mem *m)
{
    for (size_t i = 0; i < n; i++) {
        M.ram[src][off + i] = b[i];
        if (m)
            rl_rc_store(m, src, off + i);
    }
}

TEST(ramcode_two_versions_at_one_address_are_picked_by_content)
{
    memset(&M, 0, sizeof M);
    rl_rc_mem *m = rl_rc_mem_new(sizes, 2);
    rl_rc_cpu *x = rl_rc_cpu_new(m, &table, &view);
    CHECK(x != NULL);
    put(0, 0x300, (const uint8_t[]){0xAD, 0x10, 0x20, 0x60}, 4, m);
    CHECK(rl_rc_find(x, 0x300, 0) == fn_a);
    CHECK(rl_rc_find(x, 0x303, 0) == fn_a);
    CHECK_EQ(rl_rc_last(x)->hash, 0x1111u);
    put(0, 0x300, (const uint8_t[]){0xA9, 0x07}, 2, m);
    CHECK(rl_rc_find(x, 0x300, 0) == fn_b);
    rl_rc_cpu_free(x);
    rl_rc_mem_free(m);
}

TEST(ramcode_exact_lookup_rejects_an_interior_address)
{
    memset(&M, 0, sizeof M);
    rl_rc_mem *m = rl_rc_mem_new(sizes, 2);
    rl_rc_cpu *x = rl_rc_cpu_new(m, &table, &view);
    CHECK(x != NULL);
    put(0, 0x300, (const uint8_t[]){0xAD, 0x10, 0x20, 0x60}, 4, m);
    CHECK(rl_rc_find_exact(x, 0x300, 0) == fn_a);
    CHECK(rl_rc_find_exact(x, 0x303, 0) == NULL);
    CHECK(rl_rc_find(x, 0x303, 0) == fn_a);
    rl_rc_cpu_free(x);
    rl_rc_mem_free(m);
}

TEST(ramcode_a_mode_selects_its_versions_and_block_addresses)
{
    memset(&M, 0, sizeof M);
    rl_rc_mem *m = rl_rc_mem_new(sizes, 2);
    rl_rc_cpu *x = rl_rc_cpu_new(m, &table, &view);
    put(0, 0x300, (const uint8_t[]){0x60}, 1, m);
    CHECK(rl_rc_find(x, 0x300, 0) == NULL);
    CHECK(rl_rc_find(x, 0x300, 1) == fn_d);
    rl_rc_cpu_free(x);
    rl_rc_mem_free(m);
}

TEST(ramcode_banks_of_two_sources_at_one_cpu_address_are_kept_apart)
{
    memset(&M, 0, sizeof M);
    rl_rc_mem *m = rl_rc_mem_new(sizes, 2);
    rl_rc_cpu *x = rl_rc_cpu_new(m, &table, &view);
    put(0, 0x300, (const uint8_t[]){0xA9, 0x00}, 2, m);
    put(1, 0x300, (const uint8_t[]){0x60}, 1, m);
    M.bank = 0;
    CHECK(rl_rc_find(x, 0x300, 0) == fn_b);
    M.bank = 1;
    CHECK(rl_rc_find(x, 0x300, 0) == fn_c);
    rl_rc_cpu_free(x);
    rl_rc_mem_free(m);
}

TEST(ramcode_the_watched_lookup_names_only_version_pages)
{
    rl_rc_mem *m = rl_rc_mem_new(sizes, 2);
    CHECK(!rl_rc_watched(m, 0, 0x300));
    rl_rc_cpu *x = rl_rc_cpu_new(m, &table, &view);
    CHECK(rl_rc_watched(m, 0, 0x300));
    CHECK(rl_rc_watched(m, 1, 0x3FF));
    CHECK(!rl_rc_watched(m, 1, 0x200));
    CHECK(!rl_rc_watched(m, 2, 0x300));
    CHECK(!rl_rc_watched(m, 0, 0x10000));
    rl_rc_store(m, 1, 0x200);
    rl_rc_store(m, 7, 0x300);
    CHECK_EQ(rl_rc_mem_stores(m), 0u);
    rl_rc_store(m, 1, 0x3FF);
    CHECK_EQ(rl_rc_mem_stores(m), 1u);
    rl_rc_cpu_free(x);
    rl_rc_mem_free(m);
}

TEST(ramcode_a_patched_operand_stays_one_version)
{
    memset(&M, 0, sizeof M);
    rl_rc_mem *m = rl_rc_mem_new(sizes, 2);
    rl_rc_cpu *x = rl_rc_cpu_new(m, &table, &view);
    put(0, 0x300, (const uint8_t[]){0xAD, 0x00, 0x20, 0x60}, 4, m);
    for (uint8_t lo = 0; lo < 16; lo++) {
        put(0, 0x301, &lo, 1, m);
        CHECK(rl_rc_find(x, 0x300, 0) == fn_a);
    }
    rl_rc_cpu_free(x);
    rl_rc_mem_free(m);
}

TEST(ramcode_a_cached_match_is_rechecked_only_after_a_reported_store)
{
    memset(&M, 0, sizeof M);
    rl_rc_mem *m = rl_rc_mem_new(sizes, 2);
    rl_rc_cpu *x = rl_rc_cpu_new(m, &table, &view);
    put(0, 0x300, (const uint8_t[]){0xA9, 0x01}, 2, m);
    CHECK(rl_rc_find(x, 0x300, 0) == fn_b);
    uint64_t checks = rl_rc_get_stats(x).checks;
    CHECK(rl_rc_find(x, 0x300, 0) == fn_b);
    CHECK_EQ(rl_rc_get_stats(x).checks, checks);
    M.ram[0][0x300] = 0x60;
    CHECK(rl_rc_find(x, 0x300, 0) == fn_b);
    rl_rc_store(m, 0, 0x300);
    CHECK(rl_rc_find(x, 0x300, 0) == NULL);
    CHECK(rl_rc_get_stats(x).checks > checks);
    rl_rc_cpu_free(x);
    rl_rc_mem_free(m);
}

static const rl_rc_version versions_2[] = {
    {0, 0, 0x300, 0x300, 0x300, 1, 0x5555, blob + 6, NULL, 0, &unit_c},
};
static const rl_rc_table table_2 = {versions_2, 1};

TEST(ramcode_two_cpus_with_their_own_tables_share_one_memory)
{
    memset(&M, 0, sizeof M);
    rl_rc_mem *m = rl_rc_mem_new(sizes, 2);
    rl_rc_cpu *main_cpu = rl_rc_cpu_new(m, &table, &view);
    rl_rc_cpu *sub_cpu = rl_rc_cpu_new(m, &table_2, &view);
    put(0, 0x300, (const uint8_t[]){0x60}, 1, m);
    CHECK(rl_rc_find(sub_cpu, 0x300, 0) == fn_c);
    CHECK(rl_rc_find(main_cpu, 0x300, 0) == NULL);
    uint64_t hits = rl_rc_get_stats(sub_cpu).hits;
    CHECK(rl_rc_find(sub_cpu, 0x300, 0) == fn_c);
    CHECK(rl_rc_get_stats(sub_cpu).hits == hits + 1);
    put(0, 0x300, (const uint8_t[]){0xA9, 0x02}, 2, m);
    CHECK(rl_rc_find(main_cpu, 0x300, 0) == fn_b);
    CHECK(rl_rc_find(sub_cpu, 0x300, 0) == NULL);
    put(0, 0x300, (const uint8_t[]){0x60}, 1, m);
    CHECK(rl_rc_find(sub_cpu, 0x300, 0) == fn_c);
    CHECK(rl_rc_find(main_cpu, 0x300, 0) == NULL);
    rl_rc_cpu_free(main_cpu);
    rl_rc_cpu_free(sub_cpu);
    rl_rc_mem_free(m);
}

enum { BIG = 1 << 20, BIG_BASE = 0x10000 };

/** @brief A 2 MiB RAM; CPU addresses map one to one. */
static uint8_t *big_ram;

static int big_place(void *opaque, uint64_t addr, uint16_t *src, uint64_t *off)
{
    (void)opaque;
    if (addr >= 2u * BIG)
        return 0;
    *src = 0;
    *off = addr;
    return 1;
}

static int big_byte(void *opaque, uint16_t src, uint64_t off)
{
    (void)opaque;
    return src == 0 && off < 2u * BIG ? big_ram[off] : -1;
}

static const rl_fn_entry fns_big[] = {{BIG_BASE, BIG, RL_FN_RANGE, fn_a}};
static const rl_unit unit_big = {.fn_count = 1, .fns = fns_big, .name = "program"};
static const rl_rc_skip skip_big[] = {{0x100, 4}};

TEST(ramcode_a_large_version_points_into_a_program_blob)
{
    uint8_t *image = malloc(BIG);
    big_ram = calloc(2u * BIG, 1);
    CHECK(image && big_ram);
    for (uint32_t i = 0; i < BIG; i++)
        image[i] = (uint8_t)((i * 2654435761u) >> 24);
    memcpy(big_ram + BIG_BASE, image, BIG);
    rl_rc_version v = {0, 0, BIG_BASE, BIG_BASE, BIG_BASE, BIG, 0x6666, image, skip_big, 1, &unit_big};
    rl_rc_table t = {&v, 1};
    rl_rc_view bv = {NULL, big_place, big_byte};
    uint64_t sz = 2u * BIG;
    rl_rc_mem *m = rl_rc_mem_new(&sz, 1);
    rl_rc_cpu *x = rl_rc_cpu_new(m, &t, &bv);
    CHECK(rl_rc_find(x, BIG_BASE + 0x8000, 0) == fn_a);
    CHECK_EQ(rl_rc_get_stats(x).pages_checked, (uint64_t)(BIG >> 8));
    CHECK(rl_rc_find(x, BIG_BASE + 0x9000, 0) == fn_a);
    CHECK_EQ(rl_rc_get_stats(x).pages_checked, (uint64_t)(BIG >> 8));
    big_ram[BIG_BASE + 0x101] ^= 0xFF;
    rl_rc_store(m, 0, BIG_BASE + 0x101);
    CHECK(rl_rc_find(x, BIG_BASE, 0) == fn_a);
    CHECK_EQ(rl_rc_get_stats(x).pages_checked, (uint64_t)(BIG >> 8) + 1);
    big_ram[BIG_BASE + 0x80000] ^= 0xFF;
    rl_rc_store(m, 0, BIG_BASE + 0x80000);
    CHECK(rl_rc_find(x, BIG_BASE, 0) == NULL);
    big_ram[BIG_BASE + 0x80000] ^= 0xFF;
    rl_rc_store(m, 0, BIG_BASE + 0x80000);
    CHECK(rl_rc_find(x, BIG_BASE, 0) == fn_a);
    CHECK(rl_rc_find(x, BIG_BASE + BIG, 0) == NULL);
    rl_rc_cpu_free(x);
    rl_rc_mem_free(m);
    free(big_ram);
    free(image);
}

TEST(ramcode_the_miss_text_names_the_place_bytes_hash_and_versions)
{
    memset(&M, 0, sizeof M);
    rl_rc_mem *m = rl_rc_mem_new(sizes, 2);
    rl_rc_cpu *x = rl_rc_cpu_new(m, &table, &view);
    put(0, 0x300, (const uint8_t[]){0xEA, 0xEA, 0x60}, 3, m);
    CHECK(rl_rc_find(x, 0x300, 0) == NULL);
    const char *names[] = {"main", "aux"};
    char buf[512];
    rl_rc_describe(x, 0x300, 0, names, 2, buf, sizeof buf);
    CHECK(strstr(buf, "guest 0x300 (main+0x300, mode 0)") != NULL);
    CHECK(strstr(buf, "bytes ea ea 60") != NULL);
    CHECK(strstr(buf, "0000000000001111") != NULL);
    CHECK(strstr(buf, "0000000000002222") != NULL);
    CHECK(strstr(buf, "0000000000004444") == NULL);
    char hash[32];
    snprintf(hash, sizeof hash, "hash %016llx", (unsigned long long)rl_rc_hash_at(x, 0, 0x300, 16));
    CHECK(strstr(buf, hash) != NULL);
    rl_rc_describe(x, 0x500, 0, names, 2, buf, sizeof buf);
    CHECK(strstr(buf, "not writable memory") != NULL);
    rl_rc_cpu_free(x);
    rl_rc_mem_free(m);
}
