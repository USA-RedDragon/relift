/**
 * @file test_mach_msg.c
 * @brief mach_msg between the task's own ports (traps 31, 32 and 47) and the notification requests (routine 3213 and
 * trap 77), against what the Mac answers (oracle msg1.c and notify1.c on Mac14,3, macOS 26.4.1): received headers
 * with the rights swapped, descriptors in the user layout, out-of-line memory and port arrays, trailers, queue limits,
 * timeouts, too-large messages, port sets, every error, blocking receives woken from another thread, and each
 * notification kind. Port names are the layer's own (the Mac's generations are random), so the checks compare which
 * right a name denotes rather than its value.
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mhost.h"
#include "runner.h"

#include <string.h>
#ifndef _WIN32
#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

enum {
    SEND = 1,
    RCV = 2,
    RCV_LARGE = 4,
    RCV_LARGE_IDENTITY = 8,
    SEND_TIMEOUT = 0x10,
    RCV_TIMEOUT = 0x100,
    RCV_GUARDED_DESC = 0x1000,
    MQ = 0x400000000ull >> 32,
    COPY_SEND = 19,
    MOVE_SEND = 17,
    MOVE_RECEIVE = 16,
    MOVE_SEND_ONCE = 18,
    MAKE_SEND = 20,
    MAKE_SEND_ONCE = 21,
    COMPLEX = (int32_t)0x80000000,
    T_SEND = 0x10000,
    T_RECV = 0x20000,
    T_SEND_RECV = 0x30000,
    T_SO = 0x40000,
    T_DEAD = 0x100000,
    SEND_INVALID_DATA = 0x10000002,
    SEND_INVALID_DEST = 0x10000003,
    SEND_TIMED_OUT = 0x10000004,
    SEND_INVALID_VOUCHER = 0x10000005,
    SEND_MSG_TOO_SMALL = 0x10000008,
    SEND_INVALID_REPLY = 0x10000009,
    SEND_INVALID_RIGHT = 0x1000000a,
    SEND_INVALID_MEMORY = 0x1000000c,
    SEND_TOO_LARGE = 0x1000000e,
    SEND_INVALID_TYPE = 0x1000000f,
    SEND_INVALID_HEADER = 0x10000010,
    RCV_INVALID_NAME = 0x10004002,
    RCV_TIMED_OUT = 0x10004003,
    RCV_TOO_LARGE = 0x10004004,
    RCV_PORT_CHANGED = 0x10004006,
    RCV_INVALID_DATA = 0x10004008,
    MIG_TYPE_ERROR = -300,
    REPLY = 0x70b,
};

#define OPT_MQ 0x400000000ull

/** @brief Records a failure when a != b and goes on, for helpers that return a value. */
#define EXPECT(a, b)                                                                                                   \
    do {                                                                                                               \
        unsigned long long e_a_ = (unsigned long long)(a), e_b_ = (unsigned long long)(b);                             \
        if (e_a_ != e_b_)                                                                                              \
            t_fail(__FILE__, __LINE__, #a " == " #b, e_a_, e_b_, 1);                                                   \
    } while (0)
#define DEAD 0xffffffffu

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

static uint32_t rd(const uint8_t *b, uint32_t off)
{
    uint32_t v;
    memcpy(&v, b + off, 4);
    return v;
}

static uint64_t rd64(const uint8_t *b, uint32_t off)
{
    uint64_t v;
    memcpy(&v, b + off, 8);
    return v;
}

static void wr(uint8_t *b, uint32_t off, uint32_t v) { memcpy(b + off, &v, 4); }

static void wr64(uint8_t *b, uint32_t off, uint64_t v) { memcpy(b + off, &v, 8); }

/** @brief A message buffer: header fields, then a byte pattern (the byte at i reads i) for the body. */
static void hdr(uint8_t *b, uint32_t bits, uint32_t size, uint32_t remote, uint32_t local, int32_t id)
{
    for (uint32_t i = 0; i < 512; i++)
        b[i] = (uint8_t)i;
    uint32_t h[6] = { bits, size, remote, local, 0, (uint32_t)id };
    memcpy(b, h, sizeof h);
}

/** @brief mach_msg2_trap as libSystem's mach_msg makes it: the header in the trap arguments, the rest in the buffer at
 * the scratch page (filled with 0xee first); out gets the buffer after the call. */
static uint64_t m2(uint64_t opt, const uint8_t *msg, uint32_t send_size, uint32_t rcv_name, uint32_t rcv_size, uint32_t timeout,
                   uint8_t *out)
{
    uint64_t buf = scratch();
    memset(mac_host(buf), 0xee, 2048);
    if (msg)
        memcpy(mac_host(buf), msg, send_size);
    uint32_t h[6] = { 0 };
    if (msg)
        memcpy(h, msg, 24);
    uint32_t nd = msg && (h[0] & (uint32_t)COMPLEX) && send_size >= 28 ? rd(msg, 24) : 0;
    uint64_t a[8] = { buf, opt, h[0] | (uint64_t)send_size << 32, h[2] | (uint64_t)h[3] << 32, h[4] | (uint64_t)h[5] << 32,
                      nd | (uint64_t)rcv_name << 32, rcv_size, timeout };
    uint64_t kr = mac_mach_msg2(NULL, a);
    if (out)
        memcpy(out, mac_host(buf), 1024);
    return kr;
}

static uint64_t send_raw(const uint8_t *msg, uint32_t size, uint64_t extra, uint32_t timeout)
{
    return m2(OPT_MQ | SEND | extra, msg, size, 0, 0, timeout, NULL);
}

static uint64_t send_simple(uint32_t dest, uint32_t bits, uint32_t local, int32_t id, uint32_t size, uint64_t extra, uint32_t timeout)
{
    uint8_t b[512];
    hdr(b, bits, size, dest, local, id);
    return send_raw(b, size, extra, timeout);
}

static uint64_t rcv(uint32_t name, uint32_t size, uint64_t opt, uint32_t timeout, uint8_t *out)
{
    return m2(RCV | opt, NULL, 0, name, size, timeout, out);
}

static uint32_t recv_port(void)
{
    uint32_t n = 0;
    return mac_ipc_allocate(MAC_RIGHT_RECEIVE, &n) == 0 ? n : 0;
}

static uint32_t recv_send(void)
{
    uint32_t n = recv_port();
    mac_ipc_insert_right(n, n, MAC_MSGT_MAKE_SEND);
    return n;
}

static uint32_t type_of(uint32_t name)
{
    uint32_t t = 0;
    return mac_ipc_type(name, &t) == 0 ? t : 0xffffffffu;
}

static uint32_t urefs(uint32_t name, uint32_t right)
{
    uint32_t n = 0;
    return mac_ipc_get_refs(name, right, &n) == 0 ? n : 0xffffffffu;
}

/** @brief mach_port_status_t: pset, seqno, mscount, qlimit, msgcount, sorights, srights, pdrequest, nsrequest, flags. */
static void status(uint32_t name, uint32_t s[10])
{
    uint32_t info[17] = { 0 }, cnt = 10;
    memset(s, 0xee, 40);
    if (mac_ipc_get_attributes(name, 2, info, &cnt) == 0)
        memcpy(s, info, 40);
}

static uint32_t st(uint32_t name, int i)
{
    uint32_t s[10];
    status(name, s);
    return s[i];
}

enum { ST_SEQNO = 1, ST_MSCOUNT = 2, ST_QLIMIT = 3, ST_MSGCOUNT = 4, ST_SORIGHTS = 5, ST_SRIGHTS = 6, ST_PD = 7, ST_NS = 8 };

static void reset(void)
{
    mac_ipc_reset();
    CHECK(scratch() != 0);
}

TEST(a_simple_message_round_trips_with_the_default_trailer)
{
    reset();
    uint32_t r = recv_send();
    CHECK_EQ(send_simple(r, 0x13, 0, 100, 40, 0, 0), 0u);
    CHECK_EQ(st(r, ST_MSGCOUNT), 1u);
    CHECK_EQ(st(r, ST_SEQNO), 0u);
    uint8_t b[1024];
    CHECK_EQ(rcv(r, 256, 0, 0, b), 0u);
    uint32_t want[10] = { 0x1100, 40, 0, r, 0, 100, 0x1b1a1918, 0x1f1e1d1c, 0x23222120, 0x27262524 };
    CHECK_EQ(memcmp(b, want, sizeof want), 0);
    CHECK_EQ(rd(b, 40), 0u);
    CHECK_EQ(rd(b, 44), 8u);
    CHECK_EQ(rd(b, 48), 0xeeeeeeeeu);
    CHECK_EQ(st(r, ST_SEQNO), 1u);
    CHECK_EQ(st(r, ST_MSGCOUNT), 0u);
    CHECK_EQ(urefs(r, MAC_RIGHT_SEND), 1u);
}

TEST(trailer_elements_follow_the_receive_option)
{
    reset();
    uint32_t r = recv_send();
    static const uint32_t size[9] = { 8, 12, 20, 52, 60, 68, 68, 68, 68 };
    mh_identity ids;
    CHECK_EQ(mh_ids(&ids), 0);
    for (uint32_t e = 0; e <= 8; e++) {
        CHECK_EQ(send_simple(r, 0x13, 0, 100 + (int32_t)e, 28, 0, 0), 0u);
        CHECK_EQ(mac_ipc_set_context(r, 0x1122334455667788ull), 0);
        uint8_t b[1024];
        CHECK_EQ(rcv(r, 256, (uint64_t)e << 24, 0, b), 0u);
        CHECK_EQ(rd(b, 4), 28u);
        CHECK_EQ(rd(b, 28), 0u);
        CHECK_EQ(rd(b, 32), size[e]);
        CHECK_EQ(rd(b, 28 + size[e]), 0xeeeeeeeeu);
        if (e >= 1)
            CHECK_EQ(rd(b, 36), e);
        if (e >= 2) {
            CHECK_EQ(rd(b, 40), ids.euid);
            CHECK_EQ(rd(b, 44), ids.egid);
        }
        if (e >= 3) {
            uint32_t audit[8] = { ids.ruid, ids.euid, ids.egid, ids.ruid, ids.rgid, ids.pid, ids.sid, 1 };
            CHECK_EQ(memcmp(b + 48, audit, sizeof audit), 0);
        }
        if (e >= 4)
            CHECK_EQ(rd64(b, 80), 0x1122334455667788ull);
        if (e >= 5)
            CHECK_EQ(rd64(b, 88), 0u);
    }
    CHECK_EQ(send_simple(r, 0x13, 0, 120, 28, 0, 0), 0u);
    uint8_t b[1024];
    CHECK_EQ(rcv(r, 256, 1u << 28 | 1u << 24, 0, b), 0u);
    CHECK_EQ(rd(b, 28), 0u);
    CHECK_EQ(rd(b, 32), 12u);
}

TEST(reply_rights_swap_into_the_received_header)
{
    reset();
    uint32_t r = recv_send(), q = recv_port(), qs = recv_send();
    uint8_t b[1024];
    CHECK_EQ(send_simple(r, 0x1513, q, 1, 24, 0, 0), 0u);
    CHECK_EQ(rcv(r, 256, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 0), 0x1112u);
    CHECK_EQ(rd(b, 12), r);
    uint32_t so = rd(b, 8);
    CHECK(so != q);
    CHECK_EQ(type_of(so), (uint32_t)T_SO);
    CHECK_EQ(st(q, ST_SORIGHTS), 1u);
    CHECK_EQ(send_simple(r, 0x1413, q, 2, 24, 0, 0), 0u);
    CHECK_EQ(rcv(r, 256, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 0), 0x1111u);
    CHECK_EQ(rd(b, 8), q);
    CHECK_EQ(type_of(q), (uint32_t)T_SEND_RECV);
    CHECK_EQ(st(q, ST_MSCOUNT), 1u);
    CHECK_EQ(st(q, ST_SRIGHTS), 1u);
    CHECK_EQ(send_simple(r, 0x1313, qs, 3, 24, 0, 0), 0u);
    CHECK_EQ(rcv(r, 256, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 0), 0x1111u);
    CHECK_EQ(rd(b, 8), qs);
    CHECK_EQ(urefs(qs, MAC_RIGHT_SEND), 2u);
    CHECK_EQ(send_simple(r, 0x1113, qs, 4, 24, 0, 0), 0u);
    CHECK_EQ(rcv(r, 256, 0, 0, b), 0u);
    CHECK_EQ(urefs(qs, MAC_RIGHT_SEND), 2u);
    CHECK_EQ(send_simple(r, 0x1413, r, 9, 24, 0, 0), 0u);
    CHECK_EQ(st(r, ST_MSCOUNT), 2u);
    CHECK_EQ(rcv(r, 256, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 0), 0x1111u);
    CHECK_EQ(rd(b, 8), r);
    CHECK_EQ(rd(b, 12), r);
    CHECK_EQ(urefs(r, MAC_RIGHT_SEND), 2u);
    uint8_t s[512];
    hdr(s, 0x13, 24, r, 0, 12);
    wr(s, 16, 0x1234);
    uint64_t a[8] = { scratch(), OPT_MQ | SEND, 0x13 | 24ull << 32, r, 0x1234 | 12ull << 32, 0, 0, 0 };
    memcpy(mac_host(scratch()), s, 24);
    CHECK_EQ(mac_mach_msg2(NULL, a), 0u);
    CHECK_EQ(rcv(r, 256, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 16), 0x1234u);
}

TEST(destination_dispositions_make_and_move_rights)
{
    reset();
    uint32_t q = recv_port();
    uint8_t b[1024];
    CHECK_EQ(send_simple(q, MAKE_SEND, 0, 5, 24, 0, 0), 0u);
    CHECK_EQ(st(q, ST_MSCOUNT), 1u);
    CHECK_EQ(st(q, ST_SRIGHTS), 1u);
    CHECK_EQ(rcv(q, 256, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 0), 0x1100u);
    CHECK_EQ(rd(b, 12), q);
    CHECK_EQ(st(q, ST_SRIGHTS), 0u);
    CHECK_EQ(type_of(q), (uint32_t)T_RECV);
    CHECK_EQ(send_simple(q, MAKE_SEND_ONCE, 0, 6, 24, 0, 0), 0u);
    CHECK_EQ(st(q, ST_SORIGHTS), 1u);
    CHECK_EQ(rcv(q, 256, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 0), 0x1200u);
    CHECK_EQ(st(q, ST_SORIGHTS), 0u);
    uint32_t so = 0x50003;
    CHECK_EQ(mac_ipc_insert_right(so, q, MAC_MSGT_MAKE_SEND_ONCE), 0);
    CHECK_EQ(send_simple(so, MOVE_SEND_ONCE, 0, 7, 24, 0, 0), 0u);
    CHECK_EQ(type_of(so), 0xffffffffu);
    CHECK_EQ(rcv(q, 256, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 0), 0x1200u);
    uint32_t r = recv_send();
    mac_ipc_mod_refs(r, MAC_RIGHT_SEND, 1);
    CHECK_EQ(send_simple(r, MOVE_SEND, 0, 8, 24, 0, 0), 0u);
    CHECK_EQ(urefs(r, MAC_RIGHT_SEND), 1u);
    CHECK_EQ(rcv(r, 256, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 0), 0x1100u);
}

static uint32_t port_desc(uint8_t *b, uint32_t off, uint32_t name, uint32_t disp)
{
    wr(b, off, name);
    wr(b, off + 4, 0);
    wr(b, off + 8, disp << 16);
    return off + 12;
}

TEST(port_descriptors_move_copy_and_make_rights)
{
    reset();
    uint32_t r = recv_send(), p1 = recv_port(), p2 = recv_port(), s = recv_send();
    uint8_t m[512];
    hdr(m, 0x13 | (uint32_t)COMPLEX, 0, r, 0, 200);
    wr(m, 24, 5);
    uint32_t off = port_desc(m, 28, p1, MOVE_RECEIVE);
    off = port_desc(m, off, s, COPY_SEND);
    off = port_desc(m, off, p2, MAKE_SEND_ONCE);
    off = port_desc(m, off, p2, MAKE_SEND);
    off = port_desc(m, off, 0, COPY_SEND);
    memcpy(m + off, "tailtail", 8);
    wr(m, 4, off + 8);
    CHECK_EQ(send_raw(m, off + 8, 0, 0), 0u);
    CHECK_EQ(type_of(p1), 0xffffffffu);
    CHECK_EQ(st(p2, ST_MSCOUNT), 1u);
    CHECK_EQ(st(p2, ST_SORIGHTS), 1u);
    CHECK_EQ(st(p2, ST_SRIGHTS), 1u);
    uint8_t b[1024];
    CHECK_EQ(rcv(r, 512, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 0), 0x80001100u);
    CHECK_EQ(rd(b, 4), 0x60u);
    CHECK_EQ(rd(b, 12), r);
    CHECK_EQ(rd(b, 20), 200u);
    CHECK_EQ(rd(b, 24), 5u);
    uint32_t got[5], disp[5] = { 0x10, 0x11, 0x12, 0x11, 0x11 };
    for (int i = 0; i < 5; i++) {
        got[i] = rd(b, 28 + 12 * (uint32_t)i);
        CHECK_EQ(rd(b, 32 + 12 * (uint32_t)i), 0u);
        CHECK_EQ(rd(b, 36 + 12 * (uint32_t)i), disp[i] << 16);
    }
    CHECK_EQ(type_of(got[0]), (uint32_t)T_RECV);
    CHECK_EQ(got[1], s);
    CHECK_EQ(urefs(s, MAC_RIGHT_SEND), 2u);
    CHECK_EQ(type_of(got[2]), (uint32_t)T_SO);
    CHECK_EQ(got[3], p2);
    CHECK_EQ(type_of(p2), (uint32_t)T_SEND_RECV);
    CHECK_EQ(got[4], 0u);
    CHECK_EQ(memcmp(b + 88, "tailtail", 8), 0);
    CHECK_EQ(rd(b, 96), 0u);
    CHECK_EQ(rd(b, 100), 8u);
}

static uint32_t ool_desc(uint8_t *b, uint32_t off, uint64_t at, uint32_t size, uint8_t dealloc, uint8_t copy, uint8_t type)
{
    wr64(b, off, at);
    b[off + 8] = dealloc;
    b[off + 9] = copy;
    b[off + 10] = 0;
    b[off + 11] = type;
    wr(b, off + 12, size);
    return off + 16;
}

TEST(out_of_line_memory_arrives_in_fresh_pages)
{
    reset();
    uint32_t r = recv_send();
    uint64_t small = scratch() + 3 * MAC_PAGE, big = mac_alloc(3 * MAC_PAGE, 3);
    CHECK(big != 0);
    memset(mac_host(small), 0x33, 100);
    memset(mac_host(big), 0x5a, 3 * MAC_PAGE);
    uint8_t m[512];
    hdr(m, 0x13 | (uint32_t)COMPLEX, 0, r, 0, 201);
    wr(m, 24, 4);
    uint32_t off = ool_desc(m, 28, small, 100, 0, 0, 1);
    off = ool_desc(m, off, big, 3 * MAC_PAGE, 1, 1, 1);
    off = ool_desc(m, off, 0, 0, 0, 1, 1);
    off = ool_desc(m, off, small + 3, 5, 0, 1, 3);
    wr(m, 4, off);
    CHECK_EQ(send_raw(m, off, 0, 0), 0u);
    CHECK(!mac_user_span(big, MAC_PAGE, RL_VM_R));
    uint8_t b[1024];
    CHECK_EQ(rcv(r, 512, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 0), 0x80001100u);
    CHECK_EQ(rd(b, 4), 0x5cu);
    CHECK_EQ(rd(b, 24), 4u);
    static const uint32_t size[4] = { 100, 3 * MAC_PAGE, 0, 5 };
    static const uint32_t flags[4] = { 0x01000000, 0x01000101, 0x01000101, 0x03000101 };
    static const uint8_t first[4] = { 0x33, 0x5a, 0, 0x33 };
    for (uint32_t i = 0; i < 4; i++) {
        uint64_t at = rd64(b, 28 + 16 * i);
        CHECK_EQ(rd(b, 36 + 16 * i), flags[i]);
        CHECK_EQ(rd(b, 40 + 16 * i), size[i]);
        if (!size[i]) {
            CHECK_EQ(at, 0u);
            continue;
        }
        CHECK_EQ(at & (MAC_PAGE - 1), 0u);
        CHECK(mac_user_span(at, size[i], RL_VM_W));
        CHECK_EQ(*mac_host(at), first[i]);
        CHECK_EQ(*mac_host(at + size[i] - 1), first[i]);
    }
}

TEST(out_of_line_port_arrays_carry_rights_and_dead_names)
{
    reset();
    uint32_t r = recv_send(), s = recv_send(), dn = 0;
    mac_ipc_allocate(MAC_RIGHT_DEAD_NAME, &dn);
    uint64_t names = scratch() + 3 * MAC_PAGE;
    uint32_t v[4] = { s, dn, 0, DEAD };
    memcpy(mac_host(names), v, sizeof v);
    uint8_t m[512];
    hdr(m, 0x13 | (uint32_t)COMPLEX, 44, r, 0, 202);
    wr(m, 24, 1);
    wr64(m, 28, names);
    m[36] = 0;
    m[37] = 0;
    m[38] = COPY_SEND;
    m[39] = 2;
    wr(m, 40, 4);
    CHECK_EQ(send_raw(m, 44, 0, 0), 0u);
    CHECK_EQ(urefs(dn, MAC_RIGHT_DEAD_NAME), 1u);
    CHECK_EQ(urefs(s, MAC_RIGHT_SEND), 1u);
    uint8_t b[1024];
    CHECK_EQ(rcv(r, 512, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 0), 0x80001100u);
    CHECK_EQ(rd(b, 4), 0x2cu);
    CHECK_EQ(rd(b, 36), 0x02110101u);
    CHECK_EQ(rd(b, 40), 4u);
    uint64_t at = rd64(b, 28);
    CHECK_EQ(at & (MAC_PAGE - 1), 0u);
    uint32_t got[4];
    CHECK(mac_copyin(got, at, sizeof got));
    uint32_t want[4] = { s, DEAD, 0, DEAD };
    CHECK_EQ(memcmp(got, want, sizeof want), 0);
    CHECK_EQ(urefs(s, MAC_RIGHT_SEND), 2u);
}

TEST(a_complex_message_without_descriptors_keeps_its_count)
{
    reset();
    uint32_t r = recv_send();
    uint8_t m[512], b[1024];
    hdr(m, 0x13 | (uint32_t)COMPLEX, 28, r, 0, 203);
    wr(m, 24, 0);
    CHECK_EQ(send_raw(m, 28, 0, 0), 0u);
    CHECK_EQ(rcv(r, 512, 0, 0, b), 0u);
    uint32_t want[9] = { 0x80001100, 0x1c, 0, r, 0, 203, 0, 0, 8 };
    CHECK_EQ(memcmp(b, want, sizeof want), 0);
}

TEST(a_port_set_delivers_in_send_order_with_member_seqnos)
{
    reset();
    uint32_t r = recv_send(), r2 = recv_send(), ps = 0;
    mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps);
    mac_ipc_insert_member(r, ps);
    mac_ipc_insert_member(r2, ps);
    CHECK_EQ(send_simple(r2, 0x13, 0, 300, 24, 0, 0), 0u);
    CHECK_EQ(send_simple(r, 0x13, 0, 301, 24, 0, 0), 0u);
    CHECK_EQ(send_simple(r2, 0x13, 0, 302, 24, 0, 0), 0u);
    uint32_t local[3] = { r2, r, r2 }, seq[3] = { 0, 0, 1 };
    uint8_t b[1024];
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(rcv(ps, 256, 1u << 24, 0, b), 0u);
        CHECK_EQ(rd(b, 12), local[i]);
        CHECK_EQ(rd(b, 20), 300u + (uint32_t)i);
        CHECK_EQ(rd(b, 24), 0u);
        CHECK_EQ(rd(b, 28), 12u);
        CHECK_EQ(rd(b, 32), seq[i]);
    }
    CHECK_EQ(rcv(ps, 256, RCV_TIMEOUT, 0, b), (uint64_t)RCV_TIMED_OUT);
    CHECK_EQ(rd(b, 0), 0xeeeeeeeeu);
    CHECK_EQ(send_simple(r, 0x13, 0, 303, 40, 0, 0), 0u);
    CHECK_EQ(rcv(ps, 32, RCV_LARGE | RCV_LARGE_IDENTITY, 0, b), (uint64_t)RCV_TOO_LARGE);
    uint32_t want[8] = { 0xeeeeeeee, 40, 0xeeeeeeee, r, 0xeeeeeeee, 0xeeeeeeee, 0xeeeeeeee, 0xeeeeeeee };
    CHECK_EQ(memcmp(b, want, sizeof want), 0);
    CHECK_EQ(rcv(r, 256, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 20), 303u);
    CHECK_EQ(send_simple(r, 0x13, 0, 304, 24, 0, 0), 0u);
    CHECK_EQ(rcv(r, 256, RCV_TIMEOUT, 0, b), 0u);
    CHECK_EQ(rd(b, 20), 304u);
}

