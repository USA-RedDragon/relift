/** @file test_fast_unit_resources.c
 * @brief The owner hands failed backing to another worker only after joining. */
#include "runner.h"
#include "fast_unit_resources.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    rl_fast_bindings plan;
    rlvk_buf buffers[4];
    uint32_t words[4][16];
} reset_case;

static void *dirty_bindings(void *data)
{
    reset_case *f = data;
    if (rl_fast_unit_reset(&f->plan, f->buffers))
        return f;
    memset(f->words, 0xa5, sizeof f->words);
    --f->buffers[3].size;
    const char *why = rl_fast_unit_reset(&f->plan, f->buffers);
    return why && !strcmp(why, "FAST unit buffer extent") ? NULL : f;
}

TEST(orbis_fast_unit_reuse)
{
    reset_case f = { .plan = { .count = 4, .bytes = { 64, 64, 64, 64 } } };
    for (unsigned i = 0; i < 4; ++i)
        f.buffers[i] = (rlvk_buf){ .buffer = 1 + i, .memory = 5 + i, .map = f.words[i],
            .size = 64, .capacity = 64, .allocation = 64 };
    pthread_t worker;
    CHECK(!pthread_create(&worker, NULL, dirty_bindings, &f));
    void *failed = NULL;
    CHECK(!pthread_join(worker, &failed) && !failed);
    ++f.buffers[3].size;
    rlvk_buf saved = f.buffers[3];
    for (unsigned i = 0; i < 3; ++i) {
        if (i == 0)
            f.buffers[3].map = &f.words[2][15];
        if (i == 1)
            f.buffers[3].memory = f.buffers[0].memory;
        if (i == 2)
            f.buffers[3].buffer = f.buffers[1].buffer;
        const char *why = rl_fast_unit_reset(&f.plan, f.buffers);
        CHECK(why && !strcmp(why, "FAST unit buffer alias"));
        f.buffers[3] = saved;
    }
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 16; ++j)
            CHECK_EQ(f.words[i][j], 0xa5a5a5a5u);
    CHECK(!rl_fast_unit_reset(&f.plan, f.buffers));
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 16; ++j)
            CHECK_EQ(f.words[i][j], 0);
    fprintf(stderr, "UNITLIMITS reuse: failed, disjoint, zeroed\n");
}

TEST(orbis_fast_unit_staging)
{
    rl_fast_picture_sizes plan = { .reader = 64, .abi = 64, .dummy = 4, .target = 64 };
    uint32_t words[4][16];
    memset(words, 0xa5, sizeof words);
    rlvk_buf b[5] = { 0 };
    for (unsigned i = 0; i < 4; ++i)
        b[i] = (rlvk_buf){ .buffer = 1 + i, .memory = 5 + i, .map = words[i],
            .size = 64, .capacity = 64, .allocation = 64 };
    b[4] = (rlvk_buf){ .buffer = 9, .memory = 5, .size = 4, .capacity = 4, .allocation = 4 };
    const char *why = rl_fast_unit_staging(&plan, b, b + 1, b + 2, b + 3, b + 4);
    CHECK(why && !strcmp(why, "FAST unit buffer alias"));
    CHECK_EQ(words[2][15], 0xa5a5a5a5u);
    b[4].memory = 10;
    CHECK(!rl_fast_unit_staging(&plan, b, b + 1, b + 2, b + 3, b + 4));
    for (unsigned i = 0; i < 16; ++i) {
        CHECK_EQ(words[0][i], 0xa5a5a5a5u);
        CHECK_EQ(words[1][i], 0);
        CHECK_EQ(words[2][i], 0);
    }
}
