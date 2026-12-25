/**
 * @file test_mig_port.c
 * @brief The mach_port MIG routines (3200 to 3242) sent to the task port with mach_msg2, as libSystem's stubs build
 * them, against what the Mac answers (oracle migport.c, migport2.c, migport3.c, migport4.c and spaceinfo.c on
 * Mac14,3, macOS 26.4.1): reply headers, NDR, return codes, out fields, out-of-line arrays, port descriptors, the
 * server's request checks, the receive-size check and the guard violations that kill.
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "runner.h"

#include <string.h>
#ifndef _WIN32
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

enum {
    REPLY = 0x70b,
    MIG_TYPE_ERROR = -300,
    MIG_BAD_ID = -303,
    MIG_BAD_ARGUMENTS = -304,
    RCV_TOO_LARGE = 0x10004004,
    SEND_INVALID_RIGHT = 0x1000000a,
    SEND_INVALID_MEMORY = 0x1000000c,
    T_SEND = 0x10000,
    T_RECV = 0x20000,
    T_SEND_RECV = 0x30000,
    T_SO = 0x40000,
    T_PSET = 0x80000,
    T_DEAD = 0x100000,
};

/** @brief Records a failure when a != b and goes on, for helpers that return a value. */
#define EXPECT(a, b)                                                                                                   \
    do {                                                                                                               \
        unsigned long long e_a_ = (unsigned long long)(a), e_b_ = (unsigned long long)(b);                             \
        if (e_a_ != e_b_)                                                                                              \
            t_fail(__FILE__, __LINE__, #a " == " #b, e_a_, e_b_, 1);                                                   \
    } while (0)

static uint64_t g_mem;

static uint64_t scratch(void)
{
    static const rl_guest_desc guest = { .name = "macos", .page_size = MAC_PAGE, .address_bits = 47, .tick_hz = 24000000 };
    if (!mac.vm.base && (rl_core_init(&guest, rl_arm64_cpu()) != 0 || rl_vm_init(&mac.vm, MAC_RESERVE_BITS, 0) != 0))
        return 0;
    if (!g_mem && rl_vm_set(&mac.vm, 0x240000000ull, 4 * MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH) == 0)
        g_mem = 0x240000000ull;
    if (!mac.heap_next)
        mac.heap_next = MAC_HEAP_LO;
    return g_mem;
}

/** @brief The message being built and its reply, as a stub's buffer. */
typedef struct msg {
    uint32_t w[64];
    uint32_t len;
    bool complex;
} msg;

static uint32_t W(const msg *m, uint32_t off) { return m->w[off / 4]; }

static void body(msg *m, const uint32_t *v, uint32_t n)
{
    memset(m, 0, sizeof *m);
    m->w[7] = 1;
    memcpy(&m->w[8], v, 4 * n);
    m->len = 32 + 4 * n;
}

#define REQ(m, ...)                                                                                                    \
    do {                                                                                                               \
        uint32_t v_[] = { __VA_ARGS__ };                                                                               \
        body((m), v_, sizeof v_ / 4);                                                                                  \
    } while (0)

static void empty(msg *m)
{
    memset(m, 0, sizeof *m);
    m->len = 24;
}

/** @brief Sends m to the task port as routine id with send and receive, receive room rcv; the mach_msg result. */
static uint64_t send_rcv(msg *m, int32_t id, uint32_t rcv)
{
    uint64_t buf = scratch();
    uint32_t bits = 0x1513u | (m->complex ? 0x80000000u : 0);
    m->w[0] = bits;
    m->w[1] = m->len;
    m->w[2] = MAC_NAME_TASK;
    m->w[3] = REPLY;
    m->w[4] = 0;
    m->w[5] = (uint32_t)id;
    memset(mac_host(buf), 0xee, sizeof m->w);
    memcpy(mac_host(buf), m->w, m->len);
    uint64_t a[8] = { buf, 0x200000003ull, bits | (uint64_t)m->len << 32, MAC_NAME_TASK | (uint64_t)REPLY << 32, (uint64_t)(uint32_t)id << 32,
                      0, rcv, 0 };
    uint64_t kr = mac_mach_msg2(NULL, a);
    memcpy(m->w, mac_host(buf), sizeof m->w);
    return kr;
}

static uint64_t call(msg *m, int32_t id) { return send_rcv(m, id, sizeof m->w); }

/** @brief Checks a simple reply's header, NDR, return code and trailer as the Mac writes them; the return code. */
static int32_t simple(const msg *m, int32_t id, uint32_t size)
{
    EXPECT(W(m, 0), 0x1200u);
    EXPECT(W(m, 4), size);
    EXPECT(W(m, 8), 0u);
    EXPECT(W(m, 12), (uint32_t)REPLY);
    EXPECT(W(m, 16), 0u);
    EXPECT(W(m, 20), (uint32_t)(id + 100));
    EXPECT(W(m, 24), 0u);
    EXPECT(W(m, 28), 1u);
    EXPECT(W(m, size), 0u);
    EXPECT(W(m, size + 4), 8u);
    return (int32_t)W(m, 32);
}

/** @brief A routine with a return code only: sends and returns the code, checking the 36-byte reply. */
static int32_t rc(msg *m, int32_t id)
{
    EXPECT(call(m, id), 0u);
    return simple(m, id, W(m, 32) ? 36 : W(m, 4));
}

static void complex_head(const msg *m, int32_t id, uint32_t size, uint32_t ndesc)
{
    CHECK_EQ(W(m, 0), 0x80001200u);
    CHECK_EQ(W(m, 4), size);
    CHECK_EQ(W(m, 12), (uint32_t)REPLY);
    CHECK_EQ(W(m, 20), (uint32_t)(id + 100));
    CHECK_EQ(W(m, 24), ndesc);
    CHECK_EQ(W(m, size), 0u);
    CHECK_EQ(W(m, size + 4), 8u);
}

static uint64_t addr(const msg *m, uint32_t off) { return (uint64_t)W(m, off) | (uint64_t)W(m, off + 4) << 32; }

static uint32_t type_of(uint32_t name)
{
    uint32_t t = 0;
    return mac_ipc_type(name, &t) == 0 ? t : 0xffffffffu;
}

static uint32_t urefs(uint32_t name)
{
    uint32_t n = 0;
    return mac_ipc_get_refs(name, MAC_RIGHT_SEND, &n) == 0 ? n : 0xffffffffu;
}

static uint32_t recv_port(void)
{
    uint32_t n = 0;
    return mac_ipc_allocate(MAC_RIGHT_RECEIVE, &n) == 0 ? n : 0;
}

static uint32_t send_recv_port(void)
{
    uint32_t n = recv_port();
    mac_ipc_insert_right(n, n, MAC_MSGT_MAKE_SEND);
    return n;
}

static void status(uint32_t name, uint32_t s[10])
{
    uint32_t info[17] = { 0 }, cnt = 10;
    memset(s, 0xee, 40);
    if (mac_ipc_get_attributes(name, 2, info, &cnt) == 0)
        memcpy(s, info, 40);
}

TEST(names_lists_every_right_out_of_line_like_the_mac)
{
    mac_ipc_reset();
    CHECK(scratch() != 0);
    uint32_t r = recv_port(), s = send_recv_port(), ps = 0, d = 0;
    mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps);
    mac_ipc_allocate(MAC_RIGHT_DEAD_NAME, &d);
    msg m;
    empty(&m);
    CHECK_EQ(call(&m, 3200), 0u);
    complex_head(&m, 3200, 76, 2);
    CHECK_EQ(W(&m, 36), 0x01000101u);
    CHECK_EQ(W(&m, 52), 0x01000101u);
    CHECK_EQ(W(&m, 60), 0u);
    CHECK_EQ(W(&m, 64), 1u);
    uint32_t n = W(&m, 68);
    CHECK_EQ(W(&m, 72), n);
    CHECK_EQ(n, 10u);
    CHECK_EQ(W(&m, 40), 4 * n);
    CHECK_EQ(W(&m, 56), 4 * n);
    uint32_t names[16], types[16];
    CHECK(mac_copyin(names, addr(&m, 28), 4 * n));
    CHECK(mac_copyin(types, addr(&m, 44), 4 * n));
    uint32_t want[4][2] = { { r, T_RECV }, { s, T_SEND_RECV }, { ps, T_PSET }, { d, T_DEAD } };
    for (unsigned k = 0; k < 4; k++) {
        bool seen = false;
        for (uint32_t i = 0; i < n; i++)
            seen |= names[i] == want[k][0] && types[i] == want[k][1];
        CHECK(seen);
    }
    CHECK_EQ(names[0], MAC_NAME_THREAD);
    CHECK_EQ(types[0], (uint32_t)T_SEND);
    empty(&m);
    CHECK_EQ(send_rcv(&m, 3200, 40), (uint64_t)RCV_TOO_LARGE);
    CHECK_EQ(W(&m, 0), 0x80001200u);
    CHECK_EQ(W(&m, 4), 24u);
    CHECK_EQ(W(&m, 20), 3300u);
    CHECK_EQ(W(&m, 28), 8u);
}

