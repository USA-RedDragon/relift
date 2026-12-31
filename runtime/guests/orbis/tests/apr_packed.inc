static const char packed_controls[] =
    "AprPackedWait,AprReadList,AprReadCapacity,sceAmprCommandBufferReset,sceAmprCommandBufferSetBuffer,"
    "sceAmprAprCommandBufferReadFile,sceAmprCommandBufferWaitOnCounter_04_00,sceAmprCommandBufferWriteCounter_04_00,"
    "sceAmprCommandBufferWriteAddress_04_00,sceKernelAprSubmitCommandBuffer,sceKernelAprSubmitCommandBufferAndGetId,"
    "sceKernelAprWaitCommandBuffer";

static bool packed_boot(const char *root, const char *controls)
{
    if (setenv("RELIFT_ORBIS_ASSUME", controls, 1) || !apr_fixture_file(root))
        return false;
    g_c = boot_profile(root, true);
    if (!g_c)
        return false;
    g_c->r[RL_X64_RSP] = APR_ARG;
    const uint64_t p = scratch(), path = p + 16;
    return rl_orbis_write(p, "/app0/", 7) && rl_orbis_write(path, "file", 5) &&
           rl_orbis_write(p + 32, &path, sizeof path) && !H6(apr_resolve_name, p, p + 32, 1, APR_ID, p + 48, p + 56) &&
           rl_ld32(rl_orbis_mem(), APR_ID);
}

static uint64_t packed_wait(uint64_t obj, uint32_t ref)
{
    rl_st64(rl_orbis_mem(), APR_ARG, 0xff);
    rl_st64(rl_orbis_mem(), APR_ARG + 8, 0);
    return H6("sceAmprCommandBufferWaitOnCounter_04_00", obj, 1, 1, ref, 0, 1);
}

static bool packed_inject;
static unsigned packed_calls;
static off_t packed_offsets[6];

static ssize_t packed_observe(size_t size, off_t offset)
{
    if (size != 3 || packed_calls >= 6)
        _exit(84);
    packed_offsets[packed_calls++] = offset;
    if (packed_inject && packed_calls == 3)
        return 0;
    return (ssize_t)size;
}

static uint8_t packed_before[40 + 256 + 40 + 256 + 48];

static void packed_snapshot(uint8_t *out)
{
    uint8_t *mem = rl_orbis_mem();
    memcpy(out, mem + APR_OBJ, 40);
    memcpy(out + 40, mem + APR_BUF, 256);
    memcpy(out + 296, mem + APR_OBJ + 64, 40);
    memcpy(out + 336, mem + DATA + 0x1200, 256);
    memcpy(out + 592, mem + APR_DST, 48);
}

static void packed_unchanged(const char *kind, const char *text)
{
    (void)kind;
    (void)text;
    uint8_t after[sizeof packed_before];
    packed_snapshot(after);
    if (memcmp(after, packed_before, sizeof after))
        _exit(85);
    fprintf(stderr, "packed list unchanged\n");
}

static void packed_guard(void)
{
    packed_snapshot(packed_before);
    rl_orbis_set_stop_hook(packed_unchanged);
}

typedef enum apr_packed_case {
    PACKED_FOUR, PACKED_ONE, PACKED_FULL, PACKED_PLAIN_SIGNAL, PACKED_REBIND,
    PACKED_COPY, PACKED_ALIAS, PACKED_STALE, PACKED_BYTES, PACKED_CURSOR, PACKED_SUBMITTED,
    PACKED_OVERLAP, PACKED_TICKET, PACKED_DRIFT, PACKED_TRAILING, PACKED_PENDING, PACKED_COMPLETE,
    PACKED_SHORT, PACKED_SHORTCUT, PACKED_REPLAY, PACKED_ALIAS_REPLAY, PACKED_EXTENSION, PACKED_DISABLED,
    PACKED_WIDE, PACKED_SESSION, PACKED_BASE, PACKED_SIGNAL, PACKED_SHORT_PLAIN, PACKED_END,
} apr_packed_case;

static void packed_failed(const char *kind, const char *text)
{
    rl_orbis_set_stop_hook(NULL);
    const uint64_t other = APR_OBJ + 64;
    uint8_t *mem = rl_orbis_mem();
    if (strcmp(kind, "orbis-apr") || !strstr(text, "short read") || packed_calls != 3 ||
        memcmp(mem + APR_DST, "abc", 3) || memcmp(mem + APR_DST + 8, "bcd", 3) ||
        rl_ld8(mem, APR_DST + 16) != 0xa5 || rl_ld8(mem, APR_DST + 24) != 0xa5 ||
        H3("sceAmprCommandBufferSetBuffer", other, DATA + 0x1200, 128) ||
        H6("sceAmprCommandBufferWriteCounter_04_00", other, 1, 1, 3, 0, 0) ||
        H2("sceKernelAprSubmitCommandBuffer", other, 1) || packed_calls != 3 || rl_ld8(mem, APR_DST + 40) != 0xa5)
        _exit(86);
    fprintf(stderr, "third short read not retried\n");
}

