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

#ifdef __linux__
extern _Thread_local ssize_t (*test_orbis_pread_size)(size_t, off_t);

static _Thread_local struct {
    const char *path;
    uint64_t protect;
    unsigned calls;
    bool early, failed, interrupted, resumed;
} apr_probe;

static const off_t sparse_boundary = INT64_C(1) << 32;

static int sparse_open(const char *root)
{
    char path[PATH_MAX + 16];
    snprintf(path, sizeof path, "%s/file", root);
    int h = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (h < 0)
        return -1;
    if (pwrite(h, "low", 3, 0) != 3 || pwrite(h, "high", 4, sparse_boundary) != 4) {
        close(h);
        return -1;
    }
    return h;
}

static _Thread_local struct {
    int fd, peer;
    bool preserved;
} sparse_map;

static ssize_t sparse_interleave(size_t n, off_t offset)
{
    test_orbis_pread_size = NULL;
    char bytes[3];
    sparse_map.preserved = offset == sparse_boundary &&
        read(sparse_map.peer, bytes, sizeof bytes) == 3 && !memcmp(bytes, "low", 3) &&
        rl_orbis_fd_close(sparse_map.fd) == 0;
    return (ssize_t)n;
}

TEST(orbis_sparse_map_keeps_cursor)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-mapXXXXXX"));
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    const int h = sparse_open(dir.path);
    CHECK(h >= 0);
    sparse_map.peer = dup(h);
    CHECK(sparse_map.peer >= 0);
    sparse_map.fd = rl_orbis_fd_install(h, false, NULL, NULL);
    CHECK(sparse_map.fd >= 0);
    sparse_map.preserved = false;
    uint64_t addr = 0;
    test_orbis_pread_size = sparse_interleave;
    const int rc = rl_orbis_mmap(0, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ, RL_ORBIS_MAP_PRIVATE,
                                 sparse_map.fd, sparse_boundary, &addr);
    test_orbis_pread_size = NULL;
    CHECK(sparse_map.preserved);
    CHECK_EQ(rc, 0);
    CHECK_EQ(lseek(sparse_map.peer, 0, SEEK_CUR), 3);
    CHECK_EQ(close(sparse_map.peer), 0);
    char data[8];
    CHECK(rl_orbis_read(addr, data, sizeof data));
    CHECK(!memcmp(data, "high\0\0\0", sizeof data));
    CHECK_EQ(rl_orbis_munmap(addr, RL_ORBIS_PAGE), 0);
}

static ssize_t sparse_fail_tail(size_t n, off_t offset)
{
    if (offset == sparse_boundary && n >= 2)
        return 2;
    errno = EIO;
    return -1;
}

TEST(orbis_sparse_map_rejects_partial_error)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-mapXXXXXX"));
    g_c = boot(dir.path);
    CHECK(g_c != NULL);
    const int h = sparse_open(dir.path);
    CHECK(h >= 0);
    const int fd = rl_orbis_fd_install(h, false, NULL, NULL);
    CHECK(fd >= 0);
    uint64_t addr = 0;
    test_orbis_pread_size = sparse_fail_tail;
    const int rc = rl_orbis_mmap(0, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ, RL_ORBIS_MAP_PRIVATE,
                                 fd, sparse_boundary, &addr);
    test_orbis_pread_size = NULL;
    CHECK(rc == RL_ORBIS_EIO);
    CHECK_EQ(addr, 0);
    CHECK_EQ(rl_orbis_mmap(0, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ, RL_ORBIS_MAP_PRIVATE,
                           fd, sparse_boundary, &addr), 0);
    CHECK_EQ(rl_ld8(rl_orbis_mem(), addr + 3), 'h');
    CHECK_EQ(rl_ld8(rl_orbis_mem(), addr + 4), 0);
    CHECK_EQ(rl_orbis_munmap(addr, RL_ORBIS_PAGE), 0);
    CHECK_EQ(rl_orbis_fd_close(fd), 0);
}

TEST(orbis_sparse_apr_packed_direct)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-wideXXXXXX"));
    const int h = sparse_open(dir.path);
    CHECK(h >= 0);
    CHECK_EQ(close(h), 0);
    const uint32_t id = apr_fixture(dir.path);
    CHECK(id != 0);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "AprReadList,sceKernelAprGetFileStat", 1), 0);
    const uint64_t p = scratch(), size = (uint64_t)sparse_boundary + 4;
    const uint64_t entries[] = { p + 16, p + 16 };
    CHECK(rl_orbis_write(p, "/app0/", sizeof "/app0/"));
    CHECK(rl_orbis_write(p + 16, "file", sizeof "file"));
    CHECK(rl_orbis_write(p + 32, entries, sizeof entries));
    CHECK_EQ(H6(apr_resolve_name, p, p + 32, 2, p + 48, p + 56, p + 72), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), p + 48), id);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), p + 52), id);
    CHECK_EQ(rl_orbis_ld64(p + 56), size);
    CHECK_EQ(rl_orbis_ld64(p + 64), size);
    CHECK_EQ(H2("sceKernelAprGetFileStat", id, APR_DST), 0);
    CHECK_EQ(rl_orbis_ld64(APR_DST + 72), size);
    const uint32_t page = RL_ORBIS_PAGE, rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    const uint64_t span = 128 * 1024, bytes = span + page;
    CHECK_EQ(rl_orbis_direct_allocate(0, bytes, bytes, page, RL_ORBIS_DIRECT_CACHED_SHARED, APR_ID + 8), 0);
    CHECK_EQ(rl_orbis_direct_map(APR_ID + 16, bytes, rw, 0, 0, page), 0);
    CHECK_EQ(rl_orbis_direct_map(APR_ID + 24, page, rw, 0, span, page), 0);
    const uint64_t dst = rl_orbis_ld64(APR_ID + 16), alias = rl_orbis_ld64(APR_ID + 24);
    rl_st64(rl_orbis_mem(), alias, UINT64_MAX);
    H1("sceAmprCommandBufferConstructor", APR_OBJ);
    H3("sceAmprAprCommandBufferConstructor", APR_OBJ, APR_OBJ + 24, APR_OBJ + 32);
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 256), 0);
    const uint64_t old = g_c->r[RL_X64_RSP];
    g_c->r[RL_X64_RSP] = APR_ARG;
    rl_st64(rl_orbis_mem(), APR_ARG, (uint64_t)sparse_boundary - span);
    CHECK_EQ(H6("sceAmprAprCommandBufferReadFile", APR_OBJ, APR_OBJ + 24, APR_OBJ + 32, id, dst + 1, span + 1), 0);
    g_c->r[RL_X64_RSP] = old;
    CHECK_EQ(apr_enqueue(id, dst + span + 2, sparse_boundary + 1), 0);
    CHECK_EQ(H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, APR_DONE, 4, 0, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(alias), UINT64_MAX);
    CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1), 0);
    CHECK_EQ(rl_ldar(rl_orbis_mem(), APR_DONE, 8), 4);
    char tail[6];
    CHECK(rl_orbis_read(alias, tail, sizeof tail));
    CHECK(!memcmp(tail, "\0high\xff", sizeof tail));
    CHECK_EQ(rl_orbis_munmap(alias, page), 0);
    CHECK_EQ(rl_orbis_munmap(dst, bytes), 0);
    CHECK_EQ(rl_orbis_direct_release(0, bytes), 0);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

