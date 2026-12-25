/**
 * @file test_mach_vm.c
 * @brief The Mach VM routines (mach_vm 4800 to 4829, vm_map 3800 to 3833) and traps (10, 11, 12, 14, 15) against what
 * the Mac answers an ordinary arm64 process (oracle vm1.c, vm2.c, vm3.c on Mac14,3, macOS 26.4.1, 16 KiB pages).
 */
#include "mach_vm.h"
#include "mig_test.h"

#define P MAC_PAGE

static uint64_t call(msg *m, int32_t id) { return mt_send(NULL, m, id, sizeof m->w); }

static int32_t rc(msg *m, int32_t id)
{
    EXPECT(call(m, id), 0u);
    return mt_simple(m, id, 0x1200u);
}

static void fresh(void)
{
    mac_ipc_reset();
    CHECK(mt_scratch() != 0);
}

/** @brief Where the traps' in-out arguments go: past the message buffer in the scratch pages. */
static uint64_t slot(void) { return mt_scratch() + 0xc000; }

static uint64_t trap(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    const uint64_t a[8] = { a0, a1, a2, a3, a4, a5, 0, 0 };
    return mac_mach(NULL, NULL, nr, a);
}

/** @brief _kernelrpc_mach_vm_allocate_trap anywhere with flags; the address. */
static uint64_t alloc(uint64_t size, uint32_t flags)
{
    uint64_t z = 0;
    rl_vm_kernel_write(&mac.vm, slot(), &z, 8);
    EXPECT(trap(10, MAC_NAME_TASK, slot(), size, 1 | flags, 0, 0), 0u);
    uint64_t at = 0;
    rl_vm_kernel_read(&mac.vm, &at, slot(), 8);
    return at;
}

#define LO(a) ((uint32_t)(a))
#define HI(a) ((uint32_t)((uint64_t)(a) >> 32))

/** @brief mach_vm_region VM_REGION_BASIC_INFO_64 at a: the return code; *at, *size and the 9 info words. */
static int32_t basic(uint64_t *at, uint64_t *size, uint32_t w[9])
{
    msg m;
    REQ(&m, MAC_NAME_TASK, LO(*at), HI(*at), 9, 9);
    EXPECT(call(&m, 4816), 0u);
    if (!(W(&m, 0) & 0x80000000u))
        return mt_simple(&m, 4816, 0x1200u);
    mt_complex(&m, 4816, 104, 1);
    EXPECT(W(&m, 28), 0u);
    EXPECT(W(&m, 36), 0x00110000u);
    EXPECT(W(&m, 44), 1u);
    EXPECT(W(&m, 64), 9u);
    *at = W64(&m, 48);
    *size = W64(&m, 56);
    memcpy(w, &m.w[17], 36);
    return 0;
}

/** @brief mach_vm_region_recurse at a with depth and count: the return code; *at, *size, *depth and the info words. */
static int32_t recurse(uint64_t *at, uint64_t *size, uint32_t *depth, uint32_t cnt, uint32_t w[19])
{
    msg m;
    REQ(&m, MAC_NAME_TASK, LO(*at), HI(*at), *depth, cnt);
    int32_t kr = rc(&m, 4815);
    if (kr)
        return kr;
    *at = W64(&m, 36);
    *size = W64(&m, 44);
    *depth = W(&m, 52);
    uint32_t n = W(&m, 56);
    EXPECT(W(&m, 4), 60 + 4 * n);
    memset(w, 0, 19 * 4);
    memcpy(w, &m.w[15], 4 * n);
    return (int32_t)n == (int32_t)cnt || cnt > 19 ? 0 : -(int32_t)n;
}

static uint32_t prot_at(uint64_t a)
{
    uint64_t s = 0;
    uint32_t w[9] = { 0 };
    EXPECT(basic(&a, &s, w), 0);
    return w[0] | w[1] << 8 | w[2] << 16;
}

TEST(allocate_and_region_report_the_macs_entry_attributes)
{
    fresh();
    uint64_t a = alloc(3 * P, 0), at = a, size = 0;
    uint32_t w[19];
    CHECK(a != 0 && (a & (P - 1)) == 0);
    CHECK_EQ(basic(&at, &size, w), 0);
    CHECK_EQ(at, a);
    CHECK_EQ(size, 3 * P);
    static const uint32_t want[9] = { 3, 7, 1, 0, 0, 0, 0, 0, 0 };
    CHECK(memcmp(w, want, sizeof want) == 0);
    uint32_t depth = 0;
    CHECK_EQ(recurse(&at, &size, &depth, 19, w), 0);
    CHECK_EQ(depth, 0u);
    CHECK_EQ(w[0], 3u);
    CHECK_EQ(w[1], 7u);
    CHECK_EQ(w[2], 1u);
    CHECK_EQ(w[5], 0u);
    CHECK_EQ(w[11] >> 24, 2u);
    CHECK_EQ(w[10], 1u);
    CHECK_EQ(recurse(&at, &size, &depth, 16, w), 0);
    CHECK_EQ(recurse(&at, &size, &depth, 17, w), 0);
    CHECK_EQ(recurse(&at, &size, &depth, 12, w), 0);
    CHECK_EQ(w[7] >> 24, 2u);
    msg m;
    REQ(&m, MAC_NAME_TASK, LO(a), HI(a), 0, 11);
    CHECK_EQ(rc(&m, 4815), 4);
    REQ(&m, MAC_NAME_TASK, LO(a), HI(a), 9, 8);
    CHECK_EQ(rc(&m, 4816), 4);
    REQ(&m, MAC_NAME_TASK, LO(a), HI(a), 99, 10);
    CHECK_EQ(rc(&m, 4816), 4);
    REQ(&m, MAC_NAME_TASK, 0xffffffffu, 0x7fff, 9, 9);
    CHECK_EQ(rc(&m, 4816), 1);
    uint64_t t = alloc(2 * P, 240u << 24);
    at = t;
    depth = 0;
    CHECK_EQ(recurse(&at, &size, &depth, 19, w), 0);
    CHECK_EQ(w[5], 240u);
    CHECK_EQ(size, 2 * P);
}

