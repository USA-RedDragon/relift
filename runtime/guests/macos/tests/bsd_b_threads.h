/**
 * @file bsd_b_threads.h
 * @brief The threads bsd_b_cases.h's scenarios start when they run through relift's layer: each a runtime thread
 * (rl_thread_spawn) with its own Mach thread port in the task's space and its own mac_bthread record, as a guest
 * thread has. BT_THREAD_ENTER, when the driver defines it, runs first on the new thread with its rl_thread.
 */
#ifndef RL_MAC_BSD_B_THREADS_H
#define RL_MAC_BSD_B_THREADS_H

#include "bsd_b_cases.h"
#include "mac_priv.h"
#include "mach_ipc.h"

#include <stdlib.h>
#include <unistd.h>

enum { BT_THREADS = 64 };

typedef struct bt_thread {
    struct rl_thread *rt;
    void (*fn)(void *);
    void *arg;
    mac_bthread *bt;
} bt_thread;

static bt_thread bt_threads[BT_THREADS];
static int bt_nthreads;
static uint64_t bt_next_object = 0x7000;
static _Thread_local uint32_t bt_my_port;

static void bt_body(struct rl_thread *rt)
{
    bt_thread *t = rt->guest;
    mac_bthread_bind(t->bt);
    bt_my_port = t->bt->port;
#ifdef BT_THREAD_ENTER
    BT_THREAD_ENTER(rt);
#endif
    t->fn(t->arg);
}

static int bt_spawn(void (*fn)(void *), void *arg)
{
    if (bt_nthreads >= BT_THREADS)
        return -1;
    int h = bt_nthreads++;
    bt_thread *t = &bt_threads[h];
    uint64_t object = __atomic_add_fetch(&bt_next_object, 1, __ATOMIC_SEQ_CST);
    t->bt = mac_bthread_add(object);
    t->rt = rl_thread_alloc();
    if (!t->bt || !t->rt)
        return -1;
    t->bt->port = mac_ipc_kernel_send(MAC_KO_THREAD, object);
    t->fn = fn;
    t->arg = arg;
    t->rt->guest = t;
    return rl_thread_spawn(t->rt, bt_body) == 0 ? h : -1;
}

static void bt_join(int h)
{
    bt_thread *t = &bt_threads[h];
    rl_thread_join(t->rt);
    rl_thread_free(t->rt);
    mac_bthread_remove(t->bt);
    t->rt = NULL;
}

static uint32_t bt_self_port(void) { return bt_my_port ? bt_my_port : MAC_NAME_THREAD; }

static void *bt_ptr(uint64_t at) { return mac_host(at); }

static void bt_nap(void) { rl_sleep_ns(1000000); }

static void bt_threads_reset(void) { bt_nthreads = 0; }

#endif