static ssize_t apr_stream_observe(size_t n, off_t offset)
{
    if (rl_ldar(rl_orbis_mem(), APR_DONE, 8))
        apr_probe.early = true;
    if (++apr_probe.calls == 1) {
        if (apr_probe.path)
            apr_probe.failed = truncate(apr_probe.path, 8195) != 0;
        else if (apr_probe.protect)
            apr_probe.failed = rl_orbis_protect(apr_probe.protect, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ) != 0;
        else
            return 12000;
    } else if (offset == 12000) {
        if (!apr_probe.interrupted) {
            apr_probe.interrupted = true;
            errno = EINTR;
            return -1;
        }
        apr_probe.resumed = true;
    }
    return (ssize_t)n;
}

TEST(orbis_ps5_apr_stream_batched_prefix)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-apr-prefixXXXXXX"));
    char path[PATH_MAX + 16];
    snprintf(path, sizeof path, "%s/file", dir.path);
    enum { span = 512 * 1024 + 5 };
    const uint64_t dst = 0x10000000;
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fseek(f, 8191, SEEK_SET), 0);
    CHECK_EQ(fputc(31, f), 31);
    CHECK_EQ(fseek(f, span - 1, SEEK_SET), 0);
    CHECK_EQ(fputc('e', f), 'e');
    CHECK_EQ(fclose(f), 0);
    const uint32_t id = apr_fixture(dir.path);
    CHECK(id != 0);
    CHECK_EQ(rl_orbis_map_fixed(dst, span - 5 + RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_st64(rl_orbis_mem(), dst + 8192, UINT64_MAX);
    rl_st64(rl_orbis_mem(), dst + span - 1, UINT64_MAX);
    rl_stlr(rl_orbis_mem(), APR_DONE, 8, 0);
    apr_probe.path = path;
    test_orbis_pread_size = apr_stream_observe;
    const char *error = rl_orbis_apr_read_file(id, dst, span, 0);
    test_orbis_pread_size = NULL;
    CHECK(!apr_probe.failed && !apr_probe.early);
    CHECK(error && !strcmp(error, "short read"));
    CHECK_EQ(rl_ld8(rl_orbis_mem(), dst + 8191), 31);
    CHECK_EQ(rl_orbis_ld64(dst + 8192), UINT64_MAX);
    f = fopen(path, "r+b");
    CHECK(f != NULL);
    CHECK_EQ(fseek(f, 11999, SEEK_SET), 0);
    CHECK_EQ(fwrite("AB", 1, 2, f), 2);
    CHECK_EQ(fseek(f, span - 3, SEEK_SET), 0);
    CHECK_EQ(fwrite("cde", 1, 3, f), 3);
    CHECK_EQ(fclose(f), 0);
    const uint64_t edge = dst + RL_ORBIS_PAGE;
    rl_st64(rl_orbis_mem(), edge - 8, UINT64_MAX);
    rl_st64(rl_orbis_mem(), edge, UINT64_MAX);
    memset(&apr_probe, 0, sizeof apr_probe);
    apr_probe.protect = edge;
    test_orbis_pread_size = apr_stream_observe;
    error = rl_orbis_apr_read_file(id, dst, span, 0);
    test_orbis_pread_size = NULL;
    CHECK(!apr_probe.failed && !apr_probe.early);
    CHECK(error && !strcmp(error, "destination is not writable"));
    CHECK_EQ(rl_orbis_ld64(edge - 8), 0);
    CHECK_EQ(rl_orbis_ld64(edge), UINT64_MAX);
    CHECK_EQ(rl_orbis_protect(edge, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    apr_stream_list(APR_OBJ, id, dst, span);
    CHECK_EQ(rl_ldar(rl_orbis_mem(), APR_DONE, 8), 0);
    rl_stlr(rl_orbis_mem(), APR_DONE + 8, 8, 0);
    CHECK_EQ(H6("scePthreadCreate", APR_ARG + 8, 0, CODE + 0x2d0, dst + span - 3, 0, 0), 0);
    for (unsigned i = 0; i < 10000 && !rl_ldar(rl_orbis_mem(), APR_DONE + 8, 8); ++i)
        rl_sleep_ns(10000);
    bool ready = rl_ldar(rl_orbis_mem(), APR_DONE + 8, 8) == 1;
    memset(&apr_probe, 0, sizeof apr_probe);
    test_orbis_pread_size = apr_stream_observe;
    const uint64_t result = H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1);
    test_orbis_pread_size = NULL;
    CHECK_EQ(H2("pthread_join", rl_orbis_ld64(APR_ARG + 8), APR_ARG + 16), 0);
    CHECK(ready);
    CHECK_EQ(rl_orbis_ld64(APR_ARG + 16), 0);
    CHECK_EQ(rl_ld8(rl_orbis_mem(), dst + 11999), 'A');
    CHECK_EQ(rl_ld8(rl_orbis_mem(), dst + 12000), 'B');
    CHECK(!apr_probe.early);
    CHECK_EQ(result, 0);
    CHECK_EQ(rl_ldar(rl_orbis_mem(), APR_DONE, 8), 4);
    CHECK_EQ(rl_orbis_ld64(dst + 8192), 0);
    CHECK_EQ(rl_orbis_ld64(dst + span - 1), UINT64_C(0xffffffffffffff65));
    CHECK(apr_probe.interrupted && apr_probe.resumed);
    CHECK(apr_probe.calls <= 11);
}
#endif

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

#ifdef __linux__
static _Thread_local atomic_bool *apr_wait_entered;

int __real_pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *lock);
int __wrap_pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *lock);

int __wrap_pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *lock)
{
    if (apr_wait_entered)
        atomic_store(apr_wait_entered, true);
    if (ticket_caller)
        return ticket_wait(cond, lock);
    return __real_pthread_cond_wait(cond, lock);
}

typedef struct apr_counter_waiter {
    uint32_t ticket;
    atomic_bool entered, done;
    uint64_t rc;
} apr_counter_waiter;

static void *apr_counter_wait_main(void *arg)
{
    apr_counter_waiter *w = arg;
    apr_wait_entered = &w->entered;
    w->rc = H1("sceKernelAprWaitCommandBuffer", w->ticket);
    atomic_store(&w->done, true);
    return NULL;
}

static void apr_counter_release_waiter(uint32_t ticket, uint64_t writer)
{
    alarm(10);
    apr_counter_waiter waiter = { .ticket = ticket, .rc = UINT64_MAX };
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, apr_counter_wait_main, &waiter), 0);
    const uint64_t limit = rl_clock_ns() + UINT64_C(1000000000);
    while (!atomic_load(&waiter.entered) && !atomic_load(&waiter.done) && rl_clock_ns() < limit)
        sched_yield();
    const bool parked = atomic_load(&waiter.entered) && !atomic_load(&waiter.done);
    const uint64_t rc = H2("sceKernelAprSubmitCommandBuffer", writer, 1);
    CHECK_EQ(pthread_join(worker, NULL), 0);
    CHECK(parked);
    CHECK_EQ(rc, 0);
    CHECK_EQ(waiter.rc, 0);
    CHECK_EQ(H1("sceKernelAprWaitCommandBuffer", ticket), 0);
    alarm(0);
}

