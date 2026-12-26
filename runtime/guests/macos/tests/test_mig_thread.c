/**
 * @file test_mig_thread.c
 * @brief The thread_act MIG routines (3600 to 3633) against what the Mac answers an ordinary arm64 process (oracle
 * thread1.c and thread2.c on Mac14,3, macOS 26.4.1): thread_info's flavors, thread_get_state and thread_set_state of
 * the calling thread and of another one held at its safe point, suspend and resume counts, a thread made by
 * thread_create, thread_terminate, special and exception ports, and the policies.
 */
#include "mhost.h"
#include "mig_test.h"

#include <pthread.h>
#include <stdatomic.h>

static rl_ctx *g_c;

static uint64_t call(msg *m, int32_t id) { return mt_send(g_c, m, id, sizeof m->w); }

static int32_t rc(msg *m, int32_t id)
{
    EXPECT(call(m, id), 0u);
    return mt_simple(m, id, 0x1200u);
}

/** @brief A fresh space with the test's host thread bound to a runtime thread of its own, registered as the task's
 * first thread. */
static struct rl_thread *begin_thread(void)
{
    mac_ipc_reset();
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
    EXPECT(W(&m, 40), 1u);
    return t;
}

#define begin()                                                                                                        \
    begin_thread();                                                                                                    \
    CHECK(g_c != NULL)

static void end(struct rl_thread *t)
{
    mac_ipc_reset();
    rl_thread_bind(NULL);
    rl_thread_free(t);
    g_c = NULL;
}

TEST(thread_info_answers_each_flavor_as_the_mac)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    static const struct {
        int32_t flavor;
        int32_t ret;
        uint32_t count;
    } want[] = { { 0, 4, 0 },  { 1, 4, 0 },  { 2, 4, 0 },   { 3, 0, 10 },  { 4, 0, 6 },   { 5, 0, 28 }, { 6, 46, 0 },
                 { 7, 4, 0 },  { 8, 4, 0 },  { 9, 4, 0 },   { 10, 0, 5 },  { 11, 28, 0 }, { 12, 28, 0 }, { 13, 4, 0 },
                 { 16, 4, 0 } };
    msg m;
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        REQ(&m, MAC_NAME_THREAD, (uint32_t)want[i].flavor, 32);
        CHECK_EQ(rc(&m, 3612), want[i].ret);
        if (!want[i].ret)
            CHECK_EQ(W(&m, 36), want[i].count);
    }
    static const uint32_t cnt[][3] = { { 3, 9, 4 }, { 3, 11, 0 }, { 4, 5, 4 }, { 4, 6, 0 }, { 5, 27, 4 },
                                       { 5, 29, 0 }, { 10, 4, 4 }, { 11, 4, 4 }, { 11, 5, 28 }, { 12, 3, 4 } };
    for (unsigned i = 0; i < sizeof cnt / sizeof *cnt; i++) {
        REQ(&m, MAC_NAME_THREAD, cnt[i][0], cnt[i][1]);
        CHECK_EQ(rc(&m, 3612), (int32_t)cnt[i][2]);
    }
    REQ(&m, MAC_NAME_THREAD, 3, 10);
    CHECK_EQ(rc(&m, 3612), 0);
    CHECK_EQ(W(&m, 60), 1u);
    CHECK_EQ(W(&m, 64), 1u);
    CHECK_EQ(W(&m, 68), 0u);
    CHECK_EQ(W(&m, 72), 0u);
    g_c->tpidrro_el0 = 0x16f400000;
    REQ(&m, MAC_NAME_THREAD, 4, 6);
    CHECK_EQ(rc(&m, 3612), 0);
    CHECK_EQ(W64(&m, 40), 0x1000u + mh_pid());
    CHECK_EQ(W64(&m, 48), 0x16f400000u);
    CHECK_EQ(W64(&m, 56), 0x16f4000a0u);
    REQ(&m, MAC_NAME_THREAD, 10, 5);
    CHECK_EQ(rc(&m, 3612), 0);
    uint32_t sched[5] = { 63, 31, 31, 0, 0xffffffffu };
    CHECK_EQ(memcmp(&m.w[10], sched, sizeof sched), 0);
    REQ(&m, MAC_NAME_TASK, 3, 10);
    CHECK_EQ(rc(&m, 3612), 4);
    REQ(&m, MAC_NAME_THREAD, 3);
    CHECK_EQ(rc(&m, 3612), MT_MIG_BAD_ARGUMENTS);
    end(t);
}

