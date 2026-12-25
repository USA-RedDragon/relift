/**
 * @file test_restartable.c
 * @brief task_restartable_ranges_synchronize resetting another thread inside a registered range, the sleeps a signal
 * cuts short (clock_sleep_trap and mach_wait_until answer KERN_ABORTED), and the remaining Mach traps (13, 43 to 46,
 * 48 to 53, 58, 63, 96, 100), against what the Mac answers an ordinary arm64 process (oracle restart1.c, sleep1.c,
 * traps2.c, traps3.c and misc2.c on Mac14,3, macOS 26.4.1).
 */
#include "mhost.h"
#include "mig_test.h"

#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

enum {
    MS = 24000,
    ABORTED = 14,
    SIGALRM_MAC = 14,
    LOC = 0x100004000,
    LEN = 0x20,
    RECOVER = 0x30,
};

static rl_ctx *g_c;

static uint64_t trap(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    uint64_t a[8] = { a0, a1, a2, a3, a4, 0, 0, 0 };
    return mac_mach(g_c, NULL, nr, a);
}

static uint64_t call(msg *m, int32_t id) { return mt_send(g_c, m, id, sizeof m->w); }

static int32_t rc(msg *m, int32_t id)
{
    EXPECT(call(m, id), 0u);
    return mt_simple(m, id, 0x1200u);
}

static struct rl_thread *begin_thread(void)
{
    mac_ipc_reset();
    mac_signal_reset();
    if (!mt_scratch())
        return NULL;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    g_c = t->ctx;
    g_c->pc = 0x100001000;
    msg m;
    EMPTY(&m, MAC_NAME_TASK);
    EXPECT(call(&m, 3402), 0u);
    return t;
}

#define begin()                                                                                                        \
    begin_thread();                                                                                                    \
    CHECK(g_c != NULL)

static void end(struct rl_thread *t)
{
    mac_ipc_reset();
    mac_signal_reset();
    rl_thread_bind(NULL);
    rl_thread_free(t);
    g_c = NULL;
}

/** @brief task_restartable_ranges_register with one range at LOC; the return code. */
static int32_t register_range(void)
{
    msg m;
    uint32_t v[5] = { 1, (uint32_t)LOC, (uint32_t)((uint64_t)LOC >> 32), LEN | (uint32_t)RECOVER << 16, 0 };
    mt_body(&m, MAC_NAME_TASK, v, 5);
    return rc(&m, 8000);
}

/** @brief A second guest thread: it resumes at pc each time round its safe point, until told to stop. */
typedef struct peer {
    struct rl_thread *t;
    pthread_t host;
    atomic_int ready;
    atomic_int stop;
    _Atomic uint64_t pc;
    _Atomic uint64_t moved_to;
    atomic_int loops;
} peer;

static void *peer_main(void *arg)
{
    peer *p = arg;
    rl_thread_bind(p->t);
    rl_ctx *c = p->t->ctx;
    mac_thread_enter(c, atomic_load(&p->pc));
    atomic_store(&p->ready, 1);
    while (!atomic_load(&p->stop)) {
        bool moved = false;
        uint64_t r = atomic_load(&p->pc);
        mac_thread_enter(c, r);
        if (mac_thread_point(c, &r, &moved) != RL_OK)
            break;
        if (moved)
            atomic_store(&p->moved_to, r);
        atomic_fetch_add(&p->loops, 1);
        rl_host_yield();
    }
    rl_thread_bind(NULL);
    return NULL;
}

static void settle(peer *p)
{
    int l = atomic_load(&p->loops);
    while (atomic_load(&p->loops) < l + 3)
        rl_host_yield();
}

