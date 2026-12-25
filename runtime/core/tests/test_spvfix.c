/**
 * @file test_spvfix.c
 * @brief The SPIR-V load-time repairs (spvfix.c) on small modules written in this tree (the spvfix sources, embedded
 * by spvfix/gen.sh): structure checks always, spirv-val on every result when the runner found it.
 */
#include "runner.h"

#include "spvfix.h"
#include "spirvval.h"

#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#endif
#include <unistd.h>

#include "spvfix_mods.h"

enum {
    OP_TypeFloat = 22,
    OP_TypeCoop = 4456,
    OP_FConvert = 115,
    OP_Variable = 59,
    OP_Name = 5,
    OP_Store = 62,
    OP_Decorate = 71,
    OP_EntryPoint = 15,
};

#define NW(a) (sizeof(a) / sizeof((a)[0]))

/** @brief Checks the SPIR-V words in the file at path (the child of valid). */
static int check_child(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 90;
    static uint32_t words[1 << 16];
    size_t n = fread(words, 4, sizeof words / 4, f);
    fclose(f);
    rl_spirv_check(words, n, "a repaired module");
    return 0;
}

/** @brief Whether the n words at w pass the validator in a child (true without a validator). */
static bool valid(const uint32_t *w, size_t n)
{
    if (!getenv(RL_SPIRV_VAL_ENV))
        return true;
    char path[PATH_MAX];
    int fd = t_mkstemp(path, sizeof path, "relift-spv-XXXXXX");
    if (fd < 0)
        return false;
    bool wrote = write(fd, w, n * 4) == (ssize_t)(n * 4);
    close(fd);
    int st = wrote ? t_child(check_child, path, NULL, 0) : -1;
    remove(path);
    return st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

/** @brief How many instructions of op the n words at w hold. */
static size_t count_op(const uint32_t *w, size_t n, uint32_t op)
{
    size_t c = 0;
    for (size_t i = 5; i < n && (w[i] >> 16); i += w[i] >> 16)
        c += (uint16_t)w[i] == op;
    return c;
}

/** @brief The (rows, cols) literal pair of the first cooperative matrix type of use `use`, via its constants. */
static bool coop_dims(const uint32_t *w, size_t n, uint32_t use, uint32_t *rows, uint32_t *cols)
{
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        if ((uint16_t)w[i] != OP_TypeCoop)
            continue;
        uint32_t r = 0, c = 0, u = 99;
        for (size_t j = 5; j < n; j += w[j] >> 16) {
            if ((uint16_t)w[j] == 43 && (w[j] >> 16) == 4) {
                if (w[j + 2] == w[i + 4])
                    r = w[j + 3];
                if (w[j + 2] == w[i + 5])
                    c = w[j + 3];
                if (w[j + 2] == w[i + 6])
                    u = w[j + 3];
            }
        }
        if (u == use) {
            *rows = r;
            *cols = c;
            return true;
        }
    }
    return false;
}

static bool absent_all(void *ctx, uint32_t set, uint32_t binding)
{
    (void)ctx;
    (void)set;
    (void)binding;
    return true;
}

static bool absent_none(void *ctx, uint32_t set, uint32_t binding)
{
    (void)ctx;
    (void)set;
    (void)binding;
    return false;
}

/** @brief A malloc'd copy of the module so a rewrite in place leaves the fixture alone. */
static uint32_t *copy(const uint32_t *w, size_t n)
{
    uint32_t *c = malloc(n * 4);
    memcpy(c, w, n * 4);
    return c;
}

TEST(spvfix_dead_ssbo_is_dropped_with_its_names_and_decorations)
{
    size_t n = NW(spvfix_dead);
    uint32_t *m = copy(spvfix_dead, n);
    CHECK(valid(m, n));
    size_t vars = count_op(m, n, OP_Variable);
    size_t out = rl_spv_drop_dead_ssbos(m, n, absent_all, NULL);
    CHECK(out < n);
    CHECK_EQ(count_op(m, out, OP_Variable), vars - 1);
    CHECK_EQ(count_op(m, out, OP_Name), 1u);
    CHECK(valid(m, out));
    free(m);
}