TEST(a_threads_priorities_follow_its_qos_class_and_not_its_voucher)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    mac_bthread *b = mac_bthread_self();
    CHECK(b != NULL);
    static const uint32_t want[7] = { 31, 4, 4, 20, 31, 37, 37 };
    msg m;
    for (uint32_t q = 0; q < 7; q++) {
        b->qos = q;
        REQ(&m, MAC_NAME_THREAD, 5, 28);
        CHECK_EQ(rc(&m, 3612), 0);
        CHECK_EQ(W(&m, 40 + 4 * 9), want[q]);
        CHECK_EQ(W(&m, 40 + 4 * 10), want[q]);
        CHECK_EQ(W(&m, 40 + 4 * 11), 63u);
        REQ(&m, MAC_NAME_THREAD, 10, 5);
        CHECK_EQ(rc(&m, 3612), 0);
        CHECK_EQ(W(&m, 44), want[q]);
        CHECK_EQ(W(&m, 48), want[q]);
        REQ(&m, MAC_NAME_THREAD, 9, 2, 0);
        CHECK_EQ(rc(&m, 3618), 0);
        CHECK_EQ(W(&m, 40), q ? q : 4u);
    }
    b->qos = 3;
    uint32_t r[5] = { 4, 710, 0, 4, 0x21ff };
    memcpy(mac_host(mt_scratch()), r, sizeof r);
    uint64_t a[8] = { MAC_NAME_HOST, mt_scratch(), 20, mt_scratch() + 0x100, 0, 0, 0, 0 };
    CHECK_EQ(mac_mach(g_c, NULL, 70, a), 0u);
    uint32_t v = *(uint32_t *)mac_host(mt_scratch() + 0x100);
    CHECK(v != 0);
    msg p;
    memset(&p, 0, sizeof p);
    p.dest = MAC_NAME_THREAD;
    p.complex = true;
    p.w[6] = 1;
    p.w[7] = v;
    p.w[9] = MAC_MSGT_COPY_SEND << 16 | 0u << 24;
    p.len = 40;
    CHECK_EQ(call(&p, 3626), 0u);
    REQ(&m, MAC_NAME_THREAD, 5, 28);
    CHECK_EQ(rc(&m, 3612), 0);
    CHECK_EQ(W(&m, 40 + 4 * 9), 20u);
    b->qos = 0;
    end(t);
}

/** @brief A host thread with a BSD record of its own (object, QoS class) that makes one ulock or psynch call. */
typedef struct pusher {
    pthread_t host;
    uint64_t object;
    uint32_t qos;
    uint32_t nr;
    uint64_t a[8];
    uint64_t r[2];
    int err;
    atomic_int done;
} pusher;

static void *pusher_main(void *arg)
{
    pusher *p = arg;
    mac_bthread *b = mac_bthread_add(p->object);
    if (b) {
        b->qos = p->qos;
        mac_bthread_bind(b);
        p->err = p->nr == 515 ? mac_sys_b_ulock(p->nr, p->a, p->r) : mac_sys_b_psynch(p->nr, p->a, p->r);
        mac_bthread_remove(b);
    }
    atomic_store(&p->done, 1);
    return NULL;
}

static void push_start(pusher *p, uint64_t object, uint32_t qos, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2,
                       uint64_t a3, uint64_t a4)
{
    memset(p, 0, sizeof *p);
    p->object = object;
    p->qos = qos;
    p->nr = nr;
    uint64_t a[8] = { a0, a1, a2, a3, a4, 0, 0, 0 };
    memcpy(p->a, a, sizeof a);
    CHECK_EQ(pthread_create(&p->host, NULL, pusher_main, p), 0);
}

/** @brief The calling thread's current priority as thread_info's extended flavor gives it, after waiting up to two
 * seconds for it to become want. */
static uint32_t pri_becomes(uint32_t want)
{
    uint32_t got = 0;
    for (int i = 0; i < 2000; i++) {
        msg m;
        REQ(&m, MAC_NAME_THREAD, 5, 28);
        if (call(&m, 3612) != 0 || mt_simple(&m, 3612, 0x1200u) != 0)
            return 0;
        got = W(&m, 40 + 4 * 10);
        if (got == want || i == 1999)
            break;
        rl_sleep_ns(1000000);
    }
    return got;
}

