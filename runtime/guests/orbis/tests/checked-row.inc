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