TEST(synchronize_resets_another_thread_inside_a_range_to_its_recovery_point)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    msg m;
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 8001), 0);
    CHECK_EQ(register_range(), 0);
    peer p;
    memset(&p, 0, sizeof p);
    p.t = rl_thread_alloc();
    CHECK(p.t != NULL);
    atomic_store(&p.pc, (uint64_t)LOC + 8);
    CHECK_EQ(pthread_create(&p.host, NULL, peer_main, &p), 0);
    while (!atomic_load(&p.ready))
        rl_host_yield();
    CHECK_EQ(register_range(), 46);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 8001), 0);
    settle(&p);
    CHECK_EQ(atomic_load(&p.moved_to), (uint64_t)LOC + RECOVER);
    static const uint64_t outside[] = { LOC, LOC + LEN, LOC - 4, LOC + RECOVER };
    for (unsigned i = 0; i < 4; i++) {
        atomic_store(&p.moved_to, 0u);
        atomic_store(&p.pc, outside[i]);
        settle(&p);
        EMPTY(&m, MAC_NAME_TASK);
        CHECK_EQ(rc(&m, 8001), 0);
        settle(&p);
        CHECK_EQ(atomic_load(&p.moved_to), 0u);
    }
    atomic_store(&p.pc, (uint64_t)LOC + LEN - 1);
    settle(&p);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 8001), 0);
    settle(&p);
    CHECK_EQ(atomic_load(&p.moved_to), (uint64_t)LOC + RECOVER);
    atomic_store(&p.stop, 1);
    pthread_join(p.host, NULL);
    rl_thread_free(p.t);
    end(t);
}

static uint64_t ns_now(void) { return rl_clock_ns(); }

static atomic_int g_fire;

static void *poster(void *arg)
{
    struct timespec d = { 0, (long)(intptr_t)arg * 1000000 };
    nanosleep(&d, NULL);
    uint64_t a[8] = { mh_pid(), SIGALRM_MAC, 0, 0, 0, 0, 0, 0 }, r[2];
    mac_signal_call(NULL, 37, a, r);
    atomic_store(&g_fire, 1);
    return NULL;
}

static pthread_t post_in(int ms)
{
    pthread_t th;
    atomic_store(&g_fire, 0);
    pthread_create(&th, NULL, poster, (void *)(intptr_t)ms);
    return th;
}

TEST(a_signal_cuts_mach_wait_until_and_clock_sleep_short)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    uint64_t t0 = ns_now();
    pthread_t th = post_in(20);
    CHECK_EQ(trap(90, mac_ticks(NULL) + 3000 * MS, 0, 0, 0, 0), (uint64_t)ABORTED);
    CHECK(ns_now() - t0 < 2000000000);
    pthread_join(th, NULL);
    mac_signal_reset();
    th = post_in(20);
    CHECK_EQ(trap(90, 0, 0, 0, 0, 0), (uint64_t)ABORTED);
    pthread_join(th, NULL);
    mac_signal_reset();
    uint64_t at = mt_scratch() + 0x2000;
    uint32_t *w = (uint32_t *)mac_host(at);
    w[0] = w[1] = 7;
    uint64_t s0 = rl_clock_ns();
    t0 = ns_now();
    th = post_in(20);
    CHECK_EQ(trap(62, 0, 1, 3, 0, at), (uint64_t)ABORTED);
    CHECK(ns_now() - t0 < 2000000000);
    pthread_join(th, NULL);
    CHECK(w[0] != 7);
    uint64_t wake = (uint64_t)w[0] * 1000000000 + w[1];
    uint32_t now[2] = { 0, 0 };
    trap(62, 0, 0, 0, 0, at);
    memcpy(now, w, 8);
    uint64_t n = (uint64_t)now[0] * 1000000000 + now[1];
    CHECK(wake > n + 1000000000);
    (void)s0;
    mac_signal_reset();
    mac_signal_restore_mask(1u << (SIGALRM_MAC - 1));
    t0 = ns_now();
    th = post_in(5);
    CHECK_EQ(trap(90, mac_ticks(NULL) + 60 * MS, 0, 0, 0, 0), 0u);
    CHECK(ns_now() - t0 >= 60000000);
    pthread_join(th, NULL);
    CHECK_EQ(trap(62, 0, 1, 0, 30000000, at), 0u);
    mac_signal_reset();
    CHECK_EQ(trap(90, mac_ticks(NULL) + 10 * MS, 0, 0, 0, 0), 0u);
    end(t);
}