TEST(a_thread_that_higher_threads_wait_on_runs_at_their_priority)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    mac_bthread *b = mac_bthread_self();
    CHECK(b != NULL);
    b->qos = 1;
    uint64_t l1 = mt_scratch() + 0x2000, l2 = l1 + 0x10, cw = l1 + 0x20, mx = l1 + 0x30;
    uint32_t w1 = mac_ipc_kernel_send(MAC_KO_THREAD, 0x7101);
    CHECK(w1 != 0);
    *(uint32_t *)mac_host(l1) = MAC_NAME_THREAD;
    *(uint32_t *)mac_host(l2) = w1;
    *(uint32_t *)mac_host(cw) = 9;
    msg m;
    REQ(&m, MAC_NAME_THREAD, 10, 5);
    CHECK_EQ(rc(&m, 3612), 0);
    CHECK_EQ(W(&m, 44), 4u);
    pusher p0, p1, p2, p3;
    push_start(&p0, 0x7100, 0, 515, 1, cw, 9, 0, 0);
    push_start(&p1, 0x7101, 1, 515, 2, l1, MAC_NAME_THREAD, 0, 0);
    rl_sleep_ns(50000000);
    CHECK_EQ(pri_becomes(4), 4u);
    CHECK_EQ(p1.err, 0);
    CHECK_EQ(p1.r[0], 0u);
    CHECK_EQ(atomic_load(&p1.done), 0);
    push_start(&p2, 0x7102, 5, 515, 2, l2, w1, 0, 0);
    rl_sleep_ns(50000000);
    CHECK_EQ(p2.err, 0);
    CHECK_EQ(p2.r[0], 0u);
    CHECK_EQ(atomic_load(&p2.done), 0);
    CHECK_EQ(pri_becomes(37), 37u);
    REQ(&m, MAC_NAME_THREAD, 10, 5);
    CHECK_EQ(rc(&m, 3612), 0);
    CHECK_EQ(W(&m, 44), 37u);
    CHECK_EQ(W(&m, 48), 37u);
    uint64_t a[8] = { 2 | 0x400, l2, 0, 0, 0, 0, 0, 0 }, r[2] = { 0, 0 };
    CHECK_EQ(mac_sys_b_ulock(516, a, r), 0);
    CHECK_EQ(pri_becomes(4), 4u);
    pthread_join(p2.host, NULL);
    CHECK_EQ(p2.err, 0);
    a[0] = 2;
    a[1] = l1;
    CHECK_EQ(mac_sys_b_ulock(516, a, r), 0);
    pthread_join(p1.host, NULL);
    CHECK_EQ(p1.err, 0);
    push_start(&p3, 0x7103, 0, 301, mx, 0x103, 0, 0x1000u + (uint64_t)mh_pid(), 0x80);
    CHECK_EQ(pri_becomes(31), 31u);
    uint64_t d[8] = { mx, 0x100, 0x100, 0, 0x80, 0, 0, 0 };
    CHECK_EQ(mac_sys_b_psynch(302, d, r), 0);
    CHECK_EQ(pri_becomes(4), 4u);
    pthread_join(p3.host, NULL);
    CHECK_EQ(p3.err, 0);
    CHECK_EQ(p3.r[0], 0x103u);
    a[0] = 1 | 0x100;
    a[1] = cw;
    CHECK_EQ(mac_sys_b_ulock(516, a, r), 0);
    pthread_join(p0.host, NULL);
    CHECK_EQ(p0.err, 0);
    b->qos = 0;
    end(t);
}

typedef struct {
    mac_bthread *thread;
    uint64_t addr;
    uint64_t seq;
    uint64_t owner;
    atomic_bool entered;
    atomic_bool returned;
    atomic_bool release;
    int err;
    uint64_t result[2];
} mutex_handoff;

static void *mutex_handoff_wait(void *arg)
{
    mutex_handoff *w = arg;
    mac_bthread_bind(w->thread);
    uint64_t a[8] = { w->addr, w->seq, 0, w->owner, 0, 0, 0, 0 };
    atomic_store(&w->entered, true);
    w->err = mac_sys_b_psynch(301, a, w->result);
    atomic_store(&w->returned, true);
    while (!atomic_load(&w->release))
        rl_sleep_ns(1000000);
    mac_bthread_bind(NULL);
    return NULL;
}

static void mutex_handoff_observe(atomic_bool *flag)
{
    for (int i = 0; i < 2000 && !atomic_load(flag); i++)
        rl_sleep_ns(1000000);
    CHECK(atomic_load(flag));
}

TEST(a_mutex_handoff_stops_a_waiter_with_an_unknown_owner_from_donating)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    mac_bthread *current = mac_bthread_self();
    CHECK(current != NULL);
    current->qos = 1;
    struct rl_thread *first = rl_thread_alloc();
    CHECK(first != NULL);
    uint32_t name;
    uint64_t object;
    CHECK(mac_thread_adopt(first, false, &name, &object));
    mac_bthread *low = mac_bthread_add(object), *high = mac_bthread_add(0x7110);
    CHECK(low && high);
    low->qos = 3;
    high->qos = 6;
    uint64_t addr = mt_scratch() + 0x2030;
    mutex_handoff a = { .thread = low, .addr = addr, .seq = 0x100,
                        .owner = 0x1000u + (uint64_t)mh_pid() + current->object };
    mutex_handoff b = { .thread = high, .addr = addr, .seq = 0x200, .owner = 0 };
    pthread_t ta, tb;
    CHECK_EQ(pthread_create(&ta, NULL, mutex_handoff_wait, &a), 0);
    CHECK_EQ(pri_becomes(20), 20u);
    CHECK_EQ(pthread_create(&tb, NULL, mutex_handoff_wait, &b), 0);
    mutex_handoff_observe(&b.entered);
    rl_sleep_ns(50000000);
    uint64_t drop[8] = { addr, 0x200, 0, 0, 0, 0, 0, 0 }, r[2] = { 0, 0 };
    CHECK_EQ(mac_sys_b_psynch(302, drop, r), 0);
    mutex_handoff_observe(&a.returned);
    CHECK_EQ(a.err, 0);
    CHECK_EQ(a.result[0], 0x203u);
    CHECK(!atomic_load(&b.returned));
    msg m;
    REQ(&m, name, 10, 5);
    CHECK_EQ(rc(&m, 3612), 0);
    CHECK_EQ(W(&m, 44), 37u);
    drop[2] = 0x100;
    CHECK_EQ(mac_sys_b_psynch(302, drop, r), 0);
    mutex_handoff_observe(&b.returned);
    CHECK_EQ(b.err, 0);
    CHECK_EQ(b.result[0], 0x203u);
    REQ(&m, name, 10, 5);
    CHECK_EQ(rc(&m, 3612), 0);
    uint32_t after = W(&m, 44);
    atomic_store(&a.release, true);
    atomic_store(&b.release, true);
    CHECK_EQ(pthread_join(ta, NULL), 0);
    CHECK_EQ(pthread_join(tb, NULL), 0);
    mac_bthread_remove(high);
    mac_bthread_remove(low);
    mac_thread_release(object);
    rl_thread_free(first);
    end(t);
    CHECK_EQ(after, 20u);
}