TEST(orbis_ps5_apr_counter_submit_wait)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-apr-counterXXXXXX"));
    CHECK(apr_fixture_file(dir.path));
    g_c = boot_profile(dir.path, true);
    CHECK(g_c);
    const uint64_t p = scratch(), path = p + 16;
    CHECK(rl_orbis_write(p, "/app0/", 7));
    CHECK(rl_orbis_write(path, "file", 5));
    CHECK(rl_orbis_write(p + 32, &path, sizeof path));
    CHECK_EQ(H6(apr_resolve_name, p, p + 32, 1, APR_ID, p + 48, p + 56), 0);
    const uint32_t file = rl_ld32(rl_orbis_mem(), APR_ID);
    CHECK(file);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME",
                    "sceAmprCommandBufferGetBufferBaseAddress,sceAmprCommandBufferWriteCounter_04_00,"
                    "sceAmprCommandBufferWaitOnCounter_04_00,sceAmprAprCommandBufferReadFile,"
                    "sceAmprCommandBufferWriteAddress_04_00,sceAmprCommandBufferReset,"
                    "sceKernelAprSubmitCommandBuffer,sceKernelAprSubmitCommandBufferAndGetResult,"
                    "sceKernelAprSubmitCommandBufferAndGetId,sceKernelAprWaitCommandBuffer", 1), 0);
    const uint64_t writer = APR_OBJ + 64, writer_buf = DATA + 0x1200, result = APR_ID + 8, ticket = APR_ID + 16;
    const uint64_t signal = APR_DONE + 8, old_sp = g_c->r[RL_X64_RSP];
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 256), 0);
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", writer, writer_buf, 128), 0);
    CHECK_EQ(H1("sceAmprCommandBufferGetBufferBaseAddress", APR_OBJ), APR_BUF);
    g_c->r[RL_X64_RSP] = APR_ARG;
    rl_st64(rl_orbis_mem(), APR_ARG, 0xff);
    rl_st64(rl_orbis_mem(), APR_ARG + 8, 0);
    rl_st64(rl_orbis_mem(), APR_DST, UINT64_MAX);
    rl_st64(rl_orbis_mem(), signal, UINT64_MAX);
    rl_st64(rl_orbis_mem(), result, UINT64_MAX);
    rl_st64(rl_orbis_mem(), ticket, UINT64_MAX);
    CHECK_EQ(H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 1, 1, 0x103, 0, 1), 0);
    CHECK_EQ(apr_enqueue(file, APR_DST, 1), 0);
    CHECK_EQ(H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, signal, 9, 0, 0, 0), 0);
    CHECK_EQ(H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 2, 1, 7, 0, 0), 0);
    CHECK_EQ(apr_enqueue(file, APR_DST + 3, 4), 0);
    CHECK_EQ(H6("sceKernelAprSubmitCommandBufferAndGetResult", APR_OBJ, 1, result, ticket, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(result), UINT64_C(0xffffffff00000000));
    CHECK_EQ(rl_orbis_ld64(ticket), UINT64_C(0xffffffff00000001));
    CHECK_EQ(rl_orbis_ld64(APR_DST), UINT64_MAX);
    CHECK_EQ(rl_orbis_ld64(signal), UINT64_MAX);
    CHECK_EQ(H6("sceAmprCommandBufferWriteCounter_04_00", writer, 1, 1, 3, 0, 0), 0);
    CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", writer, 1), 0);
    CHECK_EQ(rl_orbis_ld64(APR_DST), UINT64_C(0xffffffffff646362));
    CHECK_EQ(rl_ldar(rl_orbis_mem(), signal, 8), 9);
    CHECK(rl_orbis_write(APR_DST, "XYZ", 3));
    rl_stlr(rl_orbis_mem(), signal, 8, 11);
    CHECK_EQ(H1("sceAmprCommandBufferReset", writer), 0);
    CHECK_EQ(H6("sceAmprCommandBufferWriteCounter_04_00", writer, 2, 1, 7, 0, 0), 0);
    apr_counter_release_waiter(rl_ld32(rl_orbis_mem(), ticket), writer);
    CHECK_EQ(rl_orbis_ld64(APR_DST), UINT64_C(0xffff6766655a5958));
    CHECK_EQ(rl_orbis_ld64(signal), 11);

    CHECK_EQ(H1("sceAmprCommandBufferReset", APR_OBJ), 0);
    CHECK_EQ(H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 2, 1, 7, 0, 0), 0);
    CHECK_EQ(H3("sceKernelAprSubmitCommandBufferAndGetId", APR_OBJ, 1, ticket), 0);
    CHECK_EQ(rl_orbis_ld64(ticket), UINT64_C(0xffffffff00000004));
    CHECK_EQ(H1("sceKernelAprWaitCommandBuffer", 4), 0);

    CHECK_EQ(H1("sceAmprCommandBufferReset", APR_OBJ), 0);
    CHECK_EQ(H1("sceAmprCommandBufferReset", writer), 0);
    CHECK_EQ(H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 3, 1, 11, 0, 0), 0);
    CHECK_EQ(H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, signal, 19, 0, 0, 0), 0);
    CHECK_EQ(H3("sceKernelAprSubmitCommandBufferAndGetId", APR_OBJ, 1, ticket), 0);
    CHECK_EQ(rl_orbis_ld64(ticket), UINT64_C(0xffffffff00000005));
    CHECK_EQ(rl_orbis_ld64(signal), 11);
    CHECK_EQ(H6("sceAmprCommandBufferWriteCounter_04_00", writer, 3, 1, 11, 0, 0), 0);
    apr_counter_release_waiter(rl_ld32(rl_orbis_mem(), ticket), writer);
    CHECK_EQ(rl_orbis_ld64(signal), 19);
    g_c->r[RL_X64_RSP] = old_sp;
    unsetenv("RELIFT_ORBIS_ASSUME");
}

extern _Thread_local void (*test_orbis_before_pread)(void *);
extern _Thread_local void *test_orbis_before_pread_arg;

typedef struct apr_read_gate {
    atomic_bool entered, release, finished_store;
    uint64_t read_rc, store_rc;
} apr_read_gate;

static bool apr_wait_flag(atomic_bool *flag)
{
    const uint64_t limit = rl_clock_ns() + UINT64_C(2000000000);
    while (!atomic_load(flag) && rl_clock_ns() < limit)
        sched_yield();
    return atomic_load(flag);
}

static void apr_pause_pread(void *arg)
{
    apr_read_gate *gate = arg;
    test_orbis_before_pread = NULL;
    atomic_store(&gate->entered, true);
    const uint64_t limit = rl_clock_ns() + UINT64_C(8000000000);
    while (!atomic_load(&gate->release) && rl_clock_ns() < limit)
        sched_yield();
}

static void *apr_read_thread(void *arg)
{
    apr_read_gate *gate = arg;
    test_orbis_before_pread = apr_pause_pread;
    test_orbis_before_pread_arg = gate;
    gate->read_rc = H3("sceKernelAprSubmitCommandBufferAndGetId", APR_OBJ, 1, APR_ID + 16);
    return NULL;
}

static void *apr_store_thread(void *arg)
{
    apr_read_gate *gate = arg;
    const uint64_t obj = APR_OBJ + 64;
    gate->store_rc = H6("sceAmprCommandBufferWriteCounter_04_00", obj, 6, 1, 1, 0, 0);
    if (!gate->store_rc)
        gate->store_rc = H3("sceKernelAprSubmitCommandBufferAndGetId", obj, 1, APR_ID + 24);
    atomic_store(&gate->finished_store, true);
    return NULL;
}