TEST(dyld_notify_get_returns_the_registered_ports)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    uint64_t names = mt_scratch() + 0x2000, cnt = names + 0x100;
    uint32_t *n = (uint32_t *)mac_host(cnt), *nm = (uint32_t *)mac_host(names);
    *n = 16;
    CHECK_EQ(trap(13, names, cnt, 0, 0, 0), 0u);
    CHECK_EQ(*n, 0u);
    *n = 0;
    CHECK_EQ(trap(13, names, cnt, 0, 0, 0), 3u);
    CHECK_EQ(trap(13, 0, cnt, 0, 0, 0), 4u);
    CHECK_EQ(trap(13, names, 0, 0, 0, 0), 4u);
    uint32_t p1 = 0, p2 = 0;
    mac_ipc_allocate(MAC_RIGHT_RECEIVE, &p1);
    mac_ipc_allocate(MAC_RIGHT_RECEIVE, &p2);
    msg m;
    PORT_REQ(&m, MAC_NAME_TASK, p1, MAC_MSGT_MAKE_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3456), 0);
    PORT_REQ(&m, MAC_NAME_TASK, p2, MAC_MSGT_MAKE_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3456), 0);
    *n = 16;
    CHECK_EQ(trap(13, names, cnt, 0, 0, 0), 0u);
    CHECK_EQ(*n, 2u);
    CHECK_EQ(nm[0], p1);
    CHECK_EQ(nm[1], p2);
    CHECK_EQ(mt_urefs(p1), 1u);
    *n = 1;
    CHECK_EQ(trap(13, names, cnt, 0, 0, 0), 3u);
    CHECK_EQ(*n, 1u);
    CHECK_EQ(mt_urefs(p1), 1u);
    CHECK_EQ(mac_ipc_mod_refs(p2, MAC_RIGHT_RECEIVE, -1), 0);
    *n = 16;
    CHECK_EQ(trap(13, names, cnt, 0, 0, 0), 0u);
    CHECK_EQ(*n, 1u);
    CHECK_EQ(nm[0], p1);
    REQ(&m, MAC_NAME_TASK, p1);
    CHECK_EQ(rc(&m, 3459), 0);
    *n = 16;
    CHECK_EQ(trap(13, names, cnt, 0, 0, 0), 0u);
    CHECK_EQ(*n, 0u);
    end(t);
}