static int packed_child(void *arg)
{
    const apr_packed_case mode = *(const apr_packed_case *)arg;
    uint8_t *mem = rl_orbis_mem();
    const uint64_t other = APR_OBJ + 64, storage = DATA + 0x1200, ticket = APR_ID + 8;
    const uint32_t file = rl_ld32(mem, APR_ID), n = mode == PACKED_ONE ? 1 : 4;
    const uint32_t cap = mode == PACKED_FULL ? 116 : 256;
    uint64_t obj = APR_OBJ;
    if (H3("sceAmprCommandBufferSetBuffer", obj, APR_BUF, cap) || H1("sceAmprCommandBufferReset", obj))
        return 91;
    if (mode == PACKED_REBIND && (H6("sceAmprCommandBufferWriteCounter_04_00", obj, 2, 1, 3, 0, 0) ||
                                  H3("sceAmprCommandBufferSetBuffer", obj, APR_BUF, cap)))
        return 92;
    memset(mem + APR_DST, 0xa5, 48);
    test_orbis_pread_size = packed_observe;
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t dst = mode == PACKED_OVERLAP && i == 3 ? APR_DST + 2 : APR_DST + i * 8;
        const uint64_t off = mode == PACKED_WIDE && !i ? UINT64_C(1) << 32 : i;
        if (apr_enqueue(file, dst, off))
            return 93;
    }
    const uint32_t used = n * 20 + (mode == PACKED_WIDE ? 4 : 0);
    uint8_t saved[256];
    memcpy(saved, mem + APR_BUF, sizeof saved);
    if (rl_ld32(mem, obj + 4) != used || rl_ld32(mem, obj + 8) != n || packed_calls)
        return 94;
    if (mode == PACKED_COPY || mode == PACKED_ALIAS || mode == PACKED_ALIAS_REPLAY) {
        memcpy(mem + other, mem + obj, 40);
        obj = other;
        if (mode == PACKED_COPY) {
            memcpy(mem + storage, saved, sizeof saved);
            rl_st64(mem, obj + 16, storage);
        }
    }
    if (mode == PACKED_STALE) {
        if (H1("sceAmprCommandBufferReset", obj))
            return 95;
        rl_st32(mem, obj + 4, used);
        rl_st32(mem, obj + 8, n);
    }
    if (mode == PACKED_SESSION)
        rl_orbis_sce_fs_mount(NULL);
    if (mode == PACKED_BASE) {
        uint8_t original[40];
        memcpy(original, mem + obj, sizeof original);
        H1("sceAmprCommandBufferConstructor", obj);
        memcpy(mem + obj, original, sizeof original);
    }
    if (mode == PACKED_EXTENSION)
        H3("sceAmprAprCommandBufferConstructor", obj, obj + 24, obj + 32);
    if (mode == PACKED_BYTES)
        rl_st32(mem, APR_BUF + 16, 1);
    if (mode == PACKED_CURSOR)
        rl_st32(mem, obj + 8, n - 1);
    if (mode == PACKED_SHORTCUT && H3("sceAmprCommandBufferSetBuffer", obj, APR_BUF, cap))
        return 96;
    if (mode == PACKED_SIGNAL && H6("sceAmprCommandBufferWriteAddress_04_00", obj, APR_DONE, 4, 0, 0, 0))
        return 115;
    if (mode == PACKED_SHORT_PLAIN) {
        packed_inject = true;
        if (H2("sceKernelAprSubmitCommandBuffer", obj, 1) != UINT32_C(0x8191203a) || packed_calls != 3 ||
            memcmp(mem + APR_DST, "abc", 3) || memcmp(mem + APR_DST + 8, "bcd", 3) || rl_ld8(mem, APR_DST + 16) != 0xa5)
            return 116;
    }
    if (mode == PACKED_PLAIN_SIGNAL) {
        if (H6("sceAmprCommandBufferWriteAddress_04_00", obj, APR_DONE, 4, 0, 0, 0) || packed_calls ||
            H2("sceKernelAprSubmitCommandBuffer", obj, 1) || packed_calls != n || rl_orbis_ld64(APR_DONE) != 4)
            return 97;
        return 0;
    }
    if (mode == PACKED_SUBMITTED || mode == PACKED_REPLAY) {
        if (H2("sceKernelAprSubmitCommandBuffer", obj, 1) || packed_calls != n || rl_ld8(mem, APR_DST) != 'a')
            return 98;
        memset(mem + APR_DST, 0x5a, 48);
    }
    if (mode == PACKED_DISABLED && setenv("RELIFT_ORBIS_ASSUME", strchr(packed_controls, ',') + 1, 1))
        return 99;
    packed_guard();
    if (mode == PACKED_REPLAY || mode == PACKED_ALIAS_REPLAY || mode == PACKED_SHORT_PLAIN)
        return H2("sceKernelAprSubmitCommandBuffer", obj, 1) ? 100 : 101;
    const uint64_t rc = packed_wait(obj, 0x103);
    if (mode == PACKED_FULL) {
        uint8_t after[sizeof packed_before];
        packed_snapshot(after);
        return rc == UINT32_C(0x80020010) && !memcmp(after, packed_before, sizeof after) && !packed_calls &&
               !H2("sceKernelAprSubmitCommandBuffer", obj, 1) && packed_calls == n ? 0 : 102;
    }
    if (rc || rl_ld32(mem, obj + 4) != used + 40 || rl_ld32(mem, obj + 8) != n + 1 ||
        memcmp(saved, mem + APR_BUF, sizeof saved) || packed_calls)
        return 103;
    if (mode != PACKED_TRAILING && apr_enqueue(file, APR_DST + 40, 5))
        return 104;
    if (mode == PACKED_DRIFT)
        rl_st32(mem, APR_BUF + 16, 1);
    if (packed_calls)
        return 105;
    packed_guard();
    if (mode == PACKED_SHORT) {
        packed_inject = true;
        rl_orbis_set_stop_hook(packed_failed);
    }
    if (H3("sceKernelAprSubmitCommandBufferAndGetId", obj, 1, mode == PACKED_TICKET ? APR_DST : ticket) ||
        !rl_ld32(mem, ticket) || rl_ld8(mem, APR_DST + 40) != 0xa5 || packed_calls != n)
        return 106;
    for (uint32_t i = 0; i < n; ++i) {
        if (packed_offsets[i] != (off_t)i || memcmp(mem + APR_DST + i * 8, &"abcdefgh"[i], 3) ||
            rl_ld8(mem, APR_DST + i * 8 + 3) != 0xa5)
            return 107;
        memset(mem + APR_DST + i * 8, 0x5a, 3);
    }
    if (mode == PACKED_PENDING) {
        packed_guard();
        return H1("sceAmprCommandBufferReset", obj) ? 108 : 109;
    }
    if (H3("sceAmprCommandBufferSetBuffer", other, storage, 128) ||
        H6("sceAmprCommandBufferWriteCounter_04_00", other, 1, 1, 3, 0, 0) ||
        H2("sceKernelAprSubmitCommandBuffer", other, 1) || memcmp(mem + APR_DST + 40, "fgh", 3) ||
        H1("sceKernelAprWaitCommandBuffer", rl_ld32(mem, ticket)) || packed_calls != n + 1 || packed_offsets[n] != 5)
        return 110;
    for (uint32_t i = 0; i < n; ++i)
        if (memcmp(mem + APR_DST + i * 8, "ZZZ", 3))
            return 111;
    if (mode == PACKED_COMPLETE) {
        packed_guard();
        return H2("sceKernelAprSubmitCommandBuffer", obj, 1) ? 112 : 113;
    }
    return H1("sceAmprCommandBufferReset", obj) ? 114 : 0;
}

