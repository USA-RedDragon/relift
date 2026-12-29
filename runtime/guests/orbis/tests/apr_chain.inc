enum { APR_OBJ = DATA + 0x900, APR_BUF = DATA + 0xa00, APR_DST = DATA + 0xb00, APR_DONE = DATA + 0xc00, APR_ARG = DATA + 0xd00, APR_ID = DATA + 0xe00 };

static uint32_t apr_fixture(const char *root)
{
    g_c = boot(root);
    if (!g_c)
        return 0;
    uint64_t p = scratch(), path = p + 16;
    rl_orbis_write(p, "/app0/", sizeof "/app0/");
    rl_orbis_write(path, "file", sizeof "file");
    rl_orbis_write(p + 32, &path, sizeof path);
    if (H6(apr_resolve_name, p, p + 32, 1, APR_ID, p + 48, p + 56))
        return 0;
    return rl_ld32(rl_orbis_mem(), APR_ID);
}

static bool apr_fixture_file(const char *root)
{
    char host[PATH_MAX + 16];
    snprintf(host, sizeof host, "%s/file", root);
    FILE *f = fopen(host, "wb");
    if (!f)
        return false;
    bool ok = fwrite("abcdefgh", 1, 8, f) == 8;
    return fclose(f) == 0 && ok;
}

static uint64_t apr_enqueue(uint32_t id, uint64_t dst, uint64_t offset)
{
    const uint64_t old = g_c->r[RL_X64_RSP];
    g_c->r[RL_X64_RSP] = APR_ARG;
    rl_orbis_write(APR_ARG, &offset, sizeof offset);
    const uint64_t result = H6("sceAmprAprCommandBufferReadFile", APR_OBJ, APR_OBJ + 24, APR_OBJ + 32, id, dst, 3);
    g_c->r[RL_X64_RSP] = old;
    return result;
}

static uint64_t apr_poll_data(rl_ctx *c, uint8_t *mem)
{
    const uint64_t dst = c->r[RL_X64_RDI];
    c->r[RL_X64_RAX] = 2;
    rl_stlr(mem, APR_DONE + 8, 8, 1);
    for (unsigned i = 0; i < 10000; ++i) {
        if (rl_ldar(mem, APR_DONE, 8) == 4) {
            c->r[RL_X64_RAX] = rl_ld8(mem, dst) == 'c' && rl_ld8(mem, dst + 2) == 'e' ? 0 : 1;
            break;
        }
        rl_sleep_ns(10000);
    }
    return pop64(c, mem);
}

static void apr_stream_list(uint64_t obj, uint32_t id, uint64_t dst, uint64_t length)
{
    H1("sceAmprCommandBufferConstructor", obj);
    H3("sceAmprAprCommandBufferConstructor", obj, obj + 24, obj + 32);
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", obj, obj + 256, 256), 0);
    const uint64_t old = g_c->r[RL_X64_RSP];
    g_c->r[RL_X64_RSP] = APR_ARG;
    rl_st64(rl_orbis_mem(), APR_ARG, 0);
    CHECK_EQ(H6("sceAmprAprCommandBufferReadFile", obj, obj + 24, obj + 32, id, dst, length), 0);
    g_c->r[RL_X64_RSP] = old;
    CHECK_EQ(H6("sceAmprCommandBufferWriteAddress_04_00", obj, APR_DONE, 4, 0, 0, 0), 0);
}

