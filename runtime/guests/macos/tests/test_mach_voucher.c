/**
 * @file test_mach_voucher.c
 * @brief Mach vouchers against what the Mac answers an ordinary arm64 process (oracle voucher1.c, voucher2.c and
 * voucher3.c on Mac14,3, macOS 26.4.1): host_create_mach_voucher by trap 70 and routine 222, one voucher for equal
 * values, the recipe commands each key takes, extraction by trap 72 and routines 5400 to 5402 with the Mac's sizes,
 * mach_voucher_attr_command on the bank key, debug info, and a voucher carried in a message.
 */
#include "mhost.h"
#include "mig_test.h"

#include <stdio.h>

enum {
    KR_NO_SPACE = 3,
    KR_INVALID_ARGUMENT = 4,
    KR_MEMORY_ERROR = 10,
    KR_INVALID_VALUE = 18,
    KR_INVALID_CAPABILITY = 20,
    SEND_INVALID_DEST = 0x10000003,
    SEND_INVALID_VOUCHER = 0x10000005,
    KOBJ_VOUCHER = 37,
};

static uint64_t trap(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    uint64_t a[8] = { a0, a1, a2, a3, 0, 0, 0, 0 };
    return mac_mach(NULL, NULL, nr, a);
}

static bool fresh(void)
{
    mac_ipc_reset();
    return mt_scratch() != 0;
}

#define FRESH() CHECK(fresh())

static uint64_t at(uint32_t off) { return mt_scratch() + 0x2000 + off; }

static uint32_t rec(uint8_t *out, uint32_t key, uint32_t cmd, uint32_t prev, const void *c, uint32_t n)
{
    uint32_t h[4] = { key, cmd, prev, n };
    memcpy(out, h, 16);
    if (n)
        memcpy(out + 16, c, n);
    return 16 + n;
}

/** @brief trap 70 with the n recipe bytes r: the result, the voucher name into *v. */
static uint64_t create(const uint8_t *r, uint32_t n, uint32_t *v)
{
    memcpy(mac_host(at(0)), r, n);
    *(uint32_t *)mac_host(at(0x800)) = 0xdead;
    uint64_t kr = trap(70, MAC_NAME_HOST, at(0), n, at(0x800));
    *v = *(uint32_t *)mac_host(at(0x800));
    return kr;
}

/** @brief trap 72 for key with room bytes: the result, the bytes into out and the size into *n. */
static uint64_t extract(uint32_t v, uint32_t key, uint32_t room, uint8_t *out, uint32_t *n)
{
    *(uint32_t *)mac_host(at(0x900)) = room;
    memset(mac_host(at(0xa00)), 0xcc, 1024);
    uint64_t kr = trap(72, v, key, at(0xa00), at(0x900));
    *n = *(uint32_t *)mac_host(at(0x900));
    memcpy(out, mac_host(at(0xa00)), 1024);
    return kr;
}

static uint32_t kobj(uint32_t name)
{
    msg m;
    REQ(&m, MAC_NAME_TASK, name);
    if (mt_send(NULL, &m, 3230, sizeof m.w) || W(&m, 32))
        return 0xffffffffu;
    return W(&m, 36);
}

static uint32_t prio_voucher(uint32_t prio)
{
    uint8_t r[32];
    uint32_t n = rec(r, 4, 710, 0, &prio, 4), v = 0;
    return create(r, n, &v) == 0 ? v : 0;
}

TEST(a_voucher_is_one_port_for_equal_values)
{
    FRESH();
    uint32_t v = prio_voucher(0x15ff);
    CHECK(v != 0);
    CHECK_EQ(mt_type(v), 0x10000u);
    CHECK_EQ(mt_urefs(v), 1u);
    CHECK_EQ(kobj(v), (uint32_t)KOBJ_VOUCHER);
    CHECK_EQ(prio_voucher(0x15ff), v);
    CHECK_EQ(mt_urefs(v), 2u);
    msg m;
    uint8_t r[32];
    uint32_t prio = 0x15ff, n = rec(r, 4, 710, 0, &prio, 4);
    uint32_t w[12] = { n };
    memcpy(w + 1, r, n);
    mt_body(&m, MAC_NAME_HOST, w, 1 + n / 4);
    CHECK_EQ(mt_send(NULL, &m, 222, sizeof m.w), 0u);
    mt_complex(&m, 222, 40, 1);
    CHECK_EQ(W(&m, 28), v);
    CHECK_EQ(mt_urefs(v), 3u);
    uint32_t other = prio_voucher(0x21ff);
    CHECK(other != 0 && other != v);
    uint32_t e = prio_voucher(0);
    CHECK(e != 0 && e != v);
    rec(r, 8, 1, 0, NULL, 0);
    uint32_t e2 = 0;
    CHECK_EQ(create(r, 16, &e2), 0u);
    CHECK_EQ(e2, e);
    CHECK_EQ(mac_ipc_deallocate(other), 0);
    CHECK_EQ(mt_type(other), 0xffffffffu);
    CHECK(prio_voucher(0x21ff) != 0);
}