TEST(thread_get_state_of_the_calling_thread_reads_its_registers)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    for (unsigned i = 0; i < 31; i++)
        g_c->x[i] = 0x1000 + i;
    g_c->sp = 0x16fdff000;
    g_c->pc = 0x100002000;
    g_c->nzcv[0] = 1;
    g_c->nzcv[3] = 1;
    g_c->v[31].d[0] = 0x3131;
    static const struct {
        int32_t flavor;
        uint32_t count;
    } want[] = { { 0, 4 }, { 1, 70 }, { 2, 65 }, { 3, 0 }, { 4, 0 }, { 5, 0 }, { 6, 68 }, { 7, 4 }, { 8, 0 }, { 9, 0 },
                 { 10, 4 }, { 14, 0 }, { 15, 130 }, { 16, 0 }, { 17, 132 }, { 18, 0 }, { 26, 0 }, { 27, 1 }, { 28, 0 },
                 { 32, 0 } };
    msg m;
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        REQ(&m, MAC_NAME_THREAD, (uint32_t)want[i].flavor, 1296);
        CHECK_EQ(rc(&m, 3603), want[i].count ? 0 : 4);
        if (want[i].count)
            CHECK_EQ(W(&m, 36), want[i].count);
    }
    REQ(&m, MAC_NAME_THREAD, 6, 68);
    CHECK_EQ(rc(&m, 3603), 0);
    CHECK_EQ(W64(&m, 40), 0x1000u);
    CHECK_EQ(W64(&m, 40 + 8 * 30), 0x101eu);
    CHECK_EQ(W64(&m, 40 + 8 * 31), 0x16fdff000u);
    CHECK_EQ(W64(&m, 40 + 8 * 32), 0x100002004u);
    CHECK_EQ(W(&m, 40 + 8 * 33), 0x90001000u);
    CHECK_EQ(W(&m, 40 + 8 * 33 + 4), 1u);
    REQ(&m, MAC_NAME_THREAD, 7, 4);
    CHECK_EQ(rc(&m, 3603), 0);
    CHECK_EQ(W(&m, 48), 0x56000080u);
    REQ(&m, MAC_NAME_THREAD, 0, 4);
    CHECK_EQ(rc(&m, 3603), 0);
    uint32_t list[4] = { 1, 2, 3, 4 };
    CHECK_EQ(memcmp(&m.w[10], list, sizeof list), 0);
    REQ(&m, MAC_NAME_THREAD, 17, 132);
    CHECK_EQ(rc(&m, 3603), 0);
    CHECK_EQ(W64(&m, 40 + 16 * 31), 0x3131u);
    REQ(&m, MAC_NAME_THREAD, 1, 70);
    CHECK_EQ(rc(&m, 3601), 0);
    CHECK_EQ(W(&m, 40), 6u);
    CHECK_EQ(W(&m, 44), 68u);
    static const uint32_t short_cnt[][2] = { { 6, 67 }, { 7, 3 }, { 17, 131 }, { 15, 129 } };
    for (unsigned i = 0; i < 4; i++) {
        REQ(&m, MAC_NAME_THREAD, short_cnt[i][0], short_cnt[i][1]);
        CHECK_EQ(rc(&m, 3603), 4);
    }
    end(t);
}

