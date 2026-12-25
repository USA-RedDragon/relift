/**
 * @file test_mach_vm_x64.c
 * @brief The Mach VM routines for an x86_64 process, as Rosetta answers them on the Mac (oracle vm1.c and vm2.c built
 * -arch x86_64 on Mac14,3, macOS 26.4.1): 4 KiB regions, read-write-execute protection allowed, the commpage no
 * region, the behaviors its 4 KiB map refuses, and mach_vm_reallocate not supported.
 */
#include "../mig_test.h"
#include "mach_vm.h"
#include "x64.h"

static const rl_guest_desc x64_vm_guest = {
    .name = "macos-x64-vm",
    .page_size = MAC_PAGE,
    .address_bits = MAC_VA_BITS,
    .tick_hz = 1000000000,
};

static const uint64_t buf_at = 0x250000000ull;

static bool vm_space(void)
{
    rl_units_reset();
    memset(&mac, 0, sizeof mac);
    mac.heap_next = MAC_HEAP_LO;
    if (rl_core_init(&x64_vm_guest, rl_x64_cpu()) != 0)
        return false;
    static const uint16_t used[3] = { MAC_SLOT_LO, MAC_SLOT_NANO, MAC_SLOT_HI };
    if (rl_vm_init_size(&mac.vm, 4ull << RL_SLOT_SHIFT, 0) != 0 || rl_vm_slots_init(&mac.vm, used, 3) != 0)
        return false;
    rl_set_mem_base(mac.vm.base);
    if (rl_vm_set(&mac.vm, buf_at, 8 * MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH) != 0 ||
        rl_vm_set(&mac.vm, MAC_COMMPAGE, MAC_PAGE, RL_VM_R, 1, RL_VM_FRESH) != 0)
        return false;
    mac_ipc_reset();
    return true;
}

static void vm_done(void)
{
    mac_ipc_reset();
    rl_vm_destroy(&mac.vm);
    rl_units_reset();
}

/** @brief Sends the simple request words v as routine id to the task port; the return code (reply in out). */
static int32_t vm_call(int32_t id, const uint32_t *v, uint32_t n, uint32_t out[16])
{
    uint32_t h[8] = { 0x1513, 32 + 4 * n, MAC_NAME_TASK, 0x70b, 0, (uint32_t)id, 0, 1 };
    memcpy(mac_host(buf_at), h, sizeof h);
    memcpy(mac_host(buf_at) + 32, v, 4 * n);
    uint64_t a[8] = { buf_at, 0x200000003ull, 0x1513 | (uint64_t)(32 + 4 * n) << 32, MAC_NAME_TASK | 0x70bull << 32,
                      (uint64_t)(uint32_t)id << 32, 0, 4096, 0 };
    EXPECT(mac_mach_msg2(NULL, a), 0u);
    memcpy(out, mac_host(buf_at), 64);
    return (int32_t)out[8];
}

static uint64_t vm_alloc(uint64_t size)
{
    uint64_t at = 0;
    EXPECT(mac_vm_allocate(&at, size, 1), 0);
    return at;
}

TEST(x86_64_regions_are_4_kib_pages_and_allow_read_write_execute)
{
    CHECK(vm_space());
    uint64_t a = vm_alloc(3 * MAC_PAGE), at = a;
    mac_vm_info r;
    CHECK_EQ(mac_vm_region(&at, 0, &r), 0);
    CHECK_EQ(r.size, 0x3000u);
    CHECK_EQ(mac_vm_protect(a + 2 * MAC_PAGE, MAC_PAGE, false, 7), 0);
    at = a + 2 * MAC_PAGE;
    CHECK_EQ(mac_vm_region(&at, 0, &r), 0);
    CHECK_EQ(r.prot, 7u);
    CHECK_EQ(r.size, 0x1000u);
    CHECK_EQ(r.offset, 0x2000u);
    CHECK_EQ(mac_vm_deallocate(a + MAC_PAGE, MAC_PAGE), 0);
    at = a + MAC_PAGE;
    CHECK_EQ(mac_vm_region(&at, 0, &r), 0);
    CHECK_EQ(at, a + 2 * MAC_PAGE);
    vm_done();
}

TEST(x86_64_commpage_is_no_region_and_reallocate_is_not_supported)
{
    CHECK(vm_space());
    uint64_t at = MAC_COMMPAGE;
    mac_vm_info r;
    CHECK_EQ(mac_vm_region(&at, 0, &r), 1);
    uint64_t a = vm_alloc(2 * MAC_PAGE), dst = 0;
    CHECK_EQ(mac_vm_reallocate(a, 2 * MAC_PAGE, &dst, 4 * MAC_PAGE, 0, 0, 1), 46);
    CHECK_EQ(dst, 0u);
    uint32_t out[16];
    uint32_t b10[5] = { (uint32_t)a, (uint32_t)(a >> 32), (uint32_t)MAC_PAGE, 0, 10 };
    CHECK_EQ(vm_call(4810, b10, 5, out), 1);
    uint32_t b12[5] = { (uint32_t)a, (uint32_t)(a >> 32), (uint32_t)MAC_PAGE, 0, 12 };
    CHECK_EQ(vm_call(4810, b12, 5, out), 8);
    uint32_t reall[12] = { (uint32_t)a, (uint32_t)(a >> 32), 0x2000, 0, 0, 0, 0x4000, 0, 0, 0, 0, 1 };
    CHECK_EQ(vm_call(4829, reall, 12, out), 46);
    vm_done();
}