TEST(recipe_commands_answer_as_each_key_does)
{
    FRESH();
    uint32_t full = 0;
    uint8_t r[256];
    uint32_t prio = 0x15ff, n = rec(r, 4, 710, 0, &prio, 4);
    n += rec(r + n, 2, 200, 0, NULL, 0);
    n += rec(r + n, 3, 610, 0, NULL, 0);
    n += rec(r + n, 7, 211, 0, "abc", 3);
    CHECK_EQ(create(r, n, &full), 0u);
    static const struct {
        uint32_t key, cmd, len;
        bool prev;
        uint64_t kr;
    } want[] = {
        { 4, 710, 8, false, 4 },  { 4, 710, 2, false, 4 },  { 4, 710, 0, false, 4 },   { 1, 510, 0, false, 4 },
        { 4, 0, 0, false, 4 },    { 0, 0, 0, false, 4 },    { 0, 1, 0, true, 4 },      { 0, 1, 0, false, 0 },
        { 99, 1, 0, false, 0 },   { 99, 1, 0, true, 4 },    { 4, 3, 0, false, 20 },    { 0, 3, 0, false, 20 },
        { 99, 3, 0, true, 20 },   { 4, 5, 0, false, 4 },    { 4, 10, 0, false, 4 },    { 3, 10, 0, false, 0 },
        { 3, 611, 0, false, 0 },  { 3, 4, 4, false, 0 },    { 2, 10, 0, false, 0 },    { 2, 200, 4, false, 4 },
        { 7, 10, 4, true, 0 },    { 5, 10, 0, false, 4 },   { 8, 10, 0, false, 0 },    { 1, 2, 0, true, 0 },
        { 0xffffffffu, 1, 4, true, 4 }, { 0xffffffffu, 2, 0, true, 0 },
    };
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        uint32_t v = 0;
        n = rec(r, want[i].key, want[i].cmd, want[i].prev ? full : 0, &prio, want[i].len);
        CHECK_EQ(create(r, n, &v), want[i].kr);
    }
    uint32_t v = 0;
    n = rec(r, 0xffffffffu, 1, 0x12345, NULL, 0);
    CHECK_EQ(create(r, n, &v), (uint64_t)KR_INVALID_CAPABILITY);
    n = rec(r, 0xffffffffu, 1, MAC_NAME_TASK, NULL, 0);
    CHECK_EQ(create(r, n, &v), (uint64_t)KR_INVALID_CAPABILITY);
    n = rec(r, 4, 710, 0, &prio, 4);
    CHECK_EQ(create(r, n - 1, &v), (uint64_t)KR_INVALID_ARGUMENT);
    CHECK_EQ(create(r, 10, &v), (uint64_t)KR_INVALID_ARGUMENT);
    CHECK_EQ(create(r, 0, &v), 0u);
    CHECK_EQ(v, 0u);
    n = rec(r, 0xffffffffu, 1, full, NULL, 0);
    CHECK_EQ(create(r, n, &v), 0u);
    CHECK_EQ(v, full);
    CHECK_EQ(trap(70, MAC_NAME_TASK, at(0), 16, at(0x800)), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(trap(70, 0x12345, at(0), 16, at(0x800)), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(trap(70, MAC_NAME_HOST, 0, 16, at(0x800)), (uint64_t)KR_MEMORY_ERROR);
    CHECK_EQ(trap(70, MAC_NAME_HOST, at(0), 5121, at(0x800)), (uint64_t)(int64_t)-307);
}

TEST(extract_answers_the_macs_recipe_bytes_and_sizes)
{
    FRESH();
    uint32_t v = prio_voucher(0x15ff), n = 0;
    uint8_t out[1024];
    CHECK_EQ(extract(v, 4, 256, out, &n), 0u);
    static const uint8_t prio[20] = { 4, 0, 0, 0, 0xbd, 2, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0xff, 0x15, 0, 0 };
    CHECK_EQ(n, 20u);
    CHECK_EQ(memcmp(out, prio, 20), 0);
    for (uint32_t key = 0; key <= 9; key++)
        if (key != 4) {
            CHECK_EQ(extract(v, key, 256, out, &n), 0u);
            CHECK_EQ(n, 0u);
        }
    CHECK_EQ(extract(v, 4, 8, out, &n), (uint64_t)KR_NO_SPACE);
    CHECK_EQ(n, 8u);
    CHECK_EQ(extract(v, 4, 16, out, &n), (uint64_t)KR_INVALID_VALUE);
    CHECK_EQ(extract(v, 4, 19, out, &n), (uint64_t)KR_NO_SPACE);
    CHECK_EQ(extract(v, 0xffffffffu, 256, out, &n), 0u);
    CHECK_EQ(n, 0u);
    *(uint32_t *)mac_host(at(0x900)) = 256;
    CHECK_EQ(trap(72, v, 4, 0, at(0x900)), (uint64_t)KR_MEMORY_ERROR);
    CHECK_EQ(trap(72, v, 4, at(0xa00), 0), (uint64_t)KR_MEMORY_ERROR);
    CHECK_EQ(trap(72, MAC_NAME_TASK, 4, at(0xa00), at(0x900)), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(trap(72, 0, 4, at(0xa00), at(0x900)), (uint64_t)SEND_INVALID_DEST);
    uint8_t r[64];
    uint32_t imp = 0, bank = 0, ud = 0;
    CHECK_EQ(create(r, rec(r, 2, 200, 0, NULL, 0), &imp), 0u);
    CHECK_EQ(create(r, rec(r, 3, 610, 0, NULL, 0), &bank), 0u);
    CHECK_EQ(create(r, rec(r, 7, 211, 0, "0123456789012345678901234567890123456789", 40), &ud), 0u);
    char s[64];
    int len = snprintf(s, sizeof s, "Importance for pid %u", (unsigned)mh_pid()) + 1;
    CHECK_EQ(extract(imp, 2, 1024, out, &n), 0u);
    CHECK_EQ(n, 16u + (uint32_t)len);
    CHECK_EQ(memcmp(out + 16, s, (size_t)len), 0);
    CHECK_EQ(extract(imp, 2, 16, out, &n), (uint64_t)KR_NO_SPACE);
    CHECK_EQ(extract(imp, 2, 20, out, &n), 0u);
    CHECK_EQ(n, 20u);
    len = snprintf(s, sizeof s, " Bank Context for a pid %u\n", (unsigned)mh_pid()) + 1;
    CHECK_EQ(extract(bank, 3, 1024, out, &n), 0u);
    CHECK_EQ(n, 16u + (uint32_t)len);
    CHECK_EQ(memcmp(out, (const uint32_t[]){ 3, 601, 0, (uint32_t)len }, 16), 0);
    CHECK_EQ(memcmp(out + 16, s, (size_t)len), 0);
    CHECK_EQ(extract(bank, 3, 16, out, &n), 0u);
    CHECK_EQ(n, 16u);
    CHECK_EQ(memcmp(out, (const uint32_t[]){ 3, 0, 0, 0 }, 16), 0);
    CHECK_EQ(extract(bank, 3, 515, out, &n), (uint64_t)KR_NO_SPACE);
    CHECK_EQ(extract(bank, 3, 516, out, &n), 0u);
    CHECK_EQ(extract(ud, 7, 55, out, &n), (uint64_t)KR_NO_SPACE);
    CHECK_EQ(extract(ud, 7, 56, out, &n), 0u);
    CHECK_EQ(n, 56u);
    CHECK_EQ(memcmp(out, (const uint32_t[]){ 7, 211, 0, 40 }, 16), 0);
}

TEST(voucher_routines_answer_as_the_mac)
{
    FRESH();
    uint8_t r[256];
    uint32_t prio = 0x15ff, n = rec(r, 4, 710, 0, &prio, 4), full = 0;
    n += rec(r + n, 3, 610, 0, NULL, 0);
    n += rec(r + n, 7, 211, 0, "abc", 3);
    n += rec(r + n, 8, 211, 0, "de", 2);
    CHECK_EQ(create(r, n, &full), 0u);
    msg m;
    REQ(&m, full, 4, 4096);
    CHECK_EQ(mt_send(NULL, &m, 5401, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5401, 0x1200u), 0);
    CHECK_EQ(W(&m, 4), 60u);
    CHECK_EQ(W(&m, 36), 20u);
    CHECK_EQ(W(&m, 56), 0x15ffu);
    REQ(&m, full, 4, 4096);
    CHECK_EQ(mt_send(NULL, &m, 5400, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5400, 0x1200u), 0);
    CHECK_EQ(W(&m, 36), 4u);
    CHECK_EQ(W(&m, 40), 0x15ffu);
    REQ(&m, full, 4, 3);
    CHECK_EQ(mt_send(NULL, &m, 5400, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5400, 0x1200u), KR_NO_SPACE);
    REQ(&m, full, 4, 0);
    CHECK_EQ(mt_send(NULL, &m, 5400, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5400, 0x1200u), KR_INVALID_VALUE);
    REQ(&m, full, 5120);
    CHECK_EQ(mt_send(NULL, &m, 5402, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5402, 0x1200u), 0);
    uint32_t all = W(&m, 36);
    CHECK_EQ(all, 16u + 26u + 20u + 19u + 18u + (uint32_t)snprintf(NULL, 0, "%u", (unsigned)mh_pid()));
    CHECK_EQ(W(&m, 40), 3u);
    REQ(&m, full, 515);
    CHECK_EQ(mt_send(NULL, &m, 5402, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5402, 0x1200u), KR_NO_SPACE);
    static const struct {
        uint32_t key, cmd, out;
        int32_t ret;
        uint32_t n, w0, w1;
    } cmd[] = {
        { 3, 1, 4096, 0, 4, 0, 0 },          { 3, 2, 4096, 29, 0, 0, 0 },          { 3, 2, 95, 3, 0, 0, 0 },
        { 3, 3, 4096, 0, 4, 0xffffffffu, 0 }, { 3, 4, 4096, 0, 4, 0, 0 },          { 3, 5, 4096, 0, 8, 0, 0xffffffffu },
        { 3, 5, 7, 3, 0, 0, 0 },             { 3, 1, 3, 3, 0, 0, 0 },              { 3, 0, 4096, 4, 0, 0, 0 },
        { 3, 6, 4096, 4, 0, 0, 0 },          { 2, 1, 4096, 4, 0, 0, 0 },           { 4, 1, 4096, 5, 0, 0, 0 },
        { 7, 0, 4096, 5, 0, 0, 0 },          { 8, 2, 4096, 5, 0, 0, 0 },           { 1, 1, 4096, 4, 0, 0, 0 },
    };
    for (unsigned i = 0; i < sizeof cmd / sizeof *cmd; i++) {
        REQ(&m, full, cmd[i].key, cmd[i].cmd, 0, cmd[i].out);
        CHECK_EQ(mt_send(NULL, &m, 5403, sizeof m.w), 0u);
        CHECK_EQ(mt_simple(&m, 5403, 0x1200u), cmd[i].ret);
        if (!cmd[i].ret) {
            CHECK_EQ(W(&m, 36), cmd[i].n);
            if (cmd[i].cmd == 1 || cmd[i].cmd == 5)
                CHECK_EQ(W(&m, 40), mh_pid());
            else
                CHECK_EQ(W(&m, 40), cmd[i].w0);
            if (cmd[i].n == 8)
                CHECK_EQ(W(&m, 44), cmd[i].w1);
        }
    }
    uint32_t p = prio_voucher(0x15ff);
    REQ(&m, p, 3, 1, 0, 4096);
    CHECK_EQ(mt_send(NULL, &m, 5403, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5403, 0x1200u), KR_INVALID_VALUE);
    REQ(&m, p, 3, 4, 0, 4096);
    CHECK_EQ(mt_send(NULL, &m, 5403, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5403, 0x1200u), 0);
    REQ(&m, full, 3, 1, 4097, 4096);
    CHECK_EQ(mt_send(NULL, &m, 5403, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5403, 0x1200u), MT_MIG_BAD_ARGUMENTS);
    REQ(&m, full, full, 5120);
    CHECK_EQ(mt_send(NULL, &m, 5404, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5404, 0x1200u), 46);
    REQ(&m, MAC_NAME_HOST, full, 5120);
    CHECK_EQ(mt_send(NULL, &m, 5404, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5404, 0x1200u), 46);
    REQ(&m, MAC_NAME_HOST, 5120);
    CHECK_EQ(mt_send(NULL, &m, 5402, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5402, 0x1200u), KR_INVALID_ARGUMENT);
    REQ(&m, MAC_NAME_TASK, 4, 4096);
    CHECK_EQ(mt_send(NULL, &m, 5401, sizeof m.w), 0u);
    CHECK_EQ(mt_simple(&m, 5401, 0x1200u), KR_INVALID_ARGUMENT);
}

/** @brief Sends an empty message to port with the voucher name v and disposition vt; the mach_msg result. */
static uint64_t send_v(uint32_t port, uint32_t v, uint32_t vt, int32_t id)
{
    uint64_t buf = at(0xe00);
    uint32_t bits = 0x13u | vt << 16;
    uint32_t h[6] = { bits, 24, port, 0, v, (uint32_t)id };
    memcpy(mac_host(buf), h, 24);
    uint64_t a[8] = { buf, 0x400000001ull, bits | (uint64_t)24 << 32, port, v | (uint64_t)(uint32_t)id << 32, 0, 0, 0 };
    return mac_mach_msg2(NULL, a);
}

/** @brief Receives one message on port (with MACH_RCV_VOUCHER when asked); its header into h. */
static uint64_t recv_v(uint32_t port, bool voucher, uint32_t h[6])
{
    uint64_t buf = at(0xe00);
    uint64_t a[8] = { buf, 0x400000102ull | (voucher ? 0x800 : 0), 0, 0, 0, (uint64_t)port << 32, 256, 0 };
    uint64_t kr = mac_mach_msg2(NULL, a);
    memcpy(h, mac_host(buf), 24);
    return kr;
}

TEST(a_voucher_travels_in_a_message_as_on_the_mac)
{
    FRESH();
    uint32_t v = prio_voucher(0x15ff), p = mt_port(), h[6];
    CHECK_EQ(send_v(p, v, 19, 77), 0u);
    CHECK_EQ(mt_urefs(v), 1u);
    CHECK_EQ(recv_v(p, false, h), 0u);
    CHECK_EQ(h[0], 0x1100u);
    CHECK_EQ(h[4], 0u);
    CHECK_EQ(mt_urefs(v), 1u);
    CHECK_EQ(send_v(p, v, 19, 78), 0u);
    CHECK_EQ(recv_v(p, true, h), 0u);
    CHECK_EQ(h[0], 0x111100u);
    CHECK_EQ(h[4], v);
    CHECK_EQ(mt_urefs(v), 2u);
    CHECK_EQ(send_v(p, v, 17, 79), 0u);
    CHECK_EQ(mt_urefs(v), 1u);
    CHECK_EQ(recv_v(p, true, h), 0u);
    CHECK_EQ(h[4], v);
    CHECK_EQ(mt_urefs(v), 2u);
    CHECK_EQ(send_v(p, v, 20, 80), (uint64_t)SEND_INVALID_VOUCHER);
    CHECK_EQ(send_v(p, v, 18, 80), (uint64_t)SEND_INVALID_VOUCHER);
    CHECK_EQ(send_v(p, p, 19, 80), (uint64_t)SEND_INVALID_VOUCHER);
    CHECK_EQ(send_v(p, 0x12345, 19, 80), (uint64_t)SEND_INVALID_VOUCHER);
    CHECK_EQ(mt_urefs(v), 2u);
    CHECK_EQ(send_v(p, v, 0, 81), 0u);
    CHECK_EQ(recv_v(p, true, h), 0u);
    CHECK_EQ(h[0], 0x1100u);
    CHECK_EQ(h[4], v);
    CHECK_EQ(mt_urefs(v), 2u);
    CHECK_EQ(send_v(p, 0, 19, 82), 0u);
    CHECK_EQ(recv_v(p, true, h), 0u);
    CHECK_EQ(h[0], 0x131100u);
    CHECK_EQ(h[4], 0u);
    uint8_t r[16];
    uint32_t bank = 0;
    CHECK_EQ(create(r, rec(r, 3, 610, 0, NULL, 0), &bank), 0u);
    CHECK_EQ(send_v(p, bank, 19, 83), 0u);
    CHECK_EQ(recv_v(p, true, h), 0u);
    CHECK_EQ(h[0], 0x111100u);
    CHECK_EQ(h[4], bank);
    uint8_t out[1024];
    uint32_t n = 0;
    CHECK_EQ(extract(h[4], 3, 1024, out, &n), 0u);
    CHECK(n > 16);
}
