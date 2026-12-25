/**
 * @file test_mach_timer.c
 * @brief The timer and scheduling traps of an arm64 process against what the Mac answers (oracle timer1.c and
 * host2.c on Mac14,3, macOS 26.4.1): mk_timer create, arm, arm_leeway, cancel and destroy with the expiry message the
 * kernel sends, swtch_pri, swtch, thread_switch, clock_sleep_trap, mach_wait_until, mach_timebase_info and
 * semaphore_signal_thread. Timing checks only bound from below, or by half a second for what must come at once.
 */
#include "mig_test.h"

#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

enum {
    MS = 24000,
    RCV_TIMED_OUT = 0x10004003,
};

static uint64_t trap(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    uint64_t a[8] = { a0, a1, a2, a3, a4, 0, 0, 0 };
    return mac_mach(NULL, NULL, nr, a);
}

static uint64_t now(void) { return mac_ticks(NULL); }

static uint64_t ns_now(void) { return rl_clock_ns(); }

static void nap(uint32_t ms)
{
    struct timespec t = { 0, (long)ms * 1000000 };
    nanosleep(&t, NULL);
}

static bool fresh(void)
{
    mac_ipc_reset();
    return mt_scratch() != 0;
}

#define FRESH() CHECK(fresh())

static uint32_t receive(uint32_t name, int64_t timeout_ns, mac_msg *out)
{
    mac_rcv r = { .name = name, .size = 4096, .trailer = 8, .timeout_ns = timeout_ns };
    return mac_ipc_msg_receive(&r, out);
}

static uint32_t status(uint32_t name, int k)
{
    uint32_t info[10] = { 0 }, n = 10;
    return mac_ipc_get_attributes(name, 2, info, &n) == 0 ? info[k] : 0xffffffffu;
}

static uint64_t *guest_u64(void) { return (uint64_t *)mac_host(mt_scratch() + 0x2000); }

TEST(mk_timer_create_gives_a_receive_right_the_kernel_sends_to)
{
    FRESH();
    uint32_t t = (uint32_t)trap(91, 0, 0, 0, 0, 0);
    CHECK(t != 0);
    CHECK_EQ(mt_type(t), MAC_TYPE_RECEIVE);
    CHECK_EQ(status(t, 2), 1u);
    CHECK_EQ(status(t, 3), 5u);
    CHECK_EQ(status(t, 6), 1u);
    mac_ko ko = MAC_KO_NONE;
    CHECK_EQ(mac_ipc_kobject_kind(t, &ko), 0);
    CHECK_EQ(ko, MAC_KO_TIMER);
}

TEST(mk_timer_arm_delivers_the_expiry_message_at_the_deadline)
{
    FRESH();
    uint32_t t = (uint32_t)trap(91, 0, 0, 0, 0, 0);
    uint64_t t0 = ns_now();
    CHECK_EQ(trap(93, t, now() + 10 * MS, 0, 0, 0), 0u);
    mac_msg r;
    CHECK_EQ(receive(t, 2000000000, &r), 0u);
    CHECK(ns_now() - t0 >= 10000000);
    CHECK_EQ(r.bits, 0x1100u);
    CHECK_EQ(r.size, 48u);
    CHECK_EQ(r.remote, 0u);
    CHECK_EQ(r.local, t);
    CHECK_EQ(r.id, 0);
    CHECK_EQ(r.blen, 24u);
    static const uint8_t zero[24];
    CHECK(memcmp(r.body, zero, 24) == 0);
    mac_msg_release(&r);
    CHECK_EQ(mt_type(t), MAC_TYPE_RECEIVE);
    CHECK_EQ(status(t, 1), 1u);
    for (int k = 0; k < 2; k++) {
        t0 = ns_now();
        CHECK_EQ(trap(93, t, k ? 0 : now() - 100, 0, 0, 0), 0u);
        CHECK_EQ(receive(t, 2000000000, &r), 0u);
        CHECK(ns_now() - t0 < 500000000);
        mac_msg_release(&r);
    }
}

TEST(mk_timer_queues_one_expiry_message_at_a_time)
{
    FRESH();
    uint32_t t = (uint32_t)trap(91, 0, 0, 0, 0, 0);
    uint64_t n = now();
    CHECK_EQ(trap(93, t, n + 5 * MS, 0, 0, 0), 0u);
    CHECK_EQ(trap(93, t, n + 6 * MS, 0, 0, 0), 0u);
    nap(60);
    CHECK_EQ(status(t, 4), 1u);
    mac_msg r;
    CHECK_EQ(receive(t, 0, &r), 0u);
    mac_msg_release(&r);
    CHECK_EQ(receive(t, 0, &r), (uint32_t)RCV_TIMED_OUT);
    CHECK_EQ(trap(93, t, 0, 0, 0, 0), 0u);
    nap(30);
    CHECK_EQ(trap(93, t, 0, 0, 0, 0), 0u);
    nap(30);
    CHECK_EQ(status(t, 4), 1u);
}