TEST(allocate_refuses_bad_flags_and_sizes_as_the_mac)
{
    fresh();
    msg m;
    REQ(&m, MAC_NAME_TASK, 0, 0, LO(P), 0, 1);
    CHECK_EQ(rc(&m, 4800), 0);
    uint64_t a = W64(&m, 36);
    CHECK(a != 0);
    REQ(&m, MAC_NAME_TASK, LO(a), HI(a), LO(P), 0, 0);
    CHECK_EQ(rc(&m, 4800), 3);
    REQ(&m, MAC_NAME_TASK, LO(a), HI(a), LO(P), 0, 0x4000);
    CHECK_EQ(rc(&m, 4800), 0);
    CHECK_EQ(W64(&m, 36), a);
    REQ(&m, MAC_NAME_TASK, 0x1234, 0, 0, 0, 1);
    CHECK_EQ(rc(&m, 4800), 0);
    CHECK_EQ(W64(&m, 36), 0u);
    REQ(&m, MAC_NAME_TASK, 0, 0, LO(P), 0, 0x100001);
    CHECK_EQ(rc(&m, 4800), 4);
    REQ(&m, MAC_NAME_TASK, 0, 0, 0xffffffffu, 0xffffffffu, 1);
    CHECK_EQ(rc(&m, 4800), 4);
    REQ(&m, MAC_NAME_TASK, 0, 0, LO(P), 0);
    CHECK_EQ(rc(&m, 4800), MT_MIG_BAD_ARGUMENTS);
    REQ(&m, MAC_NAME_HOST, 0, 0, LO(P), 0, 1);
    CHECK_EQ(rc(&m, 4800), 4);
    REQ(&m, MAC_NAME_THREAD, 0, 0, LO(P), 0, 1);
    CHECK_EQ(rc(&m, 4800), 4);
    CHECK_EQ(trap(10, MAC_NAME_HOST, slot(), P, 1, 0, 0), 0x10000003u);
    CHECK_EQ(trap(10, MAC_NAME_TASK, 0x1000, P, 1, 0, 0), 10u);
}

TEST(deallocate_unmaps_and_the_region_after_it_keeps_its_offset)
{
    fresh();
    uint64_t d = alloc(4 * P, 0), at, size;
    uint32_t w[9];
    memset(mac_host(d), 0x5a, 4 * P);
    CHECK_EQ(trap(12, MAC_NAME_TASK, d + P, P, 0, 0, 0), 0u);
    CHECK(!mac_user_span(d + P, 1, RL_VM_R));
    at = d + P;
    CHECK_EQ(basic(&at, &size, w), 0);
    CHECK_EQ(at, d + 2 * P);
    CHECK_EQ(size, 2 * P);
    CHECK_EQ(w[5], LO(2 * P));
    at = d;
    CHECK_EQ(basic(&at, &size, w), 0);
    CHECK_EQ(size, P);
    CHECK_EQ(trap(12, MAC_NAME_TASK, d + P, P, 0, 0, 0), 0u);
    CHECK_EQ(trap(12, MAC_NAME_TASK, d, 0, 0, 0, 0), 0u);
    CHECK_EQ(trap(12, MAC_NAME_TASK, ~0ull - P, 4 * P, 0, 0, 0), 4u);
    msg m;
    REQ(&m, MAC_NAME_TASK, LO(d + 2 * P + 7), HI(d + 2 * P + 7), 10, 0);
    CHECK_EQ(rc(&m, 4801), 0);
    at = d + 2 * P;
    CHECK_EQ(basic(&at, &size, w), 0);
    CHECK_EQ(at, d + 3 * P);
    CHECK_EQ(w[5], LO(3 * P));
    CHECK_EQ(trap(12, MAC_NAME_HOST, d, P, 0, 0, 0), 0x10000003u);
    uint64_t again = d + P;
    rl_vm_kernel_write(&mac.vm, slot(), &again, 8);
    CHECK_EQ(trap(10, MAC_NAME_TASK, slot(), P, 0, 0, 0), 0u);
    CHECK_EQ(*mac_host(d + P), 0);
}

TEST(protect_keeps_a_maximum_and_refuses_what_exceeds_it)
{
    fresh();
    uint64_t p = alloc(3 * P, 0), d = alloc(2 * P, 0);
    CHECK_EQ(trap(14, MAC_NAME_TASK, p, P, 0, 1, 0), 0u);
    CHECK_EQ(prot_at(p), 0x010701u);
    uint64_t at = p + P, size;
    uint32_t w[9];
    CHECK_EQ(basic(&at, &size, w), 0);
    CHECK_EQ(size, 2 * P);
    CHECK_EQ(w[5], LO(P));
    msg m;
    REQ(&m, MAC_NAME_TASK, LO(p), HI(p), LO(P), 0, 1, 1);
    CHECK_EQ(rc(&m, 4802), 0);
    CHECK_EQ(prot_at(p), 0x010101u);
    CHECK_EQ(trap(14, MAC_NAME_TASK, p, P, 0, 3, 0), 2u);
    CHECK_EQ(trap(14, MAC_NAME_TASK, p, P, 1, 3, 0), 2u);
    CHECK_EQ(trap(14, MAC_NAME_TASK, p + P, P, 0, 0, 0), 0u);
    CHECK_EQ(prot_at(p + P), 0x010700u);
    CHECK_EQ(trap(14, MAC_NAME_TASK, 0x1000, P, 0, 1, 0), 1u);
    CHECK_EQ(trap(12, MAC_NAME_TASK, d + P, P, 0, 0, 0), 0u);
    CHECK_EQ(trap(14, MAC_NAME_TASK, d, 2 * P, 0, 1, 0), 1u);
    CHECK_EQ(prot_at(d), 0x010703u);
    CHECK_EQ(trap(14, MAC_NAME_TASK, p, 0, 0, 1, 0), 0u);
    CHECK_EQ(trap(14, MAC_NAME_TASK, p + 2 * P, P, 0, 7, 0), 2u);
    CHECK_EQ(trap(14, MAC_NAME_TASK, p + 2 * P, P, 0, 0x13, 0), 0u);
    CHECK_EQ(trap(14, MAC_NAME_TASK, p + 2 * P, P, 0, 0x81, 0), 4u);
    CHECK_EQ(trap(14, MAC_NAME_TASK, ~0ull - P, 4 * P, 0, 1, 0), 4u);
    CHECK_EQ(trap(14, MAC_NAME_HOST, p, P, 0, 1, 0), 0x10000003u);
}