TEST(the_queue_limit_times_out_but_send_once_rights_pass)
{
    reset();
    uint32_t r = recv_send();
    for (int i = 0; i < 5; i++)
        CHECK_EQ(send_simple(r, 0x13, 0, 400 + i, 24, SEND_TIMEOUT, 0), 0u);
    CHECK_EQ(send_simple(r, 0x13, 0, 405, 24, SEND_TIMEOUT, 0), (uint64_t)SEND_TIMED_OUT);
    CHECK_EQ(urefs(r, MAC_RIGHT_SEND), 2u);
    CHECK_EQ(st(r, ST_SRIGHTS), 1u);
    CHECK_EQ(send_simple(r, MAKE_SEND_ONCE, 0, 410, 24, SEND_TIMEOUT, 0), 0u);
    CHECK_EQ(send_simple(r, 0x13, 0, 411, 24, SEND_TIMEOUT, 20), (uint64_t)SEND_TIMED_OUT);
    CHECK_EQ(st(r, ST_MSGCOUNT), 6u);
    CHECK_EQ(st(r, ST_SORIGHTS), 1u);
    uint32_t q = recv_send(), lim = 1;
    CHECK_EQ(mac_ipc_set_attributes(q, 1, &lim, 1), 0);
    CHECK_EQ(send_simple(q, 0x13, 0, 420, 24, SEND_TIMEOUT, 0), 0u);
    CHECK_EQ(send_simple(q, 0x13, 0, 421, 24, SEND_TIMEOUT, 0), (uint64_t)SEND_TIMED_OUT);
    uint32_t z = recv_send();
    lim = 0;
    CHECK_EQ(mac_ipc_set_attributes(z, 1, &lim, 1), 0);
    CHECK_EQ(send_simple(z, 0x13, 0, 430, 24, SEND_TIMEOUT, 0), (uint64_t)SEND_TIMED_OUT);
    CHECK_EQ(send_simple(z, MAKE_SEND_ONCE, 0, 431, 24, SEND_TIMEOUT, 0), 0u);
    CHECK_EQ(st(z, ST_MSGCOUNT), 1u);
}