TEST(orbis_ps5_apr_stream_many_live_bindings)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-apr-manyXXXXXX"));
    CHECK(apr_fixture_file(dir.path));
    const uint32_t id = apr_fixture(dir.path);
    CHECK(id != 0);
    const uint64_t base = 0x10000000;
    CHECK_EQ(rl_orbis_map_fixed(base, 0x40000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    for (unsigned i = 0; i < 300; ++i) {
        uint64_t obj = base + 512 * i;
        apr_stream_list(obj, id, APR_DST, 3);
        CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", obj, 1), 0);
    }
    for (unsigned i = 0; i < 300; ++i) {
        uint64_t obj = base + 512 * i;
        rl_st64(rl_orbis_mem(), APR_DST, 0);
        rl_st64(rl_orbis_mem(), APR_DONE, 0);
        CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", obj, 1), 0);
        CHECK_EQ(rl_orbis_ld64(APR_DST), 0x636261);
        CHECK_EQ(rl_orbis_ld64(APR_DONE), 4);
        CHECK_EQ(H1("sceAmprCommandBufferReset", obj), 0);
        CHECK_EQ(H6("sceAmprCommandBufferWriteAddress_04_00", obj, APR_DONE, 2, 0, 0, 0), 0);
        CHECK_EQ(H1("sceAmprCommandBufferGetCurrentOffset", obj), 8);
        apr_stream_list(obj, id, APR_DST, 3);
        CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", obj, 1), 0);
    }
}

TEST(orbis_ps5_apr_stream_sparse_large_read)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-apr-streamXXXXXX"));
    char path[PATH_MAX + 16];
    snprintf(path, sizeof path, "%s/file", dir.path);
    const uint64_t dst = 0x10000000, span = 64u * 1024u * 1024u;
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fputc(1, f), 1);
    CHECK_EQ(fseek(f, (long)span, SEEK_SET), 0);
    CHECK_EQ(fputc(2, f), 2);
    CHECK_EQ(fclose(f), 0);
    const uint32_t id = apr_fixture(dir.path);
    CHECK(id != 0);
    CHECK_EQ(rl_orbis_map_fixed(dst, span + RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_st64(rl_orbis_mem(), dst + span, UINT64_MAX);
    rl_st64(rl_orbis_mem(), dst + span / 2, UINT64_MAX);
    apr_stream_list(APR_OBJ, id, dst, span + 1);
    CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1), 0);
    CHECK_EQ(rl_orbis_ld64(dst), 1);
    CHECK_EQ(rl_orbis_ld64(dst + span / 2), 0);
    CHECK_EQ(rl_orbis_ld64(dst + span), UINT64_C(0xffffffffffffff02));
    CHECK_EQ(rl_orbis_ld64(APR_DONE), 4);
}

TEST(orbis_ps5_apr_chain_orders_bytes_before_completion)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-apr-chainXXXXXX"));
    CHECK(apr_fixture_file(dir.path));
    const uint32_t id = apr_fixture(dir.path);
    CHECK(id != 0);
    const uint64_t canary = UINT64_C(0xa5a5a5a5a5a5a5a5);
    CHECK(rl_orbis_write(APR_OBJ + 40, &canary, sizeof canary));
    H1("sceAmprCommandBufferConstructor", APR_OBJ);
    H3("sceAmprAprCommandBufferConstructor", APR_OBJ, APR_OBJ + 24, APR_OBJ + 32);
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t dst = APR_DST + i * 16;
        CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 0x100), 0);
        CHECK_EQ(H1("sceAmprCommandBufferReset", APR_OBJ), 0);
        CHECK_EQ(rl_orbis_ld64(APR_OBJ + 16), APR_BUF);
        CHECK_EQ(rl_ld32(rl_orbis_mem(), APR_OBJ + 12), 0x100);
        rl_stlr(rl_orbis_mem(), APR_DONE, 8, 0);
        CHECK(rl_orbis_write(dst, &canary, sizeof canary));
        CHECK_EQ(apr_enqueue(id, dst, 2), 0);
        CHECK_EQ(rl_orbis_ld64(dst), canary);
        CHECK_EQ(H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, APR_DONE, 4, 0, 0, 0), 0);
        rl_stlr(rl_orbis_mem(), APR_DONE + 8, 8, 0);
        CHECK_EQ(H6("scePthreadCreate", APR_ARG + 8, 0, CODE + 0x2d0, dst, 0, 0), 0);
        for (unsigned n = 0; n < 10000 && !rl_ldar(rl_orbis_mem(), APR_DONE + 8, 8); ++n)
            rl_sleep_ns(10000);
        CHECK_EQ(rl_ldar(rl_orbis_mem(), APR_DONE + 8, 8), 1);
        const uint64_t rc = H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1);
        CHECK_EQ(H2("pthread_join", rl_orbis_ld64(APR_ARG + 8), APR_ARG + 16), 0);
        CHECK_EQ(rc, 0);
        CHECK_EQ(rl_orbis_ld64(APR_ARG + 16), 0);
        if (!i) {
            uint8_t staging[3];
            CHECK(rl_orbis_read(dst, staging, sizeof staging));
            CHECK(rl_orbis_write(APR_DST + 32, staging, sizeof staging));
            CHECK_EQ(rl_ld8(rl_orbis_mem(), APR_DST + 34), 'e');
        }
        CHECK_EQ(rl_ld8(rl_orbis_mem(), dst + 3), 0xa5);
        CHECK_EQ(rl_orbis_ld64(APR_OBJ + 40), canary);
    }
}

#ifndef _WIN32
static int apr_private_cursor_probe(void *arg)
{
    bool signal = *(const bool *)arg;
    H1("sceAmprCommandBufferConstructor", APR_OBJ);
    H3("sceAmprAprCommandBufferConstructor", APR_OBJ, APR_OBJ + 24, APR_OBJ + 32);
    H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 0x100);
    uint32_t id = rl_ld32(rl_orbis_mem(), APR_ID);
    if (apr_enqueue(id, APR_DST, 2))
        return 91;
    if (signal && H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, APR_DONE, 4, 0, 0, 0))
        return 92;
    return (int)H1("sceAmprCommandBufferGetCurrentOffset", APR_OBJ);
}