TEST(inherit_behavior_and_msync_answer_as_the_mac)
{
    fresh();
    uint64_t i = alloc(2 * P, 0);
    msg m;
    REQ(&m, MAC_NAME_TASK, LO(i), HI(i), LO(P), 0, 0);
    CHECK_EQ(rc(&m, 4803), 0);
    CHECK_EQ(prot_at(i), 0x000703u);
    REQ(&m, MAC_NAME_TASK, LO(i + P), HI(i + P), LO(P), 0, 2);
    CHECK_EQ(rc(&m, 4803), 0);
    CHECK_EQ(prot_at(i + P), 0x020703u);
    static const int32_t inh[][2] = { { 5, 4 }, { 3, 4 } };
    for (unsigned k = 0; k < 2; k++) {
        REQ(&m, MAC_NAME_TASK, LO(i), HI(i), LO(P), 0, (uint32_t)inh[k][0]);
        CHECK_EQ(rc(&m, 4803), inh[k][1]);
    }
    REQ(&m, MAC_NAME_TASK, 0x1000, 0, LO(P), 0, 0);
    CHECK_EQ(rc(&m, 4803), 0);
    uint64_t b = alloc(2 * P, 0);
    static const int32_t beh[14] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 2, 4 };
    for (int k = 0; k < 14; k++) {
        REQ(&m, MAC_NAME_TASK, LO(b), HI(b), LO(P), 0, (uint32_t)k);
        CHECK_EQ(rc(&m, 4810), beh[k]);
    }
    REQ(&m, MAC_NAME_TASK, LO(b), HI(b), LO(P), 0, 1);
    CHECK_EQ(rc(&m, 4810), 0);
    uint64_t at = b, size;
    uint32_t w[9];
    CHECK_EQ(basic(&at, &size, w), 0);
    CHECK_EQ(w[7], 1u);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0, LO(P), 0, 1);
    CHECK_EQ(rc(&m, 4810), 3);
    REQ(&m, MAC_NAME_TASK, LO(b), HI(b), 0, 0, 1);
    CHECK_EQ(rc(&m, 4810), 0);
    static const uint32_t sync[][3] = { { 0, 2, 0 }, { 0, 1, 0 }, { 0, 3, 4 }, { 0, 4, 0 }, { 0, 0x10, 0 },
                                        { 1, 2, 0 }, { 1, 0x22, 1 }, { 0, 0, 0 }, { 0, 0x400, 0 } };
    for (unsigned k = 0; k < sizeof sync / sizeof *sync; k++) {
        uint64_t a = sync[k][0] ? 0x1000 : b;
        REQ(&m, MAC_NAME_TASK, LO(a), HI(a), LO(P), 0, sync[k][1]);
        CHECK_EQ(rc(&m, 4809), (int32_t)sync[k][2]);
    }
}

TEST(purgeable_state_is_kept_and_reported)
{
    fresh();
    uint64_t pu = alloc(2 * P, 2), plain = alloc(P, 0);
    static const struct {
        uint64_t at;
        uint32_t control, state;
        int32_t kr;
        uint32_t old;
    } seq[] = {
        { 0, 1, 0, 0, 0 },     { 0, 0, 0x301, 0, 0 }, { 0, 1, 0, 0, 1 }, { 0, 0, 0, 0, 1 },  { 0, 0, 2, 0, 0 },
        { 0, 1, 0, 0, 2 },     { 0, 0, 0, 0, 2 },     { 0, 0, 7, 4, 0 }, { 0, 0, 3, 4, 0 },  { 0, 0, 0x61, 0, 0 },
        { 0, 1, 0, 0, 1 },     { P, 1, 0, 0, 1 },     { 1, 1, 0, 4, 0 }, { 1, 0, 0, 4, 0 },  { 2, 1, 0, 1, 0 },
        { 0, 9, 0, 4, 0 },     { 0, 2, 0, 0, 0 },     { 0, 3, 0, 4, 0 }, { 0, 4, 0, 4, 0 },
    };
    msg m;
    for (unsigned k = 0; k < sizeof seq / sizeof *seq; k++) {
        uint64_t a = seq[k].at == 1 ? plain : seq[k].at == 2 ? 0x1000 : pu + seq[k].at;
        REQ(&m, MAC_NAME_TASK, LO(a), HI(a), seq[k].control, seq[k].state);
        CHECK_EQ(rc(&m, 4818), seq[k].kr);
        if (!seq[k].kr)
            CHECK_EQ(W(&m, 36), seq[k].old);
    }
    memset(mac_host(pu), 1, 2 * P);
    uint32_t st = 2;
    rl_vm_kernel_write(&mac.vm, slot(), &st, 4);
    CHECK_EQ(trap(11, MAC_NAME_TASK, pu, 0, slot(), 0, 0), 0u);
    CHECK_EQ(*mac_host(pu + P), 0);
    rl_vm_kernel_read(&mac.vm, &st, slot(), 4);
    CHECK_EQ(st, 2u);
    CHECK_EQ(trap(11, MAC_NAME_TASK, pu, 1, slot(), 0, 0), 0u);
    rl_vm_kernel_read(&mac.vm, &st, slot(), 4);
    CHECK_EQ(st, 2u);
    CHECK_EQ(trap(11, MAC_NAME_TASK, pu, 0, 0x1000, 0, 0), 10u);
    CHECK_EQ(trap(11, MAC_NAME_TASK, plain, 1, slot(), 0, 0), 4u);
    CHECK_EQ(trap(11, MAC_NAME_HOST, pu, 1, slot(), 0, 0), 0x10000003u);
    uint64_t z = 0;
    rl_vm_kernel_write(&mac.vm, slot(), &z, 8);
    CHECK_EQ(trap(15, MAC_NAME_TASK, slot(), P, 0, 3, 3), 0u);
    rl_vm_kernel_read(&mac.vm, &z, slot(), 8);
    REQ(&m, MAC_NAME_TASK, LO(z), HI(z), 1, 0);
    CHECK_EQ(rc(&m, 4818), 0);
}