TEST(spvfix_dead_ssbo_stays_when_the_layout_has_the_slot)
{
    size_t n = NW(spvfix_dead);
    uint32_t *m = copy(spvfix_dead, n);
    CHECK_EQ(rl_spv_drop_dead_ssbos(m, n, absent_none, NULL), n);
    CHECK(memcmp(m, spvfix_dead, n * 4) == 0);
    free(m);
}

TEST(spvfix_dead_ssbo_without_a_predicate_drops_every_unreferenced_one)
{
    size_t n = NW(spvfix_dead);
    uint32_t *m = copy(spvfix_dead, n);
    size_t out = rl_spv_drop_dead_ssbos(m, n, NULL, NULL);
    CHECK(out < n);
    CHECK_EQ(count_op(m, out, OP_Variable), count_op(spvfix_dead, n, OP_Variable) - 1);
    free(m);
}

TEST(spvfix_dead_ssbo_needs_variable_pointers)
{
    size_t n = NW(spvfix_conv);
    uint32_t *m = copy(spvfix_conv, n);
    CHECK_EQ(rl_spv_drop_dead_ssbos(m, n, absent_all, NULL), n);
    free(m);
}

TEST(spvfix_dead_ssbo_keeps_a_variable_a_literal_coincides_with)
{
    size_t n = NW(spvfix_dead);
    uint32_t *m = copy(spvfix_dead, n);
    uint32_t dead_id = 0;
    for (size_t i = 5; i < n; i += m[i] >> 16)
        if ((uint16_t)m[i] == OP_Name && m[i + 2] == 0x64616564u)
            dead_id = m[i + 1];
    CHECK(dead_id != 0);
    for (size_t i = 5; i < n; i += m[i] >> 16)
        if ((uint16_t)m[i] == 43 && m[i + 3] == 7)
            m[i + 3] = dead_id;
    CHECK_EQ(rl_spv_drop_dead_ssbos(m, n, absent_all, NULL), n);
    free(m);
}

TEST(spvfix_dead_ssbo_rejects_a_truncated_module)
{
    size_t n = NW(spvfix_dead);
    uint32_t *m = copy(spvfix_dead, n);
    CHECK_EQ(rl_spv_drop_dead_ssbos(m, 3, absent_all, NULL), 3u);
    m[5] = 0;
    CHECK_EQ(rl_spv_drop_dead_ssbos(m, n, absent_all, NULL), n);
    free(m);
}

TEST(spvfix_opaque_stores_to_a_write_only_temporary_are_dropped)
{
    size_t n = NW(spvfix_opaque);
    uint32_t *m = copy(spvfix_opaque, n);
    CHECK_EQ(count_op(m, n, OP_Store), 3u);
    size_t out = rl_spv_drop_opaque_stores(m, n);
    CHECK(out < n);
    CHECK_EQ(count_op(m, out, OP_Store), 1u);
    CHECK_EQ(count_op(m, out, OP_Variable), count_op(spvfix_opaque, n, OP_Variable) - 1);
    CHECK_EQ(count_op(m, out, OP_Name), 1u);
    CHECK(valid(m, out));
    CHECK_EQ(rl_spv_drop_opaque_stores(m, out), out);
    free(m);
}

TEST(spvfix_opaque_stores_keep_a_temporary_that_is_loaded)
{
    size_t n = NW(spvfix_opaque);
    uint32_t *m = copy(spvfix_opaque, n);
    /* Turn the last store of the image temporary into a use the pass must respect: swap OpStore for OpLoad's id use. */
    uint32_t tmp = 0;
    for (size_t i = 5; i < n; i += m[i] >> 16)
        if ((uint16_t)m[i] == OP_Name && m[i + 2] == 0x00706d74u)
            tmp = m[i + 1];
    CHECK(tmp != 0);
    for (size_t i = 5; i < n; i += m[i] >> 16)
        if ((uint16_t)m[i] == OP_Store && m[i + 1] != tmp && m[i + 2] != tmp) {
            m[i + 2] = tmp; /* storing the temporary's pointer somewhere is a read of it */
            break;
        }
    CHECK_EQ(rl_spv_drop_opaque_stores(m, n), n);
    free(m);
}

