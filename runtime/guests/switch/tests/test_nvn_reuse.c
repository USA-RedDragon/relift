#ifdef RL_CHECKS
#include "nvn/nvn_async.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_sched.h"
#include "nvn/nvn_vk.h"
#include "tc.h"

#include <relift/window.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct reuse_case {
    rl_ctx *c;
    uint64_t queue, at, pool, sync;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool reused, early, posted;
} reuse_case;

static void resume_draw(void *arg)
{
    reuse_case *p = arg;
    nvn_vk_pump(p->c, t_mem());
}

static void *release_draw(void *arg)
{
    reuse_case *p = arg;
    struct timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_nsec += 300000000;
    end.tv_sec += end.tv_nsec / 1000000000;
    end.tv_nsec %= 1000000000;
    pthread_mutex_lock(&p->mu);
    while (!p->reused && !pthread_cond_timedwait(&p->cv, &p->mu, &end))
        ;
    p->early = p->reused;
    __atomic_store_n((uint32_t *)(t_mem() + p->at + 256), 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&p->mu);
    p->posted = nvn_event_post(resume_draw, p);
    return NULL;
}

static void reuse_after_completion(bool present)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 128, at = (heap + 0x1ffff) & ~0xffffull;
    CHECK(heap && nvn_pool_make(pool, at, 0x40000, 0));
    reuse_case p = { .c = nvn_async_snapshot(c), .queue = heap + 512, .at = at, .pool = pool,
                     .sync = heap + 1024, .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };
    CHECK(p.c);
    c->x[30] = 0x7000000;
    c->x[0] = p.sync;
    CHECK_EQ(nvnh_nvnSyncInitialize(c, t_mem()), c->x[30]);
    nvn_render_thread_force(1);
    nvn_rt_ahead_force(1);
    uint64_t waits = nvn_vk_replay_waits();
    c->x[0] = p.queue;
    CHECK_EQ(nvnh_nvnQueueFinish(c, t_mem()), c->x[30]);
    CHECK_EQ(nvn_vk_replay_waits(), waits);
    nvn_cmdset *s = calloc(1, sizeof *s + 3 * sizeof(nvn_cmd));
    CHECK(s);
    s->refs = 1;
    s->n = 3;
    memset(t_mem() + at, 0, 512);
    rl_st32(t_mem(), at + 4, 1);
    uint64_t gpu = nvn_pool_gpu(pool);
    s->cmds[0] = (nvn_cmd){ .op = NVN_CMD_WAIT_EVENT, .x = { 0, at + 256, NVN_EVENT_WAIT_EQUAL, 1 } };
    s->cmds[1] = (nvn_cmd){ .op = NVN_CMD_DRAW_ELEMENTS_INDIRECT, .x = { 0, 4, 1, gpu + 512, gpu } };
    s->cmds[2] = (nvn_cmd){ .op = NVN_CMD_FENCE_SYNC, .x = { 0, p.sync } };
    CHECK_EQ(nvn_vk_run(c, t_mem(), p.queue, s), RL_OK);
    CHECK(!nvn_sync_is_signaled(p.sync));
    uint64_t tex = heap + 2048;
    if (present) {
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 16, .height = 16, .depth = 1, .levels = 1,
                           .flags = 1u << 4, .stride = 64, .pool = pool, .offset = 0x10000 };
        CHECK(nvn_tex_layout(&d) && nvn_texture_record(tex, &d, NULL));
    }
    pthread_t producer;
    CHECK_EQ(pthread_create(&producer, NULL, release_draw, &p), 0);
    c->x[0] = p.queue;
    nvn_vk_replay_warn_ns_for_test(50000000);
    uint64_t ret = present ? (uint64_t)nvn_present(c, t_mem(), p.queue, tex, (const int32_t[4]){0}, 0)
                           : nvnh_nvnQueueFinish(c, t_mem());
    nvn_vk_replay_warn_ns_for_test(5000000000ull);
    pthread_mutex_lock(&p.mu);
    rl_st32(t_mem(), at + 4, 17);
    p.reused = true;
    pthread_cond_signal(&p.cv);
    pthread_mutex_unlock(&p.mu);
    pthread_join(producer, NULL);
    nvn_async_drain();
    uint64_t parked_waits = nvn_vk_replay_waits() - waits;
    fprintf(stderr, "device=%s reused-before-release=%d idle-replay-waits=0 parked-replay-waits=%llu\n",
            g.name, p.early, (unsigned long long)parked_waits);
    CHECK_EQ(parked_waits, 1);
    CHECK(present || nvn_vk_seq_met(nvn_vk_fence_seq()));
    CHECK_EQ(ret, present ? RL_OK : c->x[30]);
    CHECK(p.posted && nvn_sync_is_signaled(p.sync));
    nvn_cmdset_release(s);
    nvn_rt_ahead_force(-1);
    nvn_render_thread_force(-1);
    c->x[0] = p.sync;
    nvnh_nvnSyncFinalize(c, t_mem());
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
    free(p.c);
    pthread_cond_destroy(&p.cv);
    pthread_mutex_destroy(&p.mu);
    CHECK(!p.early);
}

