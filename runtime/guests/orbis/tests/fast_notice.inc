/** @file fast_notice.inc
 * @brief Locked publications against authored AGC and PM4 inputs. */
static bool notice_bind(rl_orbis_pm4 *p, unsigned off)
{
    uint32_t h[76];
    agc_header(h, 2);
    const uint32_t command[] = { 0xc0036300, WORDS + off + 144, 0, 0x80000000, 2 };
    rl_fast_creation r;
    return rl_fast_writer_attach(p) && rl_orbis_write(DCB + off, command, sizeof command) &&
           rl_orbis_write(WORDS + off, h, sizeof h) &&
           H3("sceAgcCreateShader", OUTPUT + off, WORDS + off, SHADER + off) == 0 &&
           rl_orbis_pm4_run(p, DCB + off, 5) && !rl_fast_writer_snapshot(p, &r) && r.code == SHADER + off;
}

TEST(orbis_fast_notice_paths)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p && !atomic_load(&rl_fast_writer_active) && !rl_fast_writer_attach(p));
    uint32_t value = 7, got = 0;
    CHECK(rl_orbis_queue_label(SHADER, NULL, &value, sizeof value));
    CHECK(rl_orbis_read(SHADER, &got, sizeof got) && got == value);
    for (unsigned path = 0; path < 3; ++path) {
        CHECK(rl_fast_writer_begin() && notice_bind(p, 0));
        const uint8_t before[4] = { 0 }, after[4] = { 1, 2, 3, 4 };
        uint8_t actual[4];
        CHECK(rl_orbis_read(SHADER, actual, sizeof actual));
        if (path == 0)
            CHECK(!rl_orbis_draw_publish(SHADER, actual, after, sizeof after, false));
        else if (path == 1)
            CHECK(!rl_orbis_compute_publish(SHADER, actual, before, sizeof before, false));
        else
            CHECK(rl_orbis_queue_label(SHADER, NULL, after, sizeof after));
        CHECK(rl_orbis_read(SHADER, actual, sizeof actual));
        CHECK(!memcmp(actual, path == 1 ? before : after, sizeof actual));
        rl_fast_creation r;
        const char *why = rl_fast_writer_snapshot(p, &r);
        bool refused_locked_write = why && !strcmp(why, "FAST overwritten creation");
        CHECK(refused_locked_write);
        CHECK(!r.owners && !r.generation);
        rl_fast_writer_reset();
    }
    rl_orbis_pm4_free(p);
}

TEST(orbis_fast_notice_edges)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    rl_orbis_pm4 *q = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p && q);
    const uint64_t starts[] = { WORDS, SHADER, DCB };
    const unsigned sizes[] = { 304, 64, 20 };
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned last = 0; last < 2; ++last) {
            CHECK(rl_fast_writer_begin() && notice_bind(p, 0) && notice_bind(q, 0x1000));
            uint64_t addr = starts[i], end = addr + sizes[i];
            uint8_t b = 42;
            CHECK(rl_orbis_agc_write(addr - 1, &b, 1) && rl_orbis_agc_write(end, &b, 1));
            rl_fast_creation r;
            CHECK(!rl_fast_writer_snapshot(p, &r) && !rl_fast_writer_snapshot(q, &r));
            uint64_t at = last ? end - 1 : addr;
            CHECK(rl_orbis_read(at, &b, 1) && rl_orbis_agc_write(at, &b, 1));
            const char *why = rl_fast_writer_snapshot(p, &r);
            CHECK(why && !strcmp(why, i == 2 ? "FAST overwritten command" : "FAST overwritten creation"));
            CHECK(!r.owners && !r.generation);
            why = rl_fast_writer_snapshot(q, &r);
            if (i == 2)
                CHECK(why && !strcmp(why, "FAST overwritten command"));
            else
                CHECK(!why && r.code == SHADER + 0x1000);
            rl_fast_writer_reset();
        }
    }
    rl_orbis_pm4_free(p);
    rl_orbis_pm4_free(q);
}