TEST(thread_set_state_of_the_calling_thread_lands_when_its_trap_returns)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    g_c->pc = 0x100002000;
    msg m;
    REQ(&m, MAC_NAME_THREAD, 6, 68);
    CHECK_EQ(rc(&m, 3603), 0);
    uint32_t st[68];
    memcpy(st, &m.w[10], sizeof st);
    st[0] = 77;
    st[64] = 0x00003000;
    st[65] = 1;
    st[66] = 0x6000ffffu;
    uint32_t v[2 + 68] = { 6, 68 };
    memcpy(v + 2, st, sizeof st);
    mt_body(&m, MAC_NAME_THREAD, v, 70);
    CHECK_EQ(rc(&m, 3604), 0);
    CHECK_EQ(g_c->x[0], 77u);
    CHECK_EQ(g_c->nzcv[0], 0u);
    CHECK_EQ(g_c->nzcv[1], 1u);
    CHECK_EQ(g_c->nzcv[2], 1u);
    CHECK_EQ(mac_signal_check(g_c, g_c->pc + 4), RL_PENDING);
    CHECK_EQ(rl_common(g_c)->pend.pc, 0x100003000u);
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
    CHECK_EQ(mac_signal_check(g_c, g_c->pc + 4), RL_OK);
    mt_body(&m, MAC_NAME_THREAD, v, 69);
    m.w[9] = 67;
    CHECK_EQ(rc(&m, 3604), 4);
    uint32_t neon[2 + 132] = { 17, 132 };
    neon[2 + 4 * 5] = 0x55;
    neon[2 + 128] = 0x8000000fu;
    neon[2 + 129] = 0x01000000u;
    mt_body(&m, MAC_NAME_THREAD, neon, 134);
    CHECK_EQ(rc(&m, 3604), 0);
    CHECK_EQ(g_c->v[5].d[0], 0x55u);
    uint32_t dbg[2 + 130] = { 15, 130 };
    dbg[2 + 3] = 9;
    mt_body(&m, MAC_NAME_THREAD, dbg, 132);
    CHECK_EQ(rc(&m, 3604), 0);
    REQ(&m, MAC_NAME_THREAD, 15, 130);
    CHECK_EQ(rc(&m, 3603), 0);
    CHECK_EQ(W(&m, 52), 9u);
    uint32_t exc[2 + 4] = { 7, 4, 1, 2, 3, 4 };
    mt_body(&m, MAC_NAME_THREAD, exc, 6);
    CHECK_EQ(rc(&m, 3604), 0);
    REQ(&m, MAC_NAME_THREAD, 99, 0);
    CHECK_EQ(rc(&m, 3604), 4);
    end(t);
}

/** @brief A second guest thread: it traps once, then loops at its safe point until told to stop. */
typedef struct peer {
    struct rl_thread *t;
    pthread_t host;
    atomic_int ready;
    atomic_int stop;
    _Atomic uint64_t moved_to;
    atomic_int loops;
} peer;

static void *peer_main(void *arg)
{
    peer *p = arg;
    rl_thread_bind(p->t);
    rl_ctx *c = p->t->ctx;
    c->x[19] = 0x1919;
    c->sp = 0x16f000000;
    c->pc = 0x100004000;
    mac_thread_enter(c, 0x100004004);
    atomic_store(&p->ready, 1);
    uint64_t resume = 0x100004004;
    while (!atomic_load(&p->stop)) {
        bool moved = false;
        uint64_t r = resume;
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

static uint32_t peer_name(void)
{
    msg m;
    EMPTY(&m, MAC_NAME_TASK);
    if (call(&m, 3402) != 0 || W(&m, 40) != 2)
        return 0;
    uint32_t names[2] = { 0, 0 };
    mac_copyin(names, W64(&m, 28), 8);
    return names[0] == MAC_NAME_THREAD ? names[1] : names[0];
}

TEST(another_thread_is_held_at_its_safe_point_for_its_state_and_suspension)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    peer p;
    memset(&p, 0, sizeof p);
    p.t = rl_thread_alloc();
    CHECK(p.t != NULL);
    CHECK_EQ(pthread_create(&p.host, NULL, peer_main, &p), 0);
    while (!atomic_load(&p.ready))
        rl_host_yield();
    uint32_t th = peer_name();
    CHECK(th != 0 && th != MAC_NAME_THREAD);
    msg m;
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3606), 5);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3605), 0);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3605), 0);
    REQ(&m, th, 3, 10);
    CHECK_EQ(rc(&m, 3612), 0);
    CHECK_EQ(W(&m, 72), 2u);
    REQ(&m, th, 6, 68);
    CHECK_EQ(rc(&m, 3603), 0);
    CHECK_EQ(W64(&m, 40 + 8 * 19), 0x1919u);
    CHECK_EQ(W64(&m, 40 + 8 * 31), 0x16f000000u);
    CHECK_EQ(W64(&m, 40 + 8 * 32), 0x100004004u);
    REQ(&m, th, 3, 10);
    CHECK_EQ(rc(&m, 3612), 0);
    CHECK_EQ(W(&m, 64), 3u);
    CHECK_EQ(W(&m, 68), 1u);
    int loops = atomic_load(&p.loops);
    uint32_t st[2 + 68] = { 6, 68 };
    memcpy(st + 2, &m.w[10], 4 * 68);
    REQ(&m, th, 6, 68);
    CHECK_EQ(rc(&m, 3603), 0);
    memcpy(st + 2, &m.w[10], 4 * 68);
    st[2 + 0] = 7;
    st[2 + 64] = 0x00008000;
    st[2 + 65] = 1;
    mt_body(&m, th, st, 70);
    CHECK_EQ(rc(&m, 3604), 0);
    CHECK_EQ(p.t->ctx->x[0], 7u);
    CHECK_EQ(atomic_load(&p.loops), loops);
    CHECK_EQ(atomic_load(&p.moved_to), 0u);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3606), 0);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3606), 0);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3606), 5);
    while (atomic_load(&p.moved_to) == 0)
        rl_host_yield();
    CHECK_EQ(atomic_load(&p.moved_to), 0x100008000u);
    EMPTY(&m, th);
    CHECK_EQ(call(&m, 3632), 0u);
    mt_complex(&m, 3632, 40, 1);
    uint32_t tok = W(&m, 28);
    REQ(&m, th, 3, 10);
    CHECK_EQ(rc(&m, 3612), 0);
    CHECK_EQ(W(&m, 72), 1u);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3633), 4);
    EMPTY(&m, tok);
    CHECK_EQ(rc(&m, 3633), 0);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3600), 53);
    atomic_store(&p.stop, 1);
    pthread_join(p.host, NULL);
    rl_thread_free(p.t);
    end(t);
}

