#include "ps_batch.h"
#include "runner.h"

#include <stdlib.h>
#include <string.h>

enum { SHORT_WORDS = 1 + 12 * 33, MAX_WORDS = 1 + 12 * RL_PS_BATCH_SITES };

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

static rl_ps_batch decode(const uint32_t *words, size_t len, unsigned n, uint64_t first_bank,
                          unsigned attempt, unsigned repeats)
{
    rl_ps_site *sites = calloc(n, sizeof *sites);
    if (n && !sites)
        abort();
    for (unsigned i = 0; i < n; ++i)
        sites[i] = recipe();
    rl_ps_site_set live = { .bits = { first_bank } };
    rl_ps_batch b = rl_ps_batch_decode(words, len, sites, n, UINT64_C(0x30000000b), attempt, live, repeats);
    free(sites);
    return b;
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
    uint32_t guarded[SHORT_WORDS + 2] = { 0x12345678, 2, [SHORT_WORDS + 1] = 0xabcdef01 };
    uint32_t *words = guarded + 1;
    rl_ps_batch b = decode(words, 1, 0, 0, 0, 0);
    CHECK(rl_ps_batch_complete(&b));
    b = decode(words, SHORT_WORDS, 33, 0, 0, 0);
    CHECK(rl_ps_batch_complete(&b));
    report(words, 32, 32, 1);
    b = decode(words, SHORT_WORDS, 33, 3, 1, 2);
    CHECK_EQ(b.error, RL_PS_BATCH_OK);
    CHECK_EQ(b.count, 1);
    CHECK(rl_ps_has_site(b.sites, 32));
    CHECK(!rl_ps_batch_complete(&b));
    report(words, 9, 9, 1);
    report(words, 2, 2, 1);
    b = decode(words, SHORT_WORDS, 33, 3, 1, 2);
    CHECK_EQ(b.error, RL_PS_BATCH_OK);
    CHECK_EQ(b.count, 3);
    CHECK(rl_ps_has_site(b.sites, 2));
    CHECK(rl_ps_has_site(b.sites, 9));
    CHECK(rl_ps_has_site(b.sites, 32));
    for (unsigned i = 0; i < 32; ++i)
        report(words, i, i, 0);
    b = decode(words, 385, 32, 0, 0, 31);
    CHECK_EQ(b.error, RL_PS_BATCH_OK);
    CHECK_EQ(b.count, 32);
    for (unsigned i = 0; i < b.count; ++i)
        CHECK(rl_ps_has_site(b.sites, i));
    report(words, 32, 32, 0);
    b = decode(words, SHORT_WORDS, 33, 0, 0, 0);
    CHECK_EQ(b.error, RL_PS_BATCH_OK);
    CHECK_EQ(b.count, 33);
    CHECK_EQ(guarded[0], 0x12345678);
    CHECK_EQ(guarded[SHORT_WORDS + 1], 0xabcdef01);
}

TEST(ps_batch_errors)
{
    uint32_t words[26] = { 1 };
    CHECK_EQ(decode(words, 25, 2, 0, 0, 0).error, RL_PS_BATCH_VERSION);
    words[0] = 2;
    CHECK_EQ(decode(words, 24, 2, 0, 0, 0).error, RL_PS_BATCH_LENGTH);
    CHECK_EQ(decode(words, 26, 2, 0, 0, 0).error, RL_PS_BATCH_LENGTH);
    CHECK_EQ(decode(NULL, 0, 0, 0, 0, 0).error, RL_PS_BATCH_LENGTH);
    CHECK_EQ(decode(words, 25, 385, 0, 0, 0).error, RL_PS_BATCH_LIMIT);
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
    CHECK_EQ(rl_ps_batch_decode(words, 13, &site, 1, UINT64_C(0x30000000b), 0, (rl_ps_site_set){ 0 }, 0).error,
             RL_PS_BATCH_FIELDS);
}