TEST(type_allocate_destroy_and_refs_answer_as_the_mac)
{
    mac_ipc_reset();
    msg m;
    uint32_t s = send_recv_port(), r = recv_port();
    REQ(&m, s);
    CHECK_EQ(call(&m, 3201), 0u);
    CHECK_EQ(simple(&m, 3201, 40), 0);
    CHECK_EQ(W(&m, 36), (uint32_t)T_SEND_RECV);
    REQ(&m, 0x7ffff03);
    CHECK_EQ(rc(&m, 3201), MAC_KERN_INVALID_NAME);
    REQ(&m, 1, 0x99903);
    CHECK_EQ(rc(&m, 3203), 0);
    CHECK_EQ(type_of(0x99903), (uint32_t)T_RECV);
    REQ(&m, 1, 0x99903);
    CHECK_EQ(rc(&m, 3203), MAC_KERN_NAME_EXISTS);
    REQ(&m, 1, 0);
    CHECK_EQ(rc(&m, 3203), MAC_KERN_INVALID_VALUE);
    REQ(&m, 4, 0x62503);
    CHECK_EQ(rc(&m, 3203), 0);
    CHECK_EQ(type_of(0x62503), 0xffffffffu);
    REQ(&m, 1);
    CHECK_EQ(call(&m, 3204), 0u);
    CHECK_EQ(simple(&m, 3204, 40), 0);
    CHECK_EQ(type_of(W(&m, 36)), (uint32_t)T_RECV);
    REQ(&m, 9);
    CHECK_EQ(rc(&m, 3204), MAC_KERN_INVALID_VALUE);
    REQ(&m, 0x99903);
    CHECK_EQ(rc(&m, 3205), 0);
    CHECK_EQ(type_of(0x99903), 0xffffffffu);
    REQ(&m, r);
    CHECK_EQ(rc(&m, 3206), MAC_KERN_INVALID_RIGHT);
    REQ(&m, s, 0);
    CHECK_EQ(call(&m, 3207), 0u);
    CHECK_EQ(simple(&m, 3207, 40), 0);
    CHECK_EQ(W(&m, 36), 1u);
    REQ(&m, s, 0, 3);
    CHECK_EQ(rc(&m, 3208), 0);
    CHECK_EQ(urefs(s), 4u);
    REQ(&m, 17);
    CHECK_EQ(rc(&m, 3221), 0);
    REQ(&m, s, 0x12303);
    CHECK_EQ(rc(&m, 3202), MIG_BAD_ID);
    REQ(&m, s);
    CHECK_EQ(rc(&m, 3225), MIG_BAD_ID);
}