/** @brief A guest thread that traps once, then loops in guest code with no trap, checking only its preemption budget
 * as lifted code's back edges do and taking the safe point (mac_signal_check) when the budget has run out. */
typedef struct spinner {
    struct rl_thread *t;
    pthread_t host;
    atomic_int ready;
    atomic_int stop;
    atomic_long spins;
    atomic_int points;
} spinner;

static void *spinner_main(void *arg)
{
    spinner *p = arg;
    rl_thread_bind(p->t);
    rl_ctx *c = p->t->ctx;
    rl_preempt_clear(c);
    c->x[20] = 0x2020;
    c->sp = 0x16e000000;
    c->pc = 0x100005000;
    mac_thread_enter(c, 0x100005004);
    uint64_t r = 0x100005004;
    bool moved = false;
    mac_thread_point(c, &r, &moved);
    atomic_store(&p->ready, 1);
    while (!atomic_load(&p->stop)) {
        atomic_fetch_add(&p->spins, 1);
        c->x[21] = (uint64_t)atomic_load(&p->spins);
        if (rl_time_spent(rl_ctx_time(c))) {
            atomic_fetch_add(&p->points, 1);
            c->pc = 0x100005010;
            if (mac_signal_check(c, c->pc) != RL_OK)
                break;
        }
    }
    rl_thread_bind(NULL);
    return NULL;
}

TEST(a_thread_spinning_without_traps_is_stopped_at_its_next_preemption_check)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    spinner p;
    memset(&p, 0, sizeof p);
    p.t = rl_thread_alloc();
    CHECK(p.t != NULL);
    CHECK_EQ(pthread_create(&p.host, NULL, spinner_main, &p), 0);
    while (!atomic_load(&p.ready))
        rl_host_yield();
    uint32_t th = peer_name();
    CHECK(th != 0 && th != MAC_NAME_THREAD);
    msg m;
    REQ(&m, th, 6, 68);
    CHECK_EQ(rc(&m, 3603), 0);
    CHECK_EQ(W64(&m, 40 + 8 * 20), 0x2020u);
    CHECK_EQ(W64(&m, 40 + 8 * 32), 0x100005010u);
    CHECK(atomic_load(&p.points) >= 1);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3605), 0);
    long a = atomic_load(&p.spins);
    for (int i = 0; i < 2000; i++)
        rl_host_yield();
    CHECK_EQ(atomic_load(&p.spins), a);
    REQ(&m, th, 6, 68);
    CHECK_EQ(rc(&m, 3603), 0);
    CHECK_EQ(W64(&m, 40 + 8 * 21), (uint64_t)a);
    uint32_t st[2 + 68] = { 6, 68 };
    memcpy(st + 2, &m.w[10], 4 * 68);
    st[2 + 2 * 22] = 0x2222;
    mt_body(&m, th, st, 70);
    CHECK_EQ(rc(&m, 3604), 0);
    CHECK_EQ(p.t->ctx->x[22], 0x2222u);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3606), 0);
    while (atomic_load(&p.spins) == a)
        rl_host_yield();
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 3407), 0);
    long b = atomic_load(&p.spins);
    for (int i = 0; i < 2000; i++)
        rl_host_yield();
    CHECK_EQ(atomic_load(&p.spins), b);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 3408), 0);
    while (atomic_load(&p.spins) == b)
        rl_host_yield();
    atomic_store(&p.stop, 1);
    pthread_join(p.host, NULL);
    rl_thread_free(p.t);
    end(t);
}