TEST(spvfix_opaque_stores_leave_other_modules_alone)
{
    size_t n = NW(spvfix_dead);
    uint32_t *m = copy(spvfix_dead, n);
    CHECK_EQ(rl_spv_drop_opaque_stores(m, n), n);
    CHECK(memcmp(m, spvfix_dead, n * 4) == 0);
    CHECK_EQ(rl_spv_drop_opaque_stores(m, 3), 3u);
    free(m);
}

TEST(spvfix_apply_drops_opaque_stores_by_policy)
{
    size_t out = 0;
    rl_spvfix_policy off = { 0 };
    CHECK(rl_spvfix_apply(spvfix_opaque, NW(spvfix_opaque), &off, &out) == NULL);
    rl_spvfix_policy on = { .drop_opaque_stores = true };
    uint32_t *m = rl_spvfix_apply(spvfix_opaque, NW(spvfix_opaque), &on, &out);
    CHECK(m != NULL);
    CHECK_EQ(count_op(m, out, OP_Store), 1u);
    CHECK(valid(m, out));
    free(m);
}

TEST(spvfix_coop_convert_b_to_accumulator_becomes_legal)
{
    size_t n = NW(spvfix_conv), out = 0;
    CHECK_EQ(count_op(spvfix_conv, n, OP_FConvert), 1u);
    uint32_t *m = rl_spv_fix_coop_convert(spvfix_conv, n, &out);
    CHECK(m != NULL);
    CHECK(out > n);
    CHECK_EQ(count_op(m, out, OP_FConvert), 0u);
    CHECK(valid(m, out));
    size_t again = 0;
    CHECK(rl_spv_fix_coop_convert(m, out, &again) == NULL);
    free(m);
}

TEST(spvfix_coop_convert_leaves_other_modules_alone)
{
    size_t out = 0;
    CHECK(rl_spv_fix_coop_convert(spvfix_dead, NW(spvfix_dead), &out) == NULL);
    CHECK(rl_spv_fix_coop_convert(spvfix_pad, NW(spvfix_pad), &out) == NULL);
}

TEST(spvfix_pad_widens_the_e4m3_operands_to_the_advertised_k)
{
    size_t n = NW(spvfix_pad), out = 0;
    uint32_t *m = rl_spv_pad_e4m3_k(spvfix_pad, n, 32, &out);
    CHECK(m != NULL);
    uint32_t r = 0, c = 0;
    CHECK(coop_dims(m, out, 0, &r, &c));
    CHECK_EQ(r, 16u);
    CHECK_EQ(c, 32u);
    CHECK(coop_dims(m, out, 1, &r, &c));
    CHECK_EQ(r, 32u);
    CHECK_EQ(c, 16u);
    CHECK(coop_dims(m, out, 2, &r, &c));
    CHECK_EQ(r, 16u);
    CHECK_EQ(c, 16u);
    CHECK(valid(m, out));
    size_t again = 0;
    CHECK(rl_spv_pad_e4m3_k(m, out, 32, &again) == NULL);
    free(m);
}

TEST(spvfix_pad_refuses_k_it_does_not_implement)
{
    size_t out = 0;
    CHECK(rl_spv_pad_e4m3_k(spvfix_pad, NW(spvfix_pad), 16, &out) == NULL);
    CHECK(rl_spv_pad_e4m3_k(spvfix_pad, NW(spvfix_pad), 64, &out) == NULL);
    CHECK(rl_spv_pad_e4m3_k(spvfix_dead, NW(spvfix_dead), 32, &out) == NULL);
}

