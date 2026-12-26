/**
 * @file test_bsd_b_x64.c
 * @brief bsd_b_cases.h's scenarios through the x86_64 layer's `syscall` (class 2, arguments in RDI, RSI, RDX, R10, R8,
 * R9, the errno in RAX with the carry set): the same assertions tests/oracle/bsd_b_oracle.c checks on the Mac.
 */
static _Thread_local struct rl_ctx *bt_tls_ctx;
#define BT_THREAD_ENTER(rt) (bt_tls_ctx = (rt)->ctx)
#include "../bsd_b_threads.h"
#include "mac_priv.h"
#include "mach_ipc.h"
#include "runner.h"

#if defined(__APPLE__)
#define BT_LINK_MODES true
#else
#define BT_LINK_MODES false
#endif

#include <string.h>
#include <unistd.h>

#define BT_ARENA 0x320000000ull
#define BT_ARENA_SIZE 0x100000ull

static const rl_guest_desc bt_guest = {
    .name = "macos-x64-bsd-b",
    .page_size = MAC_PAGE,
    .address_bits = MAC_VA_BITS,
    .tick_hz = 1000000000,
};

static rl_ctx *bt_main_ctx;
#define bt_ctx (bt_guest_ctx ? bt_guest_ctx : bt_tls_ctx ? bt_tls_ctx : bt_main_ctx)
static uint64_t bt_next;

static int64_t trap_sys(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    rl_ctx *c = bt_ctx;
    c->r[RL_X64_RDI] = a0;
    c->r[RL_X64_RSI] = a1;
    c->r[RL_X64_RDX] = a2;
    c->r[RL_X64_R10] = a3;
    c->r[RL_X64_R8] = a4;
    c->r[RL_X64_R9] = a5;
    c->r[RL_X64_RAX] = 0x2000000u | nr;
    c->cf = 0;
    if (rl_x64_trap(c, mac.vm.base, RL_X64_TRAP_SYSCALL) != RL_OK)
        return -1000;
    return c->cf ? -(int64_t)c->r[RL_X64_RAX] : (int64_t)c->r[RL_X64_RAX];
}

static _Thread_local uint64_t bt_stack;

