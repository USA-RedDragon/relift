enum generation_case { GEN_ACB, GEN_DCB, GEN_CLOSED, GEN_PTHREAD, GEN_RAW };
static bool generation_active;
static enum generation_case generation_kind;
static unsigned generation_run;
static pthread_t generation_thread;

static void generation_stop(const char *kind, const char *text)
{
    if (pthread_equal(pthread_self(), generation_thread) && !strcmp(kind, "orbis-agc") &&
        !strcmp(text, "stale submission generation"))
        pthread_exit(&generation_thread);
}

static void *generation_submit(void *arg)
{
    (void)arg;
    rl_orbis_call k = { .a = { 0x20, DCB } };
    owner_stale = true;
    if (generation_kind == GEN_DCB) {
        k.a[0] = DCB;
        h_sceAgcDriverSubmitDcb(&k);
    } else {
        h_sceAgcDriverSubmitAcb(&k);
    }
    return NULL;
}

static void generation_release(void)
{
    void *result = NULL;
    owner_reopened = true;
    if (pthread_join(generation_thread, &result))
        _exit(111);
    uint32_t signal = rl_ld32(rl_orbis_mem(), FENCE);
    if (result != &generation_thread || signal != 0x11223344) {
        fprintf(stderr, "stale submission: signal %08x expected 11223344\n", signal);
        _exit(112);
    }
}

static uint64_t generation_guest(rl_ctx *c, uint8_t *mem)
{
    generation_thread = pthread_self();
    owner_parked = true;
    while (!owner_reopened)
        sched_yield();
    rl_orbis_call k = { .c = c, .mem = mem, .a = { 0x20, DCB } };
    h_sceAgcDriverSubmitAcb(&k);
    pthread_exit(NULL);
}

static uint64_t generation_main(rl_ctx *c, uint8_t *mem)
{
    if (generation_kind == GEN_RAW) {
        const uint64_t param[13] = { CODE + 0x100, 0, DATA + 0x2000, 0x1fff, DATA + 0x1000, 0x1000 };
        if (!rl_orbis_write(DATA + 0x800, param, sizeof param))
            _exit(120);
        c->r[RL_X64_RAX] = 455;
        c->r[RL_X64_RDI] = DATA + 0x800;
        c->r[RL_X64_RSI] = sizeof param;
        if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK || c->cf || c->r[RL_X64_RAX])
            _exit(121);
    } else {
        c->r[RL_X64_RDI] = DATA + 0x880;
        c->r[RL_X64_RSI] = 0;
        c->r[RL_X64_RDX] = CODE + 0x100;
        c->r[RL_X64_RCX] = 0;
        c->r[RL_X64_R8] = 0;
        CALL_SLOT(SLOT_WRITE, CODE + 16, CODE);
        if (c->r[RL_X64_RAX])
            _exit(122);
    }
    while (!owner_parked)
        sched_yield();
    c->pend.kind = RL_PEND_RETURN;
    return RL_PENDING;
}

static void generation_start(void)
{
    ++generation_run;
    if (generation_run == 1 && generation_kind >= GEN_PTHREAD)
        return;
    if (generation_run == 1 && rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE))
        _exit(113);
    uint8_t *mem = rl_orbis_mem();
    uint32_t words[] = { 0xc0033700, 0x00100200, FENCE, 0, 0x78563412 };
    memcpy(mem + WORDS, words, sizeof words);
    rl_st64(mem, DCB, WORDS);
    rl_st32(mem, DCB + 8, 5);
    rl_st32(mem, DCB + 12, generation_kind == GEN_DCB);
    rl_st32(mem, FENCE, 0x11223344);
    if (generation_run == 1) {
        if (pthread_create(&generation_thread, NULL, generation_submit, NULL))
            _exit(114);
        while (!owner_parked)
            sched_yield();
    } else {
        generation_release();
        if (generation_kind >= GEN_PTHREAD)
            return;
        rl_orbis_call k = { .a = { 0x20, DCB } };
        if (generation_kind == GEN_DCB) {
            k.a[0] = DCB;
            h_sceAgcDriverSubmitDcb(&k);
        } else {
            h_sceAgcDriverSubmitAcb(&k);
        }
        if (rl_ld32(mem, FENCE) != 0x78563412)
            _exit(115);
    }
}

static int generation_child(void *arg)
{
    alarm(15);
    generation_active = true;
    generation_kind = *(enum generation_case *)arg;
    rl_orbis_set_stop_hook(generation_stop);
    if (setenv("RELIFT_ORBIS_ASSUME", generation_kind == GEN_DCB ? "" : "AgcQueueWorkers", 1))
        return 116;
    rl_orbis_program p = { .name = "generation", .gfx10 = true, .import_count = 1 };
    if (generation_kind >= GEN_PTHREAD) {
        rl_orbis_segment segs[2];
        fill_segments(segs);
        const rl_orbis_import create = { SLOT_WRITE, table_nid("scePthreadCreate"), "libkernel", "libkernel" };
        rl_orbis_program first = make_program(segs, &create, 1, NULL, 0);
        const rl_fn_entry entries[] = { { CODE, 0x30, 0, generation_main }, { CODE + 0x100, 0x18, 0, generation_guest } };
        g_unit.fns = entries;
        g_unit.fn_count = 2;
        first.gfx10 = true;
        if (rl_orbis_run(&first) != 1 || generation_run != 1)
            return 123;
    } else if (rl_orbis_run(&p) != 67 || generation_run != 1) {
        return 117;
    }
    if (generation_kind == GEN_CLOSED) {
        generation_release();
    } else {
        if (setenv("RELIFT_ORBIS_ASSUME", generation_kind == GEN_DCB ? "AgcQueueWorkers" : "", 1))
            return 118;
        if (rl_orbis_run(&p) != 67 || generation_run != 2)
            return 119;
    }
    return 0;
}

static void generation_check(enum generation_case mode)
{
    char out[4096];
    int rc = in_child(generation_child, &mode, out, sizeof out);
    if (rc)
        fprintf(stderr, "generation case %d exit %d: %s\n", (int)mode, rc, out);
    CHECK_EQ(rc, 0);
}

TEST(orbis_queue_generation_acb) { generation_check(GEN_ACB); }
TEST(orbis_queue_generation_dcb) { generation_check(GEN_DCB); }
TEST(orbis_queue_generation_closed) { generation_check(GEN_CLOSED); }
TEST(orbis_queue_generation_pthread) { generation_check(GEN_PTHREAD); }
TEST(orbis_queue_generation_raw) { generation_check(GEN_RAW); }
