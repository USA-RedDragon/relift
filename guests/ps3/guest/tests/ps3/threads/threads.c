/**
 * @file threads.c
 * @brief relift's PPU threads and LV2 synchronization test (MIT): worker
 * threads add to counters under a mutex and a lightweight mutex, a producer
 * and a consumer pass values through two semaphores, a condition variable
 * and a lightweight condition variable signal completion, a thread sends
 * events through a port to a queue, and every joinable thread exits with a
 * value. Only totals and ordered results go to /dev_hdd0/tmp/threads.txt,
 * so the file is the same on every run.
 */

#include <stdio.h>
#include <string.h>

#include <ppu-lv2.h>

#include <lv2/cond.h>
#include <lv2/mutex.h>
#include <lv2/thread.h>
#include <sys/cond.h>
#include <sys/event_queue.h>
#include <sys/mutex.h>
#include <sys/sem.h>
#include <sys/systime.h>
#include <sys/thread.h>

#define WORKERS 4
#define ROUNDS 2000
#define ITEMS 1000
#define SLOTS 8
#define EVENTS 16
#define STACK 0x10000

static char out[4096];
static unsigned out_len;

static void put(const char *fmt, unsigned long long a, unsigned long long b)
{
    int n = snprintf(out + out_len, sizeof out - out_len, fmt, a, b);
    if (n > 0 && (unsigned)n < sizeof out - out_len)
        out_len += (unsigned)n;
}

static sys_mutex_t mtx;
static sys_lwmutex_t lw;
static volatile unsigned long long counter_mutex;
static volatile unsigned long long counter_lw;
static volatile unsigned long long weighted;

static sys_mutex_t done_mtx;
static sys_cond_t done_cond;
static volatile int done;

static sys_ppu_thread_t worker_ids[WORKERS];
static volatile sys_ppu_thread_t seen_ids[WORKERS];
static volatile s32 seen_prio[WORKERS];
static volatile u32 seen_stack[WORKERS];

static void worker(void *arg)
{
    unsigned k = (unsigned)(unsigned long)arg;
    sys_ppu_thread_t self = 0;
    s32 prio = 0;
    sys_ppu_thread_stack_t st;

    sysThreadGetId(&self);
    seen_ids[k] = self;
    sysThreadGetPriority(self, &prio);
    seen_prio[k] = prio;
    memset(&st, 0, sizeof st);
    sysThreadGetStackInformation(&st);
    seen_stack[k] = st.size;
    for (unsigned i = 0; i < ROUNDS; i++) {
        unsigned long long v;
        sysMutexLock(mtx, 0);
        v = counter_mutex;
        if ((i & 63) == 0)
            sysThreadYield();
        counter_mutex = v + 1;
        weighted += k + 1;
        sysMutexUnlock(mtx);
        sysLwMutexLock(&lw, 0);
        v = counter_lw;
        if ((i & 127) == 0)
            sysThreadYield();
        counter_lw = v + 2;
        sysLwMutexUnlock(&lw);
    }
    sysMutexLock(done_mtx, 0);
    done++;
    sysCondSignal(done_cond);
    sysMutexUnlock(done_mtx);
    sysThreadExit(100 + k);
}

static sys_sem_t sem_items, sem_slots;
static sys_lwmutex_t ring_lw;
static sys_lwcond_t ring_cond;
static volatile int consumer_done;
static unsigned ring[SLOTS];
static unsigned ring_head, ring_tail;
static volatile unsigned long long consumed_sum;
static volatile unsigned consumed_in_order;

static void producer(void *arg)
{
    (void)arg;
    for (unsigned v = 1; v <= ITEMS; v++) {
        sysSemWait(sem_slots, 0);
        ring[ring_head++ % SLOTS] = v;
        sysSemPost(sem_items, 1);
    }
    sysThreadExit(ITEMS);
}

