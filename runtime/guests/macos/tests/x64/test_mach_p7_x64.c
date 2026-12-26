/**
 * @file test_mach_p7_x64.c
 * @brief The voucher, eventlink and remaining Mach traps for an x86_64 process, which reach the same handlers through
 * the 0x1000000 trap class (oracle voucher1.c, sleep1.c, traps2.c and misc2.c built -arch x86_64 on Mac14,3, macOS
 * 26.4.1): a voucher made and extracted, a signal cutting mach_wait_until short in nanoseconds, no deferred reclamation
 * ring (KERN_NOT_FOUND, as Rosetta's process has none), the pid conversions and the IOKit trap; and the kext list an
 * x86_64 process gets, the same as an arm64 one (oracle kext4.c built -arch x86_64).
 */
#include "../mig_test.h"
#include "data_sha256.h"
#include "mig_kexts.h"
#include "mhost.h"
#include "x64.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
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

static bool kext_sha(const char *req, uint32_t want_size, const char *want)
{
    char buf[512];
    snprintf(buf, sizeof buf, "%s", req);
    char *resp = NULL;
    uint32_t size = 0;
    const char *msg = NULL;
    if (mac_kext_answer(buf, &resp, &size, &msg) != 0 || size != want_size) {
        free(resp);
        return false;
    }
    rl_data_sha256_state st;
    uint8_t d[32];
    char hex[65];
    rl_data_sha256_init(&st);
    rl_data_sha256_add(&st, (const uint8_t *)resp, size);
    rl_data_sha256_final(&st, d);
    for (int i = 0; i < 32; i++)
        snprintf(hex + 2 * i, 3, "%02x", d[i]);
    free(resp);
    return !strcmp(hex, want);
}

TEST(x64_kext_request_lists_the_macs_kexts)
{
    CHECK(kext_sha("<dict><key>Kext Request Predicate</key><string>Get Loaded Kext Info</string><key>Kext Request "
                   "Arguments</key><dict><key>CFBundleIdentifier</key><array><string>com.apple.kpi.bsd</string></array>"
                   "<key>Kext Request Info Keys</key><array></array></dict></dict>",
                   1399, "37d4e831c405ebb64772a56e62585d38b10cac1727ff7d167fc3da22c1df56fd"));
    CHECK(kext_sha("<dict><key>Kext Request Predicate</key><string>Get All Load Requests</string></dict>", 11523,
                   "00682c530704c39316e78629f434c9b6c50a3f640b43b68c4427b82c12b17c3a"));
    CHECK(kext_sha("<dict><key>Kext Request Predicate</key><string>Get Loaded Kext Info</string></dict>", 1494946,
                   "d6035e3738af87ea718c92aca2c7af6650dbf64dc79d8caaa166d67e529b6974"));
}