TEST(orbis_apr_packed_wait_order)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-packedXXXXXX"));
    CHECK(packed_boot(dir.path, packed_controls));
    const char *const reasons[PACKED_END] = {
        [PACKED_COPY] = "packed wait: no producer",
        [PACKED_ALIAS] = "packed wait: aliased storage",
        [PACKED_STALE] = "packed wait: stale cursor",
        [PACKED_BYTES] = "packed wait: changed bytes",
        [PACKED_CURSOR] = "packed wait: changed cursor",
        [PACKED_SUBMITTED] = "packed wait: already submitted",
        [PACKED_OVERLAP] = "packed read destinations overlap",
        [PACKED_TICKET] = "invalid or overlapping command output",
        [PACKED_DRIFT] = "command cursor or backing bytes changed",
        [PACKED_TRAILING] = "trailing counter wait",
        [PACKED_PENDING] = "unsupported attached buffer state",
        [PACKED_COMPLETE] = "no unsubmitted local command list",
        [PACKED_SHORT] = "short read",
        [PACKED_SHORTCUT] = "packed wait: same-buffer shortcut",
        [PACKED_REPLAY] = "packed plain submit: already submitted",
        [PACKED_ALIAS_REPLAY] = "packed plain submit: no producer",
        [PACKED_EXTENSION] = "packed wait: no producer",
        [PACKED_DISABLED] = "packed wait: opt-in removed",
        [PACKED_WIDE] = "short read",
        [PACKED_SESSION] = "packed wait: no producer",
        [PACKED_BASE] = "packed wait: no producer",
        [PACKED_SIGNAL] = "packed wait: signal prefix",
        [PACKED_SHORT_PLAIN] = "packed plain submit: already submitted",
    };
    for (apr_packed_case mode = PACKED_FOUR; mode < PACKED_END; ++mode) {
        char out[4096];
        const int rc = in_child(packed_child, &mode, out, sizeof out);
        if (mode == PACKED_FOUR && rc == 70 && strstr(out, "sceAmprCommandBufferWaitOnCounter_04_00: unsupported command buffer state"))
            fprintf(stderr, "red: recorded packed reads cannot precede WAIT\n");
        if (rc != (reasons[mode] ? 70 : 0) || (reasons[mode] && !strstr(out, reasons[mode])))
            fprintf(stderr, "packed case %u: %s\n", (unsigned)mode, out);
        CHECK_EQ(rc, reasons[mode] ? 70 : 0);
        if (reasons[mode]) {
            CHECK(strstr(out, reasons[mode]));
            CHECK(strstr(out, mode == PACKED_SHORT ? "third short read not retried" : "packed list unchanged"));
        }
    }
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