TEST(mk_timer_cancel_returns_the_armed_deadline_with_its_leeway)
{
    FRESH();
    uint32_t t = (uint32_t)trap(91, 0, 0, 0, 0, 0);
    uint64_t at = mt_scratch() + 0x2000, *res = guest_u64();
    uint64_t dl = now() + 2000 * MS;
    CHECK_EQ(trap(93, t, dl, 0, 0, 0), 0u);
    *res = 77;
    CHECK_EQ(trap(94, t, at, 0, 0, 0), 0u);
    CHECK_EQ(*res, dl + 10 * MS);
    *res = 77;
    CHECK_EQ(trap(94, t, at, 0, 0, 0), 0u);
    CHECK_EQ(*res, 0u);
    CHECK_EQ(trap(94, t, 0, 0, 0, 0), 0u);
    CHECK_EQ(trap(93, t, dl, 0, 0, 0), 0u);
    CHECK_EQ(trap(94, t, 8, 0, 0, 0), 5u);
    *res = 77;
    CHECK_EQ(trap(94, t, at, 0, 0, 0), 0u);
    CHECK_EQ(*res, 0u);
    static const struct {
        uint64_t flags, leeway, slop;
    } lw[] = { { 0, 0, 10 * MS }, { 0, MS, 10 * MS }, { 0, 50 * MS, 50 * MS }, { 1, 0, 0 },
               { 1, 5 * MS, 5 * MS }, { 2, 5 * MS, 10 * MS }, { 4, 50 * MS, 50 * MS } };
    for (unsigned i = 0; i < sizeof lw / sizeof *lw; i++) {
        dl = now() + 2000 * MS;
        CHECK_EQ(trap(95, t, lw[i].flags, dl, lw[i].leeway, 0), 0u);
        CHECK_EQ(trap(94, t, at, 0, 0, 0), 0u);
        CHECK_EQ(*res - dl, lw[i].slop);
    }
    uint64_t before = now();
    dl = before + 4 * MS;
    CHECK_EQ(trap(93, t, dl, 0, 0, 0), 0u);
    CHECK_EQ(trap(94, t, at, 0, 0, 0), 0u);
    CHECK(*res - dl <= 2 * MS);
    CHECK(*res - dl >= MS);
    mac_msg r;
    CHECK_EQ(receive(t, 50000000, &r), (uint32_t)RCV_TIMED_OUT);
}

TEST(mk_timer_traps_check_the_right_as_the_mac)
{
    FRESH();
    uint32_t p = mt_port(), ps = 0;
    CHECK(p);
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps), 0);
    for (uint32_t nr = 92; nr <= 94; nr++)
        CHECK_EQ(trap(nr, p, 0, 0, 0, 0), 4u);
    CHECK_EQ(trap(95, p, 0, 0, 0, 0), 4u);
    CHECK_EQ(trap(93, 0x1234, 0, 0, 0, 0), 15u);
    CHECK_EQ(trap(93, 0, 0, 0, 0, 0), 15u);
    CHECK_EQ(trap(92, 0x1234, 0, 0, 0, 0), 15u);
    CHECK_EQ(trap(93, MAC_NAME_HOST, 0, 0, 0, 0), 17u);
    CHECK_EQ(trap(92, MAC_NAME_HOST, 0, 0, 0, 0), 17u);
    CHECK_EQ(trap(93, ps, 0, 0, 0, 0), 17u);
    CHECK_EQ(trap(92, ps, 0, 0, 0, 0), 17u);
}

TEST(mk_timer_destroy_and_a_timer_in_a_port_set)
{
    FRESH();
    uint32_t t = (uint32_t)trap(91, 0, 0, 0, 0, 0);
    CHECK_EQ(trap(93, t, 0, 0, 0, 0), 0u);
    for (int i = 0; i < 100 && status(t, 4) == 0; i++)
        nap(5);
    CHECK_EQ(status(t, 4), 1u);
    CHECK_EQ(trap(92, t, 0, 0, 0, 0), 0u);
    uint32_t ty = 0;
    CHECK_EQ(mac_ipc_type(t, &ty), 15);
    uint32_t t2 = (uint32_t)trap(91, 0, 0, 0, 0, 0);
    CHECK_EQ(trap(93, t2, now() + 20 * MS, 0, 0, 0), 0u);
    CHECK_EQ(mac_ipc_mod_refs(t2, MAC_RIGHT_RECEIVE, -1), 0);
    CHECK_EQ(mac_ipc_type(t2, &ty), 15);
    nap(40);
    uint32_t t3 = (uint32_t)trap(91, 0, 0, 0, 0, 0), ps = 0;
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps), 0);
    CHECK_EQ(mac_ipc_insert_member(t3, ps), 0);
    CHECK_EQ(trap(93, t3, now() + 5 * MS, 0, 0, 0), 0u);
    mac_msg r;
    CHECK_EQ(receive(ps, 2000000000, &r), 0u);
    CHECK_EQ(r.local, t3);
    mac_msg_release(&r);
    CHECK_EQ(trap(92, t3, 0, 0, 0, 0), 0u);
}