TEST(ps_batch_recipe)
{
    rl_ps_site sites[2] = { recipe(), { .base = 4, .extent = 4, .words = 1 } };
    uint32_t words[25] = { [0] = 2, [13] = 1, [14] = 1, [18] = 1, [22] = 4, [24] = 1 };
    rl_ps_batch b = rl_ps_batch_decode(words, 25, sites, 2, 0, 0, (rl_ps_site_set){ 0 }, 0);
    CHECK_EQ(b.error, RL_PS_BATCH_OK);
    CHECK_EQ(b.count, 1);
    CHECK(rl_ps_has_site(b.sites, 1));
    sites[1].extent = 3;
    CHECK_EQ(rl_ps_batch_decode(words, 25, sites, 2, 0, 0, (rl_ps_site_set){ 0 }, 0).error, RL_PS_BATCH_FIELDS);
    sites[1].extent = 4;
    sites[1].base = UINT64_C(1) << 48;
    words[22] = 0;
    words[23] = 1u << 16;
    CHECK_EQ(rl_ps_batch_decode(words, 25, sites, 2, 0, 0, (rl_ps_site_set){ 0 }, 0).error, RL_PS_BATCH_FIELDS);
}

TEST(ps_batch_limits)
{
    uint32_t words[SHORT_WORDS] = { 2 };
    rl_ps_batch b = decode(words, SHORT_WORDS, 33, UINT32_MAX, 32, 32);
    CHECK(rl_ps_batch_complete(&b));
    CHECK_EQ(decode(words, SHORT_WORDS, 33, UINT64_C(0x1ffffffff), 1, 1).error, RL_PS_BATCH_OK);
    report(words, 32, 32, 1);
    CHECK_EQ(decode(words, SHORT_WORDS, 33, UINT32_MAX, 1, 1).error, RL_PS_BATCH_OK);
    CHECK_EQ(decode(words, SHORT_WORDS, 33, UINT64_C(1) << 32, 1, 1).error, RL_PS_BATCH_ANSWERED);
}

