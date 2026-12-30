enum owner_case { OWNER_SECOND, OWNER_ACB, OWNER_RESET, OWNER_SHUTDOWN, OWNER_REOPEN };
static enum owner_case owner_mode;
static atomic_bool owner_inside, owner_release, owner_acb;
static atomic_uint owner_count;
static uint8_t owner_bytes[16];
static pthread_t owner_worker, owner_closer;
static _Thread_local bool owner_joining;
static atomic_bool owner_joined;

int __real_pthread_join(pthread_t thread, void **result);
int __wrap_pthread_join(pthread_t thread, void **result);

int __real_pthread_mutex_unlock(pthread_mutex_t *lock);
int __wrap_pthread_mutex_unlock(pthread_mutex_t *lock);
bool __real_rl_orbis_queue_label(uint64_t addr, void *dst, const void *src, size_t n);
bool __wrap_rl_orbis_queue_label(uint64_t addr, void *dst, const void *src, size_t n);
bool __real_rl_orbis_agc_write(uint64_t addr, const void *src, size_t n);
bool __wrap_rl_orbis_agc_write(uint64_t addr, const void *src, size_t n);
void __real_rl_orbis_videoout_reset(void);
void __wrap_rl_orbis_videoout_reset(void);

int __wrap_pthread_mutex_unlock(pthread_mutex_t *lock)
{
    if (owner_tracking)
        --owner_locks;
    return __real_pthread_mutex_unlock(lock);
}

static void owner_event(uint8_t byte)
{
    unsigned i = atomic_fetch_add(&owner_count, 1);
    if (i >= sizeof owner_bytes)
        _exit(91);
    owner_bytes[i] = byte;
}

int __wrap_pthread_join(pthread_t thread, void **result)
{
    bool worker = owner_joining && pthread_equal(thread, owner_worker);
    int rc = __real_pthread_join(thread, result);
    if (!rc && worker) {
        owner_joining = false;
        owner_event(9);
        owner_joined = true;
    }
    return rc;
}

static void *owner_late_close(void *arg)
{
    (void)arg;
    owner_stale = true;
    rl_orbis_queue_shutdown();
    if (!owner_joined || rl_orbis_queue_cancelled())
        _exit(104);
    owner_event(8);
    return NULL;
}

static void owner_label(uint64_t addr, const void *src, size_t n)
{
    if (!owner_tracking || !src || addr < FENCE || addr >= FENCE + 20)
        return;
    uint32_t value;
    if (n != sizeof value || owner_locks)
        _exit(92);
    memcpy(&value, src, sizeof value);
    if (!value || value > 5 || addr != FENCE + (value - 1) * 4)
        _exit(93);
    owner_event((uint8_t)value);
    if (value == 1) {
        owner_worker = pthread_self();
        owner_inside = true;
        while (!owner_release && !rl_orbis_queue_cancelled())
            sched_yield();
    }
    if (value == 4)
        owner_acb = true;
}

bool __wrap_rl_orbis_queue_label(uint64_t addr, void *dst, const void *src, size_t n)
{
    bool ok = __real_rl_orbis_queue_label(addr, dst, src, n);
    if (ok)
        owner_label(addr, src, n);
    return ok;
}

bool __wrap_rl_orbis_agc_write(uint64_t addr, const void *src, size_t n)
{
    bool ok = __real_rl_orbis_agc_write(addr, src, n);
    if (ok)
        owner_label(addr, src, n);
    return ok;
}

void __wrap_rl_orbis_videoout_reset(void)
{
    if (owner_tracking)
        owner_event(7);
    __real_rl_orbis_videoout_reset();
}

static void *owner_submit(void *arg)
{
    rl_orbis_call k = { .a = { arg ? DCB + 16 : DCB } };
    if (h_sceAgcDriverSubmitDcb(&k))
        _exit(94);
    return NULL;
}

