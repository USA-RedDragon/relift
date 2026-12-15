/**
 * @file test_hang.c
 * @brief The hang report (hang.c): a mutex waiter's holder named from the mutex word, a two-thread deadlock reported
 * as a cycle, a holder that exited, and a report asked for with SIGUSR2.
 */
#include "t.h"

#include <relift/settings.h>

#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define HAS_LISTENERS 0x40000000u

static uint32_t *word(uint64_t a) { return (uint32_t *)(void *)(rl_mem_base() + a); }

static uint32_t svc_c(rl_ctx *c, uint32_t imm, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    rl_svc(c, rl_mem_base(), imm);
    return (uint32_t)c->x[0];
}

/** @brief nn::os's mutex lock over svcArbitrateLock, as test_sync.c has it. */
static void mutex_lock(rl_ctx *c, uint64_t m, uint32_t tag)
{
    uint32_t v = __atomic_load_n(word(m), __ATOMIC_ACQUIRE);
    for (;;) {
        if (v == 0) {
            if (__atomic_compare_exchange_n(word(m), &v, tag, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                return;
            continue;
        }
        if (!(v & HAS_LISTENERS) &&
            !__atomic_compare_exchange_n(word(m), &v, v | HAS_LISTENERS, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            continue;
        svc_c(c, SVC_ARBITRATE_LOCK, v & ~HAS_LISTENERS, m, tag, 0);
        v = __atomic_load_n(word(m), __ATOMIC_ACQUIRE);
        if ((v & ~HAS_LISTENERS) == tag)
            return;
    }
}

static void mutex_unlock(rl_ctx *c, uint64_t m, uint32_t tag)
{
    uint32_t v = tag;
    if (__atomic_compare_exchange_n(word(m), &v, 0, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        return;
    svc_c(c, SVC_ARBITRATE_UNLOCK, m, 0, 0, 0);
}

static struct {
    uint64_t m1, m2;
    uint32_t handles[4];
    int has[4];
    /** @brief The writable and readable ends of the event thread 3 signals and thread 4 waits for. */
    uint32_t ev_w, ev_r;
} S;

/** @brief Thread 0 of a test: takes m1, then (when m2 is set) waits for thread 1 to hold m2 and takes m2. */
static uint64_t worker_a(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    mutex_lock(c, S.m1, S.handles[0]);
    __atomic_store_n(&S.has[0], 1, __ATOMIC_SEQ_CST);
    if (!S.m2)
        return RL_OK;
    T_WAIT_UNTIL(__atomic_load_n(&S.has[1], __ATOMIC_SEQ_CST));
    mutex_lock(c, S.m2, S.handles[0]);
    return RL_OK;
}

/** @brief Thread 1: takes m2 when set, then m1 (blocks while another holds it), then lets m1 go. */
static uint64_t worker_b(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    if (S.m2) {
        mutex_lock(c, S.m2, S.handles[1]);
        __atomic_store_n(&S.has[1], 1, __ATOMIC_SEQ_CST);
    }
    mutex_lock(c, S.m1, S.handles[1]);
    mutex_unlock(c, S.m1, S.handles[1]);
    return RL_OK;
}

/** @brief Thread 2: takes m1, then sits in a long timed sleep holding it. */
static uint64_t worker_hold(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    mutex_lock(c, S.m1, S.handles[2]);
    __atomic_store_n(&S.has[2], 1, __ATOMIC_SEQ_CST);
    svc_c(c, SVC_SLEEP_THREAD, 600000000000ull, 0, 0, 0);
    return RL_OK;
}

/** @brief Thread 3: signals the event every 50 ms until S.has[3] is set. */
static uint64_t worker_wake(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    while (!__atomic_load_n(&S.has[3], __ATOMIC_SEQ_CST)) {
        svc_c(c, SVC_SLEEP_THREAD, 50000000, 0, 0, 0);
        svc_c(c, SVC_SIGNAL_EVENT, S.ev_w, 0, 0, 0);
    }
    return RL_OK;
}

/** @brief Thread 4: waits for the event (no timeout), clears it, again: each signal wakes it. */
static uint64_t worker_pong(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint64_t list = S.m1 + 0x40;
    *word(list) = S.ev_r;
    while (!__atomic_load_n(&S.has[3], __ATOMIC_SEQ_CST)) {
        svc_c(c, SVC_WAIT_SYNCHRONIZATION, 0, list, 1, (uint64_t)-1);
        svc_c(c, SVC_CLEAR_EVENT, S.ev_r, 0, 0, 0);
    }
    return RL_OK;
}

static char g_out[1 << 16];
static size_t g_len;

static void collect(void *user, const char *ln)
{
    (void)user;
    size_t n = strlen(ln);
    if (g_len + n + 2 < sizeof g_out) {
        memcpy(g_out + g_len, ln, n);
        g_len += n;
        g_out[g_len++] = '\n';
        g_out[g_len] = 0;
    }
}

static void report(void)
{
    g_len = 0;
    g_out[0] = 0;
    hos_hang_report("test", true, collect, NULL);
}

static uint64_t g_heap;

static rl_ctx *setup(void)
{
    rl_ctx *c = t_boot(NULL);
    static const uint64_t addrs[] = { 0x8000000, 0x8000100, 0x8000200, 0x8000300, 0x8000400 };
    static rl_fn const fns[] = { worker_a, worker_b, worker_hold, worker_wake, worker_pong };
    t_guest_fns(addrs, fns, 5);
    g_heap = t_heap(c, 0x200000);
    memset(&S, 0, sizeof S);
    S.m1 = g_heap + 0x100;
    hos_hang_install();
    return c;
}

static uint32_t spawn(rl_ctx *c, uint64_t entry, int i)
{
    uint64_t stack = g_heap + 0x100000 + 0x10000u * (unsigned)i;
    if (t_svc(c, SVC_CREATE_THREAD, 0, entry, (uint64_t)i, stack, 44, 0) != 0)
        return 0;
    S.handles[i] = (uint32_t)c->x[1];
    return S.handles[i];
}

static uint64_t id_of(uint32_t h)
{
    hos_lock();
    hos_thread *t = hos_thread_get(h);
    uint64_t id = t ? t->id : 0;
    hos_unlock();
    if (t)
        hos_kobj_unref(&t->obj);
    return id;
}

/** @brief Thread handle h is blocked in svcArbitrateLock on m. */
static bool blocked_on(uint32_t h, uint64_t m)
{
    hos_lock();
    hos_thread *t = hos_thread_get(h);
    bool b = t && t->wait_kind == HW_MUTEX && t->mutex_addr == m && t->block_ns;
    hos_unlock();
    if (t)
        hos_kobj_unref(&t->obj);
    return b;
}

static uint32_t self_handle(void)
{
    uint32_t h = 0;
    hos_lock();
    hos_handle_add(&hos_current()->obj, &h);
    hos_unlock();
    return h;
}

static bool has_in(const char *buf, const char *s)
{
    if (strstr(buf, s))
        return true;
    fprintf(stderr, "  missing \"%s\" in:\n%s", s, buf);
    return false;
}

static bool has(const char *s)
{
    if (strstr(g_out, s))
        return true;
    fprintf(stderr, "  missing \"%s\" in:\n%s", s, g_out);
    return false;
}

TEST(hang_report_names_holder)
{
    rl_ctx *c = setup();
    uint32_t me = self_handle();
    mutex_lock(c, S.m1, me);
    uint32_t hb = spawn(c, 0x8000100, 1);
    CHECK(hb);
    CHECK_EQ(t_svc(c, SVC_START_THREAD, hb, 0, 0, 0, 0, 0), 0);
    T_WAIT_UNTIL(blocked_on(hb, S.m1));
    report();
    char want[200];
    snprintf(want, sizeof want, "thread %llu waits for mutex 0x%llx: word 0x%08x (owner handle 0x%x, waiters bit set)",
             (unsigned long long)id_of(hb), (unsigned long long)S.m1, me | HAS_LISTENERS, me);
    CHECK(has(want));
    snprintf(want, sizeof want, "held by thread %llu: running lifted code on core 0", (unsigned long long)id_of(me));
    CHECK(has(want));
    snprintf(want, sizeof want, "blocked in svcArbitrateLock on mutex 0x%llx, for ", (unsigned long long)S.m1);
    CHECK(has(want));
    snprintf(want, sizeof want, "guest stack of thread %llu", (unsigned long long)id_of(hb));
    CHECK(has(want));
#if !defined(_WIN32)
    snprintf(want, sizeof want, "host stack of thread %llu (host tid", (unsigned long long)id_of(hb));
    CHECK(has(want));
#endif
    CHECK(has("hang report: end: 0 cycles, 0 missing holders, 0 exited holders, 0 unlocked words under a waiter"));
    mutex_unlock(c, S.m1, me);
    *word(g_heap + 0x800) = hb;
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, g_heap + 0x800, 1, (uint64_t)-1, 0, 0), 0);
    CHECK_EQ(*word(S.m1), 0);
}

/** @brief After a handoff the new owner still has HW_MUTEX until hos_block resumes on its core. */
TEST(hang_report_woken_owner_is_not_a_cycle)
{
    rl_ctx *c = setup();
    uint32_t me = self_handle();
    mutex_lock(c, S.m1, me);
    uint32_t hb = spawn(c, 0x8000100, 1);
    CHECK(hb);
    CHECK_EQ(t_svc(c, SVC_START_THREAD, hb, 0, 0, 0, 0, 0), 0);
    T_WAIT_UNTIL(blocked_on(hb, S.m1));
    hos_thread *owner = hos_current();
    hos_lock();
    owner->mutex_addr = S.m1;
    owner->wait_kind = HW_MUTEX;
    owner->woken = true;
    hos_unlock();
    report();
    hos_lock();
    owner->woken = false;
    owner->wait_kind = HW_NONE;
    owner->mutex_addr = 0;
    hos_unlock();
    CHECK(has("1 blocked in svcArbitrateLock"));
    CHECK(has("hang report: end: 0 cycles"));
    CHECK(has("woken, not yet resumed"));
    mutex_unlock(c, S.m1, me);
    *word(g_heap + 0x800) = hb;
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, g_heap + 0x800, 1, (uint64_t)-1, 0, 0), 0);
}

TEST(hang_report_cycle)
{
    rl_ctx *c = setup();
    S.m2 = g_heap + 0x200;
    uint32_t ha = spawn(c, 0x8000000, 0), hb = spawn(c, 0x8000100, 1);
    CHECK(ha && hb);
    CHECK_EQ(t_svc(c, SVC_START_THREAD, ha, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_START_THREAD, hb, 0, 0, 0, 0, 0), 0);
    T_WAIT_UNTIL(blocked_on(ha, S.m2) && blocked_on(hb, S.m1));
    report();
    unsigned long long a = id_of(ha), b = id_of(hb);
    char want[200];
    snprintf(want, sizeof want, "CYCLE: threads %llu -> %llu -> %llu wait for each other's mutexes", a, b, a);
    CHECK(has(want));
    snprintf(want, sizeof want, "CYCLE: threads %llu -> %llu -> %llu wait for each other's mutexes", b, a, b);
    CHECK(has(want));
    CHECK(has("hang report: end: 2 cycles, 0 missing holders"));
    /* The two stay deadlocked; the test process ends with them. */
}

TEST(hang_report_exited_holder)
{
    rl_ctx *c = setup();
    uint32_t ha = spawn(c, 0x8000000, 0);
    CHECK(ha);
    CHECK_EQ(t_svc(c, SVC_START_THREAD, ha, 0, 0, 0, 0, 0), 0);
    *word(g_heap + 0x800) = ha;
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, g_heap + 0x800, 1, (uint64_t)-1, 0, 0), 0);
    CHECK_EQ(*word(S.m1), ha);
    uint32_t hb = spawn(c, 0x8000100, 1);
    CHECK_EQ(t_svc(c, SVC_START_THREAD, hb, 0, 0, 0, 0, 0), 0);
    T_WAIT_UNTIL(blocked_on(hb, S.m1));
    report();
    char want[200];
    snprintf(want, sizeof want, "held by thread %llu: exited", (unsigned long long)id_of(ha));
    CHECK(has(want));
    snprintf(want, sizeof want, "EXITED HOLDER: thread %llu exited holding mutex 0x%llx", (unsigned long long)id_of(ha),
             (unsigned long long)S.m1);
    CHECK(has(want));
    CHECK(has("1 exited holder,"));
}