static _Thread_local apr_read_gate *packed_reset_gate;

static void packed_reset_stop(const char *kind, const char *text)
{
    if (packed_reset_gate && !strcmp(kind, "orbis-apr") &&
        !strcmp(text, "sceAmprCommandBufferReset: unsupported attached buffer state"))
        pthread_exit(packed_reset_gate);
}

static void *packed_reset_worker(void *arg)
{
    packed_reset_gate = arg;
    H1("sceAmprCommandBufferReset", APR_OBJ);
    return NULL;
}

TEST(orbis_apr_packed_submit_reset)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-packraceXXXXXX"));
    CHECK(packed_boot(dir.path, packed_controls));
    const uint32_t id = rl_ld32(rl_orbis_mem(), APR_ID);
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 256), 0);
    CHECK_EQ(apr_enqueue(id, APR_DST, 0), 0);
    CHECK_EQ(packed_wait(APR_OBJ, 0), 0);
    CHECK_EQ(apr_enqueue(id, APR_DST + 8, 5), 0);
    apr_read_gate gate = { .read_rc = UINT64_MAX };
    pthread_t reader, resetter;
    void *stopped = NULL;
    rl_orbis_set_stop_hook(packed_reset_stop);
    CHECK_EQ(pthread_create(&reader, NULL, apr_read_thread, &gate), 0);
    const bool entered = apr_wait_flag(&gate.entered);
    const int spawn = pthread_create(&resetter, NULL, packed_reset_worker, &gate);
    const int joined = spawn ? -1 : pthread_join(resetter, &stopped);
    atomic_store(&gate.release, true);
    const int read_join = pthread_join(reader, NULL);
    rl_orbis_set_stop_hook(NULL);
    CHECK(entered);
    CHECK_EQ(spawn, 0);
    CHECK_EQ(joined, 0);
    CHECK_EQ(read_join, 0);
    CHECK(stopped == &gate);
    CHECK_EQ(gate.read_rc, 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), APR_OBJ + 4), 80);
    CHECK(!memcmp(rl_orbis_mem() + APR_DST, "abc", 3));
    CHECK(!memcmp(rl_orbis_mem() + APR_DST + 8, "fgh", 3));
    CHECK_EQ(H1("sceAmprCommandBufferReset", APR_OBJ), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), APR_OBJ + 4), 0);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

static int packed_legacy_wait(void *arg)
{
    (void)arg;
    packed_guard();
    return packed_wait(APR_OBJ, 0) ? 91 : 92;
}

TEST(orbis_apr_packed_default)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-packoffXXXXXX"));
    CHECK(packed_boot(dir.path, strchr(packed_controls, ',') + 1));
    const uint32_t id = rl_ld32(rl_orbis_mem(), APR_ID);
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 256), 0);
    CHECK_EQ(apr_enqueue(id, APR_DST, 2), 0);
    char out[4096];
    CHECK_EQ(in_child(packed_legacy_wait, NULL, out, sizeof out), 70);
    CHECK(strstr(out, "unsupported command buffer state"));
    CHECK(strstr(out, "packed list unchanged"));
    for (unsigned i = 0; i < 2; ++i) {
        memset(rl_orbis_mem() + APR_DST, 0x5a, 3);
        CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1), 0);
        CHECK(!memcmp(rl_orbis_mem() + APR_DST, "cde", 3));
    }
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

typedef enum apr_reuse_phase { REUSE_FINISHED, REUSE_PLAIN, REUSE_PENDING, REUSE_RUNNING } apr_reuse_phase;
typedef enum apr_reuse_area { REUSE_OBJECT, REUSE_BUFFER, REUSE_READ, REUSE_SIGNAL } apr_reuse_area;
typedef struct apr_reuse_request {
    apr_reuse_phase phase;
    apr_reuse_area area;
} apr_reuse_request;

static uint64_t packed_read_at(uint64_t obj, uint64_t dst)
{
    uint8_t *mem = rl_orbis_mem();
    rl_st64(mem, APR_ARG, 3);
    return H6("sceAmprAprCommandBufferReadFile", obj, obj + 24, obj + 32, rl_ld32(mem, APR_ID), dst, 3);
}

static apr_read_gate *packed_active;
static pthread_t packed_worker;

static void packed_busy_stop(const char *kind, const char *text)
{
    packed_unchanged(kind, text);
    if (packed_active) {
        atomic_store(&packed_active->release, true);
        if (pthread_join(packed_worker, NULL) || packed_active->read_rc)
            _exit(87);
    }
}

