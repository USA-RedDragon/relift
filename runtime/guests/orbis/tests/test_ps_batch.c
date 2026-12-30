#include "ps_batch.h"
#include "runner.h"

#include <stdlib.h>
#include <string.h>

enum { MAX_WORDS = 1 + 12 * RL_PS_SITE_LIMIT };

static rl_ps_site recipe(void)
{
    return (rl_ps_site){ .base = UINT64_C(0x1fffffffc), .extent = 16, .offset = 8,
                         .root = 4, .version = 7, .words = 2 };
}

static void report(uint32_t *words, unsigned slot, unsigned site, unsigned attempt)
{
    const uint32_t record[] = { 1, 1, 11, 3, attempt, site, 4, 7, 8, 4, 2, 2 };
    memcpy(words + 1 + 12 * slot, record, sizeof record);
}

static rl_ps_batch decode(const uint32_t *words, size_t len, unsigned n, uint64_t answered,
                          unsigned attempt, unsigned repeats)
{
    rl_ps_site sites[RL_PS_SITE_LIMIT];
    for (unsigned i = 0; i < RL_PS_SITE_LIMIT; ++i)
        sites[i] = recipe();
    return rl_ps_batch_decode(words, len, sites, n, UINT64_C(0x30000000b), attempt, answered, repeats);
}

TEST(ps_batch_slot)
{
    uint32_t words[25] = { 2 };
    report(words, 1, 0, 0);
    rl_ps_batch b = decode(words, 25, 2, 0, 0, 0);
    CHECK_EQ(b.error, RL_PS_BATCH_SLOT);
    CHECK_EQ(b.count, 0);
    CHECK(!rl_ps_batch_complete(&b));
}

TEST(ps_batch_order)
{
    uint32_t guarded[MAX_WORDS + 2] = { 0x12345678, 2, [MAX_WORDS + 1] = 0xabcdef01 };
    uint32_t *words = guarded + 1;
    rl_ps_batch b = decode(words, 1, 0, 0, 0, 0);
    CHECK(rl_ps_batch_complete(&b));
    b = decode(words, MAX_WORDS, 33, 0, 0, 0);
    CHECK(rl_ps_batch_complete(&b));
    report(words, 32, 32, 1);
    b = decode(words, MAX_WORDS, 33, 3, 1, 2);
    CHECK_EQ(b.error, RL_PS_BATCH_OK);
    CHECK_EQ(b.count, 1);
    CHECK_EQ(b.sites[0], 32);
    CHECK(!rl_ps_batch_complete(&b));
    report(words, 9, 9, 1);
    report(words, 2, 2, 1);
    b = decode(words, MAX_WORDS, 33, 3, 1, 2);
    CHECK_EQ(b.error, RL_PS_BATCH_OK);
    CHECK_EQ(b.count, 3);
    CHECK_EQ(b.sites[0], 2);
    CHECK_EQ(b.sites[1], 9);
    CHECK_EQ(b.sites[2], 32);
    for (unsigned i = 0; i < 32; ++i)
        report(words, i, i, 0);
    b = decode(words, 385, 32, 0, 0, 31);
    CHECK_EQ(b.error, RL_PS_BATCH_OK);
    CHECK_EQ(b.count, 32);
    for (unsigned i = 0; i < b.count; ++i)
        CHECK_EQ(b.sites[i], i);
    report(words, 32, 32, 0);
    b = decode(words, MAX_WORDS, 33, 0, 0, 0);
    CHECK_EQ(b.error, RL_PS_BATCH_LIMIT);
    CHECK_EQ(b.count, 0);
    CHECK_EQ(guarded[0], 0x12345678);
    CHECK_EQ(guarded[MAX_WORDS + 1], 0xabcdef01);
}