TEST(nvn_reuse_queue_finish) { reuse_after_completion(false); }
TEST(nvn_reuse_present) { reuse_after_completion(true); }

typedef struct parallel_finishes {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    unsigned returned;
} parallel_finishes;

typedef struct finisher {
    rl_ctx *c;
    parallel_finishes *group;
    uint64_t ret;
} finisher;

static void *finish_parallel(void *arg)
{
    finisher *f = arg;
    f->ret = nvnh_nvnQueueFinish(f->c, t_mem());
    pthread_mutex_lock(&f->group->mu);
    f->group->returned++;
    pthread_cond_broadcast(&f->group->cv);
    pthread_mutex_unlock(&f->group->mu);
    return NULL;
}

static nvn_cmdset *wait_event_set(uint64_t word)
{
    nvn_cmdset *s = calloc(1, sizeof *s + sizeof(nvn_cmd));
    if (s) {
        s->refs = 1;
        s->n = 1;
        s->cmds[0] = (nvn_cmd){ .op = NVN_CMD_WAIT_EVENT, .x = { 0, word, NVN_EVENT_WAIT_EQUAL, 1 } };
    }
    return s;
}

static _Atomic unsigned exit_code;

static void test_exit_hook(uint32_t code) { atomic_store(&exit_code, code); }

static void exit_ends_finish(bool worker, bool window)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t queue = t_heap(c, 0x200000), word = queue + 256;
    CHECK(queue);
    rl_st32(t_mem(), word, 0);
    nvn_cmdset *set = wait_event_set(word);
    CHECK(set);
    nvn_render_thread_force(worker);
    CHECK_EQ(nvn_vk_run(c, t_mem(), queue, set), RL_OK);
    c->x[0] = queue;
    c->x[30] = 0x7000000;
    parallel_finishes done = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };
    finisher f = { nvn_async_snapshot(c), &done, 0 };
    CHECK(f.c);
    uint64_t waits = nvn_vk_replay_waits(), start;
    atomic_store(&exit_code, UINT32_MAX);
    rl_set_exit_hook(test_exit_hook);
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, finish_parallel, &f), 0);
    bool entered = nvn_vk_await_replay_waits_for_test(waits + 1, 2000);
    start = rl_clock_ns();
    if (window)
        rl_window_emit(NULL, RL_WINDOW_CLOSE);
    else
        rl_process_exit(71);
    struct timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_sec += 2;
    pthread_mutex_lock(&done.mu);
    while (!done.returned && !pthread_cond_timedwait(&done.cv, &done.mu, &end)) {
    }
    bool ended = done.returned != 0;
    pthread_mutex_unlock(&done.mu);
    uint64_t elapsed = rl_clock_ns() - start;
    uint32_t event = __atomic_load_n((uint32_t *)(t_mem() + word), __ATOMIC_ACQUIRE);
    __atomic_store_n((uint32_t *)(t_mem() + word), 1, __ATOMIC_RELEASE);
    pthread_join(thread, NULL);
    rl_set_exit_hook(NULL);
    nvn_async_drain();
    nvn_vk_pump(c, t_mem());
    nvn_cmdset_release(set);
    nvn_render_thread_force(-1);
    fprintf(stderr, "device=%s finish-exit worker=%d close=%d latency-ns=%llu\n", g.name, worker, window,
            (unsigned long long)elapsed);
    CHECK(entered && ended);
    CHECK_EQ(event, 0);
    CHECK_EQ(f.ret, RL_PENDING);
    CHECK_EQ(f.c->pend.kind, RL_PEND_EXIT_THREAD);
    CHECK_EQ(atomic_load(&exit_code), window ? 0u : 71u);
    free(f.c);
    pthread_cond_destroy(&done.cv);
    pthread_mutex_destroy(&done.mu);
}

