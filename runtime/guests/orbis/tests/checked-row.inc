#include "ps_refill.h"

static bool checked_result(rl_orbis_pm4 *p, rl_orbis_graphics row, const uint32_t *data, size_t words, bool valid)
{
    rl_orbis_checked_pixel table = { .data = data, .words = words };
    row.checked = &table;
    rl_orbis_program program = { .gfx10 = true, .graphics = &row, .graphics_count = 1 };
    const char *expected = valid ? "checked pixel not supported yet" : "invalid AOT checked pixel table";
    rl_orbis_graphics_pair pair;
    const char *error = rl_orbis_graphics_select(&program, p, &pair);
    if (!error || !strstr(error, expected) || pair.pixel || table.owner != &row ||
        pair.diagnostic_pixel != (valid ? &row : NULL))
        return false;
    struct rl_orbis_graphics_index *index = rl_orbis_graphics_index_new(&program);
    if (!index)
        return false;
    p->graphics_index = index;
    error = rl_orbis_graphics_select(&program, p, &pair);
    p->graphics_index = NULL;
    free(index);
    return error && strstr(error, expected) && !pair.pixel && pair.diagnostic_pixel == (valid ? &row : NULL);
}

TEST(pm4_checked_row)
{
    rl_shadow_enable(false);
    const uint32_t code[] = { 0xbf810000u };
    uint32_t module[] = { 0x07230203, 0x10000, 0, 1, 0 };
    uint32_t table[6 + 3 * RL_PS_SITE_LIMIT] = { 1, 0, 0, 5 };
    rl_orbis_graphics row = { .code = code, .code_bytes = sizeof code, .spv = module,
        .spv_bytes = sizeof module, .stage = 1, .user_sgprs = 2, .ps_input_addr = 2,
        .rsrc1_mode = 0xc0000, .color_format = 4, .wave_size = 64 };
    rl_orbis_program program = { .gfx10 = true, .graphics = &row, .graphics_count = 1 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    memcpy(g_mem, code, sizeof code);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ BASE >> 8, 0, 0xc0000, 4 }, 4));
    rl_orbis_graphics_pair pair;
    const char *error = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(error && !strstr(error, "checked pixel") && pair.diagnostic_pixel == &row);
    const unsigned counts[] = { 0, 1, RL_PS_SITE_LIMIT };
    const uint64_t sums[] = { UINT64_C(0x6ba9321d0205b776), UINT64_C(0x1cc607cc1b3ef473), UINT64_C(0x437fbad0c9dc3093) };
    for (unsigned n = 0; n < 3; n++) {
        table[1] = counts[n];
        for (unsigned j = 0; j < counts[n]; j++) {
            table[4 + j * 3] = 0;
            table[5 + j * 3] = 0x3ffc;
            table[6 + j * 3] = 1;
        }
        unsigned end = 4 + 3 * counts[n];
        table[end] = (uint32_t)sums[n];
        table[end + 1] = (uint32_t)(sums[n] >> 32);
        CHECK(checked_result(p, row, table, end + 2, true));
        table[end] ^= 1;
        CHECK(checked_result(p, row, table, end + 2, false));
        table[end] ^= 1;
        module[2]++;
        CHECK(checked_result(p, row, table, end + 2, false));
        module[2]--;
        for (unsigned j = 0; j < 4; j++) {
            table[j]++;
            CHECK(checked_result(p, row, table, end + 2, false));
            table[j]--;
        }
        CHECK(checked_result(p, row, table, end + 1, false));
        CHECK(checked_result(p, row, table, 0, false));
    }
    const unsigned sizes[] = { 33, 34, 64, 65, 128, 256, 384, 385 };
    const uint64_t batch_sums[] = {
        UINT64_C(0xd4dc31d6d3465b1c), UINT64_C(0x2e5a3cef213b219b),
        UINT64_C(0xbbb4ef90c5049b1d), UINT64_C(0xf4c814576b6750fc),
        UINT64_C(0xb4f76a69fab3f05d), UINT64_C(0xb7037da525c47bae),
        UINT64_C(0xae3d19178e43c02e), UINT64_C(0x86903fb614ee483f)
    };
    uint32_t *batch = calloc(6 + 3 * 385, sizeof *batch);
    CHECK(batch);
    batch[0] = 2;
    batch[3] = 5;
    for (unsigned k = 0; k < sizeof sizes / sizeof *sizes; ++k) {
        unsigned n = sizes[k];
        batch[1] = n;
        for (unsigned j = 0; j < n; ++j) {
            batch[4 + 3 * j] = 0;
            batch[5 + 3 * j] = 0x3ffc;
            batch[6 + 3 * j] = 1;
        }
        batch[4 + 3 * n] = (uint32_t)batch_sums[k];
        batch[5 + 3 * n] = (uint32_t)(batch_sums[k] >> 32);
        CHECK(checked_result(p, row, batch, 6 + 3 * n, n > 33 && n <= 384));
        CHECK(checked_result(p, row, batch, 5 + 3 * n, false));
    }
    free(batch);
    CHECK(checked_result(p, row, NULL, 6, false));
    const uint32_t invalid[][5] = {
        { 2, 0, 1, 0x6865a190, 0x16c589b2 },
        { 0, 1, 1, 0x11fec0ab, 0xdb94adc5 },
        { 0, 0, 3, 0x9d4cf550, 0x5963765c },
        { 0, 0xfffffffc, 16, 0xa846d684, 0xd0fc1dbd },
        { 0, 0, 0, 0xa236ae1b, 0xab7b525e },
        { 0, 0, 32, 0x2895547b, 0x802d0213 },
    };
    table[1] = 1;
    for (unsigned j = 0; j < sizeof invalid / sizeof *invalid; j++) {
        memcpy(table + 4, invalid[j], sizeof invalid[j]);
        CHECK(checked_result(p, row, table, 9, false));
    }
    for (unsigned j = 0; j < 2; j++) {
        rl_orbis_graphics rows[] = { row, row };
        rl_orbis_checked_pixel bad = { .data = table, .words = 9 };
        rows[j].checked = &bad;
        program.graphics = rows;
        program.graphics_count = 2;
        struct rl_orbis_graphics_index *index = rl_orbis_graphics_index_new(&program);
        CHECK(index && bad.owner == rows + j);
        p->graphics_index = index;
        error = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(error && pair.diagnostic_pixel == rows + (1 - j) && !strstr(error, "ambiguous") && !strstr(error, "checked pixel"));
        p->graphics_index = NULL;
        free(index);
        error = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(error && pair.diagnostic_pixel == rows + (1 - j) && !strstr(error, "checked pixel"));
    }
    const uint32_t empty[] = { 1, 0, 0, 5, 0x0205b776, 0x6ba9321d };
    rl_orbis_checked_pixel a = { .data = empty, .words = 6 }, b = { .data = empty, .words = 6 };
    rl_orbis_graphics both[] = { row, row };
    both[0].checked = &a;
    both[1].checked = &b;
    program.graphics = both;
    error = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(error && strstr(error, "ambiguous AOT checked pixel rows") && !pair.pixel && !pair.diagnostic_pixel);
    both[1].checked = &a;
    CHECK(!atomic_load(&a.alias_reported));
    for (unsigned j = 0; j < 2; j++) {
        error = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(error && strstr(error, "checked pixel not supported yet") && pair.diagnostic_pixel == both);
        CHECK(atomic_load(&a.alias_reported));
    }
    rl_orbis_pm4_free(p);
}