TEST(the_servers_request_checks_answer_mig_errors)
{
    mac_ipc_reset();
    msg m;
    uint32_t s = send_recv_port();
    REQ(&m, s, 0);
    CHECK_EQ(rc(&m, 3201), MIG_BAD_ARGUMENTS);
    REQ(&m, s, 0, 0);
    m.complex = true;
    CHECK_EQ(rc(&m, 3201), MIG_BAD_ARGUMENTS);
    REQ(&m, s, 1, 2, 9);
    CHECK_EQ(rc(&m, 3218), MIG_BAD_ARGUMENTS);
    REQ(&m, s, 1, 18, 9);
    CHECK_EQ(rc(&m, 3218), MIG_BAD_ARGUMENTS);
    REQ(&m, 0, 0, 0);
    CHECK_EQ(rc(&m, 3233), MIG_BAD_ARGUMENTS);
    REQ(&m, s, 0);
    CHECK_EQ(rc(&m, 3213), MIG_BAD_ARGUMENTS);
    REQ(&m, s);
    CHECK_EQ(send_rcv(&m, 3201, 32), (uint64_t)RCV_TOO_LARGE);
    CHECK_EQ(W(&m, 0), 0x1200u);
    CHECK_EQ(W(&m, 4), 24u);
    CHECK_EQ(W(&m, 24), 0u);
    CHECK_EQ(W(&m, 28), 8u);
    REQ(&m, s);
    CHECK_EQ(send_rcv(&m, 3201, 43), (uint64_t)RCV_TOO_LARGE);
    REQ(&m, s);
    CHECK_EQ(send_rcv(&m, 3201, 48), 0u);
}

TEST(peek_reports_the_queued_message_and_its_trailer)
{
    mac_ipc_reset();
    msg m;
    uint32_t q = recv_port(), so = 0;
    REQ(&m, q, 0, 0, 68);
    CHECK_EQ(rc(&m, 3209), MAC_KERN_FAILURE);
    REQ(&m, q, 0, 0, 0);
    CHECK_EQ(rc(&m, 3209), MAC_KERN_INVALID_VALUE);
    CHECK_EQ(mac_ipc_insert_right(0x45603, q, MAC_MSGT_MAKE_SEND_ONCE), 0);
    so = 0x45603;
    CHECK_EQ(mac_ipc_deallocate(so), 0);
    REQ(&m, q, 0, 0, 68);
    CHECK_EQ(call(&m, 3209), 0u);
    CHECK_EQ(simple(&m, 3209, 60), 0);
    uint32_t one[6] = { 0, 0x20, 71, 8, 0, 8 };
    CHECK_EQ(memcmp(&m.w[9], one, sizeof one), 0);
    REQ(&m, q, 2u << 24, 0, 68);
    CHECK_EQ(call(&m, 3209), 0u);
    CHECK_EQ(simple(&m, 3209, 72), 0);
    uint32_t sender[9] = { 0, 0x20, 71, 20, 0, 8, 0, 0, 1 };
    CHECK_EQ(memcmp(&m.w[9], sender, sizeof sender), 0);
    REQ(&m, q, 3u << 24, 0, 68);
    CHECK_EQ(call(&m, 3209), 0u);
    CHECK_EQ(simple(&m, 3209, 104), 0);
    CHECK_EQ(W(&m, 48), 52u);
    REQ(&m, q, 4u << 24, 0, 68);
    CHECK_EQ(rc(&m, 3209), MAC_KERN_INVALID_VALUE);
    REQ(&m, q, 1u << 24, 0, 2);
    CHECK_EQ(rc(&m, 3209), MAC_KERN_INVALID_VALUE);
    REQ(&m, q, 0, 5, 68);
    CHECK_EQ(rc(&m, 3209), MAC_KERN_FAILURE);
    REQ(&m, q, 9);
    CHECK_EQ(rc(&m, 3216), 0);
    REQ(&m, q, 1u << 24, 0, 100);
    CHECK_EQ(call(&m, 3209), 0u);
    CHECK_EQ(simple(&m, 3209, 64), 0);
    uint32_t seq[7] = { 9, 0x20, 71, 12, 0, 8, 9 };
    CHECK_EQ(memcmp(&m.w[9], seq, sizeof seq), 0);
    REQ(&m, q, 0, 10, 68);
    CHECK_EQ(rc(&m, 3209), MAC_KERN_FAILURE);
    REQ(&m, 0, 0, 0, 68);
    CHECK_EQ(rc(&m, 3209), MAC_KERN_INVALID_RIGHT);
    uint32_t ps = 0;
    mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps);
    REQ(&m, ps, 0, 0, 68);
    CHECK_EQ(rc(&m, 3209), MAC_KERN_INVALID_RIGHT);
}