TEST(ps_batch_random)
{
    uint32_t seed = 42;
    for (unsigned i = 0; i < 4096; ++i) {
        unsigned n = 1 + i % RL_PS_BATCH_SITES;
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
TEST(ps_batch_large)
{
    const unsigned counts[] = { 33, 34, 64, 65, 128, 256, 384 };
    rl_ps_site *sites = calloc(384, sizeof *sites);
    uint32_t *words = calloc(MAX_WORDS, sizeof *words);
    CHECK(sites && words);
    words[0] = 2;
    const uint64_t epoch = UINT64_C(0x30000000b);
    rl_ps_site_set empty = { 0 };
    for (unsigned k = 0; k < sizeof counts / sizeof *counts; ++k) {
        unsigned n = counts[k];
        size_t len = 1 + 12 * n;
        rl_ps_batch_layout layout = rl_ps_batch_sizes(n);
        CHECK_EQ(layout.request_words, len);
        CHECK_EQ(layout.view_words, 5 + 28 * n);
        for (unsigned i = 0; i < n; ++i) {
            sites[i] = recipe();
            report(words, i, i, 0);
        }
        rl_ps_batch b = rl_ps_batch_decode(words, len, sites, n, epoch, 0, empty, 0);
        CHECK_EQ(b.error, RL_PS_BATCH_OK);
        CHECK_EQ(b.count, n);
        for (unsigned i = 0; i < n; ++i)
            CHECK(rl_ps_has_site(b.sites, i));
        CHECK(!rl_ps_has_site(b.sites, n));
        memset(words + 1, 0, (len - 1) * sizeof *words);
        rl_ps_batch clean = rl_ps_batch_decode(words, len, sites, n, epoch, 1, b.sites, 1);
        CHECK(rl_ps_batch_complete(&clean));
        CHECK_EQ(rl_ps_batch_decode(words, len - 12, sites, n - 1, epoch, 1, b.sites, 1).error,
                 RL_PS_BATCH_LIMIT);
        report(words, n - 1, n - 1, 1);
        CHECK_EQ(rl_ps_batch_decode(words, len, sites, n, epoch, 1, b.sites, 1).error,
                 RL_PS_BATCH_ANSWERED);
    }
    CHECK_EQ(rl_ps_batch_sizes(385).view_words, 0);
    CHECK_EQ(rl_ps_batch_sizes(SIZE_MAX).request_words, 0);
    CHECK_EQ(rl_ps_batch_decode(words, MAX_WORDS + 12, sites, 385, epoch, 0, empty, 0).error,
             RL_PS_BATCH_LIMIT);
    CHECK_EQ(rl_ps_batch_decode(words, SIZE_MAX, sites, SIZE_MAX, epoch, 0, empty, 0).error,
             RL_PS_BATCH_LIMIT);
    free(words);
    free(sites);
}

TEST(ps_batch_dependencies)
{
    enum { N = 384, SRC = 300, DST = 383, LEN = 1 + 12 * N };
    uint32_t *words = calloc(LEN, sizeof *words);
    rl_ps_site *sites = calloc(N, sizeof *sites);
    rl_ps_answer *answers = calloc(N, sizeof *answers);
    CHECK(words && sites && answers);
    words[0] = 2;
    sites[SRC] = (rl_ps_site){ .base = 64, .extent = 16, .words = 4 };
    sites[DST] = (rl_ps_site){ .extent = 16, .words = 1, .offset = 4, .source = { SRC + 1, 2 },
                               .delta = { SRC + 1, 0 } };
    rl_ps_request q = { 1, 1, 8, 0, 1, DST, 0, 0, 12, UINT32_MAX - 3, 65535, 1 };
    memcpy(words + 1 + 12 * DST, &q, sizeof q);
    rl_ps_answer *a = &answers[SRC];
    *a = (rl_ps_answer){ .request = { 1, 1, 8, 0, 0, SRC, 0, 0, 0, 64, 0, 4 },
                         .data = { 8, 0, UINT32_MAX - 15, 65535 } };
    rl_ps_site_set live = { 0 };
    CHECK_EQ(rl_ps_batch_roots(words, LEN, sites, N, 8, 1, live, 1, answers).error, RL_PS_BATCH_DEPENDENCY);
    live.bits[SRC / 64] |= UINT64_C(1) << (SRC % 64);
    rl_ps_batch b = rl_ps_batch_roots(words, LEN, sites, N, 8, 1, live, 1, answers);
    CHECK_EQ(b.error, RL_PS_BATCH_OK);
    CHECK_EQ(b.count, 1);
    CHECK(rl_ps_has_site(b.sites, DST));
    a->data[2] -= 4;
    CHECK_EQ(rl_ps_batch_roots(words, LEN, sites, N, 8, 1, live, 1, answers).error, RL_PS_BATCH_FIELDS);
    a->data[2] += 8;
    CHECK_EQ(rl_ps_batch_roots(words, LEN, sites, N, 8, 1, live, 1, answers).error, RL_PS_BATCH_FIELDS);
    a->data[2] -= 4;
    a->data[0] = UINT32_MAX - 3;
    CHECK_EQ(rl_ps_batch_roots(words, LEN, sites, N, 8, 1, live, 1, answers).error, RL_PS_BATCH_FIELDS);
    a->data[0] = 8;
    sites[DST].source.word = 3;
    CHECK_EQ(rl_ps_batch_roots(words, LEN, sites, N, 8, 1, live, 1, answers).error, RL_PS_BATCH_DEPENDENCY);
    sites[DST].source.word = 2;
    a->request.epoch_lo--;
    CHECK_EQ(rl_ps_batch_roots(words, LEN, sites, N, 8, 1, live, 1, answers).error, RL_PS_BATCH_DEPENDENCY);
    free(answers);
    free(sites);
    free(words);
}
TEST(ps_batch_scalar_buffer)
{
    rl_ps_site sites[] = {
        { .base = UINT64_C(0x1000000010000), .extent = 20, .offset = 4, .words = 4, .buffer = true },
        { .base = 256, .extent = 12, .root = 8, .offset = 4, .launch_delta = 4, .words = 1,
          .buffer = true, .source = { 1, 0 } },
    };
    rl_ps_answer answers[2] = {
        { .request = { 1, 1, 13, 0, 0, 0, 0, 0, 4, 65540, 0, 4 }, .data = { 256, 0, 12, 0 } },
        { .request = { 1, 1, 13, 0, 1, 1, 8, 0, 8, 264, 0, 1 } },
    };
    uint32_t words[25] = { 2 };
    rl_ps_site_set live = { 0 };
    memcpy(words + 13, &answers[1].request, sizeof(rl_ps_request));
    CHECK_EQ(rl_ps_batch_roots(words, 25, sites, 2, 13, 1, live, 1, answers).error, RL_PS_BATCH_DEPENDENCY);
    live.bits[0] = 1;
    CHECK_EQ(rl_ps_batch_roots(words, 25, sites, 2, 13, 1, live, 1, answers).error, RL_PS_BATCH_OK);
    answers[0].data[0] = 512;
    rl_ps_batch stale = rl_ps_batch_roots(words, 25, sites, 2, 13, 1, live, 1, answers);
    CHECK_EQ(stale.error, RL_PS_BATCH_FIELDS);
    words[22] = 520;
    CHECK_EQ(rl_ps_batch_roots(words, 25, sites, 2, 13, 1, live, 1, answers).error, RL_PS_BATCH_OK);
    answers[0].data[2] = 8;
    CHECK_EQ(rl_ps_batch_roots(words, 25, sites, 2, 13, 1, live, 1, answers).error, RL_PS_BATCH_FIELDS);
    answers[0].data[2] = 11;
    CHECK_EQ(rl_ps_batch_roots(words, 25, sites, 2, 13, 1, live, 1, answers).error, RL_PS_BATCH_FIELDS);
    answers[0].data[2] = 12;
    answers[0].data[1] = 2u << 16;
    CHECK_EQ(rl_ps_batch_roots(words, 25, sites, 2, 13, 1, live, 1, answers).error, RL_PS_BATCH_FIELDS);
    answers[0].data[1] = 0;
    sites[1].source.word = 1;
    CHECK_EQ(rl_ps_batch_roots(words, 25, sites, 2, 13, 1, live, 1, answers).error, RL_PS_BATCH_DEPENDENCY);
    sites[1].source.word = 0;
    memset(words + 13, 0, sizeof(rl_ps_request));
    live.bits[0] = 3;
    CHECK_EQ(rl_ps_batch_roots(words, 25, sites, 2, 13, 2, live, 2, answers).error, RL_PS_BATCH_DEPENDENCY);
    answers[1].request.lo = 520;
    CHECK_EQ(rl_ps_batch_roots(words, 25, sites, 2, 13, 2, live, 2, answers).error, RL_PS_BATCH_OK);
    CHECK_EQ(rl_ps_batch_roots(words, 25, sites, 2, 14, 2, live, 2, answers).error, RL_PS_BATCH_DEPENDENCY);
}

static uint64_t math_sum(uint64_t hash, const uint32_t *data, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        for (unsigned shift = 0; shift < 32; shift += 8)
            hash = (hash ^ ((data[i] >> shift) & 255)) * UINT64_C(1099511628211);
    return hash;
}

static void seal(uint32_t *table, const rl_ps_math *m)
{
    size_t end = m->table_words - 2;
    uint64_t sum = math_sum(UINT64_C(14695981039346656037), table, end);
    sum = math_sum(sum, m->code, m->code_words);
    sum = math_sum(sum, m->module, m->module_words);
    table[end] = (uint32_t)sum;
    table[end + 1] = (uint32_t)(sum >> 32);
}

TEST(ps_batch_math)
{
    uint32_t code[] = { 0xbf810000 }, module[] = { 0x07230203 }, launch[] = { 64, 0 };
    uint32_t table[] = {
        1, 2, 2, 8, 1, 1,
        0, 0, 2, 0x20001, 0, 0,
        8, 0, 1, 0x80006, 0, 0,
        0, 0, 0, 1, 1, 0, 1, 0x10000, 2, 4,
        0x30003, 5, 0x30004, 5, 0x40005, 0x70002,
        0, 0,
    };
    rl_ps_math m = { table, code, module, launch, sizeof table / sizeof *table, 1, 1, 2 };
    seal(table, &m);
    rl_ps_site sites[] = { { .words = 2, .extent = 8 }, { .root = 8, .words = 1, .extent = 4 } };
    rl_ps_answer answers[2] = {
        { .request = { 1, 1, 13, 0, 0, 0, 0, 0, 0, 64, 0, 2 }, .data = { UINT32_MAX - 3, 0 } },
        { .request = { 1, 1, 13, 0, 1, 1, 8, 0, 0, 0, 1, 1 } },
    };
    uint32_t words[25] = { 2 };
    memcpy(words + 13, &answers[1].request, sizeof(rl_ps_request));
    rl_ps_site_set live = { 0 };
    CHECK_EQ(rl_ps_batch_math(words, 25, sites, 2, 13, 1, live, 1, answers, &m).error, RL_PS_BATCH_DEPENDENCY);
    live.bits[0] = 1;
    CHECK_EQ(rl_ps_batch_math(words, 25, sites, 2, 13, 1, live, 1, answers, &m).error, RL_PS_BATCH_OK);
    module[0]++;
    CHECK_EQ(rl_ps_batch_math(words, 25, sites, 2, 13, 1, live, 1, answers, &m).error, RL_PS_BATCH_MATH_IDENTITY);
    module[0]--;
    code[0]++;
    CHECK_EQ(rl_ps_batch_math(words, 25, sites, 2, 13, 1, live, 1, answers, &m).error, RL_PS_BATCH_MATH_IDENTITY);
    code[0]--;
    answers[0].request.epoch_lo++;
    words[15]++;
    answers[0].data[0] = 256;
    rl_ps_batch stale = rl_ps_batch_math(words, 25, sites, 2, 14, 1, live, 3, answers, &m);
    CHECK_EQ(stale.error, RL_PS_BATCH_FIELDS);
    words[22] = 260;
    words[23] = 0;
    CHECK_EQ(rl_ps_batch_math(words, 25, sites, 2, 14, 1, live, 3, answers, &m).error, RL_PS_BATCH_OK);
    answers[0].data[0]++;
    words[22]++;
    CHECK_EQ(rl_ps_batch_math(words, 25, sites, 2, 14, 1, live, 3, answers, &m).error, RL_PS_BATCH_FIELDS);
    answers[0].data[0] = UINT32_MAX - 3;
    answers[0].data[1] = 65535;
    CHECK_EQ(rl_ps_batch_math(words, 25, sites, 2, 14, 1, live, 3, answers, &m).error, RL_PS_BATCH_FIELDS);
    table[28] = 0x60003;
    seal(table, &m);
    CHECK_EQ(rl_ps_batch_math(words, 25, sites, 2, 14, 1, live, 3, answers, &m).error, RL_PS_BATCH_MATH_ROW);
    table[28] = 0x300ff;
    seal(table, &m);
    CHECK_EQ(rl_ps_batch_math(words, 25, sites, 2, 14, 1, live, 3, answers, &m).error, RL_PS_BATCH_MATH_OPCODE);
}

TEST(ps_batch_math_bounds)
{
    uint32_t code[] = { 1 }, module[] = { 2 }, launch[] = { 64, 0 };
    uint32_t table[8 + 6 + 2 * 35] = { 1, 2, 1, 35, 1, 1, 0, 0, 1, 0x20001, 0, 0, 0, 0, 0, 1 };
    rl_ps_math m = { table, code, module, launch, sizeof table / sizeof *table, 1, 1, 2 };
    rl_ps_site site = { .words = 1, .extent = 4 };
    rl_ps_answer answer = { 0 };
    uint32_t words[13] = { 2 };
    rl_ps_site_set live = { 0 };
    for (unsigned id = 3; id <= 35; ++id) {
        table[12 + 2 * (id - 1)] = ((id - 1) << 16) | 3;
        table[13 + 2 * (id - 1)] = 1;
    }
    seal(table, &m);
    CHECK_EQ(rl_ps_batch_math(words, 13, &site, 1, 1, 0, live, 0, &answer, &m).error, RL_PS_BATCH_MATH_DEPTH);
    table[12 + 2 * 34] = 0x10003;
    seal(table, &m);
    CHECK_EQ(rl_ps_batch_math(words, 13, &site, 1, 1, 0, live, 0, &answer, &m).error, RL_PS_BATCH_OK);
    table[9] = 0x20024;
    seal(table, &m);
    CHECK_EQ(rl_ps_batch_math(words, 13, &site, 1, 1, 0, live, 0, &answer, &m).error, RL_PS_BATCH_MATH_ROW);
    table[9] = 0x20001;
    table[12 + 2 * 34] = 0x10005;
    table[13 + 2 * 34] = 0x10001;
    seal(table, &m);
    CHECK_EQ(rl_ps_batch_math(words, 13, &site, 1, 1, 0, live, 0, &answer, &m).error, RL_PS_BATCH_MATH_ROW);
    table[3] = 513;
    CHECK_EQ(rl_ps_batch_math(words, 13, &site, 1, 1, 0, live, 0, &answer, &m).error, RL_PS_BATCH_MATH_IDENTITY);
}
