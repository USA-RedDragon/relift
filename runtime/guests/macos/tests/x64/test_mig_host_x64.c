/**
 * @file test_mig_host_x64.c
 * @brief What an x86_64 process is told by the host and timer routines where it differs from an arm64 one, as Rosetta
 * answers on the Mac (oracle host1.c, host2.c and timer1.c built -arch x86_64 on Mac14,3, macOS 26.4.1): an x86-64
 * CPU in host_info, mach_absolute_time in nanoseconds, HOST_VM_COMPRESSOR_Q_LENS answered with zeros, swtch returning
 * false, and mk_timer leeway in nanoseconds.
 */
#include "../mig_test.h"
#include "x64.h"

static const rl_guest_desc x64_guest = {
    .name = "macos-x64-host",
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
    return true;
}

static void done(void)
{
    mac_ipc_reset();
    rl_vm_destroy(&mac.vm);
    rl_units_reset();
}

static int32_t xcall(msg *m, int32_t id)
{
    uint32_t bits = 0x1513u;
    m->w[0] = bits;
    m->w[1] = m->len;
    m->w[2] = m->dest;
    m->w[3] = MT_REPLY;
    m->w[4] = 0;
    m->w[5] = (uint32_t)id;
    memcpy(mac_host(BUF), m->w, m->len);
    uint64_t a[8] = { BUF, 0x200000003ull, bits | (uint64_t)m->len << 32, m->dest | (uint64_t)MT_REPLY << 32,
                      (uint64_t)(uint32_t)id << 32, 0, sizeof m->w, 0 };
    uint64_t kr = mac_mig_msg2(NULL, a);
    memcpy(m->w, mac_host(BUF), sizeof m->w);
    return kr ? -1 : (int32_t)W(m, 32);
}

static uint64_t trap(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    uint64_t a[8] = { a0, a1, a2, a3, 0, 0, 0, 0 };
    return mac_mach(NULL, NULL, nr, a);
}

TEST(x64_host_info_names_an_x86_64_cpu)
{
    CHECK(space());
    msg m;
    REQ(&m, MAC_NAME_HOST, 1, 68);
    CHECK_EQ(xcall(&m, 200), 0);
    CHECK_EQ(W(&m, 36), 12u);
    CHECK_EQ(W(&m, 52), 7u);
    CHECK_EQ(W(&m, 56), 4u);
    REQ(&m, MAC_NAME_HOST, 12, 2);
    CHECK_EQ(xcall(&m, 200), 0);
    CHECK_EQ(W(&m, 40), 7u);
    CHECK_EQ(W(&m, 44), 4u);
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(xcall(&m, 202), 0);
    CHECK_EQ(W64(&m, 36), 0x4000u);
    REQ(&m, MAC_NAME_HOST, 1);
    xcall(&m, 204);
    CHECK_EQ(W(&m, 0), 0x80001200u);
    CHECK_EQ(W(&m, 52), 8u);
    const uint32_t *p = (const uint32_t *)mac_host(W64(&m, 28));
    CHECK_EQ(p[0], 0x0100000cu);
    for (int32_t id = 216; id <= 219; id += 3) {
        REQ(&m, MAC_NAME_HOST, 7, 68);
        CHECK_EQ(xcall(&m, id), 0);
        CHECK_EQ(W(&m, 36), 17u);
        CHECK_EQ(W(&m, 4), 108u);
        for (uint32_t k = 0; k < 17; k++)
            CHECK_EQ(W(&m, 40 + 4 * k), 0u);
    }
    done();
}

TEST(x64_time_traps_count_nanoseconds)
{
    CHECK(space());
    uint32_t *w = (uint32_t *)mac_host(BUF);
    CHECK_EQ(trap(89, BUF, 0, 0, 0), 0u);
    CHECK_EQ(w[0], 1u);
    CHECK_EQ(w[1], 1u);
    CHECK_EQ(trap(59, 0, 0, 0, 0), 0u);
    CHECK_EQ(trap(60, 0, 0, 0, 0), 0u);
    uint32_t t = (uint32_t)trap(91, 0, 0, 0, 0);
    CHECK(t != 0);
    uint64_t dl = mac_ticks(NULL) + 2000000000ull, *res = (uint64_t *)mac_host(BUF + 0x100);
    CHECK_EQ(trap(93, t, dl, 0, 0), 0u);
    CHECK_EQ(trap(94, t, BUF + 0x100, 0, 0), 0u);
    CHECK(*res - dl <= 10000000u);
    CHECK(*res - dl >= 9999900u);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(trap(90, mac_ticks(NULL) + 15000000, 0, 0, 0), 0u);
    CHECK(rl_clock_ns() - t0 >= 15000000);
    CHECK_EQ(trap(92, t, 0, 0, 0), 0u);
    done();
}