TEST(page_queries_count_mapped_pages_resident)
{
    fresh();
    uint64_t pq = alloc(3 * P, 0);
    msg m;
    REQ(&m, MAC_NAME_TASK, LO(pq + 7), HI(pq + 7));
    CHECK_EQ(rc(&m, 4814), 0);
    CHECK_EQ(W(&m, 36), 0xdu);
    CHECK_EQ(W(&m, 40), 1u);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0);
    CHECK_EQ(rc(&m, 4814), 0);
    CHECK_EQ(W(&m, 36), 0u);
    CHECK_EQ(W(&m, 40), 0u);
    REQ(&m, MAC_NAME_TASK, LO(pq + P), HI(pq + P), 1, 8);
    CHECK_EQ(rc(&m, 4819), 0);
    CHECK_EQ(W(&m, 4), 72u);
    CHECK_EQ(W(&m, 36), 8u);
    CHECK_EQ(W(&m, 40), 0xdu);
    CHECK_EQ(W(&m, 44), 1u);
    CHECK_EQ(W(&m, 56), LO(P));
    REQ(&m, MAC_NAME_TASK, LO(pq), HI(pq), 1, 3);
    CHECK_EQ(rc(&m, 4819), 4);
    REQ(&m, MAC_NAME_TASK, LO(pq), HI(pq), 2, 32);
    CHECK_EQ(rc(&m, 4819), 4);
    uint64_t out = slot();
    memset(mac_host(out), 0xee, 32);
    REQ(&m, MAC_NAME_TASK, LO(pq - P), HI(pq - P), LO(5 * P), 0, LO(out), HI(out), 8, 0);
    CHECK_EQ(rc(&m, 4820), 0);
    CHECK_EQ(W64(&m, 36), 5u);
    uint32_t d[6];
    rl_vm_kernel_read(&mac.vm, d, out, sizeof d);
    CHECK_EQ(d[0], 0u);
    CHECK_EQ(d[1], 0xdu);
    CHECK_EQ(d[3], 0xdu);
    CHECK_EQ(d[4], 0u);
    CHECK_EQ(d[5], 0xeeeeeeeeu);
    REQ(&m, MAC_NAME_TASK, LO(pq), HI(pq), LO(3 * P), 0, 0x1000, 0, 4, 0);
    CHECK_EQ(rc(&m, 4820), 14);
    REQ(&m, MAC_NAME_TASK, LO(pq), HI(pq), LO(P), 0, 1, 6);
    CHECK_EQ(rc(&m, 4812), 0);
    CHECK_EQ(W(&m, 36), 6u);
    REQ(&m, MAC_NAME_TASK, LO(pq), HI(pq), LO(P), 0, 2, 2);
    CHECK_EQ(rc(&m, 4812), 1);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0, LO(P), 0, 1, 6);
    CHECK_EQ(rc(&m, 4812), 1);
}

TEST(read_answers_an_out_of_line_copy_and_the_write_family_copies)
{
    fresh();
    uint64_t r = alloc(3 * P, 0), w = alloc(2 * P, 0), p = alloc(P, 0);
    for (unsigned k = 0; k < 3 * P; k++)
        mac_host(r)[k] = (uint8_t)(k * 7);
    CHECK_EQ(trap(14, MAC_NAME_TASK, p, P, 0, 1, 0), 0u);
    msg m;
    REQ(&m, MAC_NAME_TASK, LO(r + 4), HI(r + 4), 16, 0);
    CHECK_EQ(call(&m, 4804), 0u);
    mt_complex(&m, 4804, 56, 1);
    uint64_t c = W64(&m, 28);
    CHECK_EQ(W(&m, 36), 0x01000101u);
    CHECK_EQ(W(&m, 40), 16u);
    CHECK_EQ(W(&m, 48), 1u);
    CHECK_EQ(W(&m, 52), 16u);
    CHECK(c != 0 && (c & (P - 1)) == 0);
    CHECK(memcmp(mac_host(c), mac_host(r + 4), 16) == 0);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0, 16, 0);
    CHECK_EQ(rc(&m, 4804), 1);
    REQ(&m, MAC_NAME_TASK, LO(r), HI(r), 0, 0);
    CHECK_EQ(call(&m, 4804), 0u);
    mt_complex(&m, 4804, 56, 1);
    CHECK_EQ(W64(&m, 28), 0u);
    CHECK_EQ(W(&m, 52), 0u);
    uint64_t dst = w + 0x100;
    REQ(&m, MAC_NAME_TASK, LO(r + 3), HI(r + 3), 50, 0, LO(dst), HI(dst));
    CHECK_EQ(rc(&m, 4808), 0);
    CHECK_EQ(W64(&m, 36), 50u);
    CHECK(memcmp(mac_host(dst), mac_host(r + 3), 50) == 0);
    REQ(&m, MAC_NAME_TASK, LO(r), HI(r), 50, 0, LO(p), HI(p));
    CHECK_EQ(rc(&m, 4808), 1);
    REQ(&m, MAC_NAME_TASK, LO(r), HI(r), 64, 0, LO(w + 5), HI(w + 5));
    CHECK_EQ(rc(&m, 4807), 0);
    CHECK(memcmp(mac_host(w + 5), mac_host(r), 64) == 0);
    REQ(&m, MAC_NAME_TASK, LO(r), HI(r), 16, 0, LO(p), HI(p));
    CHECK_EQ(rc(&m, 4807), 1);
    REQ(&m, MAC_NAME_TASK, LO(r), HI(r), LO(3 * P), 0, LO(w), HI(w));
    CHECK_EQ(rc(&m, 4807), 1);
    uint64_t src = mt_scratch() + 0x8000;
    memset(mac_host(src), 0x5a, 32);
    memset(&m, 0, sizeof m);
    m.dest = MAC_NAME_TASK;
    m.complex = true;
    uint32_t body[] = { 1, LO(src), HI(src), 0x01000100, 32, 0, 1, LO(w + 0x200), HI(w + 0x200), 32 };
    memcpy(&m.w[6], body, sizeof body);
    m.len = 24 + sizeof body;
    CHECK_EQ(rc(&m, 4806), 0);
    CHECK_EQ(mac_host(w + 0x21f)[0], 0x5a);
    memcpy(&m.w[6], body, sizeof body);
    m.w[13] = LO(p);
    m.w[14] = HI(p);
    CHECK_EQ(rc(&m, 4806), 1);
}