static void apr_prepare_read_workers(const char *root, bool *ready)
{
    CHECK(apr_fixture_file(root));
    g_c = boot_profile(root, true);
    CHECK(g_c);
    const uint64_t p = scratch(), path = p + 16;
    CHECK(rl_orbis_write(p, "/app0/", 7));
    CHECK(rl_orbis_write(path, "file", 5));
    CHECK(rl_orbis_write(p + 32, &path, sizeof path));
    CHECK_EQ(H6(apr_resolve_name, p, p + 32, 1, APR_ID, p + 48, p + 56), 0);
    const uint32_t file = rl_ld32(rl_orbis_mem(), APR_ID);
    CHECK(file);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME",
                    "sceAmprCommandBufferWriteCounter_04_00,sceAmprCommandBufferWaitOnCounter_04_00,"
                    "sceAmprCommandBufferWriteAddress_04_00,sceAmprAprCommandBufferReadFile,"
                    "sceKernelAprSubmitCommandBufferAndGetId,sceKernelAprWaitCommandBuffer", 1), 0);
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 256), 0);
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ + 64, DATA + 0x1200, 128), 0);
    const uint64_t old_sp = g_c->r[RL_X64_RSP];
    g_c->r[RL_X64_RSP] = APR_ARG;
    rl_st64(rl_orbis_mem(), APR_ARG, 0);
    rl_st64(rl_orbis_mem(), APR_ARG + 8, 0);
    CHECK_EQ(H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 5, 1, 0, 0, 0), 0);
    CHECK_EQ(apr_enqueue(file, APR_DST, 2), 0);
    rl_st64(rl_orbis_mem(), APR_DST, UINT64_MAX);
    g_c->r[RL_X64_RSP] = old_sp;
    *ready = true;
}

static _Thread_local apr_read_gate *apr_failed_reader;

static ssize_t apr_inject_eof(size_t size, off_t offset)
{
    if (size != 3 || offset != 2)
        return (ssize_t)size;
    test_orbis_pread_size = NULL;
    return 0;
}

static void apr_hold_failed_reader(const char *kind, const char *text)
{
    if (apr_failed_reader && !test_orbis_pread_size && !strcmp(kind, "orbis-apr") &&
        !strcmp(text, "sceKernelAprSubmitCommandBufferAndGetId: short read")) {
        apr_pause_pread(apr_failed_reader);
        if (atomic_load(&apr_failed_reader->finished_store))
            pthread_exit(apr_failed_reader);
    }
}

static void *apr_short_reader(void *arg)
{
    apr_failed_reader = arg;
    test_orbis_pread_size = apr_inject_eof;
    apr_failed_reader->read_rc = H3("sceKernelAprSubmitCommandBufferAndGetId", APR_OBJ, 1, APR_ID + 16);
    return NULL;
}

static void apr_note_retry(void *arg)
{
    bool *retried = arg;
    *retried = true;
}

typedef struct apr_retry_probe {
    apr_read_gate gate;
    bool retried;
} apr_retry_probe;

static void *apr_retry_writer(void *arg)
{
    apr_retry_probe *probe = arg;
    test_orbis_before_pread = apr_note_retry;
    test_orbis_before_pread_arg = &probe->retried;
    return apr_store_thread(&probe->gate);
}

TEST(orbis_ps5_apr_failed_read_is_not_retried)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-apr-failXXXXXX"));
    bool ready = false;
    apr_prepare_read_workers(dir.path, &ready);
    CHECK(ready);
    rl_st64(rl_orbis_mem(), APR_DONE, UINT64_MAX);
    CHECK_EQ(H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, APR_DONE, 9, 0, 0, 0), 0);
    apr_retry_probe probe = { .gate = { .read_rc = UINT64_MAX, .store_rc = UINT64_MAX } };
    pthread_t reader, writer;
    void *stopped = NULL;
    rl_orbis_set_stop_hook(apr_hold_failed_reader);
    CHECK_EQ(pthread_create(&reader, NULL, apr_short_reader, &probe.gate), 0);
    const bool reached = apr_wait_flag(&probe.gate.entered);
    const int spawn = pthread_create(&writer, NULL, apr_retry_writer, &probe);
    const int joined = !spawn ? pthread_join(writer, NULL) : -1;
    atomic_store(&probe.gate.release, true);
    const int read_join = pthread_join(reader, &stopped);
    rl_orbis_set_stop_hook(NULL);
    CHECK(reached);
    CHECK_EQ(spawn, 0);
    CHECK_EQ(joined, 0);
    CHECK_EQ(read_join, 0);
    CHECK(stopped == &probe.gate);
    CHECK_EQ(probe.gate.store_rc, 0);
    CHECK_EQ(H1("sceKernelAprWaitCommandBuffer", rl_ld32(rl_orbis_mem(), APR_ID + 24)), 0);
    CHECK(!probe.retried);
    CHECK_EQ(rl_orbis_ld64(APR_DST), UINT64_MAX);
    CHECK_EQ(rl_orbis_ld64(APR_DONE), UINT64_MAX);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

TEST(orbis_ps5_apr_read_does_not_hold_command_lock)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-apr-read-lockXXXXXX"));
    bool ready = false;
    apr_prepare_read_workers(dir.path, &ready);
    CHECK(ready);
    apr_read_gate gate = { .read_rc = UINT64_MAX, .store_rc = UINT64_MAX };
    pthread_t reader, writer;
    CHECK_EQ(pthread_create(&reader, NULL, apr_read_thread, &gate), 0);
    const bool reached = apr_wait_flag(&gate.entered);
    const int spawn = pthread_create(&writer, NULL, apr_store_thread, &gate);
    const bool independent = !spawn && apr_wait_flag(&gate.finished_store);
    const uint64_t before = rl_orbis_ld64(APR_DST);
    atomic_store(&gate.release, true);
    const int read_join = pthread_join(reader, NULL);
    const int store_join = !spawn ? pthread_join(writer, NULL) : -1;
    CHECK_EQ(spawn, 0);
    CHECK_EQ(read_join, 0);
    CHECK_EQ(store_join, 0);
    CHECK(reached);
    CHECK(independent);
    CHECK_EQ(before, UINT64_MAX);
    CHECK_EQ(gate.read_rc, 0);
    CHECK_EQ(gate.store_rc, 0);
    CHECK_EQ(H1("sceKernelAprWaitCommandBuffer", rl_ld32(rl_orbis_mem(), APR_ID + 16)), 0);
    CHECK_EQ(H1("sceKernelAprWaitCommandBuffer", rl_ld32(rl_orbis_mem(), APR_ID + 24)), 0);
    CHECK_EQ(rl_orbis_ld64(APR_DST), UINT64_C(0xffffffffff656463));
    unsetenv("RELIFT_ORBIS_ASSUME");
}
#endif

#ifndef _WIN32
static int apr_long_append(void *arg)
{
    const unsigned mode = *(const unsigned *)arg;
    if (!mode && unsetenv("RELIFT_ORBIS_ASSUME"))
        return 91;
    if (mode == 1)
        rl_st32(rl_orbis_mem(), APR_OBJ + 4, 4096);
    if (mode == 2)
        rl_st32(rl_orbis_mem(), APR_BUF + 4096, 0);
    return (int)H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, DATA + 0x3010, 3, 0, 0, 0);
}

