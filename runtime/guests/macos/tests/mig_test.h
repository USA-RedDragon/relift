/**
 * @file mig_test.h
 * @brief Requests to the layer's kernel ports as libSystem's MIG stubs build them, sent through mach_msg2 into guest
 * scratch memory, and readers for the replies (for the task and thread_act tests).
 */
#ifndef RL_MACOS_TESTS_MIG_TEST_H
#define RL_MACOS_TESTS_MIG_TEST_H

#include "mac_priv.h"
#include "mach_ipc.h"
#include "runner.h"

#include <string.h>

enum {
    MT_REPLY = 0x70b,
    MT_MIG_TYPE_ERROR = -300,
    MT_MIG_BAD_ID = -303,
    MT_MIG_BAD_ARGUMENTS = -304,
    MT_RCV_TOO_LARGE = 0x10004004,
    MT_SEND_INVALID_RIGHT = 0x1000000a,
};

/** @brief Records a failure when a != b and goes on, for helpers that return a value. */
#define EXPECT(a, b)                                                                                                   \
    do {                                                                                                               \
        unsigned long long e_a_ = (unsigned long long)(a), e_b_ = (unsigned long long)(b);                             \
        if (e_a_ != e_b_)                                                                                              \
            t_fail(__FILE__, __LINE__, #a " == " #b, e_a_, e_b_, 1);                                                   \
    } while (0)

/** @brief A request being built and then its reply, as a stub's buffer; dest is the port it goes to. */
typedef struct msg {
    uint32_t w[1400];
    uint32_t len;
    bool complex;
    uint32_t dest;
} msg;

static inline uint32_t W(const msg *m, uint32_t off) { return m->w[off / 4]; }

static inline uint64_t W64(const msg *m, uint32_t off) { return (uint64_t)W(m, off) | (uint64_t)W(m, off + 4) << 32; }

/** @brief A simple request: the NDR record, then n words. */
static inline void mt_body(msg *m, uint32_t dest, const uint32_t *v, uint32_t n)
{
    memset(m, 0, sizeof *m);
    m->dest = dest;
    m->w[7] = 1;
    memcpy(&m->w[8], v, 4 * n);
    m->len = 32 + 4 * n;
}

#define REQ(m, dest, ...)                                                                                              \
    do {                                                                                                               \
        uint32_t v_[] = { __VA_ARGS__ };                                                                               \
        mt_body((m), (dest), v_, sizeof v_ / 4);                                                                       \
    } while (0)

/** @brief A request with no body. */
static inline void EMPTY(msg *m, uint32_t dest)
{
    memset(m, 0, sizeof *m);
    m->dest = dest;
    m->len = 24;
}

/** @brief A complex request with one port descriptor (name, disposition) and then n words after an NDR record (none
 * when n is 0). */
static inline void PORT_REQ(msg *m, uint32_t dest, uint32_t name, uint32_t disp, const uint32_t *v, uint32_t n)
{
    memset(m, 0, sizeof *m);
    m->dest = dest;
    m->complex = true;
    m->w[6] = 1;
    m->w[7] = name;
    m->w[9] = disp << 16;
    if (n) {
        m->w[11] = 1;
        memcpy(&m->w[12], v, 4 * n);
        m->len = 48 + 4 * n;
    } else {
        m->len = 40;
    }
}

/** @brief The guest scratch page the messages go through (set up by the test file). */
uint64_t mt_scratch(void);

/** @brief Sends m as routine id with send and receive (receive room rcv) for the thread of c; the mach_msg result. */
static inline uint64_t mt_send(rl_ctx *c, msg *m, int32_t id, uint32_t rcv)
{
    uint64_t buf = mt_scratch();
    uint32_t bits = 0x1513u | (m->complex ? 0x80000000u : 0);
    m->w[0] = bits;
    m->w[1] = m->len;
    m->w[2] = m->dest;
    m->w[3] = MT_REPLY;
    m->w[4] = 0;
    m->w[5] = (uint32_t)id;
    memset(mac_host(buf), 0xee, sizeof m->w);
    memcpy(mac_host(buf), m->w, m->len);
    uint64_t a[8] = { buf, 0x200000003ull, bits | (uint64_t)m->len << 32, m->dest | (uint64_t)MT_REPLY << 32,
                      (uint64_t)(uint32_t)id << 32, 0, rcv, 0 };
    uint64_t kr = mac_mach_msg2(c, a);
    memcpy(m->w, mac_host(buf), sizeof m->w);
    return kr;
}

/** @brief The reply's return code after checking a simple reply's header, NDR and trailer (size: the reply size, 0
 * for a 36-byte error reply or whatever size the reply has when it succeeded). */
static inline int32_t mt_simple(const msg *m, int32_t id, uint32_t bits)
{
    uint32_t size = W(m, 4);
    EXPECT(W(m, 0), bits);
    EXPECT(W(m, 8), 0u);
    EXPECT(W(m, 12), (uint32_t)MT_REPLY);
    EXPECT(W(m, 20), (uint32_t)(id + 100));
    EXPECT(W(m, 24), 0u);
    EXPECT(W(m, 28), 1u);
    EXPECT(W(m, size), 0u);
    EXPECT(W(m, size + 4), 8u);
    if (W(m, 32))
        EXPECT(size, 36u);
    return (int32_t)W(m, 32);
}

/** @brief Checks a complex reply's header and trailer. */
static inline void mt_complex(const msg *m, int32_t id, uint32_t size, uint32_t ndesc)
{
    EXPECT(W(m, 0), 0x80001200u);
    EXPECT(W(m, 4), size);
    EXPECT(W(m, 12), (uint32_t)MT_REPLY);
    EXPECT(W(m, 20), (uint32_t)(id + 100));
    EXPECT(W(m, 24), ndesc);
    EXPECT(W(m, size), 0u);
    EXPECT(W(m, size + 4), 8u);
}

static inline uint32_t mt_type(uint32_t name)
{
    uint32_t t = 0;
    return mac_ipc_type(name, &t) == 0 ? t : 0xffffffffu;
}

static inline uint32_t mt_urefs(uint32_t name)
{
    uint32_t n = 0;
    return mac_ipc_get_refs(name, MAC_RIGHT_SEND, &n) == 0 ? n : 0xffffffffu;
}

/** @brief A receive right with one send right under the same name. */
static inline uint32_t mt_port(void)
{
    uint32_t n = 0;
    if (mac_ipc_allocate(MAC_RIGHT_RECEIVE, &n) != 0)
        return 0;
    mac_ipc_insert_right(n, n, MAC_MSGT_MAKE_SEND);
    return n;
}

#endif
