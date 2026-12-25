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

static uint64_t layer_mem(uint64_t n)
{
    uint64_t at = bt_next;
    bt_next += (n + 15) & ~15ull;
    if (bt_next > BT_ARENA + BT_ARENA_SIZE)
        return 0;
    return at;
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
    bt_env e = { layer_sys, layer_mem, layer_put, layer_get, dir, 0, BT_LINK_MODES, layer_trap, bt_spawn, bt_join, bt_self_port, bt_ptr, bt_nap, true, layer_sys8, bt_pthread, bt_pjoin, true, bt_wq_run };
    bt_pthread_env = &e;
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
#endif