TEST(orbis_callgap_long_writes)
{
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAmprCommandBufferSetBuffer,sceAmprCommandBufferWriteAddress_04_00,"
                    "sceKernelAprSubmitCommandBuffer", 1), 0);
    g_c = boot_profile(NULL, true);
    CHECK(g_c);
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 8192), 0);
    const uint64_t dst = DATA + 0x3000;
    for (unsigned i = 0; i < 511; ++i)
        CHECK_EQ(H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, dst, 1, 0, 0, 0), 0);
    CHECK_EQ(H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, dst, 0x10000000, 0, 0, 0), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), APR_OBJ + 4), 4100);
    char out[4096];
    unsigned valid = 3;
    CHECK_EQ(in_child(apr_long_append, &valid, out, sizeof out), 0);
    const char *const reasons[] = { "write cursor", "wide length", "wide value" };
    for (unsigned i = 0; i < 3; ++i) {
        CHECK_EQ(in_child(apr_long_append, &i, out, sizeof out), 70);
        CHECK(strstr(out, reasons[i]) != NULL);
    }
    CHECK_EQ(apr_long_append(&valid), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), APR_OBJ + 4), 4108);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), APR_OBJ + 8), 513);
    CHECK_EQ(rl_orbis_ld64(dst), 0);
    CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1), 0);
    CHECK_EQ(rl_orbis_ld64(dst), 0x10000000);
    CHECK_EQ(rl_orbis_ld64(DATA + 0x3010), 3);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

enum apr_prt_case {
    PRT_BEFORE, PRT_NONE, PRT_REMOVED, PRT_DEVICE, PRT_NOT_SUBMITTED, PRT_OVERLAP,
    PRT_COUNTER, PRT_LATE, PRT_READY_THEN_REMOVED, PRT_READONLY, PRT_OBJECT, PRT_RESULT, PRT_TICKET,
    PRT_RESERVED, PRT_HOLE, PRT_PARTIAL, PRT_AFTER_READ
};

static int apr_prt_order_child(void *arg)
{
    alarm(15);
    const enum apr_prt_case mode = *(const enum apr_prt_case *)arg;
    const uint64_t dst = RL_AMM_START, obj = APR_OBJ + 64, buf = DATA + 0x1200;
    const uint32_t file = rl_ld32(rl_orbis_mem(), APR_ID);
    const rl_prt_op map = { dst, RL_ORBIS_PAGE, 0, 0 };
    const rl_prt_op unmap = { dst, RL_ORBIS_PAGE, RL_PRT_UNMAP, 0 };
    if (rl_orbis_amm_give(32 * RL_ORBIS_PAGE, RL_ORBIS_PAGE, RL_ORBIS_PAGE, APR_DONE) || !rl_orbis_prt_apply(&map, 1))
        return 91;
    const bool delayed = mode == PRT_LATE || mode == PRT_READY_THEN_REMOVED;
    if (mode != PRT_NONE && mode != PRT_AFTER_READ) {
        const uint32_t rights = mode == PRT_DEVICE ? RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE :
                                                   RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
        if (H3("sceAmprCommandBufferSetBuffer", obj, buf, 256) ||
            H6("sceAmprAmmCommandBufferAllocatePaForPrt", obj, dst, RL_ORBIS_PAGE, RL_ORBIS_DIRECT_CACHED_SHARED, rights, 0))
            return 92;
    }
    if (mode == PRT_COUNTER && (H6("sceAmprCommandBufferWaitOnCounter_04_00", obj, 2, 1, 1, 0, 0) ||
                                H3("sceAmprAmmSubmitCommandBuffer", buf, 80, 0) ||
                                H6("sceAmprCommandBufferWriteCounter_04_00", APR_OBJ, 2, 1, 1, 0, 0)))
        return 93;
    if (mode == PRT_DEVICE && H3("sceAmprAmmSubmitCommandBuffer", buf, 40, 0))
        return 94;
    uint64_t target = dst;
    switch (mode) {
    case PRT_OVERLAP: target = APR_BUF + 128; break;
    case PRT_OBJECT: target = APR_OBJ + 32; break;
    case PRT_RESULT:
    case PRT_TICKET: target = APR_DST; break;
    case PRT_READONLY: target = CODE; break;
    case PRT_RESERVED: target = dst + RL_ORBIS_PAGE; break;
    case PRT_HOLE:
        target = RL_AMM_START / 2;
        if (rl_vm_query(rl_orbis_vm(), target).tag)
            return 105;
        break;
    case PRT_PARTIAL: target = dst + RL_ORBIS_PAGE - 1; break;
    default: break;
    }
    if (H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 1, 1, delayed, 0, 0) || apr_enqueue(file, target, 2))
        return 95;
    if (mode == PRT_RESULT || mode == PRT_TICKET)
        return (int)H6("sceKernelAprSubmitCommandBufferAndGetResult", APR_OBJ, 1,
                       mode == PRT_RESULT ? target : APR_DONE, mode == PRT_TICKET ? target : APR_DONE, 0, 0);
    if (mode == PRT_DEVICE || target != dst || rl_orbis_guest_accessible(dst, 3, RL_VM_W))
        return 96;
    if (mode == PRT_AFTER_READ && H6("sceAmprAmmCommandBufferAllocatePaForPrt", APR_OBJ, dst, RL_ORBIS_PAGE,
                                    RL_ORBIS_DIRECT_CACHED_SHARED, 3, 0))
        return 97;
    if (mode == PRT_LATE && H6("sceAmprCommandBufferWriteCounter_04_00", obj, 1, 1, 1, 0, 0))
        return 98;
    if (mode == PRT_BEFORE || mode == PRT_REMOVED || mode == PRT_READY_THEN_REMOVED) {
        uint8_t before[4];
        if (H3("sceAmprAmmSubmitCommandBuffer", buf, 40, 0) || !rl_orbis_read(dst, before, sizeof before) ||
            memcmp(before, "\0\0\0\0", sizeof before))
            return 99;
    }
    if (mode == PRT_REMOVED && !rl_orbis_prt_apply(&unmap, 1))
        return 100;
    if (mode == PRT_LATE) {
#ifdef __linux__
        if (H3("sceKernelAprSubmitCommandBufferAndGetId", APR_OBJ, 1, APR_DONE) || rl_orbis_guest_accessible(dst, 3, RL_VM_W))
            return 101;
        apr_counter_waiter waiter = { .ticket = rl_ld32(rl_orbis_mem(), APR_DONE), .rc = UINT64_MAX };
        pthread_t worker;
        if (pthread_create(&worker, NULL, apr_counter_wait_main, &waiter))
            return 102;
        const bool parked = apr_wait_flag(&waiter.entered) && !atomic_load(&waiter.done);
        const uint64_t release_rc = H3("sceAmprAmmSubmitCommandBuffer", buf, 64, 0);
        if (pthread_join(worker, NULL) || !parked || release_rc || waiter.rc || !atomic_load(&waiter.done) ||
            H1("sceKernelAprWaitCommandBuffer", waiter.ticket))
            return 106;
#else
        if (H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1) || H3("sceAmprAmmSubmitCommandBuffer", buf, 64, 0))
            return 107;