TEST(nvn_reuse_finish_process_exit_worker) { exit_ends_finish(true, false); }
TEST(nvn_reuse_finish_close_worker) { exit_ends_finish(true, true); }
TEST(nvn_reuse_finish_process_exit_inline) { exit_ends_finish(false, false); }
TEST(nvn_reuse_finish_close_inline) { exit_ends_finish(false, true); }

#define EXIT_SLOT(i) static void test_exit_slot_##i(void) { atomic_store(&exit_code, i); }
EXIT_SLOT(0)
EXIT_SLOT(1)
EXIT_SLOT(2)
EXIT_SLOT(3)
EXIT_SLOT(4)
EXIT_SLOT(5)
EXIT_SLOT(6)
EXIT_SLOT(7)
#undef EXIT_SLOT

TEST(nvn_reuse_finish_with_full_exit_callback_slots_stops_without_waiting)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t queue = t_heap(c, 0x200000), word = queue + 256;
    CHECK(queue);
    void (*const slots[])(void) = { test_exit_slot_0, test_exit_slot_1, test_exit_slot_2, test_exit_slot_3,
                                    test_exit_slot_4, test_exit_slot_5, test_exit_slot_6, test_exit_slot_7 };
    unsigned total = 0;
    for (size_t i = 0; i < sizeof slots / sizeof *slots; i++)
        total += rl_at_process_exit(slots[i]);
    CHECK(total > 0);
    nvn_cmdset *set = wait_event_set(word);
    CHECK(set);
    rl_st32(t_mem(), word, 0);
    CHECK_EQ(nvn_vk_run(c, t_mem(), queue, set), RL_OK);
    c->x[0] = queue;
    uint64_t waits = nvn_vk_replay_waits();
    uint64_t ret = nvnh_nvnQueueFinish(c, t_mem());
    CHECK_EQ(ret, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(nvn_vk_replay_waits(), waits);
    nvn_cmdset_release(set);
}

typedef struct delayed_signal {
    rl_ctx *c;
    const nvn_cmdset *set;
    uint64_t queue, elapsed;
    int submit_rc;
} delayed_signal;

static void signal_after_delay(void *arg)
{
    delayed_signal *s = arg;
    uint64_t start = rl_clock_ns();
    rl_sleep_ns(50000000);
    s->elapsed = rl_clock_ns() - start;
    s->submit_rc = nvn_vk_run(s->c, t_mem(), s->queue, s->set);
}

typedef struct held_submit {
    rl_ctx *c;
    const nvn_cmdset *set;
    uint64_t queue;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool release;
    int rc;
} held_submit;

static void held_submit_run(void *arg)
{
    held_submit *s = arg;
    pthread_mutex_lock(&s->mu);
    while (!s->release)
        pthread_cond_wait(&s->cv, &s->mu);
    pthread_mutex_unlock(&s->mu);
    s->rc = nvn_vk_run(s->c, t_mem(), s->queue, s->set);
}

typedef struct timed_acquire_wait {
    rl_ctx *c;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool in_wait;
    uint64_t result, status, elapsed;
} timed_acquire_wait;

static void observe_timed_acquire_wait(void *arg)
{
    timed_acquire_wait *w = arg;
    pthread_mutex_lock(&w->mu);
    w->in_wait = true;
    pthread_cond_signal(&w->cv);
    pthread_mutex_unlock(&w->mu);
}

static void *wait_on_timed_acquire(void *arg)
{
    timed_acquire_wait *w = arg;
    uint64_t start = rl_clock_ns();
    w->result = nvnh_nvnSyncWait(w->c, t_mem());
    w->elapsed = rl_clock_ns() - start;
    w->status = w->c->x[0];
    return NULL;
}