static void checked_plan_cases(const rl_orbis_graphics *source)
{
    rl_shadow_enable(false);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    p->read = read_mem;
    CHECK(source->code_bytes <= 256);
    memcpy(g_mem, source->code, source->code_bytes);
    g_mem[64] = 0xbf810000;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ BASE >> 8, 0, 0xc0000, 4, 0 }, 5));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C48, (uint32_t[]){ (BASE >> 8) + 1, 0, 0xc0000, 0 }, 4));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_UCONFIG, 0xC263, (uint32_t[]){ 0 }, 1));
    const uint32_t state[][2] = {
        { 0xA019, 0 }, { 0xA212, 0 }, { 0xA08E, 15 }, { 0xA08F, 15 }, { 0xA1B1, 0x80 },
        { 0xA1B3, 0x302 }, { 0xA1B4, 0x302 }, { 0xA1B6, 0 }, { 0xA1B8, 0 }, { 0xA1C2, 0 },
        { 0xA1C3, 4 }, { 0xA1C4, 0 }, { 0xA1C5, 9 }, { 0xA1E0, 0 }, { 0xA200, 0 },
        { 0xA202, 0xCC0010 }, { 0xA203, 0 }, { 0xA207, 0 }, { 0xA2D5, 0 }, { 0xA31D, 0 }
    };
    for (unsigned i = 0; i < sizeof state / sizeof *state; i++)
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, state[i][0], &state[i][1], 1));
    const uint32_t vs_code = 0xbf810000;
    const rl_orbis_graphics vs = { .stage = 3, .requirements = 0x100, .code = &vs_code, .code_bytes = 4, .rsrc1_mode = 0xc0000,
        .wave_size = 64, .spv = source->spv, .spv_bytes = source->spv_bytes };
    enum {
        GOOD_PLAN, LEGACY_PLAN, BAD_BINDING, BAD_COLOR, STALE_CODE, DUPLICATE_PLAN,
        ORDINARY_PLAN, BAD_LINK, BAD_PROFILE, STALE_SITE, STALE_MODULE, PLAN_END
    };
    for (unsigned indexed = 0; indexed < 2; indexed++) {
        for (unsigned variant = 0; variant < PLAN_END; variant++) {
            rl_orbis_checked_pixel a = { .data = source->checked->data, .words = source->checked->words,
                .profile = source->checked->profile, .color_mask = source->checked->color_mask,
                .binding = source->checked->binding };
            rl_orbis_checked_pixel b = { .data = a.data, .words = a.words, .profile = a.profile,
                .color_mask = a.color_mask, .binding = a.binding };
            rl_orbis_graphics rows[] = { *source, vs, *source };
            rows[0].checked = &a;
            rows[2].checked = &b;
            rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 2 };
            uint32_t code[64];
            memcpy(code, source->code, source->code_bytes);
            const uint32_t replacement[] = { 0x07230203, 0x10000, variant == STALE_MODULE, 1, 0 };
            const uint32_t other_site[] = { 1, 1, 0, 5, 0, 0, 1, 0x1bedd356, 0xc57807a0 };
            const uint32_t other_module[] = { 1, 1, 0, 5, 0, 0x3ffc, 1, 0x602e98e2, 0xd413fd5a };
            if (variant == LEGACY_PLAN) {
                a.profile = a.color_mask = 0;
                a.binding = 0;
            } else if (variant == BAD_BINDING) {
                a.binding ^= 1;
            } else if (variant == BAD_COLOR) {
                a.color_mask = 7;
            } else if (variant == STALE_CODE) {
                code[0] ^= 1;
                rows[0].code = code;
            } else if (variant == DUPLICATE_PLAN || variant == ORDINARY_PLAN) {
                program.graphics_count = 3;
                if (variant == ORDINARY_PLAN) {
                    rows[2].checked = NULL;
                    rows[2].requirements = rows[2].dx10_clamp_key = 0;
                }
            } else if (variant == BAD_LINK) {
                rows[1].requirements = RL_ORBIS_GS_PARAM0;
            } else if (variant == BAD_PROFILE) {
                a.profile = 2;
            } else if (variant >= STALE_SITE) {
                a.data = variant == STALE_SITE ? other_site : other_module;
                rows[0].spv = replacement;
                rows[0].spv_bytes = sizeof replacement;
            }
            memcpy(g_mem, code, source->code_bytes);
            struct rl_orbis_graphics_index *index = indexed ? rl_orbis_graphics_index_new(&program) : NULL;
            CHECK(!indexed || index);
            p->graphics_index = index;
            rl_orbis_graphics_pair pair;
            const char *error = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            if (variant == ORDINARY_PLAN) {
                CHECK(pair.diagnostic_pixel == &rows[2]);
            } else if (variant == DUPLICATE_PLAN) {
                CHECK(error && strstr(error, "ambiguous AOT checked pixel rows"));
            } else if (variant == GOOD_PLAN || variant == LEGACY_PLAN || variant == BAD_LINK) {
                CHECK(error && strstr(error, "checked pixel not supported yet") && !pair.pixel);
            } else {
                CHECK(error && strstr(error, "invalid AOT checked pixel table"));
            }
            if (variant == GOOD_PLAN) {
                p->written[RL_PM4_SH][0x2C0D - p->profile->ranges[RL_PM4_SH].first] = 0;
                CHECK(!rl_orbis_graphics_plan_checked(&program, p, RL_ORBIS_PRIM_TRIANGLES));
                CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0D, (uint32_t[]){ 0 }, 1));
                CHECK(rl_orbis_graphics_plan_checked(&program, p, RL_ORBIS_PRIM_TRIANGLES) == rows);
                CHECK(!rl_orbis_graphics_plan_checked(&program, p, RL_ORBIS_PRIM_RECTANGLES));
                const uint32_t veto[][2] = {
                    { 0xA203, 16 }, { 0xA200, 2 }, { 0xA1E0, 1u << 30 }, { 0xA2F8, 1 },
                    { 0xA1B6, 1 }, { 0xA1B6, 0x8000 }, { 0xA08E, 255 }, { 0xA08F, 7 }, { 0xA1B3, 2 }
                };
                for (unsigned i = 0; i < sizeof veto / sizeof *veto; i++) {
                    unsigned reg = veto[i][0];
                    uint32_t old = rl_orbis_pm4_reg(p, reg);
                    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, reg, &veto[i][1], 1));
                    CHECK(!rl_orbis_graphics_plan_checked(&program, p, RL_ORBIS_PRIM_TRIANGLES));
                    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, reg, &old, 1));
                }
            } else {
                CHECK(!rl_orbis_graphics_plan_checked(&program, p, RL_ORBIS_PRIM_TRIANGLES));
            }
            p->graphics_index = NULL;
            free(index);
        }
    }
    rl_orbis_pm4_free(p);
}