TEST(read_list_replaces_each_entry_with_its_copy)
{
    fresh();
    uint64_t r = alloc(2 * P, 0);
    memset(mac_host(r), 3, 2 * P);
    msg m;
    memset(&m, 0, sizeof m);
    m.dest = MAC_NAME_TASK;
    m.w[7] = 1;
    uint64_t e[6] = { r + 16, 32, 0x1000, 16, r, 16 };
    memcpy(&m.w[8], e, sizeof e);
    m.w[8 + 1024] = 3;
    m.len = 32 + 4096 + 4;
    CHECK_EQ(rc(&m, 4805), 0);
    CHECK_EQ(W(&m, 4), 36u + 4096);
    CHECK(W64(&m, 36) != 0);
    CHECK_EQ(W64(&m, 44), 32u);
    CHECK_EQ(W64(&m, 52), 0u);
    CHECK_EQ(W64(&m, 60), 0u);
    CHECK(W64(&m, 68) != 0);
    CHECK_EQ(mac_host(W64(&m, 36))[0], 3);
    memset(&m, 0, sizeof m);
    m.dest = MAC_NAME_TASK;
    m.w[7] = 1;
    m.w[8 + 1024] = 300;
    m.len = 32 + 4096 + 4;
    CHECK_EQ(rc(&m, 4805), 4);
    REQ(&m, MAC_NAME_TASK, LO(r), HI(r), 16);
    CHECK_EQ(rc(&m, 4805), MT_MIG_BAD_ARGUMENTS);
}

/** @brief A remap request (mach_vm_remap, or with fresh mach_vm_remap_new and its protections). */
static void remap_req(msg *m, uint32_t src_task, uint64_t target, uint64_t size, uint32_t flags, uint64_t src, uint32_t copy,
                      uint32_t inh, bool fresh_req, uint32_t cur, uint32_t max)
{
    uint32_t v[16] = { LO(target), HI(target), LO(size), HI(size), 0, 0, flags, LO(src), HI(src), copy };
    uint32_t n = 10;
    if (fresh_req) {
        v[n++] = cur;
        v[n++] = max;
    }
    v[n++] = inh;
    PORT_REQ(m, MAC_NAME_TASK, src_task, MAC_MSGT_COPY_SEND, v, n);
}

TEST(remap_copies_or_shares_and_remap_new_checks_its_protections)
{
    fresh();
    uint64_t r = alloc(3 * P, 0), p = alloc(P, 0);
    memset(mac_host(r), 9, 3 * P);
    msg m;
    remap_req(&m, MAC_NAME_TASK, 0, 2 * P, 1, r, 1, 1, false, 0, 0);
    CHECK_EQ(rc(&m, 4813), 0);
    CHECK_EQ(W(&m, 4), 52u);
    uint64_t cp = W64(&m, 36);
    CHECK_EQ(W(&m, 44), 3u);
    CHECK_EQ(W(&m, 48), 7u);
    mac_host(r)[1] = 55;
    CHECK_EQ(mac_host(cp)[1], 9);
    remap_req(&m, MAC_NAME_TASK, 0, 2 * P, 1, r, 0, 0, false, 0, 0);
    CHECK_EQ(rc(&m, 4813), 0);
    uint64_t sh = W64(&m, 36);
    mac_host(r)[2] = 66;
    mac_host(sh)[P + 3] = 77;
    CHECK_EQ(mac_host(sh)[2], 66);
    CHECK_EQ(mac_host(r)[P + 3], 77);
    uint64_t at = sh, size;
    uint32_t w[19];
    CHECK_EQ(basic(&at, &size, w), 0);
    CHECK_EQ(size, 2 * P);
    CHECK_EQ(w[2], 0u);
    CHECK_EQ(w[3], 1u);
    uint32_t depth = 0;
    CHECK_EQ(recurse(&at, &size, &depth, 19, w), 0);
    CHECK_EQ(w[11] >> 24, 5u);
    CHECK_EQ(w[10], 2u);
    CHECK_EQ(trap(12, MAC_NAME_TASK, r, 3 * P, 0, 0, 0), 0u);
    mac_host(sh)[0] = 1;
    CHECK_EQ(mac_host(sh)[2], 66);
    CHECK_EQ(trap(14, MAC_NAME_TASK, p, P, 1, 1, 0), 0u);
    remap_req(&m, MAC_NAME_TASK, 0, P, 1, p, 0, 1, false, 0, 0);
    CHECK_EQ(rc(&m, 4813), 0);
    CHECK_EQ(W(&m, 44), 1u);
    CHECK_EQ(W(&m, 48), 1u);
    remap_req(&m, MAC_NAME_TASK, 0, P, 1, 0x1000, 0, 1, false, 0, 0);
    CHECK_EQ(rc(&m, 4813), 1);
    remap_req(&m, MAC_NAME_TASK, 0, P, 0x100001, sh + 5, 1, 1, false, 0, 0);
    CHECK_EQ(rc(&m, 4813), 0);
    CHECK_EQ(W64(&m, 36) & (P - 1), 5u);
    remap_req(&m, MAC_NAME_TASK, sh, P, 0, cp, 1, 1, false, 0, 0);
    CHECK_EQ(rc(&m, 4813), 3);
    remap_req(&m, MAC_NAME_TASK, sh, P, 0x4000, cp, 1, 1, false, 0, 0);
    CHECK_EQ(rc(&m, 4813), 0);
    CHECK_EQ(W64(&m, 36), sh);
    static const uint32_t bad[][3] = { { 1, 7, 4 }, { 0, 1, 4 }, { 3, 1, 4 }, { 0x77000001u, 1, 4 } };
    for (unsigned k = 0; k < 4; k++) {
        remap_req(&m, MAC_NAME_TASK, 0, bad[k][1] == 7 ? P : (k == 1 ? 0 : P), bad[k][0], cp, 1, bad[k][1] == 7 ? 7 : 1,
                  false, 0, 0);
        CHECK_EQ(rc(&m, 4813), (int32_t)bad[k][2]);
    }
    remap_req(&m, MAC_NAME_HOST, 0, P, 1, cp, 1, 1, false, 0, 0);
    CHECK_EQ(rc(&m, 4813), 4);
    remap_req(&m, MAC_NAME_THREAD, 0, P, 1, cp, 1, 1, false, 0, 0);
    CHECK_EQ(rc(&m, 4813), 4);
    static const struct {
        uint64_t src;
        uint32_t copy, cur, max;
        int32_t kr;
    } nw[] = {
        { 0, 0, 1, 1, 0 }, { 0, 0, 3, 1, 4 }, { 1, 0, 3, 3, 2 }, { 1, 1, 3, 3, 0 },
        { 0, 1, 1, 7, 2 }, { 0, 1, 0, 0, 0 }, { 0, 1, 0x80, 0x80, 4 },
    };
    for (unsigned k = 0; k < sizeof nw / sizeof *nw; k++) {
        remap_req(&m, MAC_NAME_TASK, 0, P, 1, nw[k].src ? p : cp, nw[k].copy, 1, true, nw[k].cur, nw[k].max);
        CHECK_EQ(rc(&m, 4821), nw[k].kr);
        if (!nw[k].kr) {
            CHECK_EQ(W(&m, 44), nw[k].cur);
            CHECK_EQ(W(&m, 48), nw[k].max);
        }
    }
}