TEST(orbis_fast_notice_commands)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    const uint32_t nested[] = { 0xc0023f00, MSG, 0, 4 };
    const uint32_t chain[] = { 0xc0023f00, MSG + 32, 0, (1u << 20) | 5 };
    const uint32_t load[] = { 0xc0036400, MSG + 64, 0, 0x80000000, 1 };
    const uint32_t table[] = { 0xc8, 7 };
    const unsigned targets[] = { MSG, MSG + 48, MSG + 68 };
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(rl_orbis_write(DCB + 64, nested, sizeof nested));
        CHECK(rl_orbis_write(MSG, chain, sizeof chain));
        CHECK(rl_orbis_write(MSG + 32, load, sizeof load));
        CHECK(rl_orbis_write(MSG + 64, table, sizeof table));
        CHECK(rl_fast_writer_begin() && notice_bind(p, 0));
        for (unsigned j = 0; j <= RL_FAST_WRITER_LIMIT; ++j)
            CHECK(rl_orbis_pm4_run(p, DCB + 64, 4));
        rl_fast_creation r;
        CHECK(!rl_fast_writer_snapshot(p, &r));
        CHECK(rl_orbis_agc_write(targets[i], table, 4));
        const char *why = rl_fast_writer_snapshot(p, &r);
        CHECK(why && !strcmp(why, "FAST overwritten command"));
        rl_fast_writer_reset();
    }
    CHECK(rl_fast_writer_begin() && notice_bind(p, 0));
    for (unsigned j = 0; j < RL_FAST_WRITER_LIMIT; ++j) {
        uint32_t pad = 0x80000000;
        CHECK(rl_orbis_write(DATA + 0x2000 + j * 4, &pad, 4));
        CHECK(rl_orbis_pm4_run(p, DATA + 0x2000 + j * 4, 1));
    }
    rl_fast_creation r;
    const char *why = rl_fast_writer_snapshot(p, &r);
    CHECK(why && !strcmp(why, "FAST command overflow"));
    rl_fast_writer_reset();
    rl_orbis_pm4_free(p);
}

static uint64_t notice_trigger;

static bool notice_read(uint64_t addr, void *dst, size_t bytes)
{
    if (!rl_orbis_read(addr, dst, bytes))
        return false;
    if (addr != notice_trigger)
        return true;
    notice_trigger = 0;
    return rl_orbis_agc_write(addr, dst, bytes);
}

TEST(orbis_fast_notice_before_read)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = notice_read;
    const uint32_t command[] = { 0xc0036300, WORDS + 144, 0, 0x80000000, 2 };
    CHECK(rl_orbis_write(DCB, command, sizeof command));
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(rl_fast_writer_begin() && rl_fast_writer_attach(p) && writer_create());
        notice_trigger = i ? WORDS + 144 : DCB;
        CHECK(rl_orbis_pm4_run(p, DCB, 5) && !notice_trigger);
        rl_fast_creation r;
        const char *why = rl_fast_writer_snapshot(p, &r);
        CHECK(why && !strcmp(why, "FAST overwritten command"));
        rl_fast_writer_reset();
    }
    rl_orbis_pm4_free(p);
}

#ifdef __linux__
TEST(orbis_fast_notice_idle)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL && !atomic_load(&rl_fast_writer_active));
    enum { count = 262144 };
    for (uint32_t i = 0; i < 4096; ++i)
        CHECK(rl_orbis_queue_label(SHADER, NULL, &i, sizeof i));
    struct timespec start, end;
    CHECK(!clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &start));
    for (uint32_t i = 0; i < count; ++i)
        CHECK(rl_orbis_queue_label(SHADER, NULL, &i, sizeof i));
    CHECK(!clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &end));
    uint32_t got = 0;
    CHECK(rl_orbis_read(SHADER, &got, sizeof got) && got == count - 1);
    CHECK(!atomic_load(&rl_fast_writer_active));
    int64_t ns = (end.tv_sec - start.tv_sec) * INT64_C(1000000000) + end.tv_nsec - start.tv_nsec;
    CHECK(ns > 0);
    fprintf(stderr, "FAST notice CPU ns=%" PRId64 " labels=%u\n", ns, (unsigned)count);
}
#endif