#endif
    } else if (H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1)) {
        return 108;
    }
    if (mode == PRT_READY_THEN_REMOVED) {
        const uint64_t release = obj + 64;
        if (!rl_orbis_prt_apply(&unmap, 1) || H3("sceAmprCommandBufferSetBuffer", release, buf + 256, 256) ||
            H6("sceAmprCommandBufferWriteCounter_04_00", release, 1, 1, 1, 0, 0) ||
            H2("sceKernelAprSubmitCommandBuffer", release, 1))
            return 103;
    }
    uint8_t bytes[4];
    return !rl_orbis_read(dst, bytes, sizeof bytes) || memcmp(bytes, "cde", sizeof bytes) ? 104 : 0;
}

TEST(orbis_local_apr_prt_order)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-wait-spanXXXXXX"));
    CHECK(apr_fixture_file(dir.path));
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAmprAmmGetVirtualAddressRanges,AprWaitRead,"
                    "sceAmprCommandBufferWaitOnCounter_04_00,sceAmprAprCommandBufferReadFile,"
                    "sceAmprAmmCommandBufferAllocatePaForPrt,sceAmprAmmSubmitCommandBuffer,"
                    "sceKernelAprSubmitCommandBufferAndGetId,sceKernelAprSubmitCommandBufferAndGetResult,"
                    "sceKernelAprWaitCommandBuffer,sceAmprCommandBufferWriteCounter_04_00,sceKernelAprSubmitCommandBuffer", 1), 0);
    g_c = boot_profile(dir.path, true);
    CHECK(g_c);
    CHECK_EQ(rl_orbis_vm()->size, RL_AMM_END);
    const uint64_t p = scratch(), path = p + 16;
    CHECK(rl_orbis_write(p, "/app0/", 7));
    CHECK(rl_orbis_write(path, "file", 5));
    CHECK(rl_orbis_write(p + 32, &path, sizeof path));
    CHECK_EQ(H6(apr_resolve_name, p, p + 32, 1, APR_ID, p + 48, p + 56), 0);
    CHECK(rl_ld32(rl_orbis_mem(), APR_ID));
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 256), 0);
    g_c->r[RL_X64_RSP] = APR_ARG;
    rl_st64(rl_orbis_mem(), APR_ARG, 0);
    rl_st64(rl_orbis_mem(), APR_ARG + 8, 0);
    char out[4096];
    for (enum apr_prt_case mode = PRT_BEFORE; mode <= PRT_AFTER_READ; ++mode) {
        const int rc = in_child(apr_prt_order_child, &mode, out, sizeof out);
        if (mode == PRT_BEFORE && rc == 70 && strstr(out, "AprWaitRead: invalid or overlapping command output"))
            fprintf(stderr, "red: PRT rejected before commit submission\n");
        if (mode == PRT_BEFORE || mode == PRT_COUNTER || mode == PRT_LATE) {
            CHECK_EQ(rc, 0);
        } else {
            CHECK_EQ(rc, 70);
            const char *why = mode == PRT_RESULT || mode == PRT_TICKET ? "sceKernelAprSubmitCommandBufferAndGetResult: invalid or overlapping command output" :
                              mode == PRT_DEVICE || mode == PRT_OVERLAP || (mode >= PRT_READONLY && mode <= PRT_PARTIAL) ? "AprWaitRead: invalid or overlapping command output" :
                              mode == PRT_AFTER_READ ? "unsupported command sequence" : "APR read destination still unbacked at execution";
            CHECK(strstr(out, why) != NULL);
        }
    }
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

static void amm_mixed_stop(const char *kind, const char *text)
{
    if (strcmp(kind, "orbis-ampr") || !strstr(text, "ordered AMM mapping failed") ||
        !rl_orbis_guest_accessible(RL_AMM_START, 8, RL_VM_W) || rl_orbis_ld64(APR_DST) != 7 ||
        rl_orbis_ld64(APR_DST + 8) != 0 || rl_orbis_ld64(APR_DST + 16) != 0 ||
        rl_orbis_ld64(APR_DONE) != 99 || rl_orbis_ld64(APR_ID))
        _exit(98);
}

#ifdef __linux__
static void *amm_mixed_wait(void *arg)
{
    apr_counter_waiter *w = arg;
    apr_wait_entered = &w->entered;
    w->rc = H1("sceAmprAmmWaitCommandBufferCompletion", w->ticket);
    atomic_store(&w->done, true);
    return NULL;
}
#endif

static int amm_mixed_child(void *arg)
{
    alarm(15);
    const int mode = *(const int *)arg;
    const uint64_t obj = APR_OBJ + 64, buf = DATA + 0x1200, dst = RL_AMM_START;
    if (rl_orbis_amm_give(32 * RL_ORBIS_PAGE, RL_ORBIS_PAGE, RL_ORBIS_PAGE, APR_DONE) ||
        H3("sceAmprCommandBufferSetBuffer", obj, buf, 512) ||
        H3("sceAmprAmmCommandBufferMapAsPrt", obj, dst, RL_ORBIS_PAGE) ||
        H6("sceAmprCommandBufferWriteCounter_04_00", obj, 2, 1, 7, 0, 0) ||
        H6("sceAmprAmmCommandBufferAllocatePaForPrt", obj, dst, RL_ORBIS_PAGE, RL_ORBIS_DIRECT_CACHED_SHARED, 3, 0) ||
        H6("sceAmprCommandBufferWriteAddressFromCounter_04_00", obj, APR_DST, 2, 0, 0, 0) ||
        H3("sceAmprCommandBufferWriteAddressOnCompletion", obj, APR_DST + 8, 17))
        return 91;
    if (mode == 1) {
        if (H6("sceAmprAmmCommandBufferAllocatePaForPrt", obj, dst, RL_ORBIS_PAGE, RL_ORBIS_DIRECT_CACHED_SHARED, 3, 0))
            return 92;
        rl_orbis_set_stop_hook(amm_mixed_stop);
    } else if (H6("sceAmprCommandBufferWaitOnCounter_04_00", obj, 3, 1, 1, 0, 0)) {
        return 93;
    }
    if (H6("sceAmprCommandBufferWriteAddressFromCounter_04_00", obj, mode == 2 ? APR_DST : APR_DST + 16, 2, 0, 0, 0) ||
        H3("sceAmprAmmCommandBufferUnmapToPrt", obj, dst, RL_ORBIS_PAGE))
        return 94;
    rl_st64(rl_orbis_mem(), APR_DONE, 99);
    const uint32_t used = rl_ld32(rl_orbis_mem(), obj + 4);
    if (H6("sceAmprAmmSubmitCommandBuffer2", buf, used, 0, APR_DONE, APR_ID, 0) || mode ||
        !rl_orbis_guest_accessible(dst, 8, RL_VM_W) || rl_orbis_ld64(APR_DST) != 7 ||
        rl_orbis_ld64(APR_DST + 8) || rl_orbis_ld64(APR_DST + 16) || rl_orbis_ld64(APR_DONE) != 99)
        return 95;
    const uint32_t ticket = rl_ld32(rl_orbis_mem(), APR_ID);
    if (!ticket || H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 256) ||
        H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 2, 1, 7, 0, 0) ||
        H6("sceAmprCommandBufferWriteCounter_04_00", APR_OBJ, 2, 1, 11, 0, 0) ||
        H6("sceAmprCommandBufferWriteCounter_04_00", APR_OBJ, 3, 1, 1, 0, 0))
        return 96;
