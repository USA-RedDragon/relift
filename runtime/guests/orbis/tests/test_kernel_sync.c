#include "../orbis.h"
#include "runner.h"

#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <pthread.h>
#include <sched.h>
#endif

#define KERR(e) (UINT32_C(0x80020000) | (e))

static uint32_t call(const char *name, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
    for (size_t i = 0; i < rl_orbis_hle_count; ++i) {
        const rl_orbis_hle *h = &rl_orbis_hle_table[i];
        if (strcmp(h->name, name) == 0) {
            rl_orbis_call k = { .mem = rl_orbis_mem(), .a = { a, b, c, d, e, f } };
            return (uint32_t)h->fn(&k);
        }
    }
    return UINT32_MAX;
}

static uint64_t scratch(void)
{
    rl_orbis_set_bits(34);
    if (rl_orbis_init(NULL) != 0)
        return 0;
    uint64_t s = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    return s && rl_orbis_write(s + 16, "sync", 5) ? s : 0;
}

TEST(orbis_kernel_event_flags_match_64_bits_and_clear_selected_bits)
{
    const uint64_t bit = UINT64_C(1) << 48;
    uint64_t s = scratch();
    CHECK(s != 0);
    CHECK_EQ(call("sceKernelCreateEventFlag", s, s + 16, 0x21, 2, 0, 0), 0);
    uint64_t h = rl_orbis_ld64(s);
    CHECK(h != 0);
    CHECK_EQ(call("sceKernelPollEventFlag", h, bit | 2, 1, 0, 0, 0), KERR(RL_ORBIS_EBUSY));
    CHECK_EQ(call("sceKernelSetEventFlag", h, bit | 4, 0, 0, 0, 0), 0);
    CHECK_EQ(call("sceKernelWaitEventFlag", h, bit | 2, 0x21, s + 32, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(s + 32), bit | 6);
    CHECK_EQ(call("sceKernelPollEventFlag", h, bit | 4, 0x12, s + 32, 0, 0), 0);
    CHECK_EQ(rl_orbis_ld64(s + 32), 4);
    CHECK_EQ(call("sceKernelPollEventFlag", h, 4, 2, 0, 0, 0), KERR(RL_ORBIS_EBUSY));
    CHECK_EQ(call("sceKernelDeleteEventFlag", h, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(call("sceKernelSetEventFlag", h, 4, 0, 0, 0, 0), KERR(RL_ORBIS_ESRCH));
}

TEST(orbis_kernel_semaphores_consume_counts_and_reject_overflow)
{
    uint64_t s = scratch();
    CHECK(s != 0);
    CHECK_EQ(call("sceKernelCreateSema", s, s + 16, 1, 1, 3, 0), 0);
    uint64_t h = rl_orbis_ld64(s);
    CHECK(h != 0);
    CHECK_EQ(call("sceKernelPollSema", h, 2, 0, 0, 0, 0), KERR(RL_ORBIS_EBUSY));
    CHECK_EQ(call("sceKernelSignalSema", h, 3, 0, 0, 0, 0), KERR(RL_ORBIS_EINVAL));
    CHECK_EQ(call("sceKernelSignalSema", h, 2, 0, 0, 0, 0), 0);
    CHECK_EQ(call("sceKernelWaitSema", h, 2, 0, 0, 0, 0), 0);
    CHECK_EQ(call("sceKernelPollSema", h, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(call("sceKernelPollSema", h, 1, 0, 0, 0, 0), KERR(RL_ORBIS_EBUSY));
    CHECK_EQ(call("sceKernelDeleteSema", h, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(call("sceKernelSignalSema", h, 1, 0, 0, 0, 0), KERR(RL_ORBIS_ESRCH));
}

TEST(orbis_kernel_sync_timeouts_write_guest_microseconds_and_preserve_counts)
{
    uint64_t s = scratch();
    CHECK(s != 0);
    CHECK_EQ(call("sceKernelCreateSema", s, s + 16, 1, 1, 2, 0), 0);
    uint64_t sem = rl_orbis_ld64(s);
    CHECK_EQ(call("sceKernelCreateEventFlag", s, s + 16, 0x11, 1, 0, 0), 0);
    uint64_t flag = rl_orbis_ld64(s);
    uint32_t us = 15000;
    CHECK(rl_orbis_write(s + 48, &us, sizeof us));
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(call("sceKernelWaitSema", sem, 2, s + 48, 0, 0, 0), KERR(RL_ORBIS_ETIMEDOUT));
    CHECK(rl_clock_ns() - t0 >= 10000000);
    CHECK(rl_orbis_read(s + 48, &us, sizeof us));
    CHECK_EQ(us, 0);
    CHECK_EQ(call("sceKernelWaitEventFlag", flag, 2, 0x12, s + 32, s + 48, 0), KERR(RL_ORBIS_ETIMEDOUT));
    CHECK_EQ(rl_orbis_ld64(s + 32), 1);
    CHECK_EQ(call("sceKernelPollSema", sem, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(call("sceKernelPollEventFlag", flag, 1, 1, 0, 0, 0), 0);
    CHECK_EQ(call("sceKernelPollSema", flag, 1, 0, 0, 0, 0), KERR(RL_ORBIS_ESRCH));
    CHECK_EQ(call("sceKernelDeleteEventFlag", flag, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(call("sceKernelDeleteSema", sem, 0, 0, 0, 0, 0), 0);
}

#ifndef _WIN32
typedef struct flag_wait {
    uint64_t handle;
    uint64_t out;
    uint32_t result;
} flag_wait;

static void *wait_on_flag(void *data)
{
    flag_wait *w = data;
    w->result = call("sceKernelWaitEventFlag", w->handle, 1, 0x21, w->out, w->out + 16, 0);
    return NULL;
}

TEST(orbis_kernel_single_flag_wakes_on_set_or_delete)
{
    uint64_t s = scratch();
    CHECK(s != 0);
    for (unsigned deleted = 0; deleted < 2; ++deleted) {
        CHECK_EQ(call("sceKernelCreateEventFlag", s, s + 16, 0x11, 0, 0, 0), 0);
        flag_wait w = { .handle = rl_orbis_ld64(s), .out = s + 32 };
        uint32_t us = 2000000;
        CHECK(rl_orbis_write(w.out + 16, &us, sizeof us));
        pthread_t thread;
        CHECK_EQ(pthread_create(&thread, NULL, wait_on_flag, &w), 0);
        uint64_t t0 = rl_clock_ns();
        uint32_t poll;
        do {
            poll = call("sceKernelPollEventFlag", w.handle, 1, 1, 0, 0, 0);
            sched_yield();
        } while (poll == KERR(RL_ORBIS_EBUSY) && rl_clock_ns() - t0 < 1000000000);
        uint32_t wake = deleted ? call("sceKernelDeleteEventFlag", w.handle, 0, 0, 0, 0, 0)
                                : call("sceKernelSetEventFlag", w.handle, 3, 0, 0, 0, 0);
        CHECK_EQ(pthread_join(thread, NULL), 0);
        CHECK_EQ(poll, KERR(RL_ORBIS_EPERM));
        CHECK_EQ(wake, 0);
        CHECK_EQ(w.result, deleted ? KERR(RL_ORBIS_EACCES) : 0);
        CHECK_EQ(rl_orbis_ld64(w.out), deleted ? 0 : 3);
        if (!deleted)
            CHECK_EQ(call("sceKernelDeleteEventFlag", w.handle, 0, 0, 0, 0, 0), 0);
    }
}

static void *wait_on_sema(void *data)
{
    flag_wait *w = data;
    w->result = call("sceKernelWaitSema", w->handle, 2, w->out, 0, 0, 0);
    return NULL;
}

TEST(orbis_kernel_sema_fifo_reserves_counts_for_a_parked_waiter)
{
    uint64_t s = scratch();
    CHECK(s != 0);
    CHECK_EQ(call("sceKernelCreateSema", s, s + 16, 1, 1, 3, 0), 0);
    flag_wait w = { .handle = rl_orbis_ld64(s), .out = s + 32 };
    uint32_t us = 2000000;
    CHECK(rl_orbis_write(w.out, &us, sizeof us));
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, wait_on_sema, &w), 0);
    uint64_t t0 = rl_clock_ns();
    uint32_t poll;
    do {
        poll = call("sceKernelPollSema", w.handle, 1, 0, 0, 0, 0);
        if (poll == 0)
            (void)call("sceKernelSignalSema", w.handle, 1, 0, 0, 0, 0);
        sched_yield();
    } while (poll == 0 && rl_clock_ns() - t0 < 1000000000);
    uint32_t wake = call("sceKernelSignalSema", w.handle, 1, 0, 0, 0, 0);
    uint32_t steal = call("sceKernelPollSema", w.handle, 1, 0, 0, 0, 0);
    CHECK_EQ(pthread_join(thread, NULL), 0);
    CHECK_EQ(poll, KERR(RL_ORBIS_EBUSY));
    CHECK_EQ(wake, 0);
    CHECK_EQ(steal, KERR(RL_ORBIS_EBUSY));
    CHECK_EQ(w.result, 0);
    CHECK_EQ(call("sceKernelDeleteSema", w.handle, 0, 0, 0, 0, 0), 0);
}
TEST(orbis_kernel_sync_run_cleanup_retires_parked_waiters)
{
    uint64_t s = scratch();
    CHECK(s != 0);
    uint32_t us = 30000000;
    uint64_t unchanged = UINT64_C(0xfeedface);
    CHECK_EQ(call("sceKernelCreateEventFlag", s, s + 16, 0x10, 0, 0, 0), 0);
    flag_wait w = { .handle = rl_orbis_ld64(s), .out = s + 32 };
    CHECK(rl_orbis_write(w.out + 16, &us, sizeof us));
    CHECK(rl_orbis_write(w.out, &unchanged, sizeof unchanged));
    CHECK_EQ(call("sceKernelCreateSema", s, s + 16, 1, 1, 1, 0), 0);
    uint64_t sem = rl_orbis_ld64(s);
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, wait_on_flag, &w), 0);
    uint64_t start = rl_clock_ns();
    uint32_t probe;
    do {
        probe = call("sceKernelPollEventFlag", w.handle, 1, 1, 0, 0, 0);
        sched_yield();
    } while (probe == KERR(RL_ORBIS_EBUSY) && rl_clock_ns() - start < UINT64_C(10000000000));

    const rl_orbis_segment invalid = { .addr = UINT64_MAX, .size = RL_ORBIS_PAGE };
    const rl_orbis_program program = { .segments = &invalid, .segment_count = 1 };
    int result = rl_orbis_run(&program);
    CHECK_EQ(pthread_join(thread, NULL), 0);
    CHECK_EQ(result, 64 + 2);
    CHECK_EQ(probe, KERR(RL_ORBIS_EPERM));
    CHECK_EQ(w.result, KERR(RL_ORBIS_EACCES));
    CHECK_EQ(rl_orbis_ld64(w.out), unchanged);
    CHECK_EQ(call("sceKernelPollEventFlag", w.handle, 1, 1, 0, 0, 0), KERR(RL_ORBIS_ESRCH));
    CHECK_EQ(call("sceKernelPollSema", sem, 1, 0, 0, 0, 0), KERR(RL_ORBIS_ESRCH));
}
#endif

static jmp_buf stopped;
static char stop_kind[48];
static char stop_text[128];

static void catch_stop(const char *kind, const char *text)
{
    snprintf(stop_kind, sizeof stop_kind, "%s", kind);
    snprintf(stop_text, sizeof stop_text, "%s", text);
    longjmp(stopped, 1);
}

TEST(orbis_kernel_sync_unsupported_priority_names_the_import)
{
    uint64_t s = scratch();
    CHECK(s != 0);
    rl_orbis_set_stop_hook(catch_stop);
    int hit = setjmp(stopped);
    if (!hit)
        (void)call("sceKernelCreateSema", s, s + 16, 2, 0, 1, 0);
    rl_orbis_set_stop_hook(NULL);
    CHECK(hit);
    CHECK(strcmp(stop_kind, "orbis-sync") == 0);
    CHECK(strstr(stop_text, "sceKernelCreateSema") != NULL);
    CHECK(strstr(stop_text, "attribute") != NULL);
}

TEST(orbis_kernel_sync_rejects_unwritable_outputs_without_consuming_state)
{
    uint64_t s = scratch();
    CHECK(s != 0);
    uint64_t ro = UINT64_C(0x500000);
    CHECK_EQ(rl_orbis_map_fixed(ro, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK_EQ(call("sceKernelCreateSema", ro, s + 16, 1, 1, 1, 0), KERR(RL_ORBIS_EFAULT));
    CHECK_EQ(call("sceKernelCreateSema", s, s + 16, 1, 1, 1, 0), 0);
    uint64_t sem = rl_orbis_ld64(s);
    CHECK_EQ(call("sceKernelWaitSema", sem, 1, ro, 0, 0, 0), KERR(RL_ORBIS_EFAULT));
    CHECK_EQ(call("sceKernelPollSema", sem, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(call("sceKernelCreateEventFlag", s, s + 16, 0x20, 3, 0, 0), 0);
    uint64_t flag = rl_orbis_ld64(s);
    CHECK_EQ(call("sceKernelPollEventFlag", flag, 1, 0x11, ro, 0, 0), KERR(RL_ORBIS_EFAULT));
    CHECK_EQ(call("sceKernelPollEventFlag", flag, 3, 1, 0, 0, 0), 0);
    CHECK_EQ(call("sceKernelDeleteEventFlag", flag, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(call("sceKernelDeleteSema", sem, 0, 0, 0, 0, 0), 0);
}