/** @brief mach_make_memory_entry_64 (parent port, size, offset, permission): the return code and the new port. */
static int32_t make_entry(uint32_t parent, uint64_t size, uint64_t off, uint32_t perm, uint32_t *port, uint64_t *got)
{
    msg m;
    uint32_t v[5] = { LO(size), HI(size), LO(off), HI(off), perm };
    PORT_REQ(&m, MAC_NAME_TASK, parent, MAC_MSGT_COPY_SEND, v, 5);
    EXPECT(call(&m, 4817), 0u);
    if (!(W(&m, 0) & 0x80000000u))
        return mt_simple(&m, 4817, 0x1200u);
    mt_complex(&m, 4817, 56, 1);
    EXPECT(W(&m, 36), 0x00110000u);
    *port = W(&m, 28);
    *got = W64(&m, 48);
    return 0;
}

static int32_t map_entry(uint32_t port, uint64_t *at, uint64_t size, uint64_t off, uint32_t copy, uint32_t cur, uint32_t max)
{
    msg m;
    uint32_t v[15] = { 0, 0, LO(size), HI(size), 0, 0, 1, LO(off), HI(off), copy, cur, max, 1 };
    PORT_REQ(&m, MAC_NAME_TASK, port, MAC_MSGT_COPY_SEND, v, 13);
    int32_t kr = rc(&m, 4811);
    if (!kr)
        *at = W64(&m, 36);
    return kr;
}

TEST(a_memory_entry_maps_the_same_pages_again)
{
    fresh();
    uint64_t s = alloc(2 * P, 0), got = 0, m1 = 0, m2 = 0, m3 = 0;
    memset(mac_host(s), 0x11, 2 * P);
    uint32_t me = 0;
    CHECK_EQ(make_entry(0, 2 * P, s, 3, &me, &got), 0);
    CHECK_EQ(got, 2 * P);
    CHECK_EQ(mt_urefs(me), 1u);
    mac_ko ko = MAC_KO_NONE;
    CHECK_EQ(mac_ipc_kobject_kind(me, &ko), 0);
    CHECK_EQ(ko, MAC_KO_MEMENTRY);
    CHECK_EQ(map_entry(me, &m1, 2 * P, 0, 0, 3, 3), 0);
    CHECK_EQ(mac_host(m1)[0], 0x11);
    mac_host(m1)[5] = 42;
    mac_host(s)[P + 6] = 43;
    CHECK_EQ(mac_host(s)[5], 42);
    CHECK_EQ(mac_host(m1)[P + 6], 43);
    CHECK_EQ(prot_at(m1), 0x010303u);
    CHECK_EQ(map_entry(me, &m2, P, P, 0, 1, 1), 0);
    CHECK_EQ(mac_host(m2)[6], 43);
    CHECK_EQ(map_entry(me, &m3, 2 * P, 0, 1, 3, 3), 0);
    mac_host(m3)[5] = 1;
    CHECK_EQ(mac_host(s)[5], 42);
    uint64_t x = 0;
    CHECK_EQ(map_entry(me, &x, 3 * P, 0, 0, 1, 1), 4);
    CHECK_EQ(map_entry(me, &x, 0, 0, 0, 1, 1), 4);
    CHECK_EQ(map_entry(me, &x, P, 0, 0, 7, 7), 17);
    uint32_t sub = 0;
    CHECK_EQ(make_entry(me, P, P, 1, &sub, &got), 0);
    CHECK_EQ(got, P);
    CHECK_EQ(map_entry(sub, &x, P, 0, 0, 1, 1), 0);
    CHECK_EQ(mac_host(x)[6], 43);
    CHECK_EQ(map_entry(sub, &x, P, 0, 0, 3, 3), 17);
    CHECK_EQ(make_entry(me, 3 * P, 0, 1, &sub, &got), 4);
    uint32_t ne = 0;
    CHECK_EQ(make_entry(0, 5 * P + 3, 0, 0x20003, &ne, &got), 0);
    CHECK_EQ(got, 6 * P);
    uint64_t n1 = 0, n2 = 0;
    CHECK_EQ(map_entry(ne, &n1, 5 * P, 0, 0, 3, 3), 0);
    CHECK_EQ(map_entry(ne, &n2, 5 * P, 0, 0, 3, 3), 0);
    mac_host(n1)[4 * P + 1] = 9;
    CHECK_EQ(mac_host(n2)[0], 0);
    CHECK_EQ(mac_host(n2)[4 * P + 1], 9);
    CHECK_EQ(make_entry(0, P, 0x1000, 1, &sub, &got), 1);
    uint64_t ro = alloc(P, 0);
    CHECK_EQ(trap(14, MAC_NAME_TASK, ro, P, 1, 1, 0), 0u);
    CHECK_EQ(make_entry(0, P, ro, 3, &sub, &got), 2);
    CHECK_EQ(make_entry(0, P, ro, 1, &sub, &got), 0);
    CHECK_EQ(make_entry(0, 100, s + 8, 1, &sub, &got), 0);
    CHECK_EQ(got, P);
    CHECK_EQ(make_entry(0, 100, s + 8, 0x100001, &sub, &got), 0);
    CHECK_EQ(got, P - 8);
    CHECK_EQ(make_entry(0, 0, s, 1, &sub, &got), 4);
    CHECK_EQ(make_entry(0, 4 * P, s, 1, &sub, &got), 0);
    CHECK_EQ(got, 2 * P);
    CHECK_EQ(map_entry(MAC_NAME_TASK, &x, P, 0, 0, 1, 1), 29);
    CHECK_EQ(map_entry(mt_port(), &x, P, 0, 0, 1, 1), 29);
    CHECK_EQ(mac_ipc_deallocate(me), 0);
    mac_host(m1)[3] = 7;
    CHECK_EQ(mac_host(s)[3], 7);
    CHECK_EQ(trap(12, MAC_NAME_TASK, s, 2 * P, 0, 0, 0), 0u);
    mac_host(m1)[4] = 8;
    CHECK_EQ(mac_host(m1)[3], 7);
}

