#if defined(__linux__) && defined(__x86_64__) && defined(RL_NATIVE_EXEC) && !defined(__ILP32__)
extern const uint8_t orbis_test_fault_store[];
__asm__(".pushsection .text\n"
        "orbis_test_fault_store: movl $1, (%rax); ud2\n"
        ".popsection");

static int report_native_store(void *arg)
{
    uint64_t stack[16];
    rl_ctx c = { .pc = (uintptr_t)orbis_test_fault_store, .mxcsr = 0x1f80, .fcw = 0x37f, .ftw = 0xffff };
    c.r[RL_X64_RAX] = 0x1234;
    c.r[RL_X64_RSP] = (uintptr_t)(stack + 16);
    rl_x64_image_stop stop = {0};
    if (rl_x64_native_image(&c, &stop))
        return 91;
    rl_report_set_dir(arg);
    rl_orbis_native_fault(&c, &stop);
}

TEST(orbis_thread_report_native_store)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-store-XXXXXX"));
    char out[8192], text[16384];
    int status = in_child(report_native_store, dir.path, out, sizeof out);
    if (status == 91) {
        t_skip("native x64 image transition unavailable");
        return;
    }
    CHECK_EQ(status, 70);
    private_gpu_report(dir.path, text, sizeof text);
    CHECK(strstr(text, "vector=14 code=1 error=0x6 fault_address=0x1234"));
    CHECK(strstr(text, "rax 0000000000001234"));
}
#endif

enum {
    DIAG_MUTEX = DATA + 0x800, DIAG_COND = DIAG_MUTEX + 8, DIAG_LOCK = DIAG_COND + 8,
    DIAG_SEM = DIAG_LOCK + 8, DIAG_FLAG = DIAG_SEM + 8, DIAG_QUEUE = DIAG_FLAG + 8,
    DIAG_PIPE = DIAG_QUEUE + 8, DIAG_THREADS = DATA + 0x900, DIAG_IMPORTS = DATA + 0x100,
};

static const char *const diag_imports[] = {
    "sceKernelUsleep", "scePthreadMutexLock", "scePthreadCondWait", "sceKernelWaitSema",
    "sceKernelWaitEventFlag", "sceKernelWaitEqueue", "scePthreadJoin", "scePthreadGetthreadid",
};

static const char *const diag_waits[] = {
    "sleep", "mutex", "condition", "semaphore", "event-flag", "event-queue", "join", "file-read",
};

static uint64_t report_waiter(rl_ctx *c, uint8_t *mem)
{
    unsigned i = (unsigned)c->r[RL_X64_RDI];
    CALL_SLOT(SLOT_MISSING, CODE + 0x108, CODE + 0x100);
    if (i == 2) {
        c->r[RL_X64_RDI] = DIAG_LOCK;
        CALL_SLOT(DIAG_IMPORTS + 8, CODE + 0x110, CODE + 0x108);
    }
    c->r[RL_X64_RSI] = c->r[RL_X64_RDX] = c->r[RL_X64_RCX] = c->r[RL_X64_R8] = 0;
    switch (i) {
    case 0: c->r[RL_X64_RDI] = 10000000; break;
    case 1: c->r[RL_X64_RDI] = DIAG_MUTEX; break;
    case 2: c->r[RL_X64_RDI] = DIAG_COND; c->r[RL_X64_RSI] = DIAG_LOCK; break;
    case 3: c->r[RL_X64_RDI] = rl_ld64(mem, DIAG_SEM); c->r[RL_X64_RSI] = 1; break;
    case 4:
        c->r[RL_X64_RDI] = rl_ld64(mem, DIAG_FLAG);
        c->r[RL_X64_RSI] = c->r[RL_X64_RDX] = 1;
        break;
    case 5:
        c->r[RL_X64_RDI] = rl_ld64(mem, DIAG_QUEUE);
        c->r[RL_X64_RSI] = DATA + 0xa00;
        c->r[RL_X64_RDX] = 1;
        c->r[RL_X64_RCX] = DATA + 0xa40;
        break;
    case 6: c->r[RL_X64_RDI] = rl_ld64(mem, DIAG_THREADS); break;
    default: {
        rl_orbis_call k = { .c = c, .mem = mem, .a = { rl_ld32(mem, DIAG_PIPE), DATA + 0xb00, 1 } };
        (void)rl_orbis_sys_transfer(&k, false, false, false);
        return rl_guest_fatal(c, "test", "pipe read returned");
    }
    }
    CALL_SLOT(DIAG_IMPORTS + i * 8, CODE + 0x118, CODE + 0x110);
    return rl_guest_fatal(c, "test", "wait %u returned", i);
}