static void worker_present_wait(bool destroy, bool wait_cancel)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 128, at = (heap + 0x1ffff) & ~0xffffull;
    uint64_t queue = heap + 512, window = heap + 768, sync = heap + 1024, tex = heap + 2048;
    uint64_t word = at + 256, index = at + 512;
    CHECK(heap && nvn_pool_make(pool, at, 0x40000, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 16, .height = 16, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 64, .pool = pool, .offset = 0x10000 };
    CHECK(nvn_tex_layout(&d) && nvn_texture_record(tex, &d, NULL));
    CHECK(nvn_window_make_for_test(window, tex));
    c->x[30] = 0x7000000;
    c->x[0] = sync;
    CHECK_EQ(nvnh_nvnSyncInitialize(c, t_mem()), c->x[30]);
    rl_st32(t_mem(), word, 0);
    nvn_cmdset *first = wait_event_set(word), *report = wait_event_set(word);
    CHECK(first && report);
    report->cmds[0] = (nvn_cmd){ .op = NVN_CMD_REPORT_VALUE, .x = { 0, 1, nvn_pool_gpu(pool) + 256 } };
    held_submit lead = { .c = nvn_async_snapshot(c), .set = first, .queue = queue,
                         .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };
    held_submit producer = { .c = nvn_async_snapshot(c), .set = report, .queue = queue + 4096,
                             .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .release = true };
    CHECK(lead.c && producer.c);
    nvn_render_thread_force(1);
    nvn_rt_ahead_force(1);
    uint64_t barriers = nvn_vk_present_barriers();
    c->x[0] = queue;
    c->x[1] = window;
    c->x[2] = 0;
    CHECK_EQ(nvnh_nvnQueuePresentTexture(c, t_mem()), c->x[30]);
    nvn_async_drain();
    CHECK_EQ(nvn_vk_present_barriers(), barriers);
    uint64_t frames = g.presents;
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", held_submit_run, &lead, queue, first));
    c->x[0] = queue;
    c->x[1] = window;
    c->x[2] = 0;
    uint64_t presented = nvnh_nvnQueuePresentTexture(c, t_mem());
    pthread_mutex_lock(&lead.mu);
    lead.release = true;
    pthread_cond_broadcast(&lead.cv);
    pthread_mutex_unlock(&lead.mu);
    nvn_async_drain();
    bool early_frame = g.presents != frames;
    c->x[0] = window;
    c->x[1] = sync;
    c->x[2] = index;
    uint64_t acquired = nvnh_nvnWindowAcquireTexture(c, t_mem());
    nvn_async_drain();
    bool early_acquire = nvn_sync_is_signaled(sync);
    c->x[0] = queue;
    parallel_finishes done = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };
    finisher f = { nvn_async_snapshot(c), &done, 0 };
    CHECK(f.c);
    uint64_t waits = nvn_vk_replay_waits();
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, finish_parallel, &f), 0);
    bool finish_waited = nvn_vk_await_replay_waits_for_test(waits + 1, 2000);
    uint64_t finalized = c->x[30];
    timed_acquire_wait waiter = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };
    pthread_t waiting_thread;
    bool entered = false;
    if (wait_cancel) {
        waiter.c = nvn_async_snapshot(c);
        CHECK(waiter.c);
        waiter.c->x[0] = sync;
        waiter.c->x[1] = 3000000000ull;
        nvn_sync_watch_acquire_wait_for_test(observe_timed_acquire_wait, &waiter);
        CHECK_EQ(pthread_create(&waiting_thread, NULL, wait_on_timed_acquire, &waiter), 0);
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += 1;
        pthread_mutex_lock(&waiter.mu);
        while (!waiter.in_wait && !pthread_cond_timedwait(&waiter.cv, &waiter.mu, &deadline)) {}
        entered = waiter.in_wait;
        pthread_mutex_unlock(&waiter.mu);
    }
    if (destroy) {
        c->x[0] = window;
        finalized = nvnh_nvnWindowFinalize(c, t_mem());
    }
    if (wait_cancel) {
        pthread_join(waiting_thread, NULL);
        nvn_sync_watch_acquire_wait_for_test(NULL, NULL);
        fprintf(stderr, "device=%s timed canceled acquire entered=%d status=%llu elapsed-ns=%llu event=%u\n", g.name,
                entered, (unsigned long long)waiter.status, (unsigned long long)waiter.elapsed, rl_ld32(t_mem(), word));
    }
    bool posted = nvn_async_post_submit("nvnQueueSubmitCommands", held_submit_run, &producer, producer.queue, report);
    if (!posted)
        __atomic_store_n((uint32_t *)(t_mem() + word), 1, __ATOMIC_RELEASE);
    pthread_join(thread, NULL);
    nvn_async_drain();
    CHECK_EQ(presented, c->x[30]);
    CHECK_EQ(acquired, c->x[30]);
    CHECK_EQ(lead.rc, RL_OK);
    CHECK(posted && producer.rc == RL_OK);
    CHECK(!early_frame);
    CHECK(!early_acquire);
    CHECK(finish_waited);
    CHECK_EQ(f.ret, c->x[30]);
    CHECK_EQ(finalized, c->x[30]);
    CHECK_EQ(g.presents, frames + !destroy);
    CHECK_EQ(nvn_vk_present_barriers(), barriers + 1);
    fprintf(stderr, "device=%s normal-present-barriers=0 parked-present-barriers=1 destroyed=%d\n", g.name, destroy);
    CHECK_EQ(nvn_sync_is_signaled(sync), !destroy);
    CHECK_EQ(rl_ld32(t_mem(), index), 0);
    nvn_render_thread_force(-1);
    nvn_rt_ahead_force(-1);
    nvn_cmdset_release(first);
    nvn_cmdset_release(report);
    free(lead.c);
    free(producer.c);
    free(f.c);
    pthread_cond_destroy(&lead.cv);
    pthread_mutex_destroy(&lead.mu);
    pthread_cond_destroy(&producer.cv);
    pthread_mutex_destroy(&producer.mu);
    pthread_cond_destroy(&done.cv);
    pthread_mutex_destroy(&done.mu);
    pthread_mutex_destroy(&waiter.mu);
    pthread_cond_destroy(&waiter.cv);
    if (wait_cancel) {
        free(waiter.c);
        CHECK(entered);
        CHECK(waiter.elapsed < 2000000000ull);
        CHECK_EQ(waiter.result, c->x[30]);
        CHECK_EQ(waiter.status, 2u);
    }
}