TEST(orbis_ps5_apr_cursor_stops_before_exposing_private_record_sizes)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-apr-cursorXXXXXX"));
    CHECK(apr_fixture_file(dir.path));
    CHECK(apr_fixture(dir.path) != 0);
    for (unsigned i = 0; i < 2; ++i) {
        bool signal = i != 0;
        char out[4096];
        CHECK_EQ(in_child(apr_private_cursor_probe, &signal, out, sizeof out), 70);
        CHECK(strstr(out, "sceAmprCommandBufferGetCurrentOffset: native APR cursor is not established") != NULL);
    }
}

static uint8_t apr_before[40 + 256];

static void apr_list_unchanged(const char *kind, const char *reason)
{
    (void)kind;
    (void)reason;
    uint8_t after[sizeof apr_before];
    if (!rl_orbis_read(APR_OBJ, after, 40) || !rl_orbis_read(APR_BUF, after + 40, 256) ||
        memcmp(after, apr_before, sizeof after) || rl_orbis_ld64(APR_DONE) || rl_orbis_ld64(APR_DST))
        _exit(93);
}

static int apr_bad_list(void *arg)
{
    unsigned which = *(const unsigned *)arg;
    const uint32_t id = rl_ld32(rl_orbis_mem(), APR_ID);
    H1("sceAmprCommandBufferConstructor", APR_OBJ);
    H3("sceAmprAprCommandBufferConstructor", APR_OBJ, APR_OBJ + 24, APR_OBJ + 32);
    H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 0x100);
    if (which >= 9 && which <= 12) {
        H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, APR_DONE, 2, 0, 0, 0);
        H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, APR_DST, 0x12345678, 0, 0, 0);
        if (which == 9)
            rl_st32(rl_orbis_mem(), APR_BUF + 8, 0x1234);
        if (which == 10)
            rl_st32(rl_orbis_mem(), APR_OBJ + 4, 16);
        if (which == 11)
            rl_st32(rl_orbis_mem(), APR_OBJ + 8, 1);
    } else {
        if (apr_enqueue(id, APR_DST, 2))
            return 95;
        if (which != 6 && which != 7)
            H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, APR_DONE, 4, 0, 0, 0);
        uint32_t used = rl_ld32(rl_orbis_mem(), APR_OBJ + 4);
        if (which == 0)
            rl_st32(rl_orbis_mem(), APR_BUF + used - 16, 0);
        if (which == 1)
            rl_st32(rl_orbis_mem(), APR_OBJ + 8, 3);
        if (which == 2)
            rl_st32(rl_orbis_mem(), APR_OBJ + 4, 260);
        if (which == 3)
            rl_st64(rl_orbis_mem(), APR_BUF + used - 8, APR_DST);
        if (which == 4) {
            H1("sceAmprCommandBufferReset", APR_OBJ);
            rl_st32(rl_orbis_mem(), APR_OBJ + 4, used);
            rl_st32(rl_orbis_mem(), APR_OBJ + 8, 2);
        }
        if (which == 5) {
            memcpy(rl_orbis_mem() + APR_BUF + 0x800, rl_orbis_mem() + APR_BUF, used);
            rl_st64(rl_orbis_mem(), APR_OBJ + 16, APR_BUF + 0x800);
        }
        if (which == 8)
            rl_st32(rl_orbis_mem(), APR_BUF + 4, UINT32_MAX);
        if (which == 13)
            rl_st32(rl_orbis_mem(), APR_OBJ + 8, 1);
        if (which == 14)
            rl_st32(rl_orbis_mem(), APR_OBJ, 1);
        if (which == 15)
            rl_st64(rl_orbis_mem(), APR_BUF + 24, 3);
        if (which == 16) {
            uint8_t prior[256];
            if (!rl_orbis_read(APR_BUF, prior, sizeof prior))
                return 97;
            H1("sceAmprCommandBufferReset", APR_OBJ);
            apr_enqueue(id, APR_DST, 2);
            H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, APR_DONE, 4, 0, 0, 0);
            if (!rl_orbis_write(APR_BUF, prior, sizeof prior))
                return 98;
        }
    }
    if (!rl_orbis_read(APR_OBJ, apr_before, 40) || !rl_orbis_read(APR_BUF, apr_before + 40, 256))
        return 96;
    rl_orbis_set_stop_hook(apr_list_unchanged);
    if (which == 13)
        H1("sceAmprCommandBufferGetCurrentOffset", APR_OBJ);
    else if (which == 6 || which == 7)
        H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, which == 6 ? APR_DST : APR_DONE, which == 6 ? 4 : 2, 0, 0, 0);
    else
        H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1);
    return 94;
}