TEST(ps_batch_errors)
{
    uint32_t words[26] = { 1 };
    CHECK_EQ(decode(words, 25, 2, 0, 0, 0).error, RL_PS_BATCH_VERSION);
    words[0] = 2;
    CHECK_EQ(decode(words, 24, 2, 0, 0, 0).error, RL_PS_BATCH_LENGTH);
    CHECK_EQ(decode(words, 26, 2, 0, 0, 0).error, RL_PS_BATCH_LENGTH);
    CHECK_EQ(decode(NULL, 0, 0, 0, 0, 0).error, RL_PS_BATCH_LENGTH);
    CHECK_EQ(decode(words, 25, 34, 0, 0, 0).error, RL_PS_BATCH_LIMIT);
    CHECK_EQ(decode(words, 25, 2, 4, 0, 0).error, RL_PS_BATCH_LIMIT);
    CHECK_EQ(decode(words, 25, 2, 0, 0, 33).error, RL_PS_BATCH_LIMIT);
    report(words, 0, 0, 0);
    report(words, 1, 1, 0);
    const rl_ps_batch_error errors[] = {
        RL_PS_BATCH_PARTIAL, RL_PS_BATCH_PARTIAL, RL_PS_BATCH_EPOCH, RL_PS_BATCH_EPOCH,
        RL_PS_BATCH_ATTEMPT, RL_PS_BATCH_SLOT, RL_PS_BATCH_FIELDS, RL_PS_BATCH_FIELDS,
        RL_PS_BATCH_FIELDS, RL_PS_BATCH_FIELDS, RL_PS_BATCH_FIELDS, RL_PS_BATCH_FIELDS
    };
    for (unsigned i = 0; i < 12; ++i) {
        words[13 + i] ^= 1;
        rl_ps_batch b = decode(words, 25, 2, 0, 0, 0);
        CHECK_EQ(b.error, errors[i]);
        CHECK_EQ(b.count, 0);
        CHECK(!rl_ps_batch_complete(&b));
        words[13 + i] ^= 1;
    }
    words[14] = RL_PS_NEED_DESCRIPTOR;
    CHECK_EQ(decode(words, 25, 2, 0, 0, 0).error, RL_PS_BATCH_FIELDS);
    memset(words + 14, 0, 11 * sizeof *words);
    CHECK_EQ(decode(words, 25, 2, 0, 0, 0).error, RL_PS_BATCH_PARTIAL);
    report(words, 1, 1, 0);
    CHECK_EQ(decode(words, 25, 2, 2, 0, 0).error, RL_PS_BATCH_ANSWERED);
    CHECK_EQ(decode(words, 25, 2, 0, 0, 32).error, RL_PS_BATCH_LIMIT);
    rl_ps_site site = recipe();
    site.source.producer = 1;
    CHECK_EQ(rl_ps_batch_decode(words, 13, &site, 1, UINT64_C(0x30000000b), 0, 0, 0).error,
             RL_PS_BATCH_FIELDS);
}

TEST(ps_batch_recipe)
{
    rl_ps_site sites[2] = { recipe(), { .base = 4, .extent = 4, .words = 1 } };
    uint32_t words[25] = { [0] = 2, [13] = 1, [14] = 1, [18] = 1, [22] = 4, [24] = 1 };
    rl_ps_batch b = rl_ps_batch_decode(words, 25, sites, 2, 0, 0, 0, 0);
    CHECK_EQ(b.error, RL_PS_BATCH_OK);
    CHECK_EQ(b.count, 1);
    CHECK_EQ(b.sites[0], 1);
    sites[1].extent = 3;
    CHECK_EQ(rl_ps_batch_decode(words, 25, sites, 2, 0, 0, 0, 0).error, RL_PS_BATCH_FIELDS);
    sites[1].extent = 4;
    sites[1].base = UINT64_C(1) << 48;
    words[22] = 0;
    words[23] = 1u << 16;
    CHECK_EQ(rl_ps_batch_decode(words, 25, sites, 2, 0, 0, 0, 0).error, RL_PS_BATCH_FIELDS);
}

TEST(ps_batch_limits)
{
    uint32_t words[MAX_WORDS] = { 2 };
    rl_ps_batch b = decode(words, MAX_WORDS, 33, UINT32_MAX, 32, 32);
    CHECK(rl_ps_batch_complete(&b));
    CHECK_EQ(decode(words, MAX_WORDS, 33, UINT64_C(0x1ffffffff), 1, 1).error, RL_PS_BATCH_LIMIT);
    report(words, 32, 32, 1);
    CHECK_EQ(decode(words, MAX_WORDS, 33, UINT32_MAX, 1, 1).error, RL_PS_BATCH_LIMIT);
    CHECK_EQ(decode(words, MAX_WORDS, 33, UINT64_C(1) << 32, 1, 1).error, RL_PS_BATCH_ANSWERED);
}

TEST(ps_batch_random)
{
    uint32_t seed = 42;
    for (unsigned i = 0; i < 4096; ++i) {
        unsigned n = 1 + i % 33;
        size_t exact = 1 + 12 * n;
        size_t len = i % 4 ? exact : seed % (MAX_WORDS + 2);
        uint32_t *words = malloc(len * sizeof *words);
        CHECK(!len || words);
        for (size_t j = 0; j < len; ++j) {
            seed = seed * 1664525u + 1013904223u;
            words[j] = seed;
        }
        if (len == exact && i % 4) {
            words[0] = 2;
            unsigned slot = seed % n;
            memset(words + 1, 0, 12 * slot * sizeof *words);
            if (i % 4 == 1)
                words[1 + 12 * slot] = 1;
        }
        rl_ps_batch b = decode(words, len, n, 0, 0, 0);
        free(words);
        if (len != exact)
            CHECK_EQ(b.error, RL_PS_BATCH_LENGTH);
        CHECK(b.error != RL_PS_BATCH_OK);
        CHECK_EQ(b.count, 0);
        CHECK(!rl_ps_batch_complete(&b));
    }
}