TEST(nvn_reuse_finish_and_acquire_wait_for_a_present_parked_on_worker) { worker_present_wait(false, false); }
TEST(nvn_reuse_destroy_window_with_present_pending) { worker_present_wait(true, false); }
TEST(nvn_reuse_cancelled_acquire_does_not_satisfy_a_timed_wait) { worker_present_wait(true, true); }

TEST(nvn_reuse_parallel_finish_ignores_a_later_wait_on_the_same_queue)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t queue = t_heap(c, 0x200000), word = queue + 256, later = word + 4;
    CHECK(queue);
    rl_st32(t_mem(), word, 0);
    rl_st32(t_mem(), later, 0);
    nvn_cmdset *a = wait_event_set(word), *b = wait_event_set(later), *signal = wait_event_set(word);
    CHECK(a && b && signal);
    signal->cmds[0] = (nvn_cmd){ .op = NVN_CMD_SIGNAL_EVENT, .x = { 0, word, NVN_EVENT_SIGNAL_WRITE, 0, 0, 1 } };
    nvn_render_thread_force(1);
    nvn_rt_ahead_force(1);
    CHECK_EQ(nvn_vk_run(c, t_mem(), queue, a), RL_OK);
    c->x[0] = queue;
    c->x[30] = 0x7000000;
    parallel_finishes g2 = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };
    finisher f[2] = {{ nvn_async_snapshot(c), &g2, 0 }, { nvn_async_snapshot(c), &g2, 0 }};
    delayed_signal slow = { .c = nvn_async_snapshot(c), .set = signal, .queue = queue + 512 };
    CHECK(f[0].c && f[1].c && slow.c);
    pthread_t threads[2];
    nvn_vk_replay_warn_ns_for_test(20000000);
    uint64_t waits = nvn_vk_replay_waits();
    CHECK_EQ(pthread_create(&threads[0], NULL, finish_parallel, &f[0]), 0);
    CHECK_EQ(pthread_create(&threads[1], NULL, finish_parallel, &f[1]), 0);
    bool both_waiting = nvn_vk_await_replay_waits_for_test(waits + 2, 2000);
    int submit = nvn_vk_run(c, t_mem(), queue, b);
    bool posted = nvn_async_post_submit("nvnQueueSubmitCommands", signal_after_delay, &slow, slow.queue, signal);
    struct timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_sec += 2;
    pthread_mutex_lock(&g2.mu);
    while (g2.returned < 2 && !pthread_cond_timedwait(&g2.cv, &g2.mu, &end)) {
    }
    unsigned before_later = g2.returned;
    pthread_mutex_unlock(&g2.mu);
    __atomic_store_n((uint32_t *)(t_mem() + word), 1, __ATOMIC_RELEASE);
    __atomic_store_n((uint32_t *)(t_mem() + later), 1, __ATOMIC_RELEASE);
    pthread_join(threads[0], NULL);
    pthread_join(threads[1], NULL);
    nvn_async_drain();
    nvn_vk_pump(c, t_mem());
    nvn_cmdset_release(a);
    nvn_cmdset_release(b);
    nvn_cmdset_release(signal);
    nvn_vk_replay_warn_ns_for_test(5000000000ull);
    nvn_rt_ahead_force(-1);
    nvn_render_thread_force(-1);
    free(f[0].c);
    free(f[1].c);
    free(slow.c);
    pthread_cond_destroy(&g2.cv);
    pthread_mutex_destroy(&g2.mu);
    fprintf(stderr, "device=%s parallel-finishes=%u delayed-producer-ns=%llu\n", g.name, before_later,
            (unsigned long long)slow.elapsed);
    CHECK_EQ(submit, RL_OK);
    CHECK(posted);
    CHECK_EQ(slow.submit_rc, RL_OK);
    CHECK(slow.elapsed >= 20000000);
    CHECK(both_waiting);
    CHECK_EQ(before_later, 2);
    CHECK_EQ(f[0].ret, c->x[30]);
    CHECK_EQ(f[1].ret, c->x[30]);
}