TEST(a_thread_create_thread_waits_unstarted_and_terminates_into_a_dead_name)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    msg m;
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(call(&m, 3411), 0u);
    mt_complex(&m, 3411, 40, 1);
    uint32_t th = W(&m, 28);
    CHECK(th != 0 && th != MAC_NAME_THREAD);
    REQ(&m, th, 3, 10);
    CHECK_EQ(rc(&m, 3612), 0);
    uint32_t basic[10] = { 0, 0, 0, 0, 0, 1, 4, 1, 1, 0 };
    CHECK_EQ(memcmp(&m.w[10], basic, sizeof basic), 0);
    REQ(&m, th, 4, 6);
    CHECK_EQ(rc(&m, 3612), 0);
    CHECK(W64(&m, 40) != 0x1000u + mh_pid());
    CHECK_EQ(W64(&m, 48), 0u);
    REQ(&m, th, 6, 68);
    CHECK_EQ(rc(&m, 3603), 0);
    for (unsigned i = 0; i < 66; i++)
        CHECK_EQ(m.w[10 + i], 0u);
    CHECK_EQ(W(&m, 40 + 4 * 66), 0x1000u);
    CHECK_EQ(W(&m, 40 + 4 * 67), 1u);
    REQ(&m, th, 7, 4);
    CHECK_EQ(rc(&m, 3603), 0);
    CHECK_EQ(W(&m, 48), 0u);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(call(&m, 3402), 0u);
    CHECK_EQ(W(&m, 40), 2u);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3606), 0);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3606), 5);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3605), 0);
    EMPTY(&m, th);
    CHECK_EQ(rc(&m, 3600), 0);
    CHECK_EQ(mt_type(th), (uint32_t)MAC_TYPE_DEAD_NAME);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(call(&m, 3402), 0u);
    CHECK_EQ(W(&m, 40), 1u);
    end(t);
}

TEST(thread_terminate_of_the_last_thread_ends_the_process_with_status_0)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    msg m;
    EMPTY(&m, MAC_NAME_THREAD);
    CHECK_EQ(rc(&m, 3600), 0);
    CHECK_EQ(mac_signal_check(g_c, g_c->pc + 4), RL_PENDING);
    CHECK_EQ(rl_common(g_c)->pend.kind, (uint32_t)RL_PEND_EXIT_PROCESS);
    CHECK_EQ(rl_common(g_c)->pend.code, 0u);
    rl_common(g_c)->pend.kind = RL_PEND_NONE;
    end(t);
}

TEST(special_and_exception_ports_of_a_thread)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    msg m;
    static const int32_t get[6] = { 4, 53, 0, 0, 4, 4 };
    for (uint32_t w = 0; w < 6; w++) {
        REQ(&m, MAC_NAME_THREAD, w);
        CHECK_EQ(call(&m, 3610), 0u);
        if (get[w]) {
            CHECK_EQ(mt_simple(&m, 3610, 0x1200u), get[w]);
            continue;
        }
        mt_complex(&m, 3610, 40, 1);
        CHECK(W(&m, 28) != 0);
    }
    uint32_t r1 = mt_port();
    static const int32_t set[6] = { 4, 8, 4, 4, 4, 4 };
    for (uint32_t w = 0; w < 6; w++) {
        PORT_REQ(&m, MAC_NAME_THREAD, r1, MAC_MSGT_COPY_SEND, &w, 1);
        CHECK_EQ(rc(&m, 3611), set[w]);
    }
    REQ(&m, MAC_NAME_THREAD, 0x3ffe);
    CHECK_EQ(call(&m, 3614), 0u);
    mt_complex(&m, 3614, 424, 32);
    CHECK_EQ(W(&m, 420), 0u);
    uint32_t v[3] = { 0x2, 1, 0 };
    PORT_REQ(&m, MAC_NAME_THREAD, r1, MAC_MSGT_COPY_SEND, v, 3);
    CHECK_EQ(rc(&m, 3613), 0);
    v[0] = 0x2000;
    PORT_REQ(&m, MAC_NAME_THREAD, r1, MAC_MSGT_COPY_SEND, v, 3);
    CHECK_EQ(rc(&m, 3613), 0);
    REQ(&m, MAC_NAME_THREAD, 0x3ffe);
    CHECK_EQ(call(&m, 3614), 0u);
    mt_complex(&m, 3614, 448, 32);
    CHECK_EQ(W(&m, 424), 0x2002u);
    CHECK_EQ(W(&m, 28), r1);
    CHECK_EQ(W(&m, 428), 0x1ffcu);
    v[0] = 0x2;
    PORT_REQ(&m, MAC_NAME_THREAD, 0, MAC_MSGT_COPY_SEND, v, 3);
    CHECK_EQ(call(&m, 3615), 0u);
    mt_complex(&m, 3615, 436, 32);
    CHECK_EQ(W(&m, 420), 1u);
    CHECK_EQ(W(&m, 28), r1);
    REQ(&m, MAC_NAME_THREAD, 0x3ffe);
    CHECK_EQ(rc(&m, 3630), 0);
    CHECK_EQ(W(&m, 4), 100u);
    CHECK_EQ(W(&m, 36), 3u);
    uint32_t masks[3] = { 2, 0x1ffc, 0x2000 };
    CHECK_EQ(memcmp(&m.w[10], masks, sizeof masks), 0);
    CHECK_EQ(W64(&m, 52), 0u);
    CHECK(W64(&m, 68) != 0);
    PORT_REQ(&m, MAC_NAME_THREAD, 0, MAC_MSGT_COPY_SEND, v, 3);
    CHECK_EQ(rc(&m, 3631), 53);
    end(t);
}