TEST(port_sets_list_and_move_their_members)
{
    mac_ipc_reset();
    msg m;
    uint32_t r = recv_port(), s = send_recv_port(), ps = 0, ps2 = 0;
    mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps);
    mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps2);
    REQ(&m, s, ps);
    CHECK_EQ(rc(&m, 3226), 0);
    REQ(&m, s, ps);
    CHECK_EQ(rc(&m, 3226), MAC_KERN_ALREADY_IN_SET);
    REQ(&m, r, ps);
    CHECK_EQ(rc(&m, 3226), 0);
    REQ(&m, ps);
    CHECK_EQ(call(&m, 3211), 0u);
    complex_head(&m, 3211, 56, 1);
    CHECK_EQ(W(&m, 36), 0x01000101u);
    CHECK_EQ(W(&m, 40), 8u);
    CHECK_EQ(W(&m, 52), 2u);
    uint32_t mem[2];
    CHECK(mac_copyin(mem, addr(&m, 28), 8));
    CHECK_EQ(mem[0], r < s ? r : s);
    CHECK_EQ(mem[1], r < s ? s : r);
    REQ(&m, ps2);
    CHECK_EQ(call(&m, 3211), 0u);
    complex_head(&m, 3211, 56, 1);
    CHECK_EQ(addr(&m, 28), 0u);
    CHECK_EQ(W(&m, 40), 0u);
    CHECK_EQ(W(&m, 52), 0u);
    REQ(&m, r);
    CHECK_EQ(rc(&m, 3211), MAC_KERN_INVALID_RIGHT);
    REQ(&m, 0);
    CHECK_EQ(rc(&m, 3211), MAC_KERN_INVALID_RIGHT);
    REQ(&m, 0x7ffff03);
    CHECK_EQ(rc(&m, 3211), MAC_KERN_INVALID_NAME);
    REQ(&m, r, ps2);
    CHECK_EQ(rc(&m, 3212), 0);
    REQ(&m, r, ps);
    CHECK_EQ(rc(&m, 3227), MAC_KERN_NOT_IN_SET);
    REQ(&m, r, 0);
    CHECK_EQ(rc(&m, 3212), 0);
    REQ(&m, r, 0);
    CHECK_EQ(rc(&m, 3212), MAC_KERN_NOT_IN_SET);
    REQ(&m, s, ps);
    CHECK_EQ(rc(&m, 3227), 0);
}

static void port_desc(msg *m, uint32_t name, uint32_t disp, uint32_t after)
{
    memset(m, 0, sizeof *m);
    m->complex = true;
    m->w[6] = 1;
    m->w[7] = name;
    m->w[9] = disp << 16;
    m->w[10] = 0;
    m->w[11] = 1;
    m->w[12] = after;
    m->len = 52;
}

TEST(insert_right_takes_the_descriptors_right_into_the_name)
{
    mac_ipc_reset();
    msg m;
    uint32_t r = recv_port(), d = 0;
    mac_ipc_allocate(MAC_RIGHT_DEAD_NAME, &d);
    port_desc(&m, r, MAC_MSGT_MAKE_SEND, r);
    CHECK_EQ(rc(&m, 3214), 0);
    CHECK_EQ(type_of(r), (uint32_t)T_SEND_RECV);
    port_desc(&m, r, MAC_MSGT_MAKE_SEND, r + 0x1000);
    CHECK_EQ(rc(&m, 3214), MAC_KERN_RIGHT_EXISTS);
    port_desc(&m, r, MAC_MSGT_MAKE_SEND_ONCE, 0x45603);
    CHECK_EQ(rc(&m, 3214), 0);
    CHECK_EQ(type_of(0x45603), (uint32_t)T_SO);
    port_desc(&m, 0, MAC_MSGT_COPY_SEND, 0x47703);
    CHECK_EQ(rc(&m, 3214), MAC_KERN_INVALID_CAPABILITY);
    port_desc(&m, d, MAC_MSGT_COPY_SEND, 0x47703);
    CHECK_EQ(rc(&m, 3214), MAC_KERN_INVALID_CAPABILITY);
    port_desc(&m, 0x7ffff03, MAC_MSGT_COPY_SEND, 0x47703);
    CHECK_EQ(call(&m, 3214), (uint64_t)SEND_INVALID_RIGHT);
    port_desc(&m, r, 25, 0x47703);
    CHECK_EQ(call(&m, 3214), (uint64_t)SEND_INVALID_RIGHT);
    port_desc(&m, r, MAC_MSGT_COPY_SEND, 0);
    CHECK_EQ(rc(&m, 3214), MAC_KERN_INVALID_VALUE);
    CHECK_EQ(urefs(r), 1u);
    port_desc(&m, r, MAC_MSGT_COPY_SEND, r);
    m.len = 48;
    CHECK_EQ(rc(&m, 3214), MIG_BAD_ARGUMENTS);
    CHECK_EQ(urefs(r), 1u);
}

