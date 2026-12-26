/**
 * @file test_bsd_b.c
 * @brief bsd_b_cases.h's scenarios through relift's layer (mac_bsd with guest memory in the layer's space): the same
 * assertions tests/oracle/bsd_b_oracle.c checks against the Mac's kernel.
 */
#include "bsd_b_threads.h"
#include "mac_priv.h"
#include "mach_ipc.h"
#include "runner.h"

#if defined(__APPLE__)
#define BT_LINK_MODES true
#else
#define BT_LINK_MODES false
#endif

#include <stdlib.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#if defined(RL_MAC_X64)
#define BT_ARENA 0x320000000ull
#else
#define BT_ARENA 0x240000000ull
#endif
#define BT_ARENA_SIZE 0x100000ull

static uint64_t bt_next;

static int64_t layer_sys(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    const uint64_t a[8] = { a0, a1, a2, a3, a4, a5, 0, 0 };
    uint64_t r[2] = { 0, 0 };
    int pend = 0;
    int err = mac_bsd(NULL, NULL, nr, a, r, &pend);
    return err ? -(int64_t)err : (int64_t)r[0];
}

static int64_t layer_sys8(uint32_t nr, const uint64_t a[8])
{
    uint64_t r[2] = { 0, 0 };
    int pend = 0;
    int err = mac_bsd(NULL, NULL, nr, a, r, &pend);
    return err ? -(int64_t)err : (int64_t)r[0];
}

static uint64_t layer_trap(uint32_t nr, uint64_t a0)
{
    const uint64_t a[8] = { a0, 0, 0, 0, 0, 0, 0, 0 };
    return mac_mach(NULL, NULL, nr, a);
}

static uint64_t layer_trap8(uint32_t nr, const uint64_t a[8]) { return mac_mach(NULL, NULL, nr, a); }

#if !defined(_WIN32)
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#endif

/** @brief pipe and socketpair belong to the 0-249 calls; the driver makes the pair with the host's calls and puts
 * both ends in the guest's descriptor table. */
static int bt_pair(bool sock, int64_t fds[2])
{
#if defined(_WIN32)
    (void)sock;
    (void)fds;
    return -1;
#else
    int h[2];
    if ((sock ? socketpair(AF_UNIX, SOCK_STREAM, 0, h) : pipe(h)) != 0)
        return -1;
    for (int k = 0; k < 2; k++) {
        int g = -1;
        for (int i = 3; i < MAC_FDS && g < 0; i++)
            if (!mac.fds[i].used)
                g = i;
        if (g < 0)
            return -1;
        mac.fds[g] = (mac_fd){ .used = true, .host = h[k] };
        fds[k] = g;
    }
    return 0;
#endif
}

static int64_t bt_child(int code, int ms)
{
#if defined(_WIN32)
    (void)code;
    (void)ms;
    return -1;
#else
    pid_t p = fork();
    if (p == 0) {
        usleep((useconds_t)ms * 1000);
        _exit(code);
    }
    return p;
#endif
}

static void bt_reap(int64_t pid)
{
#if !defined(_WIN32)
    waitpid((pid_t)pid, NULL, 0);
#else
    (void)pid;
#endif
}

static uint64_t layer_mem(uint64_t n)
{
    uint64_t at = __atomic_fetch_add(&bt_next, (n + 15) & ~15ull, __ATOMIC_SEQ_CST);
    return at + n > BT_ARENA + BT_ARENA_SIZE ? 0 : at;
}

static void layer_put(uint64_t at, const void *src, uint64_t n) { rl_vm_kernel_write(&mac.vm, at, src, n); }

static void layer_get(void *dst, uint64_t at, uint64_t n) { rl_vm_kernel_read(&mac.vm, dst, at, n); }

/** @brief A space with a fresh arena of guest memory and the standard descriptors, as test_macos.c's fs_mem makes. */
static bool layer_space(void)
{
#if !defined(RL_MAC_X64)
    static const rl_guest_desc guest = { .name = "macos", .page_size = MAC_PAGE, .address_bits = 47, .tick_hz = 24000000 };
    if (!mac.vm.base && (rl_core_init(&guest, rl_arm64_cpu()) != 0 || rl_vm_init(&mac.vm, MAC_RESERVE_BITS, 0) != 0))
        return false;
#endif
    if (rl_vm_set(&mac.vm, BT_ARENA, BT_ARENA_SIZE, RL_VM_RW, 1, RL_VM_FRESH) != 0)
        return false;
    bt_next = BT_ARENA;
    bt_threads_reset();
    mac_ipc_reset();
    mac_bthread_reset();
    mac_thread_b_reset();
    if (!mac.heap_next)
        mac.heap_next = MAC_HEAP_LO;
    static const rl_macos_program bt_prog = { .name = "bsd-b", .exec_path = "/relift-bsd-b-test-exec" };
    if (!mac.prog)
        mac.prog = &bt_prog;
    for (int i = 0; i < 3; i++)
        if (!mac.fds[i].used)
            mac.fds[i] = (mac_fd){ .used = true, .host = i };
    return true;
}