TEST(a_failed_send_gives_its_rights_back)
{
    reset();
    uint32_t r = recv_send(), q = recv_port(), lim = 0;
    CHECK_EQ(mac_ipc_set_attributes(r, 1, &lim, 1), 0);
    uint8_t b[1024], m[512];
    hdr(m, 0x1513, 24, r, q, 7);
    CHECK_EQ(m2(OPT_MQ | SEND | SEND_TIMEOUT, m, 24, 0, 0, 0, b), (uint64_t)SEND_TIMED_OUT);
    CHECK_EQ(urefs(r, MAC_RIGHT_SEND), 2u);
    CHECK_EQ(st(r, ST_SRIGHTS), 1u);
    CHECK_EQ(rd(b, 0), 0x1211u);
    CHECK_EQ(rd(b, 4), 24u);
    CHECK_EQ(rd(b, 8), r);
    uint32_t so = rd(b, 12);
    CHECK_EQ(type_of(so), (uint32_t)T_SO);
    CHECK_EQ(st(q, ST_SORIGHTS), 1u);
}

TEST(receive_timeouts_leave_the_buffer_alone)
{
    reset();
    uint32_t e = recv_send();
    uint8_t b[1024];
    CHECK_EQ(rcv(e, 256, RCV_TIMEOUT, 0, b), (uint64_t)RCV_TIMED_OUT);
    CHECK_EQ(rcv(e, 256, RCV_TIMEOUT, 10, b), (uint64_t)RCV_TIMED_OUT);
    CHECK_EQ(rd(b, 0), 0xeeeeeeeeu);
    CHECK_EQ(rd(b, 4), 0xeeeeeeeeu);
}

