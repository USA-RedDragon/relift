/**
 * @file test_mach_p7_x64.c
 * @brief The voucher, eventlink and remaining Mach traps for an x86_64 process, which reach the same handlers through
 * the 0x1000000 trap class (oracle voucher1.c, sleep1.c, traps2.c and misc2.c built -arch x86_64 on Mac14,3, macOS
 * 26.4.1): a voucher made and extracted, a signal cutting mach_wait_until short in nanoseconds, no deferred reclamation
 * ring (KERN_NOT_FOUND, as Rosetta's process has none), the pid conversions and the IOKit trap.
 */
#include "../mig_test.h"
#include "mhost.h"
#include "x64.h"

#include <pthread.h>
#include <time.h>

static const rl_guest_desc x64_guest = {
    .name = "macos-x64-p7",
    .page_size = MAC_PAGE,
    .address_bits = MAC_VA_BITS,
    .tick_hz = 1000000000,
};

enum { BUF = 0x260000000ull };

static bool space(void)
{
    rl_units_reset();
    memset(&mac, 0, sizeof mac);
    mac.heap_next = MAC_HEAP_LO;
    if (rl_core_init(&x64_guest, rl_x64_cpu()) != 0)
        return false;
    static const uint16_t used[3] = { MAC_SLOT_LO, MAC_SLOT_NANO, MAC_SLOT_HI };
    if (rl_vm_init_size(&mac.vm, 4ull << RL_SLOT_SHIFT, 0) != 0 || rl_vm_slots_init(&mac.vm, used, 3) != 0)
        return false;
    rl_set_mem_base(mac.vm.base);
    if (rl_vm_set(&mac.vm, BUF, 4 * MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH) != 0)
        return false;
    mac_ipc_reset();
    mac_signal_reset();
    return true;
}

static void done(void)
{
    mac_ipc_reset();
    mac_signal_reset();
    rl_vm_destroy(&mac.vm);
    rl_units_reset();
}

static uint64_t trap(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    uint64_t a[8] = { a0, a1, a2, a3, 0, 0, 0, 0 };
    return mac_mach(NULL, NULL, nr, a);
}

static void *poster(void *arg)
{
    (void)arg;
    struct timespec d = { 0, 20000000 };
    nanosleep(&d, NULL);
    uint64_t a[8] = { mh_pid(), 14, 0, 0, 0, 0, 0, 0 }, r[2];
    mac_signal_call(NULL, 37, a, r);
    return NULL;
}

TEST(x64_vouchers_sleeps_and_the_remaining_traps)
{
    CHECK(space());
    uint32_t r[5] = { 4, 710, 0, 4, 0x15ff };
    memcpy(mac_host(BUF), r, sizeof r);
    CHECK_EQ(trap(70, MAC_NAME_HOST, BUF, 20, BUF + 0x100), 0u);
    uint32_t v = *(uint32_t *)mac_host(BUF + 0x100);
    CHECK(v != 0);
    *(uint32_t *)mac_host(BUF + 0x104) = 256;
    CHECK_EQ(trap(72, v, 4, BUF + 0x200, BUF + 0x104), 0u);
    CHECK_EQ(*(uint32_t *)mac_host(BUF + 0x104), 20u);
    CHECK_EQ(*(uint32_t *)mac_host(BUF + 0x210), 0x15ffu);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, poster, NULL), 0);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(trap(90, mac_ticks(NULL) + 3000000000ull, 0, 0, 0), 14u);
    CHECK(rl_clock_ns() - t0 < 2000000000);
    pthread_join(th, NULL);
    mac_signal_reset();
    CHECK_EQ(trap(63, MAC_NAME_TASK, BUF, BUF + 8, 0), 56u);
    int32_t *pid = (int32_t *)mac_host(BUF);
    CHECK_EQ(trap(46, MAC_NAME_TASK, BUF, 0, 0), 0u);
    CHECK_EQ(*pid, (int32_t)mh_pid());
    CHECK_EQ(trap(45, MAC_NAME_TASK, 1, BUF, 0), 5u);
    CHECK_EQ(trap(49, 0, 0, 0, 0), 53u);
    CHECK_EQ(trap(100, 0, 0, 0, 0), 0xffffffffe00002c2ull);
    done();
}