static void run_with(void (*scenario)(bt_env *), int threads)
{
    CHECK(layer_space());
    char dir[1024];
    CHECK(t_mkdtemp(dir, sizeof dir, "bsd-b-XXXXXX"));
    bt_env e = { layer_sys, layer_mem, layer_put, layer_get, dir, 0, BT_LINK_MODES, layer_trap, bt_spawn, bt_join, bt_self_port, bt_ptr, bt_nap, true, layer_sys8, bt_pthread, bt_pjoin, true, bt_wq_run, bt_pair, bt_child, bt_reap, layer_trap8, bt_k_wq_read, bt_k_cancel, bt_k_wl_new, bt_k_wl_id, bt_k_wl_async, bt_k_wl_wait, bt_k_wl_user, bt_k_wl_trigger, bt_k_wl_current, bt_k_wl_free };
    bt_pthread_env = &e;
    bt_kq_reset();
    if (threads) {
        CHECK_EQ(bt_code_register(), 0);
        if (threads == 2)
            CHECK_EQ(bt_pthread_register(&e, NULL), 0x400011df);
    }
    scenario(&e);
    mac_workq_set_idle_ns(1000000);
    CHECK(bt_threads_gone());
    if (threads)
        rl_units_reset();
    CHECK_EQ(e.failures, 0);
    rmdir(dir);
}

static void run(void (*scenario)(bt_env *)) { run_with(scenario, 0); }

#ifndef _WIN32
TEST(bsd_b_at_calls_answer_as_the_mac_kernel) { run(bt_at_calls); }
TEST(bsd_b_at_lookup_flags_answer_as_the_mac_kernel) { run(bt_at_flags); }
TEST(bsd_b_identity_and_thread_state_answer_as_the_mac_kernel) { run(bt_proc); }
TEST(bsd_b_ulock_checks_and_errors_answer_as_the_mac_kernel) { run(bt_ulock_single); }
TEST(bsd_b_ulock_wakes_answer_as_the_mac_kernel) { run(bt_ulock_wake); }
TEST(bsd_b_ulock_locks_exclude_under_contention) { run(bt_ulock_contention); }
TEST(bsd_b_psynch_checks_and_grants_answer_as_the_mac_kernel) { run(bt_psynch_single); }
TEST(bsd_b_psynch_cancel_ends_only_condition_waits) { run(bt_psynch_cancel); }
TEST(bsd_b_psynch_mutexes_exclude_under_contention) { run(bt_psynch_mutex); }
TEST(bsd_b_psynch_conditions_lose_no_wake_under_contention) { run(bt_psynch_cond); }
TEST(bsd_b_psynch_rwlocks_exclude_under_contention) { run(bt_psynch_rwlock); }
TEST(bsd_b_thread_register_and_create_keep_the_mac_contract) { run_with(bt_thread_contract, 1); }
TEST(bsd_b_threads_each_have_their_own_port_and_id) { run_with(bt_thread_create, 2); }
TEST(bsd_b_workq_and_bsdthread_ctl_answer_as_the_mac_kernel) { run_with(bt_workq_answers, 2); }
TEST(bsd_b_workq_runs_every_item_on_workers_with_the_mac_contract) { run_with(bt_workq_contract, 1); }
TEST(bsd_b_kq_calls_answer_as_the_mac_kernel) { run(bt_kq_calls); }
TEST(bsd_b_kq_filters_answer_as_the_mac_kernel) { run(bt_kq_filters); }
TEST(bsd_b_kq_machport_answers_as_the_mac_kernel) { run(bt_kq_machport); }
TEST(bsd_b_kq_waits_lose_no_wake_under_contention) { run(bt_kq_threads); }
TEST(bsd_b_kwl_kevent_id_and_workloop_ctl_answer_as_the_mac_kernel) { run(bt_kwl_calls); }
TEST(bsd_b_kwl_workq_read_source_delivers_each_event_once) { run_with(bt_kwq_read, 2); }
TEST(bsd_b_kwl_workloop_runs_items_and_events_on_its_thread) { run_with(bt_wl_deliver, 2); }
TEST(bsd_b_kwl_workloops_lose_nothing_under_contention) { run_with(bt_wl_contention, 2); }
TEST(bsd_b_kwl_kevent_workers_keep_the_mac_register_contract) { run_with(bt_kwl_contract, 2); }
#endif