TEST(extract_right_hands_back_a_port_descriptor)
{
    mac_ipc_reset();
    msg m;
    uint32_t s = send_recv_port(), r = recv_port();
    REQ(&m, s, MAC_MSGT_COPY_SEND);
    CHECK_EQ(call(&m, 3215), 0u);
    complex_head(&m, 3215, 40, 1);
    CHECK_EQ(W(&m, 28), s);
    CHECK_EQ(W(&m, 36), 0x00110000u);
    CHECK_EQ(urefs(s), 2u);
    REQ(&m, s, MAC_MSGT_MAKE_SEND_ONCE);
    CHECK_EQ(call(&m, 3215), 0u);
    CHECK_EQ(W(&m, 36), 0x00120000u);
    uint32_t so = W(&m, 28);
    CHECK(so != s);
    CHECK_EQ(type_of(so), (uint32_t)T_SO);
    REQ(&m, s, MAC_MSGT_MOVE_SEND);
    CHECK_EQ(call(&m, 3215), 0u);
    CHECK_EQ(W(&m, 28), s);
    CHECK_EQ(W(&m, 36), 0x00110000u);
    CHECK_EQ(urefs(s), 2u);
    REQ(&m, r, MAC_MSGT_MAKE_SEND);
    CHECK_EQ(call(&m, 3215), 0u);
    CHECK_EQ(W(&m, 28), r);
    CHECK_EQ(type_of(r), (uint32_t)T_SEND_RECV);
    uint32_t q = recv_port();
    REQ(&m, q, MAC_MSGT_MOVE_RECEIVE);
    CHECK_EQ(call(&m, 3215), 0u);
    CHECK_EQ(W(&m, 36), 0x00100000u);
    uint32_t nq = W(&m, 28);
    CHECK_EQ(nq >> 8, q >> 8);
    CHECK_EQ(nq, q + 4);
    CHECK_EQ(type_of(q), 0xffffffffu);
    CHECK_EQ(type_of(nq), (uint32_t)T_RECV);
    CHECK_EQ(mac_ipc_mod_refs(MAC_NAME_TASK, MAC_RIGHT_SEND, 2), 0);
    REQ(&m, MAC_NAME_TASK, MAC_MSGT_MOVE_SEND);
    CHECK_EQ(call(&m, 3215), 0u);
    CHECK_EQ(W(&m, 28), MAC_NAME_TASK);
    CHECK_EQ(urefs(MAC_NAME_TASK), 3u);
    REQ(&m, s, 22);
    CHECK_EQ(rc(&m, 3215), MAC_KERN_INVALID_VALUE);
    REQ(&m, 0, MAC_MSGT_COPY_SEND);
    CHECK_EQ(rc(&m, 3215), MAC_KERN_INVALID_RIGHT);
    REQ(&m, 0x7ffff03, MAC_MSGT_COPY_SEND);
    CHECK_EQ(rc(&m, 3215), MAC_KERN_INVALID_NAME);
    uint32_t r2 = recv_port();
    REQ(&m, r2, MAC_MSGT_COPY_SEND);
    CHECK_EQ(rc(&m, 3215), MAC_KERN_INVALID_RIGHT);
    REQ(&m, s, MAC_MSGT_COPY_SEND);
    CHECK_EQ(send_rcv(&m, 3215, 40), (uint64_t)RCV_TOO_LARGE);
    CHECK_EQ(urefs(s), 2u);
    mac_ipc_mod_refs(s, MAC_RIGHT_SEND, -1);
    REQ(&m, s, MAC_MSGT_MOVE_SEND);
    CHECK_EQ(send_rcv(&m, 3215, 40), (uint64_t)RCV_TOO_LARGE);
    CHECK_EQ(type_of(s), (uint32_t)T_RECV);
}

TEST(attributes_get_set_and_assert_as_the_mac)
{
    mac_ipc_reset();
    msg m;
    uint32_t s = send_recv_port();
    REQ(&m, s, 2, 17);
    CHECK_EQ(call(&m, 3217), 0u);
    CHECK_EQ(simple(&m, 3217, 80), 0);
    uint32_t want[11] = { 10, 0, 0, 1, 5, 0, 0, 1, 0, 0, 0 };
    CHECK_EQ(memcmp(&m.w[9], want, sizeof want), 0);
    REQ(&m, s, 1, 1, 9);
    CHECK_EQ(rc(&m, 3218), 0);
    REQ(&m, s, 1, 30);
    CHECK_EQ(call(&m, 3217), 0u);
    CHECK_EQ(simple(&m, 3217, 44), 0);
    CHECK_EQ(W(&m, 36), 1u);
    CHECK_EQ(W(&m, 40), 9u);
    REQ(&m, s, 1, 1, 2000);
    CHECK_EQ(rc(&m, 3218), MAC_KERN_INVALID_VALUE);
    REQ(&m, s, 1, 0);
    CHECK_EQ(rc(&m, 3218), MAC_KERN_FAILURE);
    REQ(&m, 0, 1, 1, 9);
    CHECK_EQ(rc(&m, 3218), MAC_KERN_INVALID_RIGHT);
    REQ(&m, s, 3, 1, 4);
    CHECK_EQ(rc(&m, 3218), 0);
    REQ(&m, s, 9, 1, 1);
    CHECK_EQ(rc(&m, 3218), MAC_KERN_INVALID_CAPABILITY);
    REQ(&m, s, 6, 0);
    CHECK_EQ(rc(&m, 3218), 0);
    uint32_t sv[10];
    status(s, sv);
    CHECK_EQ(sv[9], 8u);
    REQ(&m, s, 4, 0);
    CHECK_EQ(rc(&m, 3218), 0);
    status(s, sv);
    CHECK_EQ(sv[9], 9u);
    REQ(&m, s, 99, 0);
    CHECK_EQ(rc(&m, 3218), MAC_KERN_INVALID_ARGUMENT);
    uint32_t sr = mac_ipc_special_reply_port();
    REQ(&m, sr, 4, 0);
    CHECK_EQ(rc(&m, 3218), MAC_KERN_INVALID_ARGUMENT);
    REQ(&m, sr, 5, 0);
    CHECK_EQ(rc(&m, 3218), MAC_KERN_INVALID_ARGUMENT);
    REQ(&m, s, 2, 9);
    CHECK_EQ(rc(&m, 3217), MAC_KERN_FAILURE);
    REQ(&m, 0, 1, 1);
    CHECK_EQ(call(&m, 3217), 0u);
    CHECK_EQ(simple(&m, 3217, 40), 0);
    CHECK_EQ(W(&m, 36), 0u);
    REQ(&m, 0, 3, 4);
    CHECK_EQ(call(&m, 3217), 0u);
    CHECK_EQ(simple(&m, 3217, 56), 0);
    CHECK_EQ(W(&m, 36), 4u);
    REQ(&m, s, 7, 17);
    CHECK_EQ(call(&m, 3217), 0u);
    CHECK_EQ(simple(&m, 3217, 108), 0);
    CHECK_EQ(W(&m, 36), 17u);
    REQ(&m, s, 99, 17);
    CHECK_EQ(rc(&m, 3217), MAC_KERN_INVALID_ARGUMENT);
    REQ(&m, s, 1, 1, 5);
    CHECK_EQ(rc(&m, 3242), MAC_KERN_INVALID_ARGUMENT);
    REQ(&m, s, 8, 1, 0x55);
    CHECK_EQ(rc(&m, 3242), MAC_KERN_FAILURE);
    REQ(&m, 0, 8, 2, 0x55, 0);
    CHECK_EQ(rc(&m, 3242), MAC_KERN_INVALID_RIGHT);
    uint32_t q = recv_port();
    CHECK_EQ(mac_ipc_guard(q, 0x55, 1), 0);
    REQ(&m, q, 8, 2, 0x55, 0);
    CHECK_EQ(rc(&m, 3242), 0);
}