static int packed_reuse(void *arg)
{
    const apr_reuse_request *request = arg;
    const apr_reuse_phase phase = request->phase;
    const apr_reuse_area area = request->area;
    const uint64_t tail = APR_BUF + 160;
    const uint64_t obj = area == REUSE_OBJECT ? tail : APR_OBJ + 64;
    const uint64_t buf = area == REUSE_BUFFER ? tail : DATA + 0x1200;
    const uint64_t dst = area == REUSE_READ ? tail : APR_DST + 16;
    uint8_t *mem = rl_orbis_mem();
    if (H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 256) || packed_read_at(APR_OBJ, APR_DST))
        return 90;
    if (phase != REUSE_PLAIN && (packed_wait(APR_OBJ, phase == REUSE_PENDING) || packed_read_at(APR_OBJ, APR_DST + 8)))
        return 91;
    apr_read_gate active = { .read_rc = UINT64_MAX };
    if (phase == REUSE_RUNNING) {
        if (pthread_create(&packed_worker, NULL, apr_read_thread, &active) || !apr_wait_flag(&active.entered))
            return 92;
        packed_active = &active;
    } else if (H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1)) {
        return 93;
    }
    if (area == REUSE_OBJECT || area == REUSE_BUFFER) {
        packed_snapshot(packed_before);
        rl_orbis_set_stop_hook(packed_busy_stop);
    }
    if (area == REUSE_OBJECT)
        H1("sceAmprCommandBufferConstructor", obj);
    if (H3("sceAmprCommandBufferSetBuffer", obj, buf, 64) || packed_read_at(obj, dst))
        return 94;
    if (area == REUSE_SIGNAL && H6("sceAmprCommandBufferWriteAddress_04_00", obj, tail, 4, 0, 0, 0))
        return 95;
    packed_snapshot(packed_before);
    rl_orbis_set_stop_hook(packed_busy_stop);
    if (H2("sceKernelAprSubmitCommandBuffer", obj, 1) || memcmp(mem + dst, "def", 3) ||
        (area == REUSE_SIGNAL && rl_orbis_ld64(tail) != 4))
        return 96;
    if (phase == REUSE_RUNNING || phase == REUSE_PENDING)
        return 97;
    fprintf(stderr, "idle storage reclaimed\n");
    packed_guard();
    return packed_wait(APR_OBJ, 0) ? 98 : 99;
}

TEST(orbis_apr_packed_reuse)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-packreuseXXXXXX"));
    CHECK(packed_boot(dir.path, packed_controls));
    for (apr_reuse_phase phase = REUSE_FINISHED; phase <= REUSE_RUNNING; ++phase) {
        for (apr_reuse_area area = REUSE_OBJECT; area <= REUSE_SIGNAL; ++area) {
            apr_reuse_request request = {phase, area};
            char out[4096];
            const int rc = in_child(packed_reuse, &request, out, sizeof out);
            const bool busy = phase == REUSE_PENDING || phase == REUSE_RUNNING;
            const char *reason = busy ? (area == REUSE_OBJECT ? "invalid or busy command storage" :
                                  area == REUSE_BUFFER ? "busy or overlapping packed storage" : "invalid or overlapping command output") :
                                 area == REUSE_OBJECT || area == REUSE_BUFFER ? "packed wait: aliased storage" : "packed wait: no producer";
            if (phase == REUSE_FINISHED && area == REUSE_OBJECT && rc == 70 && strstr(out, "invalid or busy command storage"))
                fprintf(stderr, "red: idle storage still blocked by finished list\n");
            if (rc != 70 || !strstr(out, reason))
                fprintf(stderr, "packed reuse phase %u area %u: %s\n", (unsigned)phase, (unsigned)area, out);
            CHECK_EQ(rc, 70);
            CHECK(strstr(out, reason));
            CHECK(strstr(out, "packed list unchanged"));
            CHECK((strstr(out, "idle storage reclaimed") != NULL) == !busy);
        }
    }
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

static int packed_pressure(void *arg)
{
    const unsigned which = *(unsigned *)arg;
    const uint64_t base = 0x10000000;
    if (rl_orbis_map_fixed(base, 0x84000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE))
        return 91;
    for (unsigned i = 0; i < 1025; ++i) {
        const uint64_t obj = base + 512 * i;
        if (H3("sceAmprCommandBufferSetBuffer", obj, obj + 256, 256))
            return 92;
        if (which != 2 && (packed_read_at(obj, APR_DST) || H2("sceKernelAprSubmitCommandBuffer", obj, 1) ||
                           memcmp(rl_orbis_mem() + APR_DST, "def", 3)))
            return 93;
    }
    memset(rl_orbis_mem() + APR_DST, 0x5a, 3);
    packed_guard();
    return H2("sceKernelAprSubmitCommandBuffer", base + 512 * which, 1) ? 94 : 95;
}

TEST(orbis_apr_packed_owner_pressure)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-packslotsXXXXXX"));
    CHECK(packed_boot(dir.path, packed_controls));
    const char *const reasons[] = { "packed plain submit: no producer", "packed plain submit: already submitted", "packed owner table full" };
    for (unsigned i = 0; i < 3; ++i) {
        char out[4096];
        CHECK_EQ(in_child(packed_pressure, &i, out, sizeof out), 70);
        CHECK(strstr(out, reasons[i]));
        if (i != 2)
            CHECK(strstr(out, "packed list unchanged"));
    }
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