#if !defined(_WIN32)
TEST(hang_report_on_sigusr2)
{
    rl_ctx *c = setup();
    (void)c;
    char path[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(path, sizeof path, "%s/relift-hang-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    fflush(stderr);
    int saved = dup(2);
    dup2(fd, 2);
    /* Keep the core idle for the entire report, not only during each guest sleep. */
    hos_sched_leave();
    CHECK_EQ(kill(getpid(), SIGUSR2), 0);
    char buf[8192];
    for (;;) {
        ssize_t n = pread(fd, buf, sizeof buf - 1, 0);
        buf[n > 0 ? n : 0] = 0;
        if (strstr(buf, "hang report: end"))
            break;
        const struct timespec pause = { 0, 1000000 };
        nanosleep(&pause, NULL);
    }
    hos_sched_return();
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    close(fd);
    unlink(path);
    CHECK(strstr(buf, "hang report: begin (SIGUSR2): 1 guest threads, 0 blocked in svcArbitrateLock") != NULL);
    CHECK(strstr(buf, "hang report: core 0: idle, chosen no thread") != NULL);
    CHECK(strstr(buf, "active core 0, cores 0x") != NULL);
}
#endif

#if !defined(_WIN32)
/** @brief Redirects stderr (the log) into a file until stop_log; returns false when it cannot. */
static int g_log_fd = -1, g_log_saved = -1;
static char g_log_path[512];

static bool start_log(void)
{
    const char *tmp = getenv("TMPDIR");
    snprintf(g_log_path, sizeof g_log_path, "%s/relift-hang-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    g_log_fd = mkstemp(g_log_path);
    if (g_log_fd < 0)
        return false;
    fflush(stderr);
    g_log_saved = dup(2);
    dup2(g_log_fd, 2);
    return true;
}

/** @brief Restores stderr; the log so far (NUL ended) goes to buf. */
static void stop_log(char *buf, size_t n)
{
    fflush(stderr);
    ssize_t r = pread(g_log_fd, buf, n - 1, 0);
    buf[r > 0 ? r : 0] = 0;
    dup2(g_log_saved, 2);
    close(g_log_saved);
    close(g_log_fd);
    unlink(g_log_path);
}

static int count_of(const char *buf, const char *what)
{
    int k = 0;
    for (const char *p = buf; (p = strstr(p, what)); p += strlen(what))
        k++;
    return k;
}

/** @brief A holder parked in a timed sleep on m1 and a waiter on it; with wake set a third thread keeps waking. */
static void stall_setup(rl_ctx *c, bool wake)
{
    CHECK_EQ(rl_settings_set("debug.hang_after", "1"), RL_SETTING_OK);
    uint32_t ha = spawn(c, 0x8000200, 2), hb = spawn(c, 0x8000100, 1);
    CHECK(ha && hb);
    CHECK_EQ(t_svc(c, SVC_START_THREAD, ha, 0, 0, 0, 0, 0), 0);
    T_WAIT_UNTIL(__atomic_load_n(&S.has[2], __ATOMIC_SEQ_CST));
    CHECK_EQ(t_svc(c, SVC_START_THREAD, hb, 0, 0, 0, 0, 0), 0);
    T_WAIT_UNTIL(blocked_on(hb, S.m1));
    if (wake) {
        CHECK_EQ(t_svc(c, SVC_CREATE_EVENT, 0, 0, 0, 0, 0, 0), 0);
        S.ev_w = (uint32_t)c->x[1];
        S.ev_r = (uint32_t)c->x[2];
        uint32_t hc = spawn(c, 0x8000300, 3), hd = spawn(c, 0x8000400, 0);
        CHECK(hc && hd);
        CHECK_EQ(t_svc(c, SVC_START_THREAD, hd, 0, 0, 0, 0, 0), 0);
        CHECK_EQ(t_svc(c, SVC_START_THREAD, hc, 0, 0, 0, 0, 0), 0);
    }
}

/** @brief Gives the core to the other guest threads for ms; a timed-out sleep is no wake the watch counts. */
static void quiet_for(long ms) { t_sleep((uint64_t)ms * 1000000u); }

TEST(hang_watch_quiet_while_others_wake)
{
    rl_ctx *c = setup();
    CHECK(start_log());
    stall_setup(c, true);
    quiet_for(2500);
    __atomic_store_n(&S.has[3], 1, __ATOMIC_SEQ_CST);
    char buf[8192];
    stop_log(buf, sizeof buf);
    CHECK_EQ(count_of(buf, "hang report: begin"), 0);
}

TEST(hang_watch_reports_when_nothing_wakes)
{
    rl_ctx *c = setup();
    CHECK(start_log());
    stall_setup(c, false);
    quiet_for(2500);
    char buf[16384] = "";
    for (int i = 0; i < 40 && !strstr(buf, "hang report: end"); i++) {
        quiet_for(100);
        fflush(stderr);
        ssize_t r = pread(g_log_fd, buf, sizeof buf - 1, 0);
        buf[r > 0 ? r : 0] = 0;
    }
    quiet_for(1500);
    stop_log(buf, sizeof buf);
    CHECK_EQ(count_of(buf, "hang report: begin"), 1);
    char want[200];
    snprintf(want, sizeof want, "held by thread %llu: sleeping (svcSleepThread)", (unsigned long long)id_of(S.handles[2]));
    CHECK(has_in(buf, want));
    snprintf(want, sizeof want, "waits for mutex 0x%llx", (unsigned long long)S.m1);
    CHECK(has_in(buf, want));
}
#endif