static void owner_start(void)
{
    if (owner_mode == OWNER_REOPEN && owner_parked) {
        if (!owner_joined)
            _exit(105);
        rl_orbis_call next = { .a = { DCB + 32 } };
        if (h_sceAgcDriverSubmitDcb(&next))
            _exit(106);
        owner_reopened = true;
        if (pthread_join(owner_closer, NULL))
            _exit(107);
        return;
    }
    if (rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE))
        _exit(95);
    uint8_t *mem = rl_orbis_mem();
    const uint32_t words[] = {
        0xc0064900, 0x514, 1u << 29, FENCE, 0, 1, 0, 0,
        0xc0064900, 0x514, 1u << 29, FENCE + 4, 0, 2, 0, 0,
        0xc0064900, 0x514, 1u << 29, FENCE + 8, 0, 3, 0, 0,
        0xc0064900, 0x514, 1u << 29, FENCE + 16, 0, 5, 0, 0,
        0xc0033700, 0x100200, FENCE + 12, 0, 4,
    };
    memcpy(mem + WORDS, words, sizeof words);
    const uint32_t offsets[] = { 0, 64, 96, 128 }, lengths[] = { 16, 8, 8, 5 };
    for (unsigned i = 0; i < 4; ++i) {
        rl_st64(mem, DCB + i * 16, WORDS + offsets[i]);
        rl_st32(mem, DCB + i * 16 + 8, lengths[i]);
        rl_st32(mem, DCB + i * 16 + 12, i == 2);
    }
    pthread_t first;
    if (pthread_create(&first, NULL, owner_submit, NULL) || pthread_join(first, NULL))
        _exit(96);
    while (!owner_inside)
        sched_yield();
    if (owner_mode == OWNER_REOPEN) {
        if (pthread_create(&owner_closer, NULL, owner_late_close, NULL))
            _exit(108);
        while (!owner_parked)
            sched_yield();
        owner_joining = true;
        return;
    }
    if (owner_mode == OWNER_ACB) {
        rl_orbis_call acb = { .a = { 0x20, DCB + 48 } };
        if (h_sceAgcDriverSubmitAcb(&acb))
            _exit(97);
        while (!owner_acb)
            sched_yield();
    } else {
        owner_submit(&first);
    }
    if (owner_mode == OWNER_RESET) {
        const rl_orbis_program overlap = { .name = "overlap", .gfx10 = true };
        if (rl_orbis_run_with_companions(&overlap, NULL, 0) != 64)
            _exit(103);
        return;
    }
    if (owner_mode == OWNER_SHUTDOWN) {
        rl_orbis_queue_shutdown();
        owner_event(8);
        return;
    }
    owner_release = true;
    rl_orbis_call sync = { .a = { DCB + 32 } };
    if (h_sceAgcDriverSubmitDcb(&sync))
        _exit(98);
}

static int owner_child(void *arg)
{
    alarm(15);
    owner_mode = *(enum owner_case *)arg;
    if (setenv("RELIFT_ORBIS_ASSUME", "AgcQueueWorkers", 1))
        return 99;
    owner_tracking = true;
    rl_orbis_program p = { .name = "owner", .gfx10 = true, .import_count = 1 };
    if (rl_orbis_run(&p) != 67)
        return 100;
    if (owner_mode == OWNER_REOPEN && rl_orbis_run(&p) != 67)
        return 109;
    owner_tracking = false;
    const uint8_t order[][16] = {
        { 1, 2, 6, 3, 5, 7 }, { 1, 4, 2, 6, 5, 7 }, { 1, 6, 7 }, { 1, 6, 8, 7 }, { 1, 6, 9, 7, 5, 8, 7 },
    };
    const unsigned counts[] = { 6, 6, 3, 4, 7 };
    const uint32_t labels[][5] = { { 1, 2, 3, 0, 5 }, { 1, 2, 0, 4, 5 }, { 1 }, { 1 }, { 1, 0, 0, 0, 5 } };
    if (owner_count != counts[owner_mode] || memcmp(owner_bytes, order[owner_mode], sizeof owner_bytes))
        return 101;
    return memcmp(rl_orbis_mem() + FENCE, labels[owner_mode], sizeof labels[0]) ? 102 : 0;
}

static void owner_check(enum owner_case mode)
{
    char out[4096];
    int rc = in_child(owner_child, &mode, out, sizeof out);
    if (rc)
        fprintf(stderr, "queue owner case %d exit %d: %s\n", (int)mode, rc, out);
    CHECK_EQ(rc, 0);
    if (mode == OWNER_RESET)
        CHECK(strstr(out, "another Orbis run is still active"));
}

TEST(orbis_queue_owner_second) { owner_check(OWNER_SECOND); }
TEST(orbis_queue_owner_acb) { owner_check(OWNER_ACB); }
TEST(orbis_queue_owner_reset) { owner_check(OWNER_RESET); }
TEST(orbis_queue_owner_shutdown) { owner_check(OWNER_SHUTDOWN); }
TEST(orbis_queue_owner_reopen) { owner_check(OWNER_REOPEN); }