static void consumer(void *arg)
{
    unsigned last = 0, ordered = 1;
    unsigned long long sum = 0;
    (void)arg;
    for (unsigned i = 0; i < ITEMS; i++) {
        unsigned v;
        sysSemWait(sem_items, 0);
        v = ring[ring_tail++ % SLOTS];
        sysSemPost(sem_slots, 1);
        if (v != last + 1)
            ordered = 0;
        last = v;
        sum += v;
    }
    consumed_sum = sum;
    consumed_in_order = ordered;
    sysLwMutexLock(&ring_lw, 0);
    consumer_done = 1;
    sysLwCondSignal(&ring_cond);
    sysLwMutexUnlock(&ring_lw);
    sysThreadExit(sum & 0xffff);
}

static sys_event_port_t port;

static void sender(void *arg)
{
    (void)arg;
    for (unsigned long long i = 0; i < EVENTS; i++)
        sysEventPortSend(port, i, i * i, 0xabcULL);
    sysThreadExit(EVENTS);
}

static volatile int detached_ran;

static void detached(void *arg)
{
    (void)arg;
    detached_ran = 1;
    sysThreadExit(0);
}

int main(void)
{
    sys_mutex_attr_t ma;
    sys_cond_attr_t ca;
    sys_lwmutex_attr_t la;
    sys_lwcond_attr_t lca;
    sys_sem_attr_t sa;
    sys_event_queue_attr_t qa;
    sys_event_queue_t queue;
    sys_ppu_thread_t prod, cons, send, det, self = 0;
    u64 exit_value = 0;
    s32 sem_value = -1, main_prio = 0;
    u64 t0, t1;
    FILE *f;

    t0 = sysGetSystemTime();
    sysThreadGetId(&self);
    sysThreadGetPriority(self, &main_prio);
    put("main id nonzero %llu priority known %llu\n", self != 0, main_prio >= 0);

    sysMutexAttrInitialize(ma);
    sysMutexCreate(&mtx, &ma);
    sysMutexCreate(&done_mtx, &ma);
    memset(&ca, 0, sizeof ca);
    ca.attr_pshared = SYS_COND_ATTR_PSHARED;
    sysCondCreate(&done_cond, done_mtx, &ca);
    memset(&la, 0, sizeof la);
    la.attr_protocol = SYS_LWMUTEX_PROTOCOL_PRIO;
    la.attr_recursive = SYS_LWMUTEX_ATTR_NOT_RECURSIVE;
    sysLwMutexCreate(&lw, &la);
    sysLwMutexCreate(&ring_lw, &la);
    memset(&lca, 0, sizeof lca);
    sysLwCondCreate(&ring_cond, &ring_lw, &lca);

    for (unsigned k = 0; k < WORKERS; k++)
        sysThreadCreate(&worker_ids[k], worker, (void *)(unsigned long)k, 1000 + k, STACK, THREAD_JOINABLE,
                        "worker");
    sysThreadSetPriority(worker_ids[0], 1000);
    sysMutexLock(done_mtx, 0);
    while (done < WORKERS)
        sysCondWait(done_cond, 0);
    sysMutexUnlock(done_mtx);
    for (unsigned k = 0; k < WORKERS; k++) {
        exit_value = 0;
        sysThreadJoin(worker_ids[k], &exit_value);
        put("worker %llu exit %llu\n", k, exit_value);
    }
    put("mutex counter %llu weighted %llu\n", counter_mutex, weighted);
    put("lwmutex counter %llu expected %llu\n", counter_lw, 2ULL * WORKERS * ROUNDS);
    {
        unsigned distinct = 1, matches = 1;
        for (unsigned a = 0; a < WORKERS; a++) {
            if (seen_ids[a] != worker_ids[a] || seen_ids[a] == self)
                matches = 0;
            for (unsigned b = a + 1; b < WORKERS; b++)
                if (seen_ids[a] == seen_ids[b])
                    distinct = 0;
        }
        put("thread ids distinct %llu match create %llu\n", distinct, matches);
    }
    for (unsigned k = 0; k < WORKERS; k++)
        put("worker %llu stack ok %llu\n", k, seen_stack[k] >= STACK);
    for (unsigned k = 1; k < WORKERS; k++)
        put("worker %llu priority %llu\n", k, (unsigned long long)seen_prio[k]);

    memset(&sa, 0, sizeof sa);
    sa.attr_protocol = SYS_SEM_ATTR_PROTOCOL;
    sa.attr_pshared = SYS_SEM_ATTR_PSHARED;
    sysSemCreate(&sem_items, &sa, 0, SLOTS);
    sysSemCreate(&sem_slots, &sa, SLOTS, SLOTS);
    sysThreadCreate(&cons, consumer, NULL, 1500, STACK, THREAD_JOINABLE, "consumer");
    sysThreadCreate(&prod, producer, NULL, 1500, STACK, THREAD_JOINABLE, "producer");
    sysLwMutexLock(&ring_lw, 0);
    while (!consumer_done)
        sysLwCondWait(&ring_cond, 0);
    sysLwMutexUnlock(&ring_lw);
    sysThreadJoin(prod, &exit_value);
    put("producer exit %llu\n", exit_value, 0);
    sysThreadJoin(cons, &exit_value);
    put("consumer exit %llu sum %llu\n", exit_value, consumed_sum);
    put("consumer in order %llu\n", consumed_in_order, 0);
    sysSemGetValue(sem_slots, &sem_value);
    put("free slots %llu trywait empty %llu\n", (unsigned long long)sem_value, sysSemTryWait(sem_items) != 0);
    sysSemDestroy(sem_items);
    sysSemDestroy(sem_slots);

    memset(&qa, 0, sizeof qa);
    qa.attr_protocol = SYS_EVENT_QUEUE_FIFO;
    qa.type = SYS_EVENT_QUEUE_PPU;
    sysEventQueueCreate(&queue, &qa, SYS_EVENT_QUEUE_KEY_LOCAL, 32);
    sysEventPortCreate(&port, SYS_EVENT_PORT_LOCAL, 0x5245u);
    sysEventPortConnectLocal(port, queue);
    sysThreadCreate(&send, sender, NULL, 1200, STACK, THREAD_JOINABLE, "sender");
    {
        unsigned long long sum1 = 0, sum2 = 0, ordered = 1, tag = 1;
        for (unsigned long long i = 0; i < EVENTS; i++) {
            sys_event_t ev;
            memset(&ev, 0, sizeof ev);
            sysEventQueueReceive(queue, &ev, 0);
            if (ev.data_1 != i)
                ordered = 0;
            if (ev.data_3 != 0xabcULL || ev.source != 0x5245u)
                tag = 0;
            sum1 += ev.data_1;
            sum2 += ev.data_2;
        }
        put("events data1 sum %llu data2 sum %llu\n", sum1, sum2);
        put("events in order %llu tagged %llu\n", ordered, tag);
    }
    sysThreadJoin(send, &exit_value);
    put("sender exit %llu\n", exit_value, 0);
    sysEventPortDisconnect(port);
    sysEventPortDestroy(port);
    sysEventQueueDestroy(queue, 0);

    sysThreadCreate(&det, detached, NULL, 1200, STACK, 0, "detached");
    while (!detached_ran)
        sysUsleep(1000);
    put("detached ran %llu\n", detached_ran, 0);

    sysCondDestroy(done_cond);
    sysMutexDestroy(done_mtx);
    sysMutexDestroy(mtx);
    sysLwCondDestroy(&ring_cond);
    sysLwMutexDestroy(&ring_lw);
    sysLwMutexDestroy(&lw);
    sysUsleep(2000);
    t1 = sysGetSystemTime();
    put("time advanced %llu\n", t1 >= t0 + 2000, 0);

    f = fopen("/dev_hdd0/tmp/threads.txt", "wb");
    if (f) {
        fwrite(out, 1, out_len, f);
        fclose(f);
    }
    return 0;
}