enum { LARGE_OBJ = 0x10000000, LARGE_BUF = LARGE_OBJ + 0x10000, LARGE_DST = LARGE_OBJ + 0x100000 };

static bool packed_large_fill(uint64_t obj, uint64_t buf, uint64_t dst, uint32_t n, uint32_t cap)
{
    H1("sceAmprCommandBufferConstructor", obj);
    if (H3("sceAmprCommandBufferSetBuffer", obj, buf, cap) || H1("sceAmprCommandBufferReset", obj))
        return false;
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t rc = packed_read_at(obj, dst + 8 * i);
        if (rc) {
            fprintf(stderr, "red: read %u of %u refused with %#llx\n", i + 1, n, (unsigned long long)rc);
            return false;
        }
    }
    return rl_ld32(rl_orbis_mem(), obj + 4) == 20 * n && rl_ld32(rl_orbis_mem(), obj + 8) == n;
}

static bool packed_large_done(uint64_t dst, uint32_t n)
{
    uint8_t *mem = rl_orbis_mem();
    for (uint32_t i = 0; i < n; ++i) {
        if (memcmp(mem + dst + 8 * i, "def", 3) || rl_ld8(mem, dst + 8 * i + 3))
            return false;
        memset(mem + dst + 8 * i, 0, 3);
    }
    return true;
}

static bool packed_large_boot(const char *root, const char *controls)
{
    return packed_boot(root, controls) &&
           !rl_orbis_map_fixed(LARGE_OBJ, 0x200000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE);
}

TEST(orbis_apr_packed_large_lists)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-packlargeXXXXXX"));
    CHECK(packed_large_boot(dir.path, packed_controls));
    const uint32_t sizes[] = { 1024, 1025, 4000 };
    for (unsigned i = 0; i < 3; ++i) {
        const uint32_t n = sizes[i];
        CHECK(packed_large_fill(LARGE_OBJ, LARGE_BUF, LARGE_DST, n, 20 * n));
        CHECK_EQ(packed_read_at(LARGE_OBJ, LARGE_DST + 8 * n), 0x80020010u);
        CHECK_EQ(rl_ld32(rl_orbis_mem(), LARGE_OBJ + 8), n);
        CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", LARGE_OBJ, 1), 0);
        CHECK(packed_large_done(LARGE_DST, n));
    }
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

TEST(orbis_apr_packed_large_wait)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-packlwaitXXXXXX"));
    CHECK(packed_large_boot(dir.path, packed_controls));
    const uint64_t second = LARGE_OBJ + 64, second_buf = LARGE_BUF + 0x40000, second_dst = LARGE_DST + 0x80000;
    const uint64_t writer = LARGE_OBJ + 128, ticket = APR_ID + 8;
    const uint32_t n = 4000;
    for (uint32_t round = 1; round <= 2; ++round) {
        CHECK(packed_large_fill(LARGE_OBJ, LARGE_BUF, LARGE_DST, n, 20 * n + 60));
        CHECK(packed_large_fill(second, second_buf, second_dst, 1025, 20 * 1025));
        CHECK_EQ(packed_wait(LARGE_OBJ, round), 0);
        CHECK_EQ(packed_read_at(LARGE_OBJ, LARGE_DST + 8 * n), 0);
        CHECK_EQ(packed_read_at(LARGE_OBJ, LARGE_DST + 8 * n + 8), 0x80020010u);
        CHECK_EQ(H3("sceKernelAprSubmitCommandBufferAndGetId", LARGE_OBJ, 1, ticket), 0);
        CHECK(packed_large_done(LARGE_DST, n));
        CHECK_EQ(rl_ld8(rl_orbis_mem(), LARGE_DST + 8 * n), 0);
        CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", second, 1), 0);
        CHECK(packed_large_done(second_dst, 1025));
        H1("sceAmprCommandBufferConstructor", writer);
        CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", writer, LARGE_OBJ + 0x1000, 128), 0);
        CHECK_EQ(H6("sceAmprCommandBufferWriteCounter_04_00", writer, 1, 1, round, 0, 0), 0);
        CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", writer, 1), 0);
        CHECK(packed_large_done(LARGE_DST + 8 * n, 1));
        CHECK_EQ(H1("sceKernelAprWaitCommandBuffer", rl_ld32(rl_orbis_mem(), ticket)), 0);
        CHECK_EQ(H1("sceAmprCommandBufferReset", LARGE_OBJ), 0);
        CHECK_EQ(H1("sceAmprCommandBufferReset", second), 0);
        CHECK_EQ(H1("sceAmprCommandBufferReset", writer), 0);
    }
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

static int packed_large_overlap(void *arg)
{
    (void)arg;
    if (!packed_large_fill(LARGE_OBJ, LARGE_BUF, LARGE_DST, 1500, 20 * 1500 + 40) ||
        packed_read_at(LARGE_OBJ, LARGE_DST + 2))
        return 91;
    packed_guard();
    return H2("sceKernelAprSubmitCommandBuffer", LARGE_OBJ, 1) ? 92 : 93;
}