TEST(orbis_ps5_apr_list_preflights_all_commands)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-apr-listXXXXXX"));
    CHECK(apr_fixture_file(dir.path));
    CHECK(apr_fixture(dir.path) != 0);
    const char *const fields[] = {
        "command 1: completion tag", "command 2: count", "command 0: used", "command 1: completion overlap",
        "command 0: generation", "command 0: buffer binding", "command 1: completion overlap", "command 1: write shape",
        "command 0: file ID", "command 1: opcode", "command 1: wide length", "command 1: trailing bytes",
        "command 0: native write submit", "native APR cursor is not established", "command 0: object flags",
        "command 0: record binding", "command 0: generation",
    };
    for (unsigned i = 0; i < sizeof fields / sizeof *fields; ++i) {
        char out[4096];
        int rc = in_child(apr_bad_list, &i, out, sizeof out);
        if (rc != 70 || !strstr(out, fields[i]))
            fprintf(stderr, "case %u expected %s, status %d: %.300s\n", i, fields[i], rc, out);
        CHECK_EQ(rc, 70);
        CHECK(strstr(out, fields[i]) != NULL);
    }
}

static void apr_no_partial_read(const char *kind, const char *reason)
{
    (void)kind;
    (void)reason;
    if (rl_orbis_ld64(DATA + 0x1800) || rl_orbis_ld64(APR_DONE))
        _exit(93);
}

static int apr_short_tail(void *unused)
{
    (void)unused;
    uint32_t id = rl_ld32(rl_orbis_mem(), APR_ID);
    H1("sceAmprCommandBufferConstructor", APR_OBJ);
    H3("sceAmprAprCommandBufferConstructor", APR_OBJ, APR_OBJ + 24, APR_OBJ + 32);
    H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 0x100);
    g_c->r[RL_X64_RSP] = APR_ARG;
    rl_st64(rl_orbis_mem(), APR_ARG, 0);
    H6("sceAmprAprCommandBufferReadFile", APR_OBJ, APR_OBJ + 24, APR_OBJ + 32, id, DATA + 0x1800, 8193);
    H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, APR_DONE, 4, 0, 0, 0);
    rl_orbis_set_stop_hook(apr_no_partial_read);
    H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1);
    return 94;
}

TEST(orbis_ps5_apr_list_rejects_short_tail_before_first_write)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-apr-tailXXXXXX"));
    CHECK(apr_fixture_file(dir.path));
    char path[PATH_MAX + 16], out[4096];
    snprintf(path, sizeof path, "%s/file", dir.path);
    CHECK_EQ(truncate(path, 8192), 0);
    CHECK(apr_fixture(dir.path) != 0);
    CHECK_EQ(in_child(apr_short_tail, NULL, out, sizeof out), 70);
    CHECK(strstr(out, "short read") != NULL);
}

static void apr_no_completion(const char *kind, const char *reason)
{
    (void)kind;
    (void)reason;
    if (rl_ldar(rl_orbis_mem(), APR_DONE, 8) != 0)
        _exit(93);
}

static int apr_rejected_read(void *arg)
{
    unsigned which = *(const unsigned *)arg;
    uint32_t id = rl_ld32(rl_orbis_mem(), APR_ID);
    rl_orbis_set_stop_hook(apr_no_completion);
    H1("sceAmprCommandBufferConstructor", APR_OBJ);
    H3("sceAmprAprCommandBufferConstructor", APR_OBJ, APR_OBJ + 24, APR_OBJ + 32);
    H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 0x100);
    H1("sceAmprCommandBufferReset", APR_OBJ);
    apr_enqueue(which == 1 ? UINT32_MAX : id, which == 2 ? CODE : APR_DST, which ? 0 : 8);
    H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, APR_DONE, 4, 0, 0, 0);
    H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1);
    return 94;
}

TEST(orbis_ps5_apr_chain_refuses_bad_reads_without_completion)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-apr-rejectXXXXXX"));
    CHECK(apr_fixture_file(dir.path));
    CHECK(apr_fixture(dir.path) != 0);
    const char *const reasons[] = { "short read", "unresolved file ID", "destination is not writable" };
    for (unsigned i = 0; i < sizeof reasons / sizeof *reasons; ++i) {
        char out[4096];
        CHECK_EQ(in_child(apr_rejected_read, &i, out, sizeof out), 70);
        CHECK(strstr(out, reasons[i]) != NULL);
    }
}
#endif
