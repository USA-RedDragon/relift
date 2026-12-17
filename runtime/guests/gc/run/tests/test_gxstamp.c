/** @file test_gxstamp.c
 * @brief Real CPU writes invalidate GPU texture stamps in both Wii RAM banks.
 */
#include "gcmain.h"
#include "gxstamp.h"
#include "ppc.h"
#include "runner.h"

TEST(wii_gx_stamps_follow_cpu_writes_in_both_banks_and_aliases)
{
    static const rl_guest_desc guest = {.name = "gc-stamp-test", .page_size = 4096, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_vm vm;
    CHECK_EQ(rl_vm_init_size(&vm, 1ull << 32, 0), 0);
    CHECK_EQ(rl_vm_set(&vm, RL_GC_MEM1_CACHED, vm.host_page, RL_VM_RW, 0, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_set(&vm, RL_GC_MEM2_CACHED, vm.host_page, RL_VM_RW, 0, RL_VM_FRESH), 0);
    rl_fault_install(&vm);
    rl_gc_gx_stamps w = {
        rl_wstamp_new(&vm, RL_GC_MEM1_CACHED, vm.host_page),
        rl_wstamp_new(&vm, RL_GC_MEM2_CACHED, vm.host_page)
    };
    CHECK(w.mem1 != NULL && w.mem2 != NULL);
    const uint32_t bases[] = {RL_GC_MEM1_CACHED, RL_GC_MEM2_CACHED};
    for (unsigned bank = 0; bank < 2; bank++) {
        uint32_t address = bases[bank];
        uint64_t before = rl_gc_gx_stamp(&w, address, 32);
        *(volatile uint8_t *)(vm.base + address) = (uint8_t)(bank + 1);
        uint64_t after = rl_gc_gx_stamp(&w, address & 0x3fffffffu, 32);
        CHECK(after > before);
        CHECK_EQ(rl_gc_gx_stamp(&w, address | 0x40000000u, 32), after);
        /* A palette cache line in the same bank must advance independently
         * of which logical resource previously armed this host page. */
        *(volatile uint8_t *)(vm.base + address + 64) = 0xf8;
        CHECK(rl_gc_gx_stamp(&w, address + 64, 32) > after);
    }
    rl_wstamp_free(w.mem2);
    rl_wstamp_free(w.mem1);
    rl_vm_destroy(&vm);
}