TEST(anonymous_vm_map_takes_its_tag_protections_and_inheritance)
{
    fresh();
    msg m;
    uint32_t v[13] = { 0, 0, LO(2 * P), 0, 0, 0, 1 | 99u << 24, 0, 0, 0, 1, 3, 0 };
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, v, 13);
    CHECK_EQ(rc(&m, 4811), 0);
    uint64_t z = W64(&m, 36), at = z, size;
    uint32_t w[19], depth = 0;
    CHECK_EQ(recurse(&at, &size, &depth, 19, w), 0);
    CHECK_EQ(w[0], 1u);
    CHECK_EQ(w[1], 3u);
    CHECK_EQ(w[2], 0u);
    CHECK_EQ(w[5], 99u);
    uint32_t mask[13] = { 0, 0, LO(P), 0, 0xfffff, 0, 1, 0, 0, 0, 1, 1, 1 };
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, mask, 13);
    CHECK_EQ(rc(&m, 4811), 0);
    CHECK_EQ(W64(&m, 36) & 0xfffff, 0u);
    uint32_t inh[13] = { 0, 0, LO(P), 0, 0, 0, 1, 0, 0, 0, 1, 1, 9 };
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, inh, 13);
    CHECK_EQ(rc(&m, 4811), 4);
    uint32_t low[13] = { 0x10000, 0, LO(P), 0, 0, 0, 0, 0, 0, 0, 1, 1, 1 };
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, low, 13);
    CHECK_EQ(rc(&m, 4811), 1);
    REQ(&m, MAC_NAME_TASK, 0, 0, LO(P), 0, 0, 0, 1, 0, 0, 0, 1, 1, 1);
    CHECK_EQ(rc(&m, 4811), MT_MIG_BAD_ARGUMENTS);
    rl_vm_kernel_write(&mac.vm, slot(), &(uint64_t){ 0 }, 8);
    CHECK_EQ(trap(15, MAC_NAME_TASK, slot(), P, 0, 1 | 201u << 24, 1), 0u);
    rl_vm_kernel_read(&mac.vm, &at, slot(), 8);
    depth = 0;
    CHECK_EQ(recurse(&at, &size, &depth, 19, w), 0);
    CHECK_EQ(w[0], 1u);
    CHECK_EQ(w[1], 7u);
    CHECK_EQ(w[5], 201u);
    CHECK_EQ(trap(15, MAC_NAME_HOST, slot(), P, 0, 1, 3), 0x10000003u);
}

TEST(reallocate_grows_in_place_and_the_refused_routines_answer_as_the_mac)
{
    fresh();
    uint64_t src = alloc(2 * P, 0);
    memset(mac_host(src), 0x33, 2 * P);
    msg m;
    REQ(&m, MAC_NAME_TASK, LO(src), HI(src), LO(2 * P), 0, 0, 0, LO(4 * P), 0, 0, 0, 0, 1);
    CHECK_EQ(rc(&m, 4829), 0);
    uint64_t dst = W64(&m, 36);
    CHECK(dst != 0);
    CHECK_EQ(mac_host(dst)[2 * P - 1], 0x33);
    CHECK_EQ(mac_host(dst)[3 * P], 0);
    REQ(&m, MAC_NAME_TASK, LO(src), HI(src), LO(2 * P), 0, 0, 0, LO(P), 0, 0, 0, 0, 1);
    CHECK_EQ(rc(&m, 4829), 4);
    REQ(&m, MAC_NAME_TASK, 1, 0);
    CHECK_EQ(rc(&m, 4825), 46);
    REQ(&m, MAC_NAME_TASK, 0, 0);
    CHECK_EQ(rc(&m, 4827), 5);
    REQ(&m, MAC_NAME_TASK, 1);
    CHECK_EQ(rc(&m, 3815), 46);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 3831), 0);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 3819), 5);
    REQ(&m, MAC_NAME_TASK, LO(src));
    CHECK_EQ(rc(&m, 3818), 5);
    REQ(&m, MAC_NAME_TASK, LO(src));
    CHECK_EQ(rc(&m, 3823), 5);
    remap_req(&m, MAC_NAME_TASK, 0, P, 1, src, 1, 1, true, 1, 1);
    CHECK_EQ(rc(&m, 3832), MT_MIG_BAD_ID);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 4824), MT_MIG_BAD_ID);
}

TEST(the_deferred_reclamation_ring_is_one_and_queries_back)
{
    fresh();
    msg m;
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 4828), 0);
    CHECK_EQ(W64(&m, 36), 0u);
    REQ(&m, MAC_NAME_TASK, 0);
    CHECK_EQ(rc(&m, 4823), 4);
    REQ(&m, MAC_NAME_TASK, 16);
    CHECK_EQ(rc(&m, 4826), 16);
    REQ(&m, MAC_NAME_TASK, 8, 64);
    CHECK_EQ(rc(&m, 4822), 0);
    uint64_t ring = W64(&m, 36);
    CHECK(ring != 0);
    REQ(&m, MAC_NAME_TASK, 8, 64);
    CHECK_EQ(rc(&m, 4822), 0x20004006);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 4828), 0);
    CHECK_EQ(W64(&m, 36), ring);
    CHECK_EQ(W64(&m, 44), P);
    REQ(&m, MAC_NAME_TASK, 4);
    CHECK_EQ(rc(&m, 4823), 0);
    CHECK_EQ(W64(&m, 36), 0u);
    REQ(&m, MAC_NAME_TASK, 16);
    CHECK_EQ(rc(&m, 4826), 0);
    REQ(&m, MAC_NAME_TASK, 100000);
    CHECK_EQ(rc(&m, 4826), 3);
    REQ(&m, MAC_NAME_TASK, 0);
    CHECK_EQ(rc(&m, 4826), 4);
}