TEST(the_remaining_traps_answer_as_the_mac)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    uint64_t at = mt_scratch() + 0x2000;
    uint64_t *id = (uint64_t *)mac_host(at);
    CHECK_EQ(trap(43, 0, 1, at, 0, 0), 0u);
    uint64_t first = *id;
    CHECK_EQ(trap(43, 0x12345, 3, at, 0, 0), 0u);
    CHECK_EQ(*id, first + 1);
    CHECK_EQ(trap(43, 0, 16, at, 0, 0), 0u);
    CHECK_EQ(*id, first + 4);
    CHECK_EQ(trap(43, 0, 1, at, 0, 0), 0u);
    CHECK_EQ(*id, first + 20);
    CHECK_EQ(trap(43, 0, 0, at, 0, 0), 4u);
    CHECK_EQ(trap(43, 0, 17, at, 0, 0), 4u);
    CHECK_EQ(trap(43, 0, 0xffffffffu, at, 0, 0), 4u);
    CHECK_EQ(trap(43, 0, 1, 0, 0, 0), 14u);
    uint32_t *w = (uint32_t *)mac_host(at);
    uint32_t pid = mh_pid();
    *w = 0xdead;
    CHECK_EQ(trap(44, MAC_NAME_TASK, pid, at, 0, 0), 0u);
    uint32_t name = *w;
    CHECK(name != 0 && name != MAC_NAME_TASK);
    CHECK_EQ(trap(44, MAC_NAME_TASK, pid, at, 0, 0), 0u);
    CHECK_EQ(*w, name);
    CHECK_EQ(mt_urefs(name), 2u);
    msg m;
    REQ(&m, MAC_NAME_TASK, 3);
    CHECK_EQ(call(&m, 3409), 0u);
    CHECK_EQ(W(&m, 28), name);
    static const uint32_t refused[] = { 44, 45, 96 };
    for (unsigned i = 0; i < 3; i++) {
        uint32_t nr = refused[i];
        *w = 0xdead;
        CHECK_EQ(trap(nr, MAC_NAME_TASK, 1, at, 0, 0), 5u);
        CHECK_EQ(*w, 0u);
        CHECK_EQ(trap(nr, MAC_NAME_TASK, 999999, at, 0, 0), 5u);
        CHECK_EQ(trap(nr, 0x12345, pid, at, 0, 0), 5u);
        CHECK_EQ(trap(nr, MAC_NAME_THREAD, pid, at, 0, 0), 5u);
    }
    CHECK_EQ(trap(45, MAC_NAME_TASK, 0, at, 0, 0), 5u);
    CHECK_EQ(trap(45, name, pid, at, 0, 0), 5u);
    uint32_t before = mt_urefs(MAC_NAME_TASK);
    CHECK_EQ(trap(45, MAC_NAME_TASK, pid, at, 0, 0), 0u);
    CHECK_EQ(*w, MAC_NAME_TASK);
    CHECK_EQ(mt_urefs(MAC_NAME_TASK), before + 1);
    CHECK_EQ(trap(44, MAC_NAME_TASK, pid, 0, 0, 0), 0u);
    int32_t *ip = (int32_t *)mac_host(at);
    *ip = -7;
    CHECK_EQ(trap(46, MAC_NAME_TASK, at, 0, 0, 0), 0u);
    CHECK_EQ(*ip, (int32_t)pid);
    *ip = -7;
    CHECK_EQ(trap(46, name, at, 0, 0, 0), 0u);
    CHECK_EQ(*ip, (int32_t)pid);
    static const uint32_t not_task[] = { MAC_NAME_HOST, 0x12345, MAC_NAME_THREAD };
    for (unsigned i = 0; i < 3; i++) {
        *ip = -7;
        CHECK_EQ(trap(46, not_task[i], at, 0, 0, 0), 5u);
        CHECK_EQ(*ip, -1);
    }
    CHECK_EQ(trap(46, MAC_NAME_TASK, 0, 0, 0, 0), 0u);
    *w = 0xdead;
    CHECK_EQ(trap(96, MAC_NAME_TASK, pid, at, 0, 0), 0u);
    uint32_t dbg = *w;
    REQ(&m, MAC_NAME_TASK, 10);
    CHECK_EQ(call(&m, 3409), 0u);
    CHECK_EQ(W(&m, 28), dbg);
    CHECK_EQ(trap(46, dbg, at, 0, 0, 0), 5u);
    static const uint32_t macx[][2] = { { 48, 45 }, { 49, 53 }, { 51, 45 }, { 52, 45 }, { 53, 45 } };
    for (unsigned i = 0; i < 5; i++) {
        CHECK_EQ(trap(macx[i][0], at, 0, 0, 0, 0), macx[i][1]);
        CHECK_EQ(trap(macx[i][0], 0, 0, 0, 0, 0), macx[i][1]);
    }
    CHECK_EQ(trap(58, 0, 0, 0, 0, 0), 0u);
    uint64_t *b = (uint64_t *)mac_host(at), *d = (uint64_t *)mac_host(at + 8);
    *b = *d = 7;
    CHECK_EQ(trap(63, MAC_NAME_TASK, at, at + 8, 0, 0), 56u);
    CHECK_EQ(*b, 7u);
    CHECK_EQ(trap(63, MAC_NAME_TASK, 0, at + 8, 0, 0), 4u);
    CHECK_EQ(trap(63, 0x12345, at, at + 8, 0, 0), 0x10000003u);
    CHECK_EQ(trap(63, MAC_NAME_HOST, at, at + 8, 0, 0), 0x10000003u);
    REQ(&m, MAC_NAME_TASK, 1, 16);
    CHECK_EQ(rc(&m, 4822), 0);
    uint64_t t0 = mac_ticks(NULL);
    CHECK_EQ(trap(63, MAC_NAME_TASK, at, at + 8, 0, 0), 0u);
    CHECK_EQ(*b, 0u);
    CHECK(*d >= t0 + 10 * 24000000ull && *d <= mac_ticks(NULL) + 10 * 24000000ull);
    uint64_t first_deadline = *d;
    CHECK_EQ(trap(63, MAC_NAME_TASK, at, at + 8, 0, 0), 0u);
    CHECK_EQ(*d, first_deadline);
    CHECK_EQ(trap(100, 0, 0, 0, 0, 0), 0xffffffffe00002c2ull);
    CHECK_EQ(trap(100, MAC_NAME_HOST, 1, 2, 3, 4), 0xffffffffe00002c2ull);
    end(t);
}
