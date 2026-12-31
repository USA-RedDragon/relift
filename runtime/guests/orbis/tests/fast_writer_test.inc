/** @file fast_writer_test.inc
 * @brief Authored AGC creations and actual PM4 last writers. */
#include "fast_writer.h"

static bool writer_create(void)
{
    uint32_t h[76];
    agc_header(h, 2);
    return rl_orbis_write(WORDS, h, sizeof h) && H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER) == 0;
}

TEST(orbis_fast_writer_history)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint32_t program[16] = { 0xbf810000 };
    const uint32_t commands[] = {
        0xc0036300, WORDS + 144, 0, 0x80000000, 2,
        0xc0017600, 0xc9, 0,
        0xc0036300, WORDS + 152, 0, 0x80000000, 1,
        0xc0036400, MSG, 0, 0x80000000, 2,
        0xc0039f00, MSG, 0, 0x80000000, 2,
        0xc0036300, MSG + 32, 0, 0x80000000, 2,
        0xc0001200, 0,
    };
    const uint32_t other[] = { 0xc8, 1234, 0xc9, 4321 };
    CHECK(rl_orbis_write(MSG, other, sizeof other));
    CHECK(rl_orbis_write(SHADER, program, sizeof program));
    CHECK(rl_orbis_write(DCB, commands, sizeof commands));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    CHECK(rl_fast_writer_begin());
    CHECK(!rl_fast_writer_begin());
    CHECK(rl_fast_writer_attach(p));
    CHECK(writer_create());
    rl_fast_creation r;
    CHECK(rl_orbis_pm4_run(p, DCB, 5));
    CHECK(!rl_fast_writer_snapshot(p, &r));
    CHECK(r.owners == 1 && r.generation && r.base == WORDS && r.code == SHADER);
    uint64_t generation = r.generation;
    for (unsigned i = 0; i < 2; ++i) {
        CHECK_EQ(r.writer[i].generation, generation);
        CHECK_EQ(r.writer[i].source, WORDS + 148 + 8 * i);
        CHECK_EQ(p->fast_writer.word[i].command, DCB);
    }
    CHECK(rl_orbis_pm4_run(p, DCB + 20, 3));
    const char *why = rl_fast_writer_snapshot(p, &r);
    bool refused_inline = why && !strcmp(why, "FAST inline program writer");
    CHECK(refused_inline);
    CHECK(!r.generation && !r.owners);
    CHECK_EQ(p->fast_writer.word[0].generation, generation);
    CHECK_EQ(p->fast_writer.word[1].source, DCB + 28);
    CHECK_EQ(p->fast_writer.word[1].command, DCB + 20);
    CHECK_EQ(p->fast_writer.word[1].generation, 0);
    CHECK(rl_orbis_pm4_run(p, DCB + 32, 5));
    CHECK(!rl_fast_writer_snapshot(p, &r));
    CHECK_EQ(p->fast_writer.word[1].command, DCB + 32);
    CHECK(rl_orbis_pm4_run(p, DCB + 52, 10));
    CHECK(!rl_fast_writer_snapshot(p, &r));
    CHECK_EQ(rl_orbis_pm4_reg(p, 0xc0c8), 1234);
    CHECK_EQ(rl_orbis_pm4_reg(p, 0xa0c9), 4321);
    CHECK_EQ(rl_orbis_pm4_reg(p, 0x2cc8), SHADER >> 8);
    CHECK_EQ(rl_orbis_pm4_reg(p, 0x2cc9), 0);
    CHECK_EQ(p->fast_writer.word[0].command, DCB);
    CHECK_EQ(p->fast_writer.word[1].command, DCB + 32);
    uint32_t zero = 0;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2cc9, &zero, 1));
    why = rl_fast_writer_snapshot(p, &r);
    bool refused_unknown = why && !strcmp(why, "FAST unknown program writer");
    CHECK(refused_unknown);
    const uint32_t copied[] = { 0xc8, SHADER >> 8, 0xc9, 0 };
    CHECK(rl_orbis_write(MSG + 32, copied, sizeof copied));
    CHECK(rl_orbis_pm4_run(p, DCB + 92, 5));
    why = rl_fast_writer_snapshot(p, &r);
    CHECK(why && !strcmp(why, "FAST unknown program writer"));
    CHECK_EQ(p->fast_writer.word[0].source, MSG + 36);
    CHECK_EQ(p->fast_writer.word[1].generation, 0);
    CHECK(rl_orbis_pm4_run(p, DCB, 5));
    CHECK(!rl_fast_writer_snapshot(p, &r));
    CHECK(writer_create());
    why = rl_fast_writer_snapshot(p, &r);
    CHECK(why && !strcmp(why, "FAST overwritten command"));
    rl_fast_writer_reset();
    CHECK(rl_fast_writer_begin() && rl_fast_writer_attach(p));
    CHECK(writer_create() && writer_create());
    CHECK(rl_orbis_pm4_run(p, DCB, 5));
    why = rl_fast_writer_snapshot(p, &r);
    CHECK(why && !strcmp(why, "FAST ambiguous creation"));
    CHECK(!r.owners && !r.generation);
    rl_orbis_defaults_reset();
    CHECK(rl_fast_writer_snapshot(p, &r));
    CHECK(rl_fast_writer_begin());
    CHECK(writer_create());
    CHECK(rl_fast_writer_snapshot(p, &r));
    CHECK(rl_fast_writer_attach(p));
    CHECK(rl_fast_writer_snapshot(p, &r));
    CHECK(rl_orbis_pm4_run(p, DCB, 5));
    CHECK(!rl_fast_writer_snapshot(p, &r));
    CHECK(r.generation > generation);
    CHECK(rl_orbis_write(SHADER, program, sizeof program));
    why = rl_fast_writer_snapshot(p, &r);
    CHECK(why && !strcmp(why, "FAST overwritten creation"));
    rl_fast_writer_reset();
    CHECK(rl_fast_writer_begin() && rl_fast_writer_attach(p));
    for (unsigned i = 0; i <= RL_FAST_WRITER_LIMIT; ++i)
        CHECK(writer_create());
    why = rl_fast_writer_snapshot(p, &r);
    CHECK(why && !strcmp(why, "FAST writer overflow"));
    CHECK(!rl_fast_writer_attach(p));
    rl_fast_writer_reset();
    CHECK(rl_fast_writer_begin());
    CHECK(rl_fast_writer_attach(p));
    CHECK(writer_create());
    CHECK(rl_orbis_pm4_run(p, DCB, 5));
    CHECK(!rl_fast_writer_snapshot(p, &r));
    CHECK(!rl_orbis_pm4_run(p, DCB + 112, 2));
    CHECK(strstr(p->error, "CLEAR_STATE"));
    why = rl_fast_writer_snapshot(p, &r);
    CHECK(why && !strcmp(why, "FAST untracked writer"));
    rl_fast_writer_reset();
    rl_orbis_pm4_free(p);
}

