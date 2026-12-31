/** @file fast_writer_bench.inc
 * @brief Mixed direct and table PM4 packet throughput, no guest VM or GPU. */
#ifdef __linux__
enum { WRITER_PAIRS = 256, WRITER_RUNS = 512 };
static uint32_t writer_commands[8 * WRITER_PAIRS];

static bool writer_bench_read(uint64_t addr, void *dst, size_t bytes)
{
    const uint32_t table[] = { 0xc8, SHADER >> 8, 0xc9, 0 };
    if (addr == WORDS + 144 && bytes == sizeof table) {
        memcpy(dst, table, bytes);
        return true;
    }
    uint64_t off = addr - (DATA + 0x2000);
    if (off > sizeof writer_commands || bytes > sizeof writer_commands - off)
        return false;
    memcpy(dst, (const uint8_t *)writer_commands + off, bytes);
    return true;
}

static bool writer_bench(rl_orbis_pm4 *p)
{
    const uint32_t pair[] = { 0xc0017600, 0xc9, 0, 0xc0036300, WORDS + 144, 0, 0x80000000, 2 };
    for (unsigned i = 0; i < WRITER_PAIRS; ++i)
        memcpy(writer_commands + 8 * i, pair, sizeof pair);
    p->read = writer_bench_read;
    if (!rl_orbis_pm4_run(p, DATA + 0x2000, 8 * WRITER_PAIRS))
        return false;
    uint64_t count = p->packets;
    struct timespec start, end;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &start))
        return false;
    for (unsigned i = 0; i < WRITER_RUNS; ++i)
        if (!rl_orbis_pm4_run(p, DATA + 0x2000, 8 * WRITER_PAIRS))
            return false;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &end))
        return false;
    int64_t ns = (end.tv_sec - start.tv_sec) * INT64_C(1000000000) + end.tv_nsec - start.tv_nsec;
    count = p->packets - count;
    if (ns <= 0 || count != 2 * WRITER_RUNS * WRITER_PAIRS ||
        rl_orbis_pm4_reg(p, 0x2cc8) != SHADER >> 8 || rl_orbis_pm4_reg(p, 0x2cc9))
        return false;
    fprintf(stderr, "FAST writer CPU ns=%" PRId64 " packets=%" PRIu64 "\n", ns, count);
    return true;
}

TEST(orbis_fast_writer_bench_idle)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p && writer_bench(p));
    rl_orbis_pm4_free(p);
}
#endif