TEST(too_large_with_rcv_large_leaves_the_message_queued)
{
    reset();
    uint32_t r = recv_send(), q = recv_port();
    CHECK_EQ(send_simple(r, 0x1513, q, 500, 64, 0, 0), 0u);
    uint8_t b[1024];
    CHECK_EQ(rcv(r, 40, RCV_LARGE, 0, b), (uint64_t)RCV_TOO_LARGE);
    CHECK_EQ(rd(b, 0), 0xeeeeeeeeu);
    CHECK_EQ(rd(b, 4), 64u);
    CHECK_EQ(rd(b, 8), 0xeeeeeeeeu);
    CHECK_EQ(rd(b, 12), 0xeeeeeeeeu);
    CHECK_EQ(st(r, ST_MSGCOUNT), 1u);
    CHECK_EQ(st(r, ST_SEQNO), 0u);
    CHECK_EQ(rcv(r, 16, RCV_LARGE, 0, b), (uint64_t)RCV_TOO_LARGE);
    CHECK_EQ(rd(b, 4), 64u);
    CHECK_EQ(rcv(r, 4, RCV_LARGE, 0, b), (uint64_t)RCV_TOO_LARGE);
    CHECK_EQ(rd(b, 4), 0xeeeeeeeeu);
    CHECK_EQ(rcv(r, 40, 0, 0, b), (uint64_t)RCV_TOO_LARGE);
    uint32_t want[8] = { 0x1112, 24, 0, r, 0, 500, 0, 8 };
    CHECK_EQ(memcmp(b, want, sizeof want), 0);
    CHECK_EQ(rd(b, 32), 0xeeeeeeeeu);
    CHECK_EQ(st(r, ST_SEQNO), 1u);
    CHECK_EQ(st(r, ST_MSGCOUNT), 0u);
    CHECK_EQ(st(q, ST_MSGCOUNT), 1u);
    CHECK_EQ(rcv(q, 256, RCV_TIMEOUT, 0, b), 0u);
    uint32_t once[8] = { 0x1200, 24, 0, q, 0, 71, 0, 8 };
    CHECK_EQ(memcmp(b, once, sizeof once), 0);
}

TEST(too_large_without_rcv_large_destroys_the_message)
{
    reset();
    uint32_t r = recv_send();
    uint8_t b[1024];
    CHECK_EQ(send_simple(r, 0x13, 0, 501, 64, 0, 0), 0u);
    CHECK_EQ(rcv(r, 20, 0, 0, b), (uint64_t)RCV_INVALID_DATA);
    CHECK_EQ(rd(b, 0), 0xeeeeeeeeu);
    CHECK_EQ(st(r, ST_MSGCOUNT), 0u);
    CHECK_EQ(send_simple(r, 0x13, 0, 502, 64, 0, 0), 0u);
    CHECK_EQ(rcv(r, 64, 0, 0, b), (uint64_t)RCV_TOO_LARGE);
    uint32_t want[8] = { 0x1100, 24, 0, r, 0, 502, 0, 8 };
    CHECK_EQ(memcmp(b, want, sizeof want), 0);
    CHECK_EQ(send_simple(r, 0x13, 0, 503, 24, 0, 0), 0u);
    CHECK_EQ(rcv(r, 28, 0, 0, b), (uint64_t)RCV_TOO_LARGE);
    uint32_t cut[8] = { 0x1100, 24, 0, r, 0, 503, 0, 0xeeeeeeee };
    CHECK_EQ(memcmp(b, cut, sizeof cut), 0);
    CHECK_EQ(send_simple(r, 0x13, 0, 504, 24, 0, 0), 0u);
    CHECK_EQ(rcv(r, 32, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 20), 504u);
    CHECK_EQ(urefs(r, MAC_RIGHT_SEND), 1u);
}

static uint64_t complex_send(uint32_t dest, uint32_t ndesc, uint32_t size, const uint8_t *desc, uint32_t dlen)
{
    uint8_t m[512];
    hdr(m, 0x13 | (uint32_t)COMPLEX, size, dest, 0, 1);
    wr(m, 24, ndesc);
    memset(m + 28, 0, 64);
    if (desc)
        memcpy(m + 28, desc, dlen);
    return send_raw(m, size, 0, 0);
}