static uint64_t report_program(rl_ctx *c, uint8_t *mem)
{
    alarm(8);
    g_c = c;
    rl_orbis_call pipe_call = { .c = c, .mem = mem, .a = { DIAG_PIPE } };
    int64_t result;
    if (rl_orbis_sys_pipe2(&pipe_call, &result) || result || H1("pthread_mutex_lock", DIAG_MUTEX) ||
        H6("sceKernelCreateSema", DIAG_SEM, MSG, 0, 0, 1, 0) || H2("sceKernelCreateEventFlag", DIAG_FLAG, MSG) ||
        H2("sceKernelCreateEqueue", DIAG_QUEUE, MSG))
        return rl_guest_fatal(c, "test", "wait object setup failed");
    for (unsigned i = 0; i < 8; ++i) {
        c->r[RL_X64_RDI] = DIAG_THREADS + i * 8;
        c->r[RL_X64_RSI] = 0;
        c->r[RL_X64_RDX] = CODE + 0x100;
        c->r[RL_X64_RCX] = i;
        c->r[RL_X64_R8] = i == 0 ? DATA + 0xc00 : i == 1 ? MSG : DATA + 0xc20;
        CALL_SLOT(SLOT_WRITE, CODE + 8, CODE);
        if (c->r[RL_X64_RAX])
            return rl_guest_fatal(c, "test", "waiter creation failed");
    }
    const uint64_t objects[] = { 0, DIAG_MUTEX, DIAG_COND, rl_ld64(mem, DIAG_SEM), rl_ld64(mem, DIAG_FLAG),
                                 rl_ld64(mem, DIAG_QUEUE), rl_ld64(mem, DIAG_THREADS), rl_ld32(mem, DIAG_PIPE) };
    uint64_t deadline = rl_clock_ns() + UINT64_C(3000000000);
    for (;;) {
        char text[4096];
        rl_orbis_thread_report(text, sizeof text);
        unsigned ready = 0;
        for (unsigned i = 0; i < 8; ++i) {
            char pattern[160];
            snprintf(pattern, sizeof pattern, "state=waiting wait=%s object=0x%" PRIx64 " elapsed_us=", diag_waits[i], objects[i]);
            const char *p = strstr(text, pattern);
            if (p && strtoull(p + strlen(pattern), NULL, 10) > 0)
                ++ready;
        }
        if (ready == 8)
            break;
        if (rl_clock_ns() >= deadline)
            return rl_guest_fatal(c, "test", "not all waits reached: %s", text);
        rl_host_yield();
    }
    for (unsigned i = 0; i < 16; ++i)
        c->r[i] = UINT64_C(0xace0000000000000) + i;
    const rl_x64_image_stop stop = { .signal_number = 11, .signal_code = 1, .vector = 14, .error = 6, .address = 0x1234 };
    rl_orbis_native_fault(c, &stop);
}

TEST(orbis_thread_report_fault_and_waits)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-waits-XXXXXX"));
    rl_orbis_segment segs[2];
    fill_segments(segs);
    memcpy(g_data + 0xc00, "/private/path", sizeof "/private/path");
    memcpy(g_data + 0xc20, "hello", sizeof "hello");
    rl_orbis_import imports[9] = {
        { SLOT_WRITE, table_nid("scePthreadCreate"), "libkernel", "libkernel" },
        { SLOT_MISSING, table_nid("scePthreadGetthreadid"), "libkernel", "libkernel" },
    };
    for (unsigned i = 0; i < 7; ++i)
        imports[2 + i] = (rl_orbis_import){ DIAG_IMPORTS + i * 8, table_nid(diag_imports[i]), "libkernel", "libkernel" };
    rl_orbis_program p = make_program(segs, imports, 9, NULL, 0);
    const rl_fn_entry entries[] = { { CODE, 0x30, 0, report_program }, { CODE + 0x100, 0x20, 0, report_waiter } };
    g_unit.fns = entries;
    g_unit.fn_count = 2;
    p.gfx10 = true;
    run_args a = { &p, dir.path };
    char out[16384], text[32768];
    int status = in_child(run_it, &a, out, sizeof out);
    if (status != 70 || !strstr(out, "orbis-native-fault"))
        fprintf(stderr, "%s", out);
    CHECK_EQ(status, 70);
    CHECK(!strstr(out, "fault_address=") && !strstr(out, "ace00000") && !strstr(out, "last_import="));
    private_gpu_report(dir.path, text, sizeof text);
    CHECK(strstr(text, "vector=14 code=1 error=0x6 fault_address=0x1234"));
    CHECK(!strstr(text, "/private/path") && strstr(text, "name=[redacted]"));
    if (!strstr(text, "name=hello state=waiting") || !strstr(text, "tid=10002 handle="))
        fprintf(stderr, "%s", text);
    CHECK(strstr(text, "name=hello state=waiting") && strstr(text, "tid=10002 handle="));
    CHECK(strstr(text, "name=[redacted] state=waiting wait=sleep "));
    CHECK(strstr(text, "name=[redacted] state=waiting wait=mutex "));
    CHECK(strstr(text, "name=main state=running wait=- object=0x0 elapsed_us=0 last_import=scePthreadCreate current"));
    const char *names[] = { "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15" };
    for (unsigned i = 0; i < 16; ++i) {
        char reg[64];
        snprintf(reg, sizeof reg, "%-3s ace000000000000%x", names[i], i);
        CHECK(strstr(text, reg));
    }
    for (unsigned i = 0; i < 8; ++i) {
        char pattern[64];
        snprintf(pattern, sizeof pattern, "wait=%s object=", diag_waits[i]);
        const char *row = strstr(text, pattern);
        CHECK(row != NULL);
        snprintf(pattern, sizeof pattern, " last_import=%s\n", diag_imports[i]);
        const char *last = strstr(row, pattern);
        CHECK(last && last < strchr(row, '\n'));
    }
}