TEST(the_vm_map_routines_use_the_kernels_32_bit_layout)
{
    fresh();
    const uint64_t low = 0xf0000000ull;
    CHECK_EQ(rl_vm_set(&mac.vm, low, P, RL_VM_RW, 1, RL_VM_FRESH), 0);
    uint64_t a = alloc(2 * P, 0);
    msg m;
    REQ(&m, MAC_NAME_TASK, LO(low), 10, 8);
    CHECK_EQ(call(&m, 3800), 0u);
    mt_complex(&m, 3800, 92, 1);
    CHECK_EQ(W(&m, 48), LO(low));
    CHECK_EQ(W(&m, 52), LO(P));
    CHECK_EQ(W(&m, 56), 8u);
    CHECK_EQ(W(&m, 60), 3u);
    CHECK_EQ(W(&m, 64), 7u);
    CHECK_EQ(W(&m, 68), 1u);
    REQ(&m, MAC_NAME_TASK, LO(low + P), 10, 8);
    CHECK_EQ(rc(&m, 3800), 1);
    REQ(&m, MAC_NAME_TASK, LO(low), 9, 9);
    CHECK_EQ(call(&m, 3824), 0u);
    mt_complex(&m, 3824, 96, 1);
    CHECK_EQ(W(&m, 48), LO(low));
    CHECK_EQ(W(&m, 52), LO(P));
    CHECK_EQ(W(&m, 56), 9u);
    CHECK_EQ(W(&m, 60), 3u);
    REQ(&m, MAC_NAME_TASK, LO(low + P), 9, 9);
    CHECK_EQ(call(&m, 3824), 0u);
    mt_complex(&m, 3824, 96, 1);
    REQ(&m, MAC_NAME_TASK, 0, 9, 8);
    CHECK_EQ(rc(&m, 3824), 4);
    REQ(&m, MAC_NAME_TASK, LO(a), HI(a), 9, 9);
    CHECK_EQ(rc(&m, 3824), MT_MIG_BAD_ARGUMENTS);
    REQ(&m, MAC_NAME_TASK, LO(low), 0, 19);
    CHECK_EQ(rc(&m, 3822), 0);
    CHECK_EQ(W(&m, 4), 128u);
    CHECK_EQ(W(&m, 36), LO(low));
    CHECK_EQ(W(&m, 48), 19u);
    REQ(&m, MAC_NAME_TASK, LO(low), 0, 16);
    CHECK_EQ(rc(&m, 3821), 0);
    CHECK_EQ(W(&m, 4), 116u);
    CHECK_EQ(W(&m, 52), 3u);
    REQ(&m, MAC_NAME_TASK, LO(low + P), 0, 16);
    CHECK_EQ(rc(&m, 3821), 1);
    REQ(&m, MAC_NAME_TASK, 0, 0, 11);
    CHECK_EQ(rc(&m, 3821), 4);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0x1000, 1);
    CHECK_EQ(rc(&m, 3804), 0);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0x1000, 7);
    CHECK_EQ(rc(&m, 3804), 4);
    uint32_t anon[15] = { 0, LO(P), 0, 1, 0, 0, 3, 7, 1 };
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, anon, 9);
    CHECK_EQ(rc(&m, 3812), 0);
    CHECK_EQ(W(&m, 4), 40u);
    uint32_t anon64[15] = { 0, LO(P), 0, 1, 0, 0, 0, 3, 7, 1 };
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, anon64, 10);
    CHECK_EQ(rc(&m, 3826), 0);
    uint32_t fixed_low[15] = { 0x10000, LO(P), 0, 0, 0, 0, 3, 7, 1 };
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, fixed_low, 9);
    CHECK_EQ(rc(&m, 3812), 1);
    REQ(&m, MAC_NAME_TASK, 0x1000);
    CHECK_EQ(rc(&m, 3817), 0);
    CHECK_EQ(W(&m, 36), 0u);
    REQ(&m, MAC_NAME_TASK, LO(a), 1, 0);
    CHECK_EQ(rc(&m, 3830), 1);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0x1000, 2);
    CHECK_EQ(rc(&m, 3810), 0);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0x1000, 1);
    CHECK_EQ(rc(&m, 3811), 3);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0x10, 0x2000);
    CHECK_EQ(rc(&m, 3808), 1);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0x10);
    CHECK_EQ(rc(&m, 3805), 1);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0);
    CHECK_EQ(call(&m, 3805), 0u);
    mt_complex(&m, 3805, 56, 1);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0x10, 0x2000);
    CHECK_EQ(rc(&m, 3809), 1);
    REQ(&m, MAC_NAME_TASK, 0x1000, 0x1000, 1, 6);
    CHECK_EQ(rc(&m, 3813), 1);
    REQ(&m, MAC_NAME_TASK, LO(a), LO(P), 0, LO(2 * P), 0, 0, 1);
    CHECK_EQ(rc(&m, 3833), 1);
    uint32_t rm[15] = { 0, LO(P), 0, 1, LO(a), 1, 1 };
    PORT_REQ(&m, MAC_NAME_TASK, MAC_NAME_TASK, MAC_MSGT_COPY_SEND, rm, 7);
    CHECK_EQ(rc(&m, 3814), 1);
    uint32_t me[15] = { LO(P), 0, 0, 0, 3 };
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, me, 5);
    CHECK_EQ(rc(&m, 3825), 1);
    uint32_t me32[15] = { LO(P), 0, 3 };
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, me32, 3);
    CHECK_EQ(rc(&m, 3816), 1);
    CHECK_EQ(rl_vm_set(&mac.vm, low, P, RL_VM_NONE, 0, RL_VM_DISCARD), 0);
}
