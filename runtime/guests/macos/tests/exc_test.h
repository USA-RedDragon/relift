/**
 * @file exc_test.h
 * @brief A Mach exception handler for the tests (arm64 and x86_64): a host thread bound to a guest thread of its own
 * that receives exception messages on a port with mach_msg2, records each and answers it with the return code the
 * test asks for, a state reply moving the pc (oracle exc1.c on Mac14,3, macOS 26.4.1).
 */
#ifndef RL_MACOS_TESTS_EXC_TEST_H
#define RL_MACOS_TESTS_EXC_TEST_H

#include "mig_test.h"

#include <pthread.h>
#include <stdatomic.h>
#if !defined(_WIN32)
#include <unistd.h>
#endif

/** @brief One message a handler took: its header and body words as the receiver sees them. */
typedef struct exc_seen {
    uint32_t w[400];
} exc_seen;

/** @brief A handler on port: the return codes for the messages in turn (the last repeats), the pc a state reply sets
 * and the word put in the state's first register, whether it destroys the reply right instead of answering, and a
 * descriptor each message's first 128 bytes are written to before the answer (0 for none). */
typedef struct exc_handler {
    uint32_t port;
    int32_t ret[4];
    uint64_t new_pc;
    uint64_t new_x0;
    bool drop;
    int out;
    struct rl_thread *t;
    pthread_t host;
    atomic_int count;
    atomic_int stop;
    atomic_int ready;
    exc_seen seen[4];
} exc_handler;

/** @brief The handler's scratch buffer in guest memory: past the request scratch. */
static inline uint64_t exc_buf(void) { return mt_scratch() + 0x2000; }

static void *exc_main(void *arg)
{
    exc_handler *h = arg;
    rl_thread_bind(h->t);
    rl_ctx *c = h->t->ctx;
    atomic_store(&h->ready, 1);
    uint64_t buf = exc_buf();
    while (!atomic_load(&h->stop)) {
        uint64_t a[8] = { buf, 0x102ull, 0, 0, 0, (uint64_t)h->port << 32, 0x2000, 50 };
        uint64_t kr = mac_mach_msg2(c, a);
        if (kr == 0x10004003u)
            continue;
        if (kr)
            break;
        uint32_t *w = (uint32_t *)mac_host(buf);
        int n = atomic_load(&h->count);
        if (n < 4)
            memcpy(h->seen[n].w, w, sizeof h->seen[n].w);
        int32_t ret = h->ret[n < 4 ? n : 3];
        int32_t id = (int32_t)w[5];
        uint32_t reply = w[2];
        atomic_fetch_add(&h->count, 1);
        if (h->out > 0 && write(h->out, w, 128) != 128)
            break;
        if (h->drop) {
            mac_ipc_deallocate(reply);
            continue;
        }
        bool state = id == 2402 || id == 2403 || id == 2406 || id == 2407 || id == 2410;
        uint32_t r[400] = { 0 };
        uint32_t size = 36;
        r[7] = 1;
        r[8] = (uint32_t)ret;
        if (state) {
            uint32_t off = (w[0] & 0x80000000u) ? 28 + 12 * w[6] : 24;
            off += 8 + (id == 2410 ? 8 : 0);
            bool c64 = id >= 2405;
            off += 8 + (c64 ? 16 : 8);
            uint32_t fl = w[off / 4], cnt = w[off / 4 + 1];
            r[9] = fl;
            r[10] = cnt;
            memcpy(&r[11], &w[off / 4 + 2], 4 * cnt);
#if defined(RL_MAC_X64)
            unsigned pcw = 32;
#else
            unsigned pcw = 64;
#endif
            r[11 + pcw] = (uint32_t)h->new_pc;
            r[11 + pcw + 1] = (uint32_t)(h->new_pc >> 32);
            r[11] = (uint32_t)h->new_x0;
            r[12] = (uint32_t)(h->new_x0 >> 32);
            size = 44 + 4 * cnt;
        }
        r[0] = 0x12;
        r[1] = size;
        r[2] = reply;
        r[5] = (uint32_t)(id + 100);
        memcpy(mac_host(buf), r, size);
        uint64_t s[8] = { buf, 0x800000001ull, 0x12 | (uint64_t)size << 32, reply, (uint64_t)(uint32_t)(id + 100) << 32,
                          0, 0, 0 };
        mac_mach_msg2(c, s);
    }
    rl_thread_bind(NULL);
    return NULL;
}

/** @brief Starts h on its port. */
static inline bool exc_start(exc_handler *h)
{
    h->t = rl_thread_alloc();
    if (!h->t || pthread_create(&h->host, NULL, exc_main, h) != 0)
        return false;
    while (!atomic_load(&h->ready))
        rl_host_yield();
    return true;
}

static inline void exc_stop(exc_handler *h)
{
    atomic_store(&h->stop, 1);
    pthread_join(h->host, NULL);
    rl_thread_free(h->t);
}

/** @brief set_exception_ports (3413 on the task port, 3613 on a thread port) for mask with behavior and flavor; the
 * return code. */
static inline int32_t exc_set(rl_ctx *c, uint32_t target, int32_t id, uint32_t port, uint32_t mask, uint32_t behavior,
                              uint32_t flavor)
{
    msg m;
    uint32_t v[3] = { mask, behavior, flavor };
    PORT_REQ(&m, target, port, port ? MAC_MSGT_MAKE_SEND : 0, v, 3);
    EXPECT(mt_send(c, &m, id, sizeof m.w), 0u);
    return (int32_t)W(&m, 32);
}

#endif