TEST(orbis_apr_packed_large_overlap)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-packlapXXXXXX"));
    CHECK(packed_large_boot(dir.path, packed_controls));
    char out[4096];
    CHECK_EQ(in_child(packed_large_overlap, NULL, out, sizeof out), 70);
    CHECK(strstr(out, "packed read destinations overlap"));
    CHECK(strstr(out, "packed list unchanged"));
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

enum { PACKED_PREFIX = 3999 * 20, PACKED_ROOM = 4000 * 20 };
static uint64_t packed_checked;
static unsigned packed_chunks;

static void packed_check_begin(uint64_t addr, uint64_t len, int content)
{
    if (content == RL_VM_KEEP && addr >= LARGE_BUF && addr < LARGE_BUF + PACKED_PREFIX) {
        if (addr != LARGE_BUF + packed_checked)
            packed_checked = UINT32_MAX;
        packed_checked += len;
        ++packed_chunks;
    }
}

static void packed_check_end(void) {}

TEST(orbis_apr_packed_single_pass)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-packscanXXXXXX"));
    CHECK(packed_large_boot(dir.path, packed_controls));
    CHECK(packed_large_fill(LARGE_OBJ, LARGE_BUF, LARGE_DST, 3999, PACKED_ROOM));
    rl_vm *vm = rl_orbis_vm();
    static const rl_vm_change_hook check = { packed_check_begin, packed_check_end };
    CHECK(!__atomic_load_n(&vm->change_hook, __ATOMIC_ACQUIRE));
    packed_checked = packed_chunks = 0;
    __atomic_store_n(&vm->change_hook, &check, __ATOMIC_RELEASE);
    const uint64_t rc = packed_read_at(LARGE_OBJ, LARGE_DST + 8 * 3999);
    __atomic_store_n(&vm->change_hook, NULL, __ATOMIC_RELEASE);
    CHECK_EQ(rc, 0);
    if (packed_chunks > 2)
        fprintf(stderr, "red: packed prefix read in %u chunks\n", packed_chunks);
    CHECK_EQ(packed_chunks, 2);
    CHECK_EQ(packed_checked, PACKED_PREFIX);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), LARGE_OBJ + 4), PACKED_ROOM);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), LARGE_OBJ + 8), 4000);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

static uint8_t packed_append_object[40], packed_append_bytes[PACKED_ROOM + 20];

static void packed_append_stop(const char *kind, const char *text)
{
    (void)text;
    uint8_t *mem = rl_orbis_mem();
    if (strcmp(kind, "orbis-apr") || memcmp(packed_append_object, mem + LARGE_OBJ, sizeof packed_append_object) ||
        memcmp(packed_append_bytes, mem + LARGE_BUF, sizeof packed_append_bytes) || rl_ld64(mem, LARGE_DST))
        _exit(86);
    fprintf(stderr, "packed append unchanged\n");
}

typedef enum packed_edit {
    EDIT_FIRST, EDIT_MIDDLE, EDIT_BOUNDARY, EDIT_FULL, EDIT_ZERO, EDIT_MOVE, EDIT_REUSE, EDIT_RECLAIM
} packed_edit;

static int packed_edit_append(void *arg)
{
    const packed_edit mode = *(packed_edit *)arg;
    uint8_t *mem = rl_orbis_mem();
    const uint64_t moved = LARGE_BUF + 0x40000;
    switch (mode) {
    case EDIT_FIRST: mem[LARGE_BUF] ^= 1; break;
    case EDIT_MIDDLE: mem[LARGE_BUF + 40016] ^= 1; break;
    case EDIT_BOUNDARY: mem[LARGE_BUF + 65536] ^= 1; break;
    case EDIT_FULL:
        if (packed_read_at(LARGE_OBJ, LARGE_DST + 8 * 3999))
            return 91;
        mem[LARGE_BUF + 65535] ^= 1;
        break;
    case EDIT_ZERO:
        rl_st32(mem, LARGE_OBJ + 4, 0);
        rl_st32(mem, LARGE_OBJ + 8, 0);
        break;
    case EDIT_MOVE:
        memcpy(mem + moved, mem + LARGE_BUF, PACKED_ROOM);
        rl_st64(mem, LARGE_OBJ + 16, moved);
        break;
    case EDIT_REUSE: memset(mem + LARGE_BUF + 16384, 0, 16384); break;
    case EDIT_RECLAIM:
        if (H3("sceAmprCommandBufferSetBuffer", LARGE_OBJ + 64, LARGE_BUF, PACKED_ROOM))
            return 92;
        break;
    }
    memcpy(packed_append_object, mem + LARGE_OBJ, sizeof packed_append_object);
    memcpy(packed_append_bytes, mem + LARGE_BUF, sizeof packed_append_bytes);
    rl_orbis_set_stop_hook(packed_append_stop);
    return packed_read_at(LARGE_OBJ, LARGE_DST + 8 * 4000) ? 93 : 94;
}