TEST(thread_policies_and_the_rest_of_the_routines)
{
    g_c = NULL;
    struct rl_thread *t = begin();
    msg m;
    static const int32_t get[17] = { 4, 0, 0, 0, 46, 4, 2, 0, 0, 0, 0, 0, 4, 4, 4, 4, 4 };
    for (uint32_t f = 0; f < 17; f++) {
        REQ(&m, MAC_NAME_THREAD, f, 16, 0);
        CHECK_EQ(rc(&m, 3618), get[f]);
        if (!get[f]) {
            CHECK_EQ(W(&m, 4), 108u);
            CHECK_EQ(W(&m, 36), 16u);
        }
    }
    REQ(&m, MAC_NAME_THREAD, 1, 16, 0);
    rc(&m, 3618);
    CHECK_EQ(W(&m, 40), 1u);
    REQ(&m, MAC_NAME_THREAD, 2, 16, 0);
    rc(&m, 3618);
    uint32_t tc[4] = { 0, 120000, 240000, 1 };
    CHECK_EQ(memcmp(&m.w[10], tc, sizeof tc), 0);
    REQ(&m, MAC_NAME_THREAD, 10, 16, 0);
    rc(&m, 3618);
    CHECK_EQ(W(&m, 56), 0x61u);
    REQ(&m, MAC_NAME_THREAD, 9, 16, 0);
    rc(&m, 3618);
    CHECK_EQ(W(&m, 40), 4u);
    REQ(&m, MAC_NAME_THREAD, 9, 16, 1);
    rc(&m, 3618);
    CHECK_EQ(W(&m, 40), 0u);
    CHECK_EQ(W(&m, 104), 1u);
    static const struct {
        uint32_t v[6];
        uint32_t n;
        int32_t ret;
    } set[] = { { { 1, 1, 0 }, 3, 0 },  { { 3, 1, 5 }, 3, 0 },  { { 4, 1, 7 }, 3, 46 }, { { 2, 4, 1000, 500, 1000, 1 }, 6, 4 },
                { { 5, 1, 0 }, 3, 4 },  { { 8, 1, 0 }, 3, 0 },  { { 9, 1, 0 }, 3, 4 },  { { 99, 1, 0 }, 3, 4 } };
    for (unsigned i = 0; i < sizeof set / sizeof *set; i++) {
        mt_body(&m, MAC_NAME_THREAD, set[i].v, set[i].n);
        CHECK_EQ(rc(&m, 3617), set[i].ret);
    }
    REQ(&m, MAC_NAME_THREAD, 1, 16, 0);
    rc(&m, 3618);
    CHECK_EQ(W(&m, 40), 0u);
    REQ(&m, MAC_NAME_THREAD, 3, 16, 0);
    rc(&m, 3618);
    CHECK_EQ(W(&m, 40), 5u);
    REQ(&m, MAC_NAME_THREAD, 1, 0);
    CHECK_EQ(rc(&m, 3617), 0);
    REQ(&m, MAC_NAME_THREAD, 1, 16, 0);
    rc(&m, 3618);
    CHECK_EQ(W(&m, 40), 1u);
    static const struct {
        int32_t id;
        int32_t ret;
    } empty[] = { { 3607, 0 }, { 3608, 0 }, { 3609, 36 }, { 3606, 5 }, { 3622, MT_MIG_BAD_ID }, { 3623, MT_MIG_BAD_ID } };
    for (unsigned i = 0; i < sizeof empty / sizeof *empty; i++) {
        EMPTY(&m, MAC_NAME_THREAD);
        CHECK_EQ(rc(&m, empty[i].id), empty[i].ret);
    }
    REQ(&m, MAC_NAME_THREAD, 1, 5, 0, 0, 0, 0, 0, 0);
    CHECK_EQ(rc(&m, 3616), 4);
    REQ(&m, MAC_NAME_THREAD, 0);
    CHECK_EQ(rc(&m, 3620), MT_MIG_BAD_ID);
    REQ(&m, MAC_NAME_THREAD, 0);
    CHECK_EQ(call(&m, 3625), 0u);
    mt_complex(&m, 3625, 40, 1);
    CHECK_EQ(W(&m, 28), 0u);
    PORT_REQ(&m, MAC_NAME_THREAD, 0, MAC_MSGT_COPY_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3626), 0);
    g_c->pc = 0x100002000;
    REQ(&m, MAC_NAME_THREAD, 6, 68);
    rc(&m, 3603);
    uint32_t cv[3 + 68 + 1] = { 1, 6, 68 };
    memcpy(cv + 3, &m.w[10], 4 * 68);
    cv[3 + 68] = 68;
    mt_body(&m, MAC_NAME_THREAD, cv, 72);
    CHECK_EQ(rc(&m, 3628), 0);
    CHECK_EQ(W(&m, 36), 68u);
    CHECK_EQ(memcmp(&m.w[10], cv + 3, 4 * 68), 0);
    end(t);
}