TEST(swtch_and_thread_switch_answer_as_the_mac)
{
    FRESH();
    CHECK_EQ(trap(59, 0, 0, 0, 0, 0), 1u);
    CHECK_EQ(trap(60, 0, 0, 0, 0, 0), 1u);
    CHECK_EQ(trap(59, 127, 0, 0, 0, 0), 1u);
    for (uint64_t o = 0; o <= 5; o++)
        CHECK_EQ(trap(61, 0, o, 0, 0, 0), 0u);
    static const uint64_t bad[] = { 6, 7, 0xffffffffu, 99 };
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(trap(61, 0, bad[i], 0, 0, 0), 4u);
    CHECK_EQ(trap(61, 0x1234, 0, 0, 0, 0), 0u);
    CHECK_EQ(trap(61, MAC_NAME_TASK, 2, 1, 0, 0), 0u);
    static const struct {
        uint64_t option, time, ns;
    } waits[] = { { 2, 10, 10000000 }, { 5, 10, 10000000 }, { 3, 3000, 3000000 } };
    for (unsigned i = 0; i < 3; i++) {
        uint64_t t0 = ns_now();
        CHECK_EQ(trap(61, 0, waits[i].option, waits[i].time, 0, 0), 0u);
        CHECK(ns_now() - t0 >= waits[i].ns);
    }
}

static void sys_time(uint32_t *sec, uint32_t *nsec)
{
    msg m;
    EMPTY(&m, MAC_NAME_SYSTEM_CLOCK);
    mt_send(NULL, &m, 1000, sizeof m.w);
    *sec = W(&m, 36);
    *nsec = W(&m, 40);
}

static uint64_t ts_ns(uint32_t sec, uint32_t nsec) { return (uint64_t)sec * 1000000000u + nsec; }

TEST(clock_sleep_trap_sleeps_on_the_system_clock)
{
    FRESH();
    uint64_t at = mt_scratch() + 0x2000;
    uint32_t *w = (uint32_t *)mac_host(at), s0, n0;
    sys_time(&s0, &n0);
    uint64_t t0 = ns_now();
    w[0] = w[1] = 7;
    CHECK_EQ(trap(62, 0, 1, 0, 20000000, at), 0u);
    CHECK(ns_now() - t0 >= 20000000);
    CHECK(ts_ns(w[0], w[1]) >= ts_ns(s0, n0) + 20000000);
    uint32_t s1, n1;
    sys_time(&s1, &n1);
    CHECK(ts_ns(w[0], w[1]) <= ts_ns(s1, n1));
    uint64_t target = ts_ns(s1, n1) + 10000000;
    t0 = ns_now();
    CHECK_EQ(trap(62, MAC_NAME_SYSTEM_CLOCK, 0, target / 1000000000, target % 1000000000, at), 0u);
    CHECK(ns_now() - t0 >= 5000000);
    CHECK(ts_ns(w[0], w[1]) >= target);
    t0 = ns_now();
    CHECK_EQ(trap(62, MAC_NAME_SYSTEM_CLOCK, 0, 1, 5, at), 0u);
    CHECK(ns_now() - t0 < 500000000);
    CHECK(ts_ns(w[0], w[1]) >= ts_ns(s1, n1));
    CHECK_EQ(trap(62, 0, 1, 0xfffffffbu, 0, at), 0u);
    CHECK(ts_ns(w[0], w[1]) >= ts_ns(s1, n1));
    static const struct {
        uint64_t name, type, sec, nsec;
        uint32_t kr, w0, w1;
    } bad[] = {
        { MAC_NAME_CALENDAR_CLOCK, 1, 0, 1000, 5, 7, 7 },
        { 0x1234, 1, 0, 1000, 4, 7, 7 },
        { MAC_NAME_HOST, 1, 0, 1000, 4, 7, 7 },
        { 0, 2, 3, 4, 18, 3, 4 },
        { 0, 0x101, 3, 4, 18, 3, 4 },
        { 0, 1, 3, 1000000000, 18, 3, 1000000000 },
        { 0, 1, 3, 0xffffffffu, 18, 3, 0xffffffffu },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        w[0] = w[1] = 7;
        CHECK_EQ(trap(62, bad[i].name, bad[i].type, bad[i].sec, bad[i].nsec, at), bad[i].kr);
        CHECK_EQ(w[0], bad[i].w0);
        CHECK_EQ(w[1], bad[i].w1);
    }
    CHECK_EQ(trap(62, 0, 1, 0, 1000, 8), 0u);
    CHECK_EQ(trap(62, 0, 1, 0, 1000, 0), 0u);
}