TEST(pm4_checked_plan)
{
    const uint32_t code[] = { 0xf4000100, 0xfa003ffc, 0xbf8cc07f, 0x7e080204, 0xf800180f, 0x04040404, 0xbf810000 };
    const uint32_t module[] = { 0x07230203, 0x10000, 0, 1, 0 };
    const uint32_t data[] = { 1, 1, 0, 5, 0, 0x3ffc, 1, 0x1b3ef473, 0x1cc607cc };
    rl_orbis_checked_pixel table = { .data = data, .words = 9, .profile = 1, .color_mask = 15,
        .binding = UINT64_C(0xb9353293a4207359) };
    const rl_orbis_graphics row = { .code = code, .code_bytes = sizeof code, .spv = module,
        .spv_bytes = sizeof module, .stage = 1, .user_sgprs = 2, .ps_input_addr = 0x302,
        .rsrc1_mode = 0xc0000, .color_format = 9, .wave_size = 64, .requirements = RL_ORBIS_PS_DX10_CLAMP,
        .dx10_clamp_key = 1, .checked = &table };
    checked_plan_cases(&row);
}

enum { CHECKED_WORKERS = 4 };

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t start;
    unsigned ready;
    bool indexed;
    rl_orbis_program program;
} checked_race;

static void *checked_select_worker(void *arg)
{
    checked_race *race = arg;
    pthread_mutex_lock(&race->lock);
    if (++race->ready == CHECKED_WORKERS)
        pthread_cond_broadcast(&race->start);
    while (race->ready < CHECKED_WORKERS)
        pthread_cond_wait(&race->start, &race->lock);
    pthread_mutex_unlock(&race->lock);
    struct rl_orbis_graphics_index *index = race->indexed ? rl_orbis_graphics_index_new(&race->program) : NULL;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    bool ok = p && (!race->indexed || index) && rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ BASE >> 8 }, 1);
    if (ok) {
        p->read = read_mem;
        p->graphics_index = index;
        rl_orbis_graphics_pair pair;
        const char *error = rl_orbis_graphics_select(&race->program, p, &pair);
        ok = error && strstr(error, "checked pixel not supported yet") && !pair.pixel &&
             pair.diagnostic_pixel == race->program.graphics;
    }
    if (p)
        rl_orbis_pm4_free(p);
    free(index);
    return ok ? NULL : arg;
}