typedef struct queued_present_check {
    rl_ctx *c;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool done;
    uint64_t result;
} queued_present_check;

static void *queue_second_present(void *arg)
{
    queued_present_check *p = arg;
    uint64_t ret = nvnh_nvnQueuePresentTexture(p->c, t_mem());
    pthread_mutex_lock(&p->mu);
    p->result = ret;
    p->done = true;
    pthread_cond_broadcast(&p->cv);
    pthread_mutex_unlock(&p->mu);
    return NULL;
}

TEST(nvn_reuse_ordinary_presents_do_not_wait_for_the_worker_fifo)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 128, at = (heap + 0x1ffff) & ~0xffffull;
    uint64_t queue = heap + 512, window = heap + 768, tex = heap + 2048, word = at + 256;
    CHECK(heap && nvn_pool_make(pool, at, 0x40000, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 16, .height = 16, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 64, .pool = pool, .offset = 0x10000 };
    CHECK(nvn_tex_layout(&d) && nvn_texture_record(tex, &d, NULL));
    CHECK(nvn_window_make_for_test(window, tex));
    c->x[30] = 0x7000000;
    c->x[0] = queue;
    c->x[1] = window;
    c->x[2] = 0;
    rl_st32(t_mem(), word, 1);
    nvn_cmdset *set = wait_event_set(word);
    CHECK(set);
    held_submit lead = { .c = nvn_async_snapshot(c), .set = set, .queue = queue,
                         .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };
    queued_present_check next = { .c = nvn_async_snapshot(c), .mu = PTHREAD_MUTEX_INITIALIZER,
                                  .cv = PTHREAD_COND_INITIALIZER };
    CHECK(lead.c && next.c);
    nvn_render_thread_force(1);
    nvn_rt_ahead_force(1);
    uint64_t barriers = nvn_vk_present_barriers();
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", held_submit_run, &lead, queue, set));
    uint64_t first = nvnh_nvnQueuePresentTexture(c, t_mem());
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, queue_second_present, &next), 0);
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 1;
    pthread_mutex_lock(&next.mu);
    while (!next.done && !pthread_cond_timedwait(&next.cv, &next.mu, &deadline)) {}
    bool before_release = next.done;
    pthread_mutex_unlock(&next.mu);
    pthread_mutex_lock(&lead.mu);
    lead.release = true;
    pthread_cond_broadcast(&lead.cv);
    pthread_mutex_unlock(&lead.mu);
    pthread_join(thread, NULL);
    nvn_async_drain();
    CHECK_EQ(first, c->x[30]);
    CHECK_EQ(next.result, c->x[30]);
    CHECK_EQ(lead.rc, RL_OK);
    CHECK_EQ(nvn_vk_present_barriers(), barriers);
    fprintf(stderr, "device=%s ordinary second present returned before FIFO release=%d parked barriers=0\n", g.name,
            before_release);
    nvn_render_thread_force(-1);
    nvn_rt_ahead_force(-1);
    free(lead.c);
    free(next.c);
    nvn_cmdset_release(set);
    pthread_cond_destroy(&lead.cv);
    pthread_mutex_destroy(&lead.mu);
    pthread_cond_destroy(&next.cv);
    pthread_mutex_destroy(&next.mu);
    CHECK(before_release);
}
#endif