TEST(orbis_fast_writer_cross_overlap)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint32_t h[76];
    agc_header(h, 2);
    const uint32_t commands[] = { 0xc0036300, WORDS + 144, 0, 0x80000000, 2,
                                  0xc0036300, SHADER + 144, 0, 0x80000000, 2 };
    CHECK(rl_orbis_write(DCB, commands, sizeof commands));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p && rl_fast_writer_begin() && rl_fast_writer_attach(p));
    CHECK(writer_create());
    CHECK(rl_orbis_write(SHADER, h, sizeof h));
    CHECK_EQ(H3("sceAgcCreateShader", FENCE + 0x200, SHADER, DATA + 0xc00), 0);
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(rl_orbis_pm4_run(p, DCB + 20 * i, 5));
        rl_fast_creation r;
        const char *why = rl_fast_writer_snapshot(p, &r);
        CHECK(why && !strcmp(why, "FAST ambiguous creation"));
        CHECK(!r.generation && !r.owners);
    }
    rl_fast_writer_reset();
    rl_orbis_pm4_free(p);
}

static bool writer_read(uint64_t addr, void *dst, size_t bytes)
{
    unsigned lane = addr >= DATA + 0x1000;
    unsigned offset = lane * 0x1000;
    const uint32_t stream[] = { 0xc0036300, WORDS + offset + 144, 0, 0x80000000, 2,
                                0xc0017600, 0xc9, 0 };
    const uint32_t pairs[] = { 0xc8, (SHADER + offset) >> 8, 0xc9, 0 };
    if (addr == WORDS + offset + 144 && bytes == sizeof pairs) {
        memcpy(dst, pairs, bytes);
        return true;
    }
    uint64_t delta = addr - (DCB + offset);
    if (delta > sizeof stream || bytes > sizeof stream - delta)
        return false;
    memcpy(dst, (const uint8_t *)stream + delta, bytes);
    return true;
}