TEST(mach_wait_until_and_the_timebase)
{
    FRESH();
    uint64_t t0 = ns_now();
    CHECK_EQ(trap(90, now() - 1000, 0, 0, 0, 0), 0u);
    CHECK(ns_now() - t0 < 500000000);
    t0 = ns_now();
    CHECK_EQ(trap(90, now() + 15 * MS, 0, 0, 0, 0), 0u);
    CHECK(ns_now() - t0 >= 15000000);
    uint64_t at = mt_scratch() + 0x2000;
    uint32_t *w = (uint32_t *)mac_host(at);
    w[0] = w[1] = 0;
    CHECK_EQ(trap(89, at, 0, 0, 0, 0), 0u);
    CHECK_EQ(w[0], 125u);
    CHECK_EQ(w[1], 3u);
    CHECK_EQ(trap(89, 8, 0, 0, 0, 0), 0u);
}

static struct {
    uint32_t sem;
    _Atomic uint32_t name;
    _Atomic uint32_t kr;
    atomic_bool done;
} g_w;

static void *waiter(void *arg)
{
    (void)arg;
    struct rl_thread *t = rl_thread_alloc();
    if (t)
        rl_thread_bind(t);
    atomic_store(&g_w.name, mac_thread_self_name());
    atomic_store(&g_w.kr, mac_sem_wait(g_w.sem, -1));
    atomic_store(&g_w.done, true);
    if (t) {
        rl_thread_bind(NULL);
        rl_thread_free(t);
    }
    return NULL;
}

static bool start_waiter(pthread_t *th, uint32_t sem)
{
    g_w.sem = sem;
    atomic_store(&g_w.name, 0u);
    atomic_store(&g_w.done, false);
    if (pthread_create(th, NULL, waiter, NULL) != 0)
        return false;
    for (int i = 0; i < 400 && (mac_sem_waiters(sem) < 1 || !atomic_load(&g_w.name)); i++)
        nap(5);
    return mac_sem_waiters(sem) == 1;
}

TEST(semaphore_signal_thread_wakes_that_thread_or_answers_not_waiting)
{
    FRESH();
    struct rl_thread *self = rl_thread_alloc();
    CHECK(self != NULL);
    rl_thread_bind(self);
    uint32_t s = mac_sem_create(0), s2 = mac_sem_create(0), me = mac_thread_self_name();
    CHECK(s && s2 && me);
    CHECK_EQ(trap(35, s, 0, 0, 0, 0), 48u);
    CHECK_EQ(trap(35, s, me, 0, 0, 0), 48u);
    CHECK_EQ(trap(35, s, 0x1234, 0, 0, 0), 4u);
    CHECK_EQ(trap(35, s, MAC_NAME_TASK, 0, 0, 0), 4u);
    CHECK_EQ(trap(35, 0x1234, 0, 0, 0, 0), 15u);
    CHECK_EQ(trap(35, 0x1234, 0x1234, 0, 0, 0), 4u);
    CHECK_EQ(trap(35, 0, 0, 0, 0, 0), 15u);
    CHECK_EQ(mac_sem_count(s), 0);
    pthread_t th;
    CHECK(start_waiter(&th, s));
    uint32_t other = atomic_load(&g_w.name);
    CHECK(other != me);
    CHECK_EQ(trap(35, s2, other, 0, 0, 0), 48u);
    CHECK_EQ(trap(35, s, me, 0, 0, 0), 48u);
    CHECK_EQ(trap(35, s, other, 0, 0, 0), 0u);
    pthread_join(th, NULL);
    CHECK(atomic_load(&g_w.done));
    CHECK_EQ(atomic_load(&g_w.kr), 0u);
    CHECK_EQ(mac_sem_count(s), 0);
    CHECK(start_waiter(&th, s));
    CHECK_EQ(trap(35, s, 0, 0, 0, 0), 0u);
    pthread_join(th, NULL);
    CHECK_EQ(atomic_load(&g_w.kr), 0u);
    CHECK_EQ(mac_sem_count(s), 0);
    CHECK_EQ(mac_sem_destroy(s2), 0u);
    CHECK_EQ(trap(35, s2, 0, 0, 0, 0), 15u);
    rl_thread_bind(NULL);
    rl_thread_free(self);
    mac_ipc_reset();
}