#ifdef __linux__
    apr_counter_waiter w = { .ticket = ticket, .rc = UINT64_MAX };
    pthread_t worker;
    if (pthread_create(&worker, NULL, amm_mixed_wait, &w) || !apr_wait_flag(&w.entered) || atomic_load(&w.done))
        return 97;
#endif
    if (H3("sceAmprAmmSubmitCommandBuffer", APR_BUF, 88, 0))
        return 99;
#ifdef __linux__
    if (pthread_join(worker, NULL) || w.rc || !atomic_load(&w.done))
        return 100;
#endif
    return H1("sceAmprAmmWaitCommandBufferCompletion", ticket) || !rl_orbis_apr_uncommitted_prt(dst, 8) ||
           rl_orbis_ld64(APR_DST) != 7 || rl_orbis_ld64(APR_DST + 8) != 17 ||
           rl_orbis_ld64(APR_DST + 16) != 11 || rl_orbis_ld64(APR_DONE) != 0 ? 101 : 0;
}

TEST(orbis_local_amm_mixed_order)
{
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAmprAmmGetVirtualAddressRanges,sceAmprAmmCommandBufferMapAsPrt,"
                    "sceAmprAmmCommandBufferAllocatePaForPrt,sceAmprAmmCommandBufferUnmapToPrt,"
                    "sceAmprCommandBufferWriteAddressFromCounter_04_00,sceAmprCommandBufferWriteAddressOnCompletion,"
                    "sceAmprCommandBufferWaitOnCounter_04_00,sceAmprCommandBufferWriteCounter_04_00,"
                    "sceAmprAmmSubmitCommandBuffer,sceAmprAmmSubmitCommandBuffer2,sceAmprAmmWaitCommandBufferCompletion", 1), 0);
    g_c = boot_profile(NULL, true);
    CHECK(g_c);
    CHECK_EQ(rl_orbis_vm()->size, RL_AMM_END);
    g_c->r[RL_X64_RSP] = APR_ARG;
    rl_st64(rl_orbis_mem(), APR_ARG, 0);
    rl_st64(rl_orbis_mem(), APR_ARG + 8, 0);
    for (unsigned i = 0; i < 3; ++i)
        rl_st64(rl_orbis_mem(), APR_DST + 8 * i, 0);
    rl_st64(rl_orbis_mem(), APR_ID, 0);
    char out[4096];
    for (int mode = 0; mode < 3; ++mode) {
        const int rc = in_child(amm_mixed_child, &mode, out, sizeof out);
        if (!mode && rc == 70 && strstr(out, "AMM mappings must precede nonmapping commands"))
            fprintf(stderr, "red: interleaved AMM command rejected\n");
        CHECK_EQ(rc, mode ? 70 : 0);
        if (mode)
            CHECK(strstr(out, mode == 1 ? "ordered AMM mapping failed" : "invalid command completion output") != NULL);
    }
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

typedef enum apr_rebind_mode {
    REBIND_COMPLETE, REBIND_IDLE, REBIND_PENDING, REBIND_CHANGED, REBIND_DISABLED, REBIND_WAIT_NOP,
} apr_rebind_mode;

typedef struct apr_rebind_case {
    bool pair;
    apr_rebind_mode mode;
} apr_rebind_case;

static int apr_rebind_child(void *arg)
{
    const apr_rebind_case *request = arg;
    const apr_rebind_mode mode = request->mode;
    const bool pair = request->pair;
    const uint32_t cap = pair ? 128 : 256;
    uint8_t *mem = rl_orbis_mem();
    if (pair && setenv("RELIFT_ORBIS_ASSUME", "AprReadCapacity,sceAmprCommandBufferNop,sceAmprCommandBufferSetBuffer,sceAmprCommandBufferReset,"
                       "sceAmprCommandBufferWriteCounter_04_00,sceAmprCommandBufferWaitOnCounter_04_00,"
                       "sceKernelAprSubmitCommandBuffer", 1))
        return 91;
    if (H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, cap) ||
        apr_enqueue(rl_ld32(mem, APR_ID), APR_DST, 0) ||
        (pair && H6("sceAmprCommandBufferWriteAddress_04_00", APR_OBJ, APR_DONE, 4, 0, 0, 0)))
        return 92;
    if (H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, cap) ||
        rl_ld32(mem, APR_OBJ + 4) != (pair ? 48u : 20u) || rl_ld32(mem, APR_OBJ + 8) != (pair ? 2u : 1u))
        return 93;
    uint8_t saved[64];
    memcpy(saved, mem + APR_BUF, sizeof saved);
    if (H1("sceAmprCommandBufferReset", APR_OBJ) || rl_ld32(mem, APR_OBJ + 4) || rl_ld32(mem, APR_OBJ + 8))
        return 94;
    g_c->r[RL_X64_RSP] = APR_ARG;
    rl_st64(mem, APR_ARG, 0);
    rl_st64(mem, APR_ARG + 8, 0);
    if (mode == REBIND_WAIT_NOP) {
        if (H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 1, 1, 8, 0, 0) ||
            H2("sceAmprCommandBufferNop", APR_OBJ, 2))
            return 95;
    } else {
        if (H6("sceAmprCommandBufferWriteCounter_04_00", APR_OBJ, 1, 1, 7, 0, 0))
            return 95;
        if (mode == REBIND_PENDING) {
            if (H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 1, 1, 8, 0, 0))
                return 95;
        } else if (pair && H6("sceAmprCommandBufferWriteCounter_04_00", APR_OBJ, 2, 1, 8, 0, 0)) {
            return 95;
        }
    }
    if ((mode != REBIND_IDLE && H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1)) ||
        rl_ld32(mem, APR_OBJ + 4) != (mode == REBIND_PENDING ? 64u : pair ? 48u : 24u) ||
        rl_ld32(mem, APR_OBJ + 8) != (pair || mode == REBIND_PENDING ? 2u : 1u) ||
        memcmp(mem + APR_BUF, saved, sizeof saved))
        return 96;
    if (mode == REBIND_CHANGED)
        rl_st32(mem, APR_BUF + 4, ~rl_ld32(mem, APR_BUF + 4));
    if (mode == REBIND_DISABLED && setenv("RELIFT_ORBIS_ASSUME", "AprReadList,AprReadCapacity", 1))
        return 97;
    if (H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, cap))
        return 98;
    if (mode != REBIND_IDLE && mode != REBIND_COMPLETE)
        return 99;
    const uint32_t expected = mode == REBIND_IDLE ? 0 : 7;
    if (H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 1, 1, expected, 0, 0) ||
        rl_ld32(mem, APR_OBJ + 4) != 40 || rl_ld32(mem, APR_OBJ + 8) != 1 ||
        memcmp(mem + APR_BUF, saved, sizeof saved) || H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1))
        return 100;
    return H1("sceAmprCommandBufferReset", APR_OBJ) ? 101 : 0;
}