TEST(spvfix_pad_follows_a_converted_module)
{
    size_t n = NW(spvfix_conv), mid = 0, out = 0;
    uint32_t *a = rl_spv_fix_coop_convert(spvfix_conv, n, &mid);
    CHECK(a != NULL);
    uint32_t *b = rl_spv_pad_e4m3_k(a, mid, 32, &out);
    CHECK(b != NULL);
    CHECK(valid(b, out));
    free(a);
    free(b);
}

TEST(spvfix_apply_runs_what_the_policy_asks_for)
{
    size_t out = 0;
    rl_spvfix_policy none = { 0 };
    CHECK(rl_spvfix_apply(spvfix_conv, NW(spvfix_conv), &none, &out) == NULL);

    rl_spvfix_policy all = { .strip_dead_ssbos = true, .fix_coop_convert = true, .e4m3_k = 32 };
    uint32_t *m = rl_spvfix_apply(spvfix_conv, NW(spvfix_conv), &all, &out);
    CHECK(m != NULL);
    CHECK_EQ(count_op(m, out, OP_FConvert), 0u);
    CHECK(valid(m, out));
    free(m);

    m = rl_spvfix_apply(spvfix_dead, NW(spvfix_dead), &all, &out);
    CHECK(m != NULL);
    CHECK_EQ(count_op(m, out, OP_Variable), count_op(spvfix_dead, NW(spvfix_dead), OP_Variable) - 1);
    free(m);

    rl_spvfix_policy k16 = { .e4m3_k = 16 };
    CHECK(rl_spvfix_apply(spvfix_pad, NW(spvfix_pad), &k16, &out) == NULL);
    rl_spvfix_policy k32 = { .e4m3_k = 32 };
    m = rl_spvfix_apply(spvfix_pad, NW(spvfix_pad), &k32, &out);
    CHECK(m != NULL);
    CHECK(valid(m, out));
    free(m);
}

/** @brief One advertised subgroup-scope shape with f32 accumulation. */
static rl_spvfix_shape shape(uint32_t m, uint32_t n, uint32_t k, uint32_t ab)
{
    return (rl_spvfix_shape){ .m = m, .n = n, .k = k, .a = ab, .b = ab, .c = RL_SPVFIX_F32, .result = RL_SPVFIX_F32,
                              .scope = RL_SPVFIX_SUBGROUP };
}

TEST(spvfix_e4m3_k_is_zero_when_the_device_advertises_k16)
{
    rl_spvfix_shape s[] = { shape(16, 16, 16, RL_SPVFIX_F16), shape(16, 16, 16, RL_SPVFIX_E4M3),
                            shape(16, 16, 32, RL_SPVFIX_E4M3) };
    CHECK_EQ(rl_spvfix_e4m3_k(s, 3), 0u);
}

TEST(spvfix_e4m3_k_is_the_smallest_advertised_k_without_k16)
{
    rl_spvfix_shape s[] = { shape(16, 16, 16, RL_SPVFIX_F16), shape(16, 16, 64, RL_SPVFIX_E4M3),
                            shape(16, 16, 32, RL_SPVFIX_E4M3) };
    CHECK_EQ(rl_spvfix_e4m3_k(s, 3), 32u);
}

TEST(spvfix_e4m3_k_ignores_shapes_that_do_not_fit_the_shaders)
{
    rl_spvfix_shape s[] = { shape(16, 8, 32, RL_SPVFIX_E4M3), shape(16, 16, 32, RL_SPVFIX_F16) };
    CHECK_EQ(rl_spvfix_e4m3_k(s, 2), 0u);
    s[0] = shape(16, 16, 32, RL_SPVFIX_E4M3);
    s[0].scope = 2;
    CHECK_EQ(rl_spvfix_e4m3_k(s, 1), 0u);
    s[0].scope = RL_SPVFIX_SUBGROUP;
    s[0].result = 2;
    CHECK_EQ(rl_spvfix_e4m3_k(s, 1), 0u);
    CHECK_EQ(rl_spvfix_e4m3_k(NULL, 0), 0u);
}
