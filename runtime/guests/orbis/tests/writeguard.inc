/** @file writeguard.inc
 * @brief Real stores after an authored creation, before a command address is known. */
static bool wg_begin(void)
{
    if (!rl_fast_writer_begin())
        return false;
    rl_fast_writer_created(WORDS, 252, SHADER, 48, WORDS + 220, 2);
    return true;
}

static bool wg_reason(const char *expected)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    uint64_t map = __atomic_load_n(&rl_orbis_vm()->map_gen, __ATOMIC_ACQUIRE);
    const uint32_t stream[13] = { 0 };
    const char *why = p && rl_fast_writer_attach(p) ?
        rl_fast_writer_guard(p, DCB, (rl_fast_words){ stream, 13 }, map) : "attach failure";
    bool ok = expected ? why && !strcmp(expected, why) : !why;
    if (!ok)
        fprintf(stderr, "writeguard expected %s got %s\n", expected ? expected : "clean", why ? why : "clean");
    if (!why)
        rl_fast_writer_finish(p, (rl_fast_words){ stream, 13 });
    rl_fast_writer_reset();
    if (p)
        rl_orbis_pm4_free(p);
    return ok;
}

static const char wg_rewind[] = "sceAgcRewindPatchSetRewindState";

static bool wg_packet(void)
{
    const uint32_t packet[] = { 0xc0005900, 0 };
    g_c = boot_profile(NULL, true);
    return g_c && !setenv("RELIFT_ORBIS_ASSUME", wg_rewind, 1) && rl_orbis_write(SHADER, packet, sizeof packet);
}

TEST(orbis_writeguard_rewind)
{
    CHECK(wg_packet());
    CHECK(wg_begin());
    CHECK_EQ(H2(wg_rewind, SHADER, 0), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), SHADER + 4), 0);
    bool caught_identical = wg_reason("history AGC rewind");
    CHECK(caught_identical);
    CHECK(wg_begin());
    CHECK_EQ(H2(wg_rewind, SHADER, 1), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), SHADER + 4), 0x80000000u);
    CHECK_EQ(H2(wg_rewind, SHADER, 0), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), SHADER + 4), 0);
    bool caught_rewind = wg_reason("history AGC rewind");
    CHECK(caught_rewind);
}

TEST(orbis_writeguard_receipt)
{
    CHECK(wg_packet());
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    const uint32_t pair[] = { 0xc8, SHADER >> 8, 0xc9, 0 };
    const uint32_t packet[] = { 0xc0036300, WORDS + 220, 0, 0x80000000, 2 };
    CHECK(rl_orbis_write(WORDS + 220, pair, sizeof pair));
    CHECK(rl_orbis_write(DCB, packet, sizeof packet));
    CHECK(wg_begin() && rl_fast_writer_attach(p));
    rl_fast_creation c;
    CHECK(rl_orbis_pm4_run(p, DCB, 5));
    CHECK(!rl_fast_writer_snapshot(p, &c));
    CHECK_EQ(H2(wg_rewind, SHADER, 0), 0);
    const char *why = rl_fast_writer_snapshot(p, &c);
    CHECK(why && !strcmp(why, "FAST overwritten creation") && !c.owners);
    rl_fast_writer_reset();
    rl_orbis_pm4_free(p);
}

TEST(orbis_writeguard_idle)
{
    CHECK(wg_packet());
    CHECK(!atomic_load(&rl_fast_writer_active));
    CHECK_EQ(H2(wg_rewind, SHADER, 1), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), SHADER + 4), 0x80000000u);
    CHECK(rl_fast_writer_begin());
    CHECK_EQ(H2(wg_rewind, SHADER, 0), 0);
    rl_fast_writer_created(WORDS, 252, SHADER, 48, WORDS + 220, 2);
    CHECK(wg_reason(NULL));
}

static bool wg_compact(uint64_t obj, uint64_t buf, uint64_t target)
{
    return !setenv("RELIFT_ORBIS_ASSUME", "sceKernelAprSubmitCommandBuffer", 1) &&
           !H3("sceAmprCommandBufferSetBuffer", obj, buf, 256) &&
           !H6("sceAmprCommandBufferWriteAddress_04_00", obj, target, 1, 0, 0, 0);
}