TEST(pm4_checked_race)
{
    const uint32_t module[] = { 0x07230203, 0x10000, 0, 1, 0 };
    const uint32_t empty[] = { 1, 0, 0, 5, 0x0205b776, 0x6ba9321d };
    g_mem[0] = 0xbf810000u;
    for (unsigned i = 0; i < 2; i++) {
        rl_orbis_checked_pixel table = { .data = empty, .words = 6 };
        const rl_orbis_graphics row = { .code = g_mem, .code_bytes = 4, .spv = module, .spv_bytes = sizeof module,
            .stage = 1, .wave_size = 64, .checked = &table };
        checked_race race = { .lock = PTHREAD_MUTEX_INITIALIZER, .start = PTHREAD_COND_INITIALIZER, .indexed = i != 0,
            .program = { .gfx10 = true, .graphics = &row, .graphics_count = 1 } };
        pthread_t threads[CHECKED_WORKERS];
        CHECK(!atomic_load(&table.state));
        for (unsigned j = 0; j < CHECKED_WORKERS; j++)
            CHECK_EQ(pthread_create(&threads[j], NULL, checked_select_worker, &race), 0);
        for (unsigned j = 0; j < CHECKED_WORKERS; j++) {
            void *result;
            CHECK_EQ(pthread_join(threads[j], &result), 0);
            CHECK(!result);
        }
        CHECK(table.owner == &row && !atomic_load(&table.alias_reported));
        CHECK_EQ(pthread_mutex_destroy(&race.lock), 0);
        CHECK_EQ(pthread_cond_destroy(&race.start), 0);
    }
}