TEST(orbis_apr_packed_append_drift)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-packeditXXXXXX"));
    CHECK(packed_large_boot(dir.path, packed_controls));
    CHECK(packed_large_fill(LARGE_OBJ, LARGE_BUF, LARGE_DST, 3999, PACKED_ROOM));
    for (packed_edit mode = EDIT_FIRST; mode <= EDIT_RECLAIM; ++mode) {
        char out[4096];
        const int rc = in_child(packed_edit_append, &mode, out, sizeof out);
        const char *reason = mode == EDIT_MOVE || mode == EDIT_ZERO ? "invalid APR object storage" :
                             mode == EDIT_RECLAIM ? "packed builder: missing or changed attachment" :
                             "packed builder: changed cursor or bytes";
        if (rc != 70 || !strstr(out, reason))
            fprintf(stderr, "append drift %u: %s\n", (unsigned)mode, out);
        CHECK_EQ(rc, 70);
        CHECK(strstr(out, "packed append unchanged"));
        CHECK(strstr(out, reason));
    }
    CHECK_EQ(H1("sceAmprCommandBufferReset", LARGE_OBJ), 0);
    CHECK_EQ(packed_read_at(LARGE_OBJ, LARGE_DST + 8), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), LARGE_OBJ + 4), 20);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), LARGE_OBJ + 8), 1);
    CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", LARGE_OBJ, 1), 0);
    CHECK_EQ(rl_ld64(rl_orbis_mem(), LARGE_DST), 0);
    CHECK(packed_large_done(LARGE_DST + 8, 1));
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

static _Thread_local apr_read_gate *packed_dispatch;

static void packed_stack_begin(uint64_t addr, uint64_t len, int content)
{
    if (packed_dispatch && addr == APR_ARG && len == 8 && content == RL_VM_KEEP) {
        atomic_store(&packed_dispatch->entered, true);
        const uint64_t limit = rl_clock_ns() + UINT64_C(8000000000);
        while (!atomic_load(&packed_dispatch->release) && rl_clock_ns() < limit)
            sched_yield();
    }
}

static void packed_dispatch_stop(const char *kind, const char *text)
{
    if (packed_dispatch && !strcmp(kind, "orbis-apr") &&
        !strcmp(text, "sceAmprAprCommandBufferReadFile: packed builder: missing or changed attachment"))
        pthread_exit(packed_dispatch);
}

static void *packed_dispatch_thread(void *arg)
{
    packed_dispatch = arg;
    packed_dispatch->read_rc = packed_read_at(APR_OBJ, APR_DST + 8);
    return NULL;
}

TEST(orbis_apr_packed_dispatch_reset)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-packdispatchXXXXXX"));
    CHECK(packed_boot(dir.path, packed_controls));
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 256), 0);
    CHECK_EQ(packed_read_at(APR_OBJ, APR_DST), 0);
    const uint32_t id = rl_ld32(rl_orbis_mem(), APR_ID);
    const uint64_t p = scratch(), path = p + 16;
    CHECK(rl_orbis_write(p, "/app0/", 7));
    CHECK(rl_orbis_write(path, "file", 5));
    CHECK(rl_orbis_write(p + 32, &path, sizeof path));
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", strchr(packed_controls, ',') + 1, 1), 0);
    packed_snapshot(packed_before);
    apr_read_gate gate = { .read_rc = UINT64_MAX };
    rl_vm *vm = rl_orbis_vm();
    static const rl_vm_change_hook hook = { packed_stack_begin, packed_check_end };
    CHECK(!__atomic_load_n(&vm->change_hook, __ATOMIC_ACQUIRE));
    __atomic_store_n(&vm->change_hook, &hook, __ATOMIC_RELEASE);
    rl_orbis_set_stop_hook(packed_dispatch_stop);
    pthread_t thread;
    const int spawn = pthread_create(&thread, NULL, packed_dispatch_thread, &gate);
    const bool entered = !spawn && apr_wait_flag(&gate.entered);
    bool rebound = false;
    if (entered) {
        rl_orbis_sce_fs_mount(dir.path);
        rebound = !H6(apr_resolve_name, p, p + 32, 1, APR_ID, p + 48, p + 56) && rl_ld32(rl_orbis_mem(), APR_ID) == id;
    }
    atomic_store(&gate.release, true);
    void *stopped = NULL;
    const int joined = spawn ? -1 : pthread_join(thread, &stopped);
    rl_orbis_set_stop_hook(NULL);
    __atomic_store_n(&vm->change_hook, NULL, __ATOMIC_RELEASE);
    CHECK(entered && rebound);
    CHECK_EQ(joined, 0);
    if (!stopped && !gate.read_rc)
        fprintf(stderr, "red: recorded read appended after legacy remount\n");
    CHECK(stopped == &gate);
    uint8_t after[sizeof packed_before];
    packed_snapshot(after);
    CHECK(!memcmp(after, packed_before, sizeof after));
    CHECK_EQ(packed_read_at(APR_OBJ, APR_DST + 8), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), APR_OBJ + 4), 40);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), APR_OBJ + 8), 2);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}