TEST(context_and_guards_follow_xnu)
{
    mac_ipc_reset();
    msg m;
    uint32_t s = send_recv_port(), r = recv_port(), ps = 0;
    mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps);
    REQ(&m, s);
    CHECK_EQ(call(&m, 3228), 0u);
    CHECK_EQ(simple(&m, 3228, 44), 0);
    CHECK_EQ(addr(&m, 36), 0u);
    REQ(&m, s, 0x1234, 5);
    CHECK_EQ(rc(&m, 3229), 0);
    REQ(&m, s);
    CHECK_EQ(call(&m, 3228), 0u);
    CHECK_EQ(addr(&m, 36), 0x500001234ull);
    REQ(&m, 0);
    CHECK_EQ(rc(&m, 3228), MAC_KERN_INVALID_RIGHT);
    REQ(&m, ps);
    CHECK_EQ(rc(&m, 3228), MAC_KERN_INVALID_RIGHT);
    REQ(&m, s, 0xffffffffu, 0x1234, 5);
    CHECK_EQ(rc(&m, 3232), 0);
    CHECK_EQ(type_of(s), 0xffffffffu);
    REQ(&m, r, 0x77, 0, 1);
    CHECK_EQ(rc(&m, 3233), 0);
    uint32_t sv[10];
    status(r, sv);
    CHECK_EQ(sv[9], 6u);
    REQ(&m, r);
    CHECK_EQ(call(&m, 3228), 0u);
    CHECK_EQ(addr(&m, 36), 0u);
    REQ(&m, r, 0x77, 0);
    CHECK_EQ(rc(&m, 3234), 0);
    REQ(&m, r, 0x88, 0, 2, 0);
    CHECK_EQ(rc(&m, 3237), 0);
    status(r, sv);
    CHECK_EQ(sv[9], 0x42u);
    REQ(&m, r, 0x99, 0, 0);
    CHECK_EQ(rc(&m, 3233), MAC_KERN_INVALID_ARGUMENT);
    REQ(&m, r, 0x88, 0, 0x89, 0);
    CHECK_EQ(rc(&m, 3238), 0);
    REQ(&m, r);
    CHECK_EQ(call(&m, 3228), 0u);
    CHECK_EQ(addr(&m, 36), 0x89u);
    REQ(&m, r, 1, 0);
    CHECK_EQ(rc(&m, 3229), 0);
    REQ(&m, 0, 1, 0, 2, 0);
    CHECK_EQ(rc(&m, 3238), MAC_KERN_INVALID_NAME);
    REQ(&m, 0, 0, 0, 0);
    CHECK_EQ(rc(&m, 3233), MAC_KERN_INVALID_NAME);
    REQ(&m, ps, 0, 0, 0);
    CHECK_EQ(rc(&m, 3233), MAC_KERN_INVALID_RIGHT);
}

#ifndef _WIN32
static void kill_case(uint32_t id, uint32_t a, uint32_t b, uint32_t c, uint32_t d, bool strict, bool guarded)
{
    pid_t p = fork();
    if (p == 0) {
        mac_ipc_reset();
        uint32_t q = recv_port();
        if (guarded)
            mac_ipc_guard(q, 0x55, strict);
        msg m;
        REQ(&m, q, a, b, c, d);
        if (id == 3229)
            m.len = 44;
        call(&m, (int32_t)id);
        _exit(0);
    }
    int st = 0;
    waitpid(p, &st, 0);
    CHECK(WIFSIGNALED(st));
    CHECK_EQ(WTERMSIG(st), SIGKILL);
}

TEST(guard_violations_through_mig_kill_like_the_mac)
{
    kill_case(3238, 1, 0, 2, 0, false, false);
    kill_case(3238, 0x56, 0, 2, 0, false, true);
    kill_case(3238, 0x55, 0, 2, 0, true, true);
    kill_case(3229, 9, 0, 0, 0, true, true);
    kill_case(3242, 8, 2, 0x55, 0, false, false);
    kill_case(3242, 8, 2, 0x55, 0, false, true);
    kill_case(3242, 8, 2, 0x56, 0, true, true);
}
#endif