static int64_t trap_sys8(uint32_t nr, const uint64_t a[8])
{
    rl_ctx *c = bt_ctx;
    if (!bt_stack)
        bt_stack = __atomic_fetch_add(&bt_next, 64, __ATOMIC_SEQ_CST);
    rl_vm_kernel_write(&mac.vm, bt_stack + 8, &a[6], 16);
    c->r[RL_X64_RSP] = bt_stack;
    int64_t rc = trap_sys(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    c->r[RL_X64_RSP] = 0;
    return rc;
}

static uint64_t trap_trap(uint32_t nr, uint64_t a0)
{
    rl_ctx *c = bt_ctx;
    c->r[RL_X64_RDI] = a0;
    c->r[RL_X64_RAX] = 0x1000000u | nr;
    if (rl_x64_trap(c, mac.vm.base, RL_X64_TRAP_SYSCALL) != RL_OK)
        return 0;
    return c->r[RL_X64_RAX];
}

static uint64_t trap_trap8(uint32_t nr, const uint64_t a[8]) { return mac_mach(bt_ctx, mac.vm.base, nr, a); }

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

static uint64_t trap_mem(uint64_t n)
{
    uint64_t at = __atomic_fetch_add(&bt_next, (n + 15) & ~15ull, __ATOMIC_SEQ_CST);
    return at + n > BT_ARENA + BT_ARENA_SIZE ? 0 : at;
}

static void trap_put(uint64_t at, const void *src, uint64_t n) { rl_vm_kernel_write(&mac.vm, at, src, n); }

static void trap_get(void *dst, uint64_t at, uint64_t n) { rl_vm_kernel_read(&mac.vm, dst, at, n); }

static void run_with(void (*scenario)(bt_env *), int threads)
{
    rl_units_reset();
    memset(&mac, 0, sizeof mac);
    mac.heap_next = MAC_HEAP_LO;
    mac_ipc_reset();
    mac_bthread_reset();
    mac_thread_b_reset();
    for (int i = 0; i < 3; i++)
        mac.fds[i] = (mac_fd){ .used = true, .host = i };
    CHECK_EQ(rl_core_init(&bt_guest, rl_x64_cpu()), 0);
    static const uint16_t used[3] = { MAC_SLOT_LO, MAC_SLOT_NANO, MAC_SLOT_HI };
    CHECK_EQ(rl_vm_init_size(&mac.vm, 4ull << RL_SLOT_SHIFT, 0), 0);
    CHECK_EQ(rl_vm_slots_init(&mac.vm, used, 3), 0);
    rl_set_mem_base(mac.vm.base);
    mac_commpage();
    mac_x64_install();
    CHECK_EQ(rl_vm_set(&mac.vm, BT_ARENA, BT_ARENA_SIZE, RL_VM_RW, 1, RL_VM_FRESH), 0);
    bt_next = BT_ARENA;
    bt_stack = 0;
    static const rl_macos_program bt_prog = { .name = "bsd-b", .exec_path = "/relift-bsd-b-test-exec" };
    if (!mac.prog)
        mac.prog = &bt_prog;
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    bt_main_ctx = t->ctx;
    bt_threads_reset();
    char dir[1024];
    CHECK(t_mkdtemp(dir, sizeof dir, "bsd-b-x64-XXXXXX"));
    bt_env e = { trap_sys, trap_mem, trap_put, trap_get, dir, 0, BT_LINK_MODES, trap_trap, bt_spawn, bt_join, bt_self_port, bt_ptr, bt_nap, true, trap_sys8, bt_pthread, bt_pjoin, true, bt_wq_run, bt_pair, bt_child, bt_reap, trap_trap8, bt_k_wq_read, bt_k_cancel, bt_k_wl_new, bt_k_wl_id, bt_k_wl_async, bt_k_wl_wait, bt_k_wl_user, bt_k_wl_trigger, bt_k_wl_current, bt_k_wl_free, false, false, false, false };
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
    CHECK_EQ(e.failures, 0);
    rmdir(dir);
    rl_thread_free(t);
    rl_vm_destroy(&mac.vm);
    rl_units_reset();
}

static void run(void (*scenario)(bt_env *)) { run_with(scenario, 0); }

TEST(bsd_b_at_calls_answer_as_the_mac_kernel_through_syscall) { run(bt_at_calls); }
TEST(bsd_b_at_lookup_flags_answer_as_the_mac_kernel_through_syscall) { run(bt_at_flags); }
TEST(bsd_b_identity_and_thread_state_answer_as_the_mac_kernel_through_syscall) { run(bt_proc); }
TEST(bsd_b_ulock_checks_and_errors_answer_as_the_mac_kernel_through_syscall) { run(bt_ulock_single); }
TEST(bsd_b_ulock_wakes_answer_as_the_mac_kernel_through_syscall) { run(bt_ulock_wake); }
TEST(bsd_b_ulock_locks_exclude_under_contention_through_syscall) { run(bt_ulock_contention); }
TEST(bsd_b_psynch_checks_and_grants_answer_as_the_mac_kernel_through_syscall) { run(bt_psynch_single); }
TEST(bsd_b_psynch_cancel_ends_only_condition_waits_through_syscall) { run(bt_psynch_cancel); }
TEST(bsd_b_psynch_mutexes_exclude_under_contention_through_syscall) { run(bt_psynch_mutex); }
TEST(bsd_b_psynch_conditions_lose_no_wake_under_contention_through_syscall) { run(bt_psynch_cond); }
TEST(bsd_b_psynch_rwlocks_exclude_under_contention_through_syscall) { run(bt_psynch_rwlock); }
TEST(bsd_b_thread_register_and_create_keep_the_mac_contract_through_syscall) { run_with(bt_thread_contract, 1); }
TEST(bsd_b_threads_each_have_their_own_port_and_id_through_syscall) { run_with(bt_thread_create, 2); }
TEST(bsd_b_workq_and_bsdthread_ctl_answer_as_the_mac_kernel_through_syscall) { run_with(bt_workq_answers, 2); }
TEST(bsd_b_workq_runs_every_item_on_workers_with_the_mac_contract_through_syscall) { run_with(bt_workq_contract, 1); }
TEST(bsd_b_kq_calls_answer_as_the_mac_kernel_through_syscall) { run(bt_kq_calls); }
TEST(bsd_b_kq_filters_answer_as_the_mac_kernel_through_syscall) { run(bt_kq_filters); }
TEST(bsd_b_kq_machport_answers_as_the_mac_kernel_through_syscall) { run(bt_kq_machport); }
TEST(bsd_b_kq_waits_lose_no_wake_under_contention_through_syscall) { run(bt_kq_threads); }
TEST(bsd_b_kwl_kevent_id_and_workloop_ctl_answer_as_the_mac_kernel_through_syscall) { run(bt_kwl_calls); }
TEST(bsd_b_kwl_workq_read_source_delivers_each_event_once_through_syscall) { run_with(bt_kwq_read, 2); }
TEST(bsd_b_kwl_workloop_runs_items_and_events_on_its_thread_through_syscall) { run_with(bt_wl_deliver, 2); }
TEST(bsd_b_kwl_workloops_lose_nothing_under_contention_through_syscall) { run_with(bt_wl_contention, 2); }
TEST(bsd_b_kwl_kevent_workers_keep_the_mac_register_contract_through_syscall) { run_with(bt_kwl_contract, 2); }