TEST(send_errors_match_the_mac)
{
    reset();
    uint32_t d = 0, ps = 0, r = recv_send();
    mac_ipc_allocate(MAC_RIGHT_DEAD_NAME, &d);
    mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps);
    CHECK_EQ(send_simple(d, 0x13, 0, 1, 24, 0, 0), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(send_simple(d, 0x11, 0, 1, 24, 0, 0), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(urefs(d, MAC_RIGHT_DEAD_NAME), 1u);
    CHECK_EQ(send_simple(0, 0x13, 0, 1, 24, 0, 0), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(send_simple(0x7ff03, 0x13, 0, 1, 24, 0, 0), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(send_simple(recv_port(), 0x13, 0, 1, 24, 0, 0), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(send_simple(recv_port(), MOVE_RECEIVE, 0, 1, 24, 0, 0), (uint64_t)SEND_INVALID_HEADER);
    CHECK_EQ(send_simple(ps, 0x13, 0, 1, 24, 0, 0), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(send_simple(r, 0x00100013, 0, 1, 24, 0, 0), (uint64_t)SEND_INVALID_VOUCHER);
    CHECK_EQ(send_simple(r, 0x00200013, 0, 1, 24, 0, 0), (uint64_t)SEND_INVALID_HEADER);
    CHECK_EQ(send_simple(r, 0x1013, recv_port(), 1, 24, 0, 0), (uint64_t)SEND_INVALID_HEADER);
    CHECK_EQ(send_simple(r, 0x13, recv_port(), 1, 24, 0, 0), (uint64_t)SEND_INVALID_HEADER);
    CHECK_EQ(send_simple(r, 1, 0, 1, 24, 0, 0), (uint64_t)SEND_INVALID_HEADER);
    CHECK_EQ(send_simple(r, 0x13, 0, 1, 20, 0, 0), (uint64_t)SEND_MSG_TOO_SMALL);
    CHECK_EQ(send_simple(r, 0x13, 0, 1, 26, 0, 0), (uint64_t)SEND_MSG_TOO_SMALL);
    CHECK_EQ(send_simple(r, 0x1513, 0x7ff03, 1, 24, 0, 0), (uint64_t)SEND_INVALID_REPLY);
    CHECK_EQ(send_simple(r, 0x1313, recv_port(), 1, 24, 0, 0), (uint64_t)SEND_INVALID_REPLY);
    CHECK_EQ(send_simple(r, 0x1113, d, 1, 24, 0, 0), (uint64_t)SEND_INVALID_REPLY);
    CHECK_EQ(urefs(d, MAC_RIGHT_DEAD_NAME), 1u);
    CHECK_EQ(send_simple(r, 0x1213, r, 1, 24, 0, 0), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(complex_send(r, 0, 24, NULL, 0), (uint64_t)SEND_MSG_TOO_SMALL);
    CHECK_EQ(complex_send(r, 3, 40, NULL, 0), (uint64_t)SEND_MSG_TOO_SMALL);
    uint8_t dd[32] = { 0 };
    dd[11] = 9;
    CHECK_EQ(complex_send(r, 1, 40, dd, 12), (uint64_t)SEND_INVALID_TYPE);
    port_desc(dd, 0, recv_port(), COPY_SEND);
    CHECK_EQ(complex_send(r, 1, 40, dd, 12), (uint64_t)SEND_INVALID_RIGHT);
    port_desc(dd, 0, recv_send(), 3);
    CHECK_EQ(complex_send(r, 1, 40, dd, 12), (uint64_t)SEND_INVALID_RIGHT);
    ool_desc(dd, 0, scratch(), 8, 0, 7, 1);
    CHECK_EQ(complex_send(r, 1, 44, dd, 16), (uint64_t)SEND_INVALID_TYPE);
    ool_desc(dd, 0, 0x10, 8, 0, 0, 1);
    CHECK_EQ(complex_send(r, 1, 44, dd, 16), (uint64_t)SEND_INVALID_MEMORY);
    uint64_t a[8] = { 0x10, OPT_MQ | SEND, 0x13 | 28ull << 32, r, 0, 0, 0, 0 };
    CHECK_EQ(mac_mach_msg2(NULL, a), (uint64_t)SEND_INVALID_DATA);
    a[0] = scratch();
    a[5] = 1;
    CHECK_EQ(mac_mach_msg2(NULL, a), (uint64_t)SEND_TOO_LARGE);
    CHECK_EQ(st(r, ST_MSGCOUNT), 0u);
    CHECK_EQ(urefs(r, MAC_RIGHT_SEND), 1u);
}

TEST(a_descriptor_failure_destroys_the_rights_already_taken)
{
    reset();
    uint32_t a = recv_port(), r = recv_send();
    uint8_t m[512];
    hdr(m, 0x1513 | (uint32_t)COMPLEX, 52, r, a, 0);
    wr(m, 24, 2);
    port_desc(m, 28, a, MAKE_SEND);
    port_desc(m, 40, 0x7ff03, COPY_SEND);
    CHECK_EQ(send_raw(m, 52, 0, 0), (uint64_t)SEND_INVALID_RIGHT);
    CHECK_EQ(st(a, ST_MSCOUNT), 1u);
    CHECK_EQ(st(a, ST_SRIGHTS), 0u);
    CHECK_EQ(st(a, ST_MSGCOUNT), 1u);
    CHECK_EQ(st(a, ST_SORIGHTS), 1u);
    CHECK_EQ(st(r, ST_MSGCOUNT), 0u);
    CHECK_EQ(st(r, ST_SRIGHTS), 1u);
    uint8_t b[1024];
    CHECK_EQ(rcv(a, 256, RCV_TIMEOUT, 0, b), 0u);
    CHECK_EQ(rd(b, 20), 71u);
}

TEST(receive_errors_match_the_mac)
{
    reset();
    uint32_t r = recv_send(), d = 0, ps = 0;
    mac_ipc_allocate(MAC_RIGHT_DEAD_NAME, &d);
    uint8_t b[1024];
    uint32_t s = 0x50003;
    uint32_t q = recv_port();
    CHECK_EQ(mac_ipc_insert_right(s, q, MAC_MSGT_MAKE_SEND_ONCE), 0);
    CHECK_EQ(rcv(s, 256, RCV_TIMEOUT, 0, b), (uint64_t)RCV_INVALID_NAME);
    CHECK_EQ(rcv(0, 256, RCV_TIMEOUT, 0, b), (uint64_t)RCV_INVALID_NAME);
    CHECK_EQ(rcv(0x7ff03, 256, RCV_TIMEOUT, 0, b), (uint64_t)RCV_INVALID_NAME);
    CHECK_EQ(rcv(d, 256, RCV_TIMEOUT, 0, b), (uint64_t)RCV_INVALID_NAME);
    uint32_t x = recv_send();
    mac_ipc_mod_refs(x, MAC_RIGHT_RECEIVE, -1);
    CHECK_EQ(rcv(x, 256, RCV_TIMEOUT, 0, b), (uint64_t)RCV_INVALID_NAME);
    mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps);
    mac_ipc_insert_member(r, ps);
    CHECK_EQ(send_simple(r, 0x13, 0, 1, 24, 0, 0), 0u);
    CHECK_EQ(rcv(r, 256, RCV_TIMEOUT, 0, b), 0u);
    uint64_t a[8] = { 0x10, RCV | RCV_TIMEOUT, 0, 0, 0, (uint64_t)r << 32, 256, 0 };
    CHECK_EQ(send_simple(r, 0x13, 0, 2, 24, 0, 0), 0u);
    CHECK_EQ(mac_mach_msg2(NULL, a), (uint64_t)RCV_INVALID_DATA);
}

TEST(a_combined_send_and_receive_uses_one_buffer)
{
    reset();
    uint32_t r = recv_send();
    uint8_t m[512], b[1024];
    hdr(m, 0x13, 28, r, 0, 66);
    m[24] = 0xab;
    CHECK_EQ(m2(OPT_MQ | SEND | RCV, m, 28, r, 256, 0, b), 0u);
    uint32_t want[10] = { 0x1100, 28, 0, r, 0, 66, rd(m, 24), 0, 8, 0xeeeeeeee };
    CHECK_EQ(memcmp(b, want, sizeof want), 0);
}

#ifndef _WIN32
typedef struct waker {
    uint32_t name;
    int mode;
} waker;

static void *wake_thread(void *arg)
{
    waker *w = arg;
    while (mac_msg_waiters() == 0) {
        struct timespec ts = { 0, 100000 };
        nanosleep(&ts, NULL);
    }
    if (w->mode == 0)
        send_simple(w->name, 0x13, 0, 777, 24, 0, 0);
    else if (w->mode == 1)
        mac_ipc_mod_refs(w->name, MAC_RIGHT_RECEIVE, -1);
    else
        mac_ipc_mod_refs(w->name, MAC_RIGHT_PORT_SET, -1);
    return NULL;
}

static uint64_t blocked_rcv(uint32_t name, uint32_t wake, int mode, uint8_t *b)
{
    waker w = { wake, mode };
    pthread_t t;
    if (pthread_create(&t, NULL, wake_thread, &w) != 0)
        return 0xdead;
    uint64_t buf = scratch() + MAC_PAGE;
    memset(mac_host(buf), 0xee, 64);
    uint64_t a[8] = { buf, RCV | RCV_TIMEOUT, 0, 0, 0, (uint64_t)name << 32, 256, 5000 };
    uint64_t kr = mac_mach_msg2(NULL, a);
    pthread_join(t, NULL);
    memcpy(b, mac_host(buf), 64);
    return kr;
}

TEST(a_blocked_receive_is_woken_by_a_send_from_another_thread_100_times)
{
    reset();
    for (int i = 0; i < 100; i++) {
        uint32_t r = recv_send();
        uint8_t b[64];
        CHECK_EQ(blocked_rcv(r, r, 0, b), 0u);
        CHECK_EQ(rd(b, 0), 0x1100u);
        CHECK_EQ(rd(b, 12), r);
        CHECK_EQ(rd(b, 20), 777u);
        CHECK_EQ(mac_msg_waiters(), 0u);
        mac_ipc_mod_refs(r, MAC_RIGHT_RECEIVE, -1);
        mac_ipc_mod_refs(r, MAC_RIGHT_DEAD_NAME, -1);
    }
}

TEST(a_blocked_receive_sees_its_port_or_set_go)
{
    reset();
    uint8_t b[64];
    uint32_t r = recv_send();
    CHECK_EQ(blocked_rcv(r, r, 1, b), (uint64_t)RCV_PORT_CHANGED);
    CHECK_EQ(rd(b, 0), 0xeeeeeeeeu);
    uint32_t p = recv_send(), ps = 0;
    mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps);
    mac_ipc_insert_member(p, ps);
    CHECK_EQ(blocked_rcv(ps, ps, 2, b), (uint64_t)RCV_PORT_CHANGED);
    uint32_t x = recv_send(), ps2 = 0;
    mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps2);
    mac_ipc_insert_member(x, ps2);
    CHECK_EQ(blocked_rcv(ps2, x, 0, b), 0u);
    CHECK_EQ(rd(b, 12), x);
}

static int child_status(void (*f)(void))
{
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        f();
        _exit(0);
    }
    int s = 0;
    waitpid(p, &s, 0);
    return WIFSIGNALED(s) ? WTERMSIG(s) : -WEXITSTATUS(s);
}

static void k_no_cfi(void)
{
    reset();
    uint32_t r = recv_send();
    uint8_t m[512];
    hdr(m, 0x13, 24, r, 0, 1);
    m2(SEND, m, 24, 0, 0, 0, NULL);
}

static void k_two_cfi(void)
{
    reset();
    uint32_t r = recv_send();
    uint8_t m[512];
    hdr(m, 0x13, 24, r, 0, 1);
    m2(0x600000000ull | SEND, m, 24, 0, 0, 0, NULL);
}

static void k_kobject_to_queue(void)
{
    reset();
    uint32_t r = recv_send();
    uint8_t m[512];
    hdr(m, 0x13, 24, r, 0, 1);
    m2(0x200000000ull | SEND, m, 24, 0, 0, 0, NULL);
}

static void k_queue_to_kobject(void)
{
    reset();
    uint8_t m[512];
    hdr(m, 0x13, 24, MAC_NAME_TASK, 0, 3201);
    m2(OPT_MQ | SEND | RCV, m, 24, 0, 256, 0, NULL);
}

static void k_guarded_wrong(void)
{
    reset();
    uint32_t r = recv_send(), g = recv_port();
    uint8_t m[512];
    hdr(m, 0x13 | (uint32_t)COMPLEX, 44, r, 0, 204);
    wr(m, 24, 1);
    wr64(m, 28, 0x77);
    wr(m, 36, 1 | MOVE_RECEIVE << 16 | 4u << 24);
    wr(m, 40, g);
    send_raw(m, 44, 0, 0);
}

static void k_legacy_send(void)
{
    reset();
    uint32_t r = recv_send();
    uint8_t m[512];
    hdr(m, 0x13, 24, r, 0, 1);
    memcpy(mac_host(scratch()), m, 24);
    uint64_t a[8] = { scratch(), SEND, 24, 0, 0, 0, 0, 0 };
    mac_mach(NULL, NULL, 31, a);
}

TEST(mach_msg2_option_violations_kill_like_the_mac)
{
    CHECK_EQ(child_status(k_no_cfi), SIGKILL);
    CHECK_EQ(child_status(k_two_cfi), SIGKILL);
    CHECK_EQ(child_status(k_kobject_to_queue), SIGKILL);
    CHECK_EQ(child_status(k_queue_to_kobject), SIGKILL);
    CHECK_EQ(child_status(k_guarded_wrong), SIGKILL);
#if !defined(RL_MAC_X64)
    CHECK_EQ(child_status(k_legacy_send), SIGKILL);
#endif
}
#endif

TEST(any_call_reaches_a_queue_and_receive_needs_no_call_kind)
{
    reset();
    uint32_t r = recv_send();
    uint8_t m[512], b[1024];
    hdr(m, 0x13, 24, r, 0, 55);
    CHECK_EQ(m2(0x800000000ull | SEND, m, 24, 0, 0, 0, NULL), 0u);
    CHECK_EQ(m2(RCV, NULL, 0, r, 256, 0, b), 0u);
    CHECK_EQ(rd(b, 20), 55u);
}

TEST(guarded_descriptors_need_the_option_to_arrive)
{
    reset();
    uint32_t r = recv_send(), g = recv_port();
    uint8_t m[512], b[1024];
    hdr(m, 0x13 | (uint32_t)COMPLEX, 44, r, 0, 204);
    wr(m, 24, 1);
    wr64(m, 28, 0);
    wr(m, 36, 2 | MOVE_RECEIVE << 16 | 4u << 24);
    wr(m, 40, g);
    CHECK_EQ(send_raw(m, 44, 0, 0), 0u);
    CHECK_EQ(rcv(r, 512, RCV_GUARDED_DESC, 0, b), 0u);
    CHECK_EQ(rd(b, 4), 0x2cu);
    CHECK_EQ(rd(b, 36), 0x04100002u);
    uint32_t got = rd(b, 40);
    CHECK_EQ(type_of(got), (uint32_t)T_RECV);
    CHECK_EQ(st(got, 9), 0u);
    g = recv_port();
    wr(m, 40, g);
    CHECK_EQ(send_raw(m, 44, 0, 0), 0u);
    CHECK_EQ(rcv(r, 512, 0, 0, b), 0u);
    CHECK_EQ(rd64(b, 28), 0u);
    CHECK_EQ(rd(b, 40), 0u);
    wr(m, 36, 0 | MOVE_RECEIVE << 16 | 4u << 24);
    wr(m, 40, recv_port());
    CHECK_EQ(send_raw(m, 44, 0, 0), (uint64_t)SEND_INVALID_TYPE);
    g = recv_port();
    CHECK_EQ(mac_ipc_guard(g, 0x77, 0), 0);
    wr64(m, 28, 0x77);
    wr(m, 36, 1 | MOVE_RECEIVE << 16 | 4u << 24);
    wr(m, 40, g);
    CHECK_EQ(send_raw(m, 44, 0, 0), 0u);
    CHECK_EQ(rcv(r, 512, RCV_GUARDED_DESC, 0, b), 0u);
    CHECK_EQ(rd64(b, 28), scratch());
    CHECK_EQ(rd(b, 36), 0x04100001u);
    got = rd(b, 40);
    CHECK_EQ(st(got, 9) & 2, 2u);
}

TEST(legacy_traps_send_and_receive_from_the_buffer)
{
    reset();
    uint32_t r = recv_send();
    uint8_t m[512], b[1024];
    hdr(m, 0x13, 24, r, 0, 5);
    CHECK_EQ(send_raw(m, 24, 0, 0), 0u);
    uint64_t buf = scratch();
    memset(mac_host(buf), 0xee, 64);
    uint64_t a[8] = { buf, RCV | RCV_TIMEOUT, 0, 256, r, 0, 0, 0 };
    CHECK_EQ(mac_mach(NULL, NULL, 31, a), 0u);
    memcpy(b, mac_host(buf), 64);
    uint32_t want[9] = { 0x1100, 24, 0, r, 0, 5, 0, 8, 0xeeeeeeee };
    CHECK_EQ(memcmp(b, want, sizeof want), 0);
    a[1] = SEND;
    a[2] = 20;
    CHECK_EQ(mac_mach(NULL, NULL, 31, a), (uint64_t)SEND_MSG_TOO_SMALL);
#if defined(RL_MAC_X64)
    hdr(m, 0x13, 32, r, 0, 900);
    memcpy(m + 24, "legacy!!", 8);
    memcpy(mac_host(buf), m, 32);
    uint64_t c[8] = { buf, SEND | RCV, 32, 256, r, 0, 0, buf + 512 };
    c[7] = 0;
    CHECK_EQ(mac_mach(NULL, NULL, 31, c), 0u);
    memcpy(b, mac_host(buf), 48);
    uint32_t got[10] = { 0x1100, 32, 0, r, 0, 900, rd(m, 24), rd(m, 28), 0, 8 };
    CHECK_EQ(memcmp(b, got, sizeof got), 0);
    memcpy(mac_host(buf), m, 32);
    memset(mac_host(buf + 512), 0xee, 64);
    uint64_t o[8] = { buf, SEND | RCV, 32, 256, r, 0, 0, buf + 512 };
    CHECK_EQ(mac_mach(NULL, NULL, 32, o), 0u);
    CHECK_EQ(memcmp(mac_host(buf), m, 32), 0);
    CHECK_EQ(memcmp(mac_host(buf + 512), got, sizeof got), 0);
#endif
}

static uint64_t req77(uint32_t name, int32_t id, uint32_t sync, uint32_t notify, uint32_t poly, uint32_t *prev)
{
    uint64_t at = scratch() + 2 * MAC_PAGE;
    uint32_t mark = 0x5a5a5a5a;
    memcpy(mac_host(at), &mark, 4);
    uint64_t a[8] = { MAC_NAME_TASK, name, (uint32_t)id, sync, notify, poly, at, 0 };
    uint64_t kr = mac_mach(NULL, NULL, 77, a);
    memcpy(prev, mac_host(at), 4);
    return kr;
}

/** @brief Receives one notification on n: the header fields after the bits, size, local (n) and id, plus the word at 32. */
static int32_t note(uint32_t n, uint32_t *val, uint8_t *b)
{
    if (rcv(n, 256, RCV_TIMEOUT | 2u << 24, 0, b) != 0)
        return -1;
    EXPECT(rd(b, 8), 0u);
    EXPECT(rd(b, 12), n);
    *val = rd(b, 32);
    return (int32_t)rd(b, 20);
}

static void kernel_trailer(const uint8_t *b, uint32_t size)
{
    CHECK_EQ(rd(b, size), 0u);
    CHECK_EQ(rd(b, size + 4), 20u);
    CHECK_EQ(rd(b, size + 12), 0u);
    CHECK_EQ(rd(b, size + 16), 1u);
}

/** @brief A send right whose receive right is in flight in a message queued on *q (so the name holds the send right
 * alone, as one task can only see it that way). */
static uint32_t pure_send(uint32_t *q)
{
    uint32_t r = recv_send();
    *q = recv_port();
    uint8_t m[512];
    hdr(m, MAKE_SEND | (uint32_t)COMPLEX, 40, *q, 0, 0);
    wr(m, 24, 1);
    port_desc(m, 28, r, MOVE_RECEIVE);
    EXPECT(send_raw(m, 40, 0, 0), 0u);
    EXPECT(type_of(r), (uint32_t)T_SEND);
    return r;
}

TEST(a_dead_name_notification_follows_the_port_death)
{
    reset();
    uint32_t q, s = pure_send(&q), n = recv_port(), prev = 0, v = 0;
    uint8_t b[1024];
    CHECK_EQ(req77(s, 72, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(prev, 0u);
    CHECK_EQ(st(n, ST_SORIGHTS), 1u);
    mac_ipc_mod_refs(q, MAC_RIGHT_RECEIVE, -1);
    CHECK_EQ(type_of(s), (uint32_t)T_DEAD);
    CHECK_EQ(urefs(s, MAC_RIGHT_DEAD_NAME), 2u);
    CHECK_EQ(note(n, &v, b), 72);
    CHECK_EQ(rd(b, 0), 0x1200u);
    CHECK_EQ(rd(b, 4), 36u);
    CHECK_EQ(rd(b, 24), 0u);
    CHECK_EQ(rd(b, 28), 1u);
    CHECK_EQ(v, s);
    kernel_trailer(b, 36);
    CHECK_EQ(note(n, &v, b), -1);
    uint32_t r = recv_send();
    CHECK_EQ(req77(r, 72, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    mac_ipc_mod_refs(r, MAC_RIGHT_RECEIVE, -1);
    CHECK_EQ(urefs(r, MAC_RIGHT_DEAD_NAME), 2u);
    CHECK_EQ(note(n, &v, b), 72);
    CHECK_EQ(v, r);
    uint32_t p = recv_port(), so = 0x60003;
    CHECK_EQ(mac_ipc_insert_right(so, p, MAC_MSGT_MAKE_SEND_ONCE), 0);
    CHECK_EQ(req77(so, 72, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    mac_ipc_mod_refs(p, MAC_RIGHT_RECEIVE, -1);
    CHECK_EQ(urefs(so, MAC_RIGHT_DEAD_NAME), 2u);
    CHECK_EQ(note(n, &v, b), 72);
    CHECK_EQ(v, so);
    uint32_t q2, s2 = pure_send(&q2);
    CHECK_EQ(req77(s2, 66, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    mac_ipc_mod_refs(q2, MAC_RIGHT_RECEIVE, -1);
    CHECK_EQ(note(n, &v, b), 72);
    CHECK_EQ(v, s2);
}

TEST(a_name_that_goes_away_sends_port_deleted)
{
    reset();
    uint32_t q, s = pure_send(&q), n = recv_port(), prev = 0, v = 0;
    uint8_t b[1024];
    mac_ipc_mod_refs(s, MAC_RIGHT_SEND, 1);
    CHECK_EQ(req77(s, 72, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    mac_ipc_deallocate(s);
    CHECK_EQ(note(n, &v, b), -1);
    mac_ipc_deallocate(s);
    CHECK_EQ(note(n, &v, b), 65);
    CHECK_EQ(rd(b, 4), 36u);
    CHECK_EQ(v, s);
    uint32_t q2, s2 = pure_send(&q2), q3 = recv_send();
    CHECK_EQ(req77(s2, 72, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    uint8_t m[512];
    hdr(m, 0x13 | (uint32_t)COMPLEX, 40, q3, 0, 0);
    wr(m, 24, 1);
    port_desc(m, 28, s2, MOVE_SEND);
    CHECK_EQ(send_raw(m, 40, 0, 0), 0u);
    CHECK_EQ(note(n, &v, b), 65);
    CHECK_EQ(v, s2);
    uint32_t r = recv_port();
    CHECK_EQ(req77(r, 72, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    mac_ipc_mod_refs(r, MAC_RIGHT_RECEIVE, -1);
    CHECK_EQ(type_of(r), 0xffffffffu);
    CHECK_EQ(note(n, &v, b), 65);
    CHECK_EQ(v, r);
}

TEST(dead_name_requests_replace_and_cancel)
{
    reset();
    uint32_t r = recv_send(), n = recv_port(), n2 = recv_port(), prev = 0, d = 0, v;
    uint8_t b[1024];
    CHECK_EQ(req77(r, 72, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(req77(r, 72, 0, n2, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(type_of(prev), (uint32_t)T_SO);
    CHECK_EQ(req77(r, 72, 0, 0, 0, &prev), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(prev, 0x5a5a5a5au);
    CHECK_EQ(req77(r, 72, 0, 0, MAKE_SEND_ONCE, &prev), (uint64_t)SEND_INVALID_DEST);
    mac_ipc_allocate(MAC_RIGHT_DEAD_NAME, &d);
    CHECK_EQ(req77(d, 72, 0, n, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_INVALID_ARGUMENT);
    CHECK_EQ(note(n, &v, b), 71);
    CHECK_EQ(req77(d, 66, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(prev, 0u);
    CHECK_EQ(urefs(d, MAC_RIGHT_DEAD_NAME), 2u);
    CHECK_EQ(note(n, &v, b), 72);
    CHECK_EQ(v, d);
}

TEST(no_senders_fires_at_once_or_when_the_last_send_right_goes)
{
    reset();
    uint32_t r = recv_send(), n = recv_port(), prev = 0, v = 0;
    uint8_t b[1024];
    CHECK_EQ(req77(r, 70, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(st(r, ST_NS), 1u);
    mac_ipc_mod_refs(r, MAC_RIGHT_SEND, -1);
    CHECK_EQ(st(r, ST_NS), 0u);
    CHECK_EQ(note(n, &v, b), 70);
    CHECK_EQ(rd(b, 4), 36u);
    CHECK_EQ(v, 1u);
    kernel_trailer(b, 36);
    CHECK_EQ(req77(r, 70, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(note(n, &v, b), 70);
    CHECK_EQ(req77(r, 70, 1, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(note(n, &v, b), 70);
    CHECK_EQ(req77(r, 70, 2, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(st(r, ST_NS), 1u);
    CHECK_EQ(note(n, &v, b), -1);
    mac_ipc_insert_right(r, r, MAC_MSGT_MAKE_SEND);
    mac_ipc_mod_refs(r, MAC_RIGHT_SEND, -1);
    CHECK_EQ(note(n, &v, b), 70);
    CHECK_EQ(v, 2u);
    uint32_t n2 = recv_port();
    mac_ipc_insert_right(r, r, MAC_MSGT_MAKE_SEND);
    CHECK_EQ(req77(r, 70, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(prev, 0u);
    CHECK_EQ(req77(r, 70, 0, n2, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(type_of(prev), (uint32_t)T_SO);
    mac_ipc_mod_refs(r, MAC_RIGHT_SEND, -1);
    CHECK_EQ(note(n2, &v, b), 70);
    CHECK_EQ(v, 3u);
    uint32_t p = recv_port(), so = 0x60003;
    mac_ipc_insert_right(so, p, MAC_MSGT_MAKE_SEND_ONCE);
    CHECK_EQ(req77(p, 70, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(note(n, &v, b), 70);
    CHECK_EQ(v, 0u);
    uint32_t z = recv_port(), qz = recv_send();
    CHECK_EQ(send_simple(qz, 0x1413, z, 1, 24, 0, 0), 0u);
    CHECK_EQ(req77(z, 70, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(note(n, &v, b), -1);
    mac_ipc_mod_refs(qz, MAC_RIGHT_RECEIVE, -1);
    CHECK_EQ(note(n, &v, b), 70);
    CHECK_EQ(v, 1u);
}

TEST(port_destroyed_hands_the_receive_right_back_with_its_messages)
{
    reset();
    uint32_t r = recv_send(), n = recv_port(), prev = 0;
    CHECK_EQ(send_simple(r, 0x13, 0, 4242, 24, 0, 0), 0u);
    mac_ipc_set_context(r, 0x99);
    CHECK_EQ(req77(r, 69, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(prev, 0u);
    CHECK_EQ(st(r, ST_PD), 1u);
    mac_ipc_mod_refs(r, MAC_RIGHT_RECEIVE, -1);
    CHECK_EQ(type_of(r), (uint32_t)T_SEND);
    uint8_t b[1024];
    CHECK_EQ(rcv(n, 256, RCV_TIMEOUT | 2u << 24, 0, b), 0u);
    uint32_t want[10] = { 0x80001200, 40, 0, n, 0, 69, 1, r, 0, 0x00100000 };
    CHECK_EQ(memcmp(b, want, sizeof want), 0);
    kernel_trailer(b, 40);
    CHECK_EQ(type_of(r), (uint32_t)T_SEND_RECV);
    CHECK_EQ(st(r, ST_MSCOUNT), 0u);
    CHECK_EQ(st(r, ST_MSGCOUNT), 1u);
    uint64_t ctx = 1;
    CHECK_EQ(mac_ipc_get_context(r, &ctx), 0);
    CHECK_EQ(ctx, 0u);
    CHECK_EQ(rcv(r, 256, 0, 0, b), 0u);
    CHECK_EQ(rd(b, 20), 4242u);
    CHECK_EQ(req77(r, 69, 1, n, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_INVALID_VALUE);
    CHECK_EQ(req77(r, 69, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(req77(r, 69, 0, n, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_FAILURE);
    uint32_t v;
    CHECK_EQ(note(n, &v, b), 71);
    CHECK_EQ(note(n, &v, b), 71);
    uint32_t r2 = recv_send(), n2 = recv_port();
    CHECK_EQ(req77(r2, 69, 0, n2, MAKE_SEND_ONCE, &prev), 0u);
    mac_ipc_mod_refs(n2, MAC_RIGHT_RECEIVE, -1);
    mac_ipc_mod_refs(r2, MAC_RIGHT_RECEIVE, -1);
    CHECK_EQ(type_of(r2), (uint32_t)T_DEAD);
    uint32_t r3 = recv_send(), q3 = recv_send();
    CHECK_EQ(req77(r3, 69, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    uint8_t m[512];
    hdr(m, 0x13 | (uint32_t)COMPLEX, 40, q3, 0, 0);
    wr(m, 24, 1);
    port_desc(m, 28, r3, MOVE_RECEIVE);
    CHECK_EQ(send_raw(m, 40, 0, 0), 0u);
    mac_ipc_mod_refs(q3, MAC_RIGHT_RECEIVE, -1);
    CHECK_EQ(note(n, &v, b), 69);
    CHECK_EQ(rd(b, 28), r3);
}

TEST(send_possible_fires_now_or_when_the_queue_drains)
{
    reset();
    uint32_t r = recv_send(), n = recv_port(), prev = 0, v = 0;
    uint8_t b[1024];
    CHECK_EQ(req77(r, 66, 1, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(note(n, &v, b), 66);
    CHECK_EQ(rd(b, 4), 36u);
    CHECK_EQ(v, r);
    CHECK_EQ(req77(r, 66, 0, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(note(n, &v, b), -1);
    for (int i = 0; i < 5; i++)
        CHECK_EQ(send_simple(r, 0x13, 0, 1, 24, SEND_TIMEOUT, 0), 0u);
    CHECK_EQ(req77(r, 66, 1, n, MAKE_SEND_ONCE, &prev), 0u);
    CHECK_EQ(type_of(prev), (uint32_t)T_SO);
    CHECK_EQ(note(n, &v, b), -1);
    CHECK_EQ(rcv(r, 256, 0, 0, b), 0u);
    CHECK_EQ(note(n, &v, b), 66);
    CHECK_EQ(v, r);
}

TEST(request_notification_errors_match_the_mac)
{
    reset();
    uint32_t r = recv_send(), n = recv_port(), prev = 0, ps = 0;
    mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps);
    CHECK_EQ(req77(r, 99, 0, n, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_INVALID_VALUE);
    CHECK_EQ(req77(r, 71, 0, n, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_INVALID_VALUE);
    CHECK_EQ(req77(0, 72, 0, n, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_INVALID_ARGUMENT);
    CHECK_EQ(req77(DEAD, 72, 0, n, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_INVALID_ARGUMENT);
    CHECK_EQ(req77(r, 72, 0, DEAD, MAKE_SEND_ONCE, &prev), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(req77(0x7ff03, 72, 0, n, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_INVALID_NAME);
    CHECK_EQ(req77(ps, 72, 0, n, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_INVALID_RIGHT);
    CHECK_EQ(req77(ps, 70, 0, n, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_INVALID_RIGHT);
    CHECK_EQ(req77(0x7ff03, 70, 0, n, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_INVALID_NAME);
    CHECK_EQ(req77(0x7ff03, 69, 0, n, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_INVALID_NAME);
    CHECK_EQ(req77(r, 72, 0, n, MAKE_SEND, &prev), (uint64_t)SEND_INVALID_DEST);
    CHECK_EQ(req77(r, 72, 0, 0x7ff03, MAKE_SEND_ONCE, &prev), (uint64_t)MAC_KERN_INVALID_NAME);
    uint64_t a[8] = { r, r, 72, 0, n, MAKE_SEND_ONCE, scratch(), 0 };
    CHECK_EQ(mac_mach(NULL, NULL, 77, a), (uint64_t)SEND_INVALID_DEST);
    a[0] = MAC_NAME_TASK;
    a[6] = 0x10;
    CHECK_EQ(mac_mach(NULL, NULL, 77, a), 10u);
    CHECK_EQ(st(n, ST_MSGCOUNT), 9u);
}

/** @brief Routine 3213 as libSystem's stub sends it, the notify right in a port descriptor; the reply in b. */
static uint64_t mig3213(uint32_t name, int32_t id, uint32_t sync, uint32_t notify, uint32_t poly, uint8_t *b)
{
    uint8_t m[512];
    uint32_t w[15] = { 0x80001513, 60, MAC_NAME_TASK, REPLY, 0, 3213, 1, notify, 0, poly << 16, 0, 1, name, (uint32_t)id, sync };
    memcpy(m, w, sizeof w);
    return m2(0x200000000ull | SEND | RCV, m, 60, REPLY, 256, 0, b);
}

TEST(routine_3213_answers_in_the_macs_reply_layout)
{
    reset();
    uint32_t r = recv_send(), n = recv_port(), n2 = recv_port();
    uint8_t b[1024];
    CHECK_EQ(mig3213(r, 72, 0, n, MAKE_SEND_ONCE, b), 0u);
    uint32_t ok[12] = { 0x80001200, 40, 0, REPLY, 0, 3313, 1, 0, 0, 0x00120000, 0, 8 };
    CHECK_EQ(memcmp(b, ok, sizeof ok), 0);
    CHECK_EQ(mig3213(r, 72, 0, n2, MAKE_SEND_ONCE, b), 0u);
    uint32_t p = rd(b, 28);
    CHECK_EQ(type_of(p), (uint32_t)T_SO);
    CHECK_EQ(rd(b, 36), 0x00120000u);
    CHECK_EQ(mig3213(r, 72, 0, 0, MOVE_SEND_ONCE, b), 0u);
    CHECK_EQ(type_of(rd(b, 28)), (uint32_t)T_SO);
    CHECK(rd(b, 28) != p);
    CHECK_EQ(mig3213(r, 99, 0, n, MAKE_SEND_ONCE, b), 0u);
    uint32_t bad[11] = { 0x1200, 36, 0, REPLY, 0, 3313, 0, 1, MAC_KERN_INVALID_VALUE, 0, 8 };
    CHECK_EQ(memcmp(b, bad, sizeof bad), 0);
    CHECK_EQ(mig3213(r, 69, 0, n, MAKE_SEND, b), 0u);
    CHECK_EQ(rd(b, 32), (uint32_t)MIG_TYPE_ERROR);
    CHECK_EQ(st(n, ST_MSCOUNT), 1u);
}