TEST(allocate_qos_and_full_check_their_options)
{
    mac_ipc_reset();
    msg m;
    REQ(&m, 1, 0, 0);
    CHECK_EQ(call(&m, 3219), 0u);
    CHECK_EQ(simple(&m, 3219, 48), 0);
    CHECK_EQ(type_of(W(&m, 44)), (uint32_t)T_RECV);
    REQ(&m, 1, 1, 0);
    CHECK_EQ(rc(&m, 3219), MAC_KERN_INVALID_ARGUMENT);
    REQ(&m, 1, 2, 0);
    CHECK_EQ(call(&m, 3219), 0u);
    CHECK_EQ(W(&m, 36), 0u);
    REQ(&m, 3, 2, 0);
    CHECK_EQ(rc(&m, 3219), MAC_KERN_INVALID_VALUE);
    REQ(&m, 1, 2, 0xffffffc0u);
    CHECK_EQ(rc(&m, 3219), MAC_KERN_RESOURCE_SHORTAGE);
    REQ(&m, 4, 0, 0);
    CHECK_EQ(call(&m, 3219), 0u);
    CHECK_EQ(type_of(W(&m, 44)), (uint32_t)T_DEAD);
    uint32_t s = send_recv_port();
    uint32_t full[10] = { 1, 0, 0, (uint32_t)MAC_MSGT_COPY_SEND << 16, 0, 1, 1, 0, 0, 0 };
    memset(&m, 0, sizeof m);
    m.complex = true;
    memcpy(&m.w[6], full, sizeof full);
    m.len = 64;
    CHECK_EQ(call(&m, 3220), 0u);
    CHECK_EQ(simple(&m, 3220, 48), 0);
    CHECK_EQ(type_of(W(&m, 44)), (uint32_t)T_RECV);
    full[1] = s;
    memset(&m, 0, sizeof m);
    m.complex = true;
    memcpy(&m.w[6], full, sizeof full);
    m.len = 64;
    CHECK_EQ(rc(&m, 3220), MAC_KERN_INVALID_VALUE);
    CHECK_EQ(urefs(s), 1u);
    full[1] = 0;
    full[3] = (uint32_t)MAC_MSGT_MAKE_SEND_ONCE << 16;
    memset(&m, 0, sizeof m);
    m.complex = true;
    memcpy(&m.w[6], full, sizeof full);
    m.len = 64;
    CHECK_EQ(rc(&m, 3220), MIG_TYPE_ERROR);
    uint32_t named[10] = { 1, 0, 0, (uint32_t)MAC_MSGT_COPY_SEND << 16, 0, 1, 3, 1, 0, 0x64503 };
    memset(&m, 0, sizeof m);
    m.complex = true;
    memcpy(&m.w[6], named, sizeof named);
    m.len = 64;
    CHECK_EQ(call(&m, 3220), 0u);
    CHECK_EQ(simple(&m, 3220, 48), 0);
    CHECK_EQ(W(&m, 36), 1u);
    CHECK_EQ(W(&m, 44), 0x64503u);
    CHECK_EQ(type_of(0x64503), (uint32_t)T_PSET);
    named[6] = 1;
    named[9] = 0;
    memset(&m, 0, sizeof m);
    m.complex = true;
    memcpy(&m.w[6], named, sizeof named);
    m.len = 64;
    CHECK_EQ(rc(&m, 3220), MAC_KERN_INVALID_VALUE);
    uint32_t pre[10] = { 1, 0, 0, (uint32_t)MAC_MSGT_COPY_SEND << 16, 0, 1, 1, 2, 100, 0 };
    memset(&m, 0, sizeof m);
    m.complex = true;
    memcpy(&m.w[6], pre, sizeof pre);
    m.len = 64;
    CHECK_EQ(call(&m, 3220), 0u);
    CHECK_EQ(W(&m, 36), 0u);
    CHECK_EQ(W(&m, 40), 100u);
}

TEST(construct_reads_its_options_as_the_macs_kernel_does)
{
    mac_ipc_reset();
    uint64_t buf = scratch();
    CHECK(buf != 0);
    uint32_t opts[6] = { 0x10 | 0x01 | 0x20, 3, 0, 0, 0, 0 };
    memcpy(mac_host(buf + 0x2000), opts, sizeof opts);
    msg m;
    memset(&m, 0, sizeof m);
    m.complex = true;
    uint32_t co[9] = { 1, (uint32_t)(buf + 0x2000), (uint32_t)((buf + 0x2000) >> 32), 0x01000000u, 24, 0, 1, 0x42, 0 };
    memcpy(&m.w[6], co, sizeof co);
    m.len = 60;
    CHECK_EQ(call(&m, 3231), 0u);
    CHECK_EQ(simple(&m, 3231, 40), 0);
    uint32_t n = W(&m, 36), sv[10];
    CHECK_EQ(type_of(n), (uint32_t)T_RECV);
    status(n, sv);
    CHECK_EQ(sv[3], 0u);
    CHECK_EQ(sv[9], 0u);
    uint64_t ctx = 0;
    CHECK_EQ(mac_ipc_get_context(n, &ctx), 0);
    CHECK_EQ(ctx, 0x42u);
    co[4] = 8;
    memset(&m, 0, sizeof m);
    m.complex = true;
    memcpy(&m.w[6], co, sizeof co);
    m.len = 60;
    CHECK_EQ(rc(&m, 3231), MIG_TYPE_ERROR);
    co[1] = 8;
    co[2] = 0;
    co[4] = 24;
    memset(&m, 0, sizeof m);
    m.complex = true;
    memcpy(&m.w[6], co, sizeof co);
    m.len = 60;
    CHECK_EQ(call(&m, 3231), (uint64_t)SEND_INVALID_MEMORY);
    co[3] = 0;
    memset(&m, 0, sizeof m);
    m.complex = true;
    memcpy(&m.w[6], co, sizeof co);
    m.len = 60;
    CHECK_EQ(call(&m, 3231), (uint64_t)SEND_INVALID_RIGHT);
}