TEST(orbis_writeguard_compact)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c && wg_compact(APR_OBJ, APR_BUF, DCB));
    rl_st64(rl_orbis_mem(), DCB, 1);
    CHECK_EQ(rl_orbis_ld64(DCB), 1);
    CHECK(wg_begin());
    CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1), 0);
    CHECK_EQ(rl_orbis_ld64(DCB), 1);
    CHECK(wg_reason("history APR compact"));
}

static void wg_read_completion(bool list)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-wgXXXXXX"));
    CHECK(apr_fixture_file(dir.path));
    uint32_t id = apr_fixture(dir.path);
    CHECK(id);
    if (list)
        CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "AprReadList", 1), 0);
    apr_stream_list(APR_OBJ, id, APR_DST, 3);
    rl_st64(rl_orbis_mem(), APR_DONE, 4);
    CHECK_EQ(rl_orbis_ld64(APR_DONE), 4);
    CHECK(wg_begin());
    CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1), 0);
    CHECK_EQ(rl_orbis_ld64(APR_DONE), 4);
    CHECK_EQ(rl_ld8(rl_orbis_mem(), APR_DST), 'a');
    CHECK(wg_reason(list ? "history APR list" : "history APR completion"));
}

TEST(orbis_writeguard_list) { wg_read_completion(true); }
TEST(orbis_writeguard_completion) { wg_read_completion(false); }

TEST(orbis_writeguard_local)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAmprCommandBufferWaitOnCounter_04_00,"
                    "sceAmprCommandBufferWriteAddress_04_00,sceKernelAprSubmitCommandBuffer", 1), 0);
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 256), 0);
    uint64_t old = g_c->r[RL_X64_RSP];
    g_c->r[RL_X64_RSP] = APR_ARG;
    rl_st64(rl_orbis_mem(), APR_ARG, 0);
    rl_st64(rl_orbis_mem(), APR_ARG + 8, 0);
    CHECK_EQ(H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 1, 1, 0, 0, 0), 0);
    g_c->r[RL_X64_RSP] = old;
    CHECK_EQ(H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, WORDS, 9, 0, 0, 0), 0);
    rl_st64(rl_orbis_mem(), WORDS, 9);
    CHECK_EQ(rl_orbis_ld64(WORDS), 9);
    CHECK(wg_begin());
    CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1), 0);
    CHECK_EQ(rl_orbis_ld64(WORDS), 9);
    CHECK(wg_reason("history APR local"));
}

TEST(orbis_writeguard_file)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-wgmapXXXXXX"));
    char host[PATH_MAX + 16];
    snprintf(host, sizeof host, "%s/file", dir.path);
    FILE *file = fopen(host, "wb");
    CHECK(file);
    const char zero[8] = { 0 };
    CHECK_EQ(fwrite(zero, 1, sizeof zero, file), sizeof zero);
    CHECK_EQ(fclose(file), 0);
    g_c = boot(dir.path);
    CHECK(g_c && rl_orbis_write(MSG, "/app0/file", sizeof "/app0/file"));
    uint64_t fd = H3("open", MSG, 0, 0), addr = 0;
    CHECK(fd >= 3 && fd <= INT32_MAX);
    CHECK(wg_begin());
    CHECK_EQ(rl_orbis_mmap(0, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ, RL_ORBIS_MAP_PRIVATE, (int)fd, 0, &addr), 0);
    char bytes[8];
    CHECK(rl_orbis_read(addr, bytes, sizeof bytes) && !memcmp(bytes, zero, sizeof bytes));
    CHECK(wg_reason("history file fill"));
    CHECK_EQ(rl_orbis_fd_close((int)fd), 0);
    CHECK_EQ(rl_orbis_munmap(addr, RL_ORBIS_PAGE), 0);
}