typedef struct {
    unsigned offset;
    rl_orbis_pm4 *queue;
    uint64_t generation;
    atomic_uint *ready;
} writer_worker;

static void *writer_walk(void *arg)
{
    writer_worker *w = arg;
    rl_orbis_pm4 *p = w->queue;
    unsigned off = w->offset;
    atomic_fetch_add(w->ready, 1);
    while (atomic_load(w->ready) < 2)
        rl_sleep_ns(10000);
    rl_fast_writer_created(WORDS + off, 304, SHADER + off, 64, WORDS + off + 144, 2);
    for (unsigned i = 0; i < 2000; ++i) {
        rl_fast_creation r;
        if (!rl_orbis_pm4_run(p, DCB + off, 5) || rl_fast_writer_snapshot(p, &r) ||
            r.base != WORDS + off || r.code != SHADER + off || !r.generation ||
            (i && w->generation != r.generation) || r.writer[0].source != WORDS + off + 148 ||
            r.writer[1].source != WORDS + off + 156 || p->fast_writer.word[1].command != DCB + off)
            return NULL;
        w->generation = r.generation;
        if (!rl_orbis_pm4_run(p, DCB + off + 20, 3) || !rl_fast_writer_snapshot(p, &r))
            return NULL;
    }
    return w;
}

TEST(orbis_fast_writer_two_queues)
{
    atomic_uint ready = 0;
    writer_worker w[2] = { 0 };
    pthread_t threads[2];
    CHECK(rl_fast_writer_begin());
    for (unsigned i = 0; i < 2; ++i) {
        w[i].queue = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(w[i].queue && rl_fast_writer_attach(w[i].queue));
        w[i].queue->read = writer_read;
        w[i].offset = i * 0x1000;
        w[i].ready = &ready;
    }
    CHECK_EQ(pthread_create(threads, NULL, writer_walk, &w[0]), 0);
    int rc = pthread_create(threads + 1, NULL, writer_walk, &w[1]);
    if (rc)
        atomic_fetch_add(&ready, 1);
    void *results[2] = { 0 };
    CHECK_EQ(pthread_join(threads[0], &results[0]), 0);
    CHECK_EQ(rc, 0);
    CHECK_EQ(pthread_join(threads[1], &results[1]), 0);
    rl_fast_writer_reset();
    for (unsigned i = 0; i < 2; ++i) {
        rl_orbis_pm4_free(w[i].queue);
        CHECK(results[i] == &w[i]);
    }
    CHECK(w[0].generation != w[1].generation);
}

static bool writer_late_read(uint64_t addr, void *dst, size_t bytes)
{
    if (!writer_read(addr, dst, bytes))
        return false;
    if (addr == WORDS + 144)
        rl_fast_writer_created(WORDS, 304, SHADER, 64, WORDS + 144, 2);
    return true;
}

TEST(orbis_fast_writer_late_creation)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p && rl_fast_writer_begin() && rl_fast_writer_attach(p));
    p->read = writer_late_read;
    CHECK(rl_orbis_pm4_run(p, DCB, 5));
    rl_fast_creation r;
    const char *why = rl_fast_writer_snapshot(p, &r);
    CHECK(why && !strcmp(why, "FAST unknown program writer"));
    p->read = writer_read;
    CHECK(rl_orbis_pm4_run(p, DCB, 5));
    CHECK(!rl_fast_writer_snapshot(p, &r));
    rl_fast_writer_reset();
    rl_orbis_pm4_free(p);
}

#ifdef __linux__
TEST(orbis_fast_writer_bench_active)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p && rl_fast_writer_begin() && rl_fast_writer_attach(p));
    rl_fast_writer_created(WORDS, 304, SHADER, 64, WORDS + 144, 2);
    CHECK(writer_bench(p));
    rl_fast_creation r;
    CHECK(!rl_fast_writer_snapshot(p, &r));
    rl_fast_writer_reset();
    rl_orbis_pm4_free(p);
}
#endif