TEST(orbis_local_apr_rebind_stale_records)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-rebindXXXXXX"));
    CHECK(apr_fixture_file(dir.path));
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAmprAmmGetVirtualAddressRanges,AprReadList,sceAmprCommandBufferSetBuffer,"
                    "sceAmprCommandBufferReset,sceAmprCommandBufferWriteCounter_04_00,"
                    "sceAmprCommandBufferWaitOnCounter_04_00,sceKernelAprSubmitCommandBuffer", 1), 0);
    g_c = boot_profile(dir.path, true);
    CHECK(g_c);
    CHECK_EQ(rl_orbis_vm()->size, RL_AMM_END);
    const uint64_t p = scratch(), path = p + 16;
    CHECK(rl_orbis_write(p, "/app0/", 7));
    CHECK(rl_orbis_write(path, "file", 5));
    CHECK(rl_orbis_write(p + 32, &path, sizeof path));
    CHECK_EQ(H6(apr_resolve_name, p, p + 32, 1, APR_ID, p + 48, p + 56), 0);
    CHECK(rl_ld32(rl_orbis_mem(), APR_ID));
    apr_rebind_case cases[] = {
        {false, REBIND_COMPLETE}, {true, REBIND_COMPLETE}, {false, REBIND_IDLE}, {true, REBIND_IDLE},
        {false, REBIND_PENDING}, {true, REBIND_PENDING}, {true, REBIND_WAIT_NOP},
        {false, REBIND_CHANGED}, {true, REBIND_CHANGED}, {false, REBIND_DISABLED}, {true, REBIND_DISABLED},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        char out[4096];
        const bool refuse = cases[i].mode != REBIND_IDLE && cases[i].mode != REBIND_COMPLETE;
        const int rc = in_child(apr_rebind_child, cases + i, out, sizeof out);
        if (!i && rc == 70 && strstr(out, "sceAmprCommandBufferWaitOnCounter_04_00: unsupported command buffer state"))
            fprintf(stderr, "red: stale packed record kept submitted slot after SetBuffer\n");
        if (rc != (refuse ? 70 : 0))
            fprintf(stderr, "rebind case %zu: %s\n", i, out);
        CHECK_EQ(rc, refuse ? 70 : 0);
        if (refuse)
            CHECK(strstr(out, "unsupported tracked buffer replacement") != NULL);
    }
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

static int apr_first_copy(void *arg)
{
    const unsigned mode = *(const unsigned *)arg;
    if (!mode && unsetenv("RELIFT_ORBIS_ASSUME"))
        return 91;
    return (int)H6("sceAmprCommandBufferWriteAddressFromCounter_04_00", APR_OBJ,
                   mode == 2 ? APR_DONE + 4 : mode == 3 ? APR_BUF : APR_DONE, 5, mode == 1, 0, 0);
}

TEST(orbis_callgap_first_counter_copy)
{
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAmprAmmGetVirtualAddressRanges,sceAmprCommandBufferWriteAddressFromCounter_04_00,"
                    "sceAmprCommandBufferWriteCounter_04_00,sceKernelAprSubmitCommandBuffer", 1), 0);
    g_c = boot_profile(NULL, true);
    CHECK(g_c);
    const uint64_t writer = APR_OBJ + 64;
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", writer, DATA + 0x1200, 128), 0);
    CHECK_EQ(H6("sceAmprCommandBufferWriteCounter_04_00", writer, 5, 1, 123, 0, 0), 0);
    CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", writer, 1), 0);
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 256), 0);
    rl_st64(rl_orbis_mem(), APR_DONE, UINT64_MAX);
    unsigned valid = 4;
    char out[4096];
    CHECK_EQ(in_child(apr_first_copy, &valid, out, sizeof out), 0);
    const char *const reasons[] = { "opt-in disabled", "mode=1", "unsupported output command", "overlapping command output" };
    for (unsigned i = 0; i < 4; ++i) {
        CHECK_EQ(in_child(apr_first_copy, &i, out, sizeof out), 70);
        CHECK(strstr(out, reasons[i]) != NULL);
    }
    CHECK_EQ(apr_first_copy(&valid), 0);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), APR_OBJ + 4), 24);
    CHECK_EQ(rl_ld32(rl_orbis_mem(), APR_OBJ + 8), 1);
    CHECK_EQ(rl_orbis_ld64(APR_DONE), UINT64_MAX);
    CHECK_EQ(H2("sceKernelAprSubmitCommandBuffer", APR_OBJ, 1), 0);
    CHECK_EQ(rl_orbis_ld64(APR_DONE), 123);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

static int apr_counter_refusal(void *arg)
{
    const unsigned mode = *(const unsigned *)arg;
    if (mode < 6) {
        if (setenv("RELIFT_ORBIS_ASSUME", "sceAmprCommandBuffer,sceKernelApr", 1))
            return 91;
        switch (mode) {
        case 0: return H1("sceAmprCommandBufferGetBufferBaseAddress", APR_OBJ) == APR_BUF ? 92 : 93;
        case 1: return H6("sceAmprCommandBufferWriteCounter_04_00", APR_OBJ, 1, 1, 3, 0, 0) ? 93 : 92;
        case 2: return H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 1, 1, 3, 0, 0) ? 93 : 92;
        case 3: return H6("sceKernelAprSubmitCommandBufferAndGetResult", APR_OBJ, 1, APR_ID, APR_ID + 16, 0, 0) ? 93 : 92;
        case 4: return H3("sceKernelAprSubmitCommandBufferAndGetId", APR_OBJ, 1, APR_ID) ? 93 : 92;
        default: return H1("sceKernelAprWaitCommandBuffer", 1) ? 93 : 92;
        }
    }
    if (setenv("RELIFT_ORBIS_ASSUME", "sceAmprCommandBufferWriteCounter_04_00,sceAmprCommandBufferWaitOnCounter_04_00,"
                                   "sceKernelAprSubmitCommandBufferAndGetResult,sceKernelAprWaitCommandBuffer", 1))
        return 91;
    if (mode == 6)
        return (int)H6("sceAmprCommandBufferWriteCounter_04_00", APR_OBJ, 128, 1, 3, 0, 0);
    if (mode == 7)
        return (int)H6("sceAmprCommandBufferWaitOnCounter_04_00", APR_OBJ, 1, 1, 3, 7, 0);
    if (mode == 8)
        return (int)H1("sceKernelAprWaitCommandBuffer", 1);
    if (H6("sceAmprCommandBufferWriteCounter_04_00", APR_OBJ, 1, 1, 3, 0, 0))
        return 94;
    if (mode == 10)
        rl_st8(rl_orbis_mem(), APR_BUF, 1);
    return (int)H6("sceKernelAprSubmitCommandBufferAndGetResult", APR_OBJ, 1, APR_ID, APR_ID + (mode == 9 ? 0 : 16), 0, 0);
}

TEST(orbis_ps5_apr_counter_refusals)
{
    g_c = boot_profile(NULL, true);
    CHECK(g_c);
    CHECK_EQ(H3("sceAmprCommandBufferSetBuffer", APR_OBJ, APR_BUF, 256), 0);
    const char *const expected[] = {
        "sceAmprCommandBufferGetBufferBaseAddress", "sceAmprCommandBufferWriteCounter_04_00", "sceAmprCommandBufferWaitOnCounter_04_00",
        "sceKernelAprSubmitCommandBufferAndGetResult", "sceKernelAprSubmitCommandBufferAndGetId", "sceKernelAprWaitCommandBuffer",
        "unsupported counter store", "unsupported counter wait", "no matching local completion", "invalid or overlapping submit outputs",
        "command cursor or backing bytes changed",
    };
    for (unsigned i = 0; i < sizeof expected / sizeof *expected; ++i) {
        char out[4096];
        CHECK_EQ(in_child(apr_counter_refusal, &i, out, sizeof out), 70);
        CHECK(strstr(out, expected[i]));
    }
}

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