TEST(orbis_writeguard_prt)
{
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAmprAmmGetVirtualAddressRanges", 1), 0);
    g_c = boot_profile(NULL, true);
    CHECK(g_c);
    const uint64_t page = RL_ORBIS_PAGE;
    CHECK_EQ(rl_orbis_amm_give(32 * page, page, page, APR_DONE), 0);
    const rl_prt_op ops[] = { { RL_AMM_START, page, 0, 0 },
        { RL_AMM_START, page, RL_ORBIS_DIRECT_CACHED_SHARED, RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE } };
    CHECK(rl_orbis_prt_apply(ops, 2));
    uint32_t word = 42, got = 0;
    CHECK_EQ(rl_orbis_prt_gpu(RL_AMM_START, sizeof word, NULL, &word), 1);
    CHECK(wg_begin());
    CHECK_EQ(rl_orbis_prt_gpu(RL_AMM_START, sizeof got, &got, NULL), 1);
    CHECK_EQ(got, word);
    CHECK(wg_reason(NULL));
    CHECK(wg_begin());
    CHECK_EQ(rl_orbis_prt_gpu(RL_AMM_START, sizeof word, NULL, &word), 1);
    CHECK_EQ(rl_orbis_prt_gpu(RL_AMM_START, sizeof got, &got, NULL), 1);
    CHECK_EQ(got, word);
    CHECK(wg_reason("history PRT write"));
}

static uint64_t wg_thread_entry(rl_ctx *c, uint8_t *mem)
{
    const uint64_t param[13] = { CODE + 0x100, 0x12345678, DATA + 0x2000, 0x1fff, DATA + 0x1000, 0x1000,
                                 DATA + 0x900, DATA + 0x908 };
    rl_st64(mem, DATA + 0x918, 1);
    if (!rl_orbis_write(DATA + 0x800, param, sizeof param) || !wg_begin())
        return rl_guest_fatal(c, "test", "exit fixture setup");
    rl_orbis_call k = { .c = c, .mem = mem, .a = { DATA + 0x800, sizeof param } };
    if (rl_orbis_sys_thr_new(&k))
        return rl_guest_fatal(c, "test", "worker creation");
    uint64_t id = rl_ld64(mem, DATA + 0x908);
    for (unsigned i = 0; i < 10000; ++i) {
        if (rl_orbis_signal_thread(id, 0) == -RL_ORBIS_ESRCH) {
            bool ok = id && id == rl_ld64(mem, DATA + 0x910) && rl_ld64(mem, DATA + 0x918) == 1 &&
                      wg_reason("history thread exit");
            c->r[RL_X64_RAX] = 1;
            c->r[RL_X64_RDI] = ok ? 43 : 44;
            return rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL);
        }
        rl_sleep_ns(100000);
    }
    return rl_guest_fatal(c, "test", "worker still live");
}

TEST(orbis_writeguard_exit)
{
    rl_orbis_segment segs[2];
    fill_segments(segs);
    rl_orbis_program program = make_program(segs, NULL, 0, NULL, 0);
    const rl_fn_entry entries[] = { { CODE, 0x30, 0, wg_thread_entry }, { CODE + 0x100, 0x18, 0, raw_thread_worker } };
    g_unit.fns = entries;
    g_unit.fn_count = sizeof entries / sizeof entries[0];
    program.gfx10 = true;
    run_args args = { &program, NULL };
    char log[4096];
    int rc = in_child(run_it, &args, log, sizeof log);
    if (rc != 43)
        fprintf(stderr, "%s", log);
    CHECK_EQ(rc, 43);
}

TEST(orbis_writeguard_cost)
{
    CHECK(wg_packet());
    CHECK(!atomic_load(&rl_fast_writer_active));
    enum { RUNS = 262144 };
    rl_orbis_call call = { .c = g_c, .mem = rl_orbis_mem(), .a = { SHADER, 0 } };
    for (unsigned i = 0; i < 4096; ++i) {
        call.a[1] = i & 1;
        CHECK_EQ(h_sceAgcRewindPatchSetRewindState(&call), 0);
    }
    struct timespec start, end;
    CHECK_EQ(clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &start), 0);
    for (unsigned i = 0; i < RUNS; ++i) {
        call.a[1] = i & 1;
        CHECK_EQ(h_sceAgcRewindPatchSetRewindState(&call), 0);
    }
    CHECK_EQ(clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &end), 0);
    int64_t ns = (int64_t)(end.tv_sec - start.tv_sec) * 1000000000 + end.tv_nsec - start.tv_nsec;
    CHECK(ns > 0 && !atomic_load(&rl_fast_writer_active));
    CHECK_EQ(rl_ld32(rl_orbis_mem(), SHADER + 4), 0x80000000u);
    fprintf(stderr, "writeguard CPU ns=%" PRId64 " stores=%u\n", ns, (unsigned)RUNS);
}