TEST(space_info_and_debug_routines_describe_the_space)
{
    mac_ipc_reset();
    msg m;
    uint32_t r = recv_port(), s = send_recv_port(), d = 0;
    mac_ipc_allocate(MAC_RIGHT_DEAD_NAME, &d);
    mac_ipc_mod_refs(s, MAC_RIGHT_SEND, 2);
    empty(&m);
    CHECK_EQ(call(&m, 3235), 0u);
    CHECK_EQ(simple(&m, 3235, 60), 0);
    CHECK_EQ(W(&m, 36), 0xffu);
    uint32_t size = W(&m, 40);
    CHECK_EQ(W(&m, 44), 0u);
    CHECK_EQ(W(&m, 48), 9u);
    empty(&m);
    CHECK_EQ(call(&m, 3223), 0u);
    complex_head(&m, 3223, 100, 2);
    CHECK_EQ(W(&m, 36), 0x01000101u);
    CHECK_EQ(W(&m, 40), 28 * size);
    CHECK_EQ(addr(&m, 44), 0u);
    CHECK_EQ(W(&m, 52), 0x01000101u);
    CHECK_EQ(W(&m, 56), 0u);
    CHECK_EQ(W(&m, 68), 0xffu);
    CHECK_EQ(W(&m, 72), size);
    CHECK_EQ(W(&m, 92), size);
    CHECK_EQ(W(&m, 96), 0u);
    uint32_t row[7];
    CHECK(mac_copyin(row, addr(&m, 28), sizeof row));
    CHECK_EQ(row[0], 0xffu);
    CHECK_EQ(row[2], 0u);
    CHECK(mac_copyin(row, addr(&m, 28) + 28 * (s >> 8), sizeof row));
    CHECK_EQ(row[0], s);
    CHECK_EQ(row[2], (uint32_t)T_SEND_RECV);
    CHECK_EQ(row[3], 3u);
    CHECK(row[4] != 0);
    CHECK(mac_copyin(row, addr(&m, 28) + 28 * (d >> 8), sizeof row));
    CHECK_EQ(row[2], (uint32_t)T_DEAD);
    CHECK_EQ(row[3], 1u);
    CHECK_EQ(row[4], 0u);
    REQ(&m, s);
    CHECK_EQ(call(&m, 3222), 0u);
    CHECK_EQ(simple(&m, 3222, 40), 0);
    CHECK_EQ(W(&m, 36), 1u);
    REQ(&m, r);
    CHECK_EQ(call(&m, 3222), 0u);
    CHECK_EQ(W(&m, 36), 0u);
    REQ(&m, 0);
    CHECK_EQ(rc(&m, 3222), MAC_KERN_INVALID_NAME);
    REQ(&m, s);
    CHECK_EQ(call(&m, 3224), 0u);
    CHECK_EQ(simple(&m, 3224, 44), 0);
    REQ(&m, d);
    CHECK_EQ(rc(&m, 3224), MAC_KERN_INVALID_NAME);
    REQ(&m, s, 7);
    CHECK_EQ(rc(&m, 3210), 0);
    uint32_t sv[10];
    status(s, sv);
    CHECK_EQ(sv[2], 7u);
    REQ(&m, 0, 7);
    CHECK_EQ(rc(&m, 3210), MAC_KERN_INVALID_RIGHT);
    REQ(&m, d, 7);
    CHECK_EQ(rc(&m, 3210), MAC_KERN_INVALID_NAME);
    REQ(&m, s, 5);
    CHECK_EQ(rc(&m, 3216), 0);
    status(s, sv);
    CHECK_EQ(sv[1], 5u);
    REQ(&m, r);
    CHECK_EQ(rc(&m, 3236), 46);
    REQ(&m, r, s);
    CHECK_EQ(rc(&m, 3240), MAC_KERN_INVALID_CAPABILITY);
    REQ(&m, 0, s);
    CHECK_EQ(rc(&m, 3240), MAC_KERN_INVALID_NAME);
    REQ(&m, r, d);
    CHECK_EQ(rc(&m, 3240), MAC_KERN_INVALID_NAME);
    REQ(&m, r);
    CHECK_EQ(rc(&m, 3241), MAC_KERN_INVALID_CAPABILITY);
    REQ(&m, 0);
    CHECK_EQ(rc(&m, 3241), MAC_KERN_INVALID_RIGHT);
    REQ(&m, MAC_NAME_BOOTSTRAP);
    CHECK_EQ(rc(&m, 3241), MAC_KERN_INVALID_RIGHT);
}

TEST(kobject_names_the_kernel_object_type)
{
    mac_ipc_reset();
    msg m;
    uint32_t r = recv_port(), d = 0, ps = 0, so = 0x45603;
    mac_ipc_allocate(MAC_RIGHT_DEAD_NAME, &d);
    mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps);
    mac_ipc_insert_right(so, r, MAC_MSGT_MAKE_SEND_ONCE);
    uint32_t sem = mac_sem_create(0);
    struct {
        uint32_t name, type;
    } ok[] = { { MAC_NAME_TASK, 2 },           { MAC_NAME_THREAD, 1 }, { MAC_NAME_HOST, 3 },      { MAC_NAME_SYSTEM_CLOCK, 25 },
               { sem, 23 },                    { r, 0xffffffffu },     { MAC_NAME_BOOTSTRAP, 0xffffffffu } };
    for (unsigned i = 0; i < sizeof ok / sizeof *ok; i++) {
        REQ(&m, ok[i].name);
        CHECK_EQ(call(&m, 3230), 0u);
        CHECK_EQ(simple(&m, 3230, 48), 0);
        uint32_t want[3] = { ok[i].type, 0, 0 };
        CHECK_EQ(memcmp(&m.w[9], want, sizeof want), 0);
    }
    REQ(&m, so);
    CHECK_EQ(rc(&m, 3230), MAC_KERN_INVALID_RIGHT);
    REQ(&m, ps);
    CHECK_EQ(rc(&m, 3230), MAC_KERN_INVALID_RIGHT);
    REQ(&m, d);
    CHECK_EQ(rc(&m, 3230), MAC_KERN_INVALID_NAME);
    REQ(&m, 0);
    CHECK_EQ(rc(&m, 3230), MAC_KERN_INVALID_NAME);
    REQ(&m, MAC_NAME_TASK);
    CHECK_EQ(call(&m, 3239), 0u);
    CHECK_EQ(simple(&m, 3239, 60), 0);
    uint32_t desc[6] = { 2, 0, 0, 0, 1, 0 };
    CHECK_EQ(memcmp(&m.w[9], desc, sizeof desc), 0);
    REQ(&m, d);
    CHECK_EQ(rc(&m, 3239), MAC_KERN_INVALID_NAME);
}
