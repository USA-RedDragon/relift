/**
 * @file test_srv_gsv.c
 * @brief The Switch 2 graphics supervisor the way nn::gs::sdk::BootGraphicsSystem
 * reaches it: GetGraphicsSupervisor from am, then the boot, the contexts and
 * the INvDrv2User session over TIPC.
 */
#include "am.h"
#include "nv.h"
#include "nvn/nvn_priv.h"
#include "tc.h"
#include "services.h"

#include <relift/settings.h>
#include <relift/video.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CUR_PROCESS_HANDLE 0xFFFF8001u

/** @brief A TIPC request on session h with the copy handles and the data words; returns the result. */
static uint32_t tipc(rl_ctx *c, uint32_t h, uint32_t cmd, const uint32_t *copy, uint32_t ncopy, uint32_t ndata)
{
    tc_req q = tc_new(cmd);
    q.tipc = true;
    q.ncopy = ncopy;
    for (uint32_t i = 0; i < ncopy; i++)
        q.copy[i] = copy[i];
    for (uint32_t i = 0; i < ndata; i++)
        tc_put32(&q, 0);
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, q);
    return r.svc_rc ? r.svc_rc : r.result;
}

static uint32_t supervisor(rl_ctx *c, uint64_t heap)
{
    tc_obj svc = tc_open_service(c, heap, "appletOE");
    if (!svc.handle || tc_to_domain(c, &svc) != 0)
        return 0;
    tc_req q = tc_new(10);
    q.send_pid = true;
    q.ncopy = 1;
    q.copy[0] = CUR_PROCESS_HANDLE;
    tc_put64(&q, 0);
    tc_obj proxy, sc;
    if (tc_sub(c, svc, q, &proxy) != 0 || tc_sub(c, proxy, tc_new(1), &sc) != 0)
        return 0;
    tc_res r = tc_send(c, sc, tc_new(2000));
    if (r.svc_rc || r.result || r.ncopy != 1)
        return 0;
    return r.copy[0];
}

TEST(gsv_boots_and_opens_nvdrv2)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    uint32_t proc = CUR_PROCESS_HANDLE;
    CHECK_EQ(tipc(c, h, 4, &proc, 1, 12), 0);
    CHECK_EQ(tipc(c, h, 11, &proc, 1, 0), 0);
    tc_req b = tc_new(126);
    b.tipc = true;
    tc_res br = tc_send(c, (tc_obj){ .handle = h }, b);
    CHECK_EQ(br.result, 0);
    CHECK_EQ(tc_u32(&br, 0), 0);
    CHECK_EQ(tipc(c, h, 120, NULL, 0, 0), SF_RESULT_UNKNOWN_COMMAND);
    b = tc_new(1202);
    b.tipc = true;
    br = tc_send(c, (tc_obj){ .handle = h }, b);
    CHECK_EQ(br.result, 0);
    CHECK_EQ(br.nmove, 1);
    uint32_t chat = br.move[0];
    b = tc_new(1);
    b.tipc = true;
    br = tc_send(c, (tc_obj){ .handle = chat }, b);
    CHECK_EQ(br.result, 0);
    CHECK_EQ(tc_u32(&br, 0), 0);
    b = tc_new(11);
    b.tipc = true;
    tc_put32(&b, 0);
    br = tc_send(c, (tc_obj){ .handle = chat }, b);
    CHECK_EQ(br.result, 0);
    CHECK_EQ(br.nmove, 1);
    CHECK_EQ(tipc(c, chat, 103, NULL, 0, 3), 0);
    CHECK_EQ(tipc(c, chat, 103, NULL, 0, 1), SF_RESULT_INVALID_HEADER);
    CHECK_EQ(tipc(c, chat, 2, NULL, 0, 0), SF_RESULT_UNKNOWN_COMMAND);
    CHECK_EQ(tipc(c, h, 101, NULL, 0, 0), 0);
    CHECK_EQ(tipc(c, h, 201, NULL, 0, 0), 0);
    CHECK_EQ(tipc(c, h, 202, NULL, 0, 0), 0);
    CHECK_EQ(tipc(c, h, 1402, NULL, 0, 0), 0);
    CHECK_EQ(tipc(c, h, 115, NULL, 0, 2), 0);
    CHECK_EQ(tipc(c, h, 1101, NULL, 0, 0), 0);
    CHECK_EQ(tipc(c, h, 1102, NULL, 0, 0), 0);
    tc_req q = tc_new(497);
    q.tipc = true;
    tc_put64(&q, 4);
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.nmove, 1);
    uint32_t gpu = r.move[0];
    q = tc_new(11);
    q.tipc = true;
    r = tc_send(c, (tc_obj){ .handle = gpu }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 4);
    CHECK_EQ(tc_u32(&r, 4), 4);
    q = tc_new(12);
    q.tipc = true;
    tc_put32(&q, 4);
    r = tc_send(c, (tc_obj){ .handle = gpu }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.nmove, 1);
    *(uint32_t *)(void *)(t_mem() + heap + 0x800) = r.move[0];
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), KR_TIMED_OUT);
    q = tc_new(12);
    q.tipc = true;
    tc_put32(&q, 3);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = gpu }, q).result, SF_RESULT_NOT_SUPPORTED);
    q = tc_new(21);
    q.tipc = true;
    tc_put32(&q, 4);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = gpu }, q).result, 0);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), 0);
    q = tc_new(22);
    q.tipc = true;
    r = tc_send(c, (tc_obj){ .handle = gpu }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.nmove, 1);
    CHECK_EQ(tipc(c, h, 401, NULL, 0, 0), 0);
    CHECK_EQ(tipc(c, h, 402, NULL, 0, 0), 0);
    CHECK_EQ(tipc(c, h, 4, &proc, 1, 2), SF_RESULT_INVALID_HEADER);
    CHECK_EQ(tipc(c, h, 999, NULL, 0, 0), SF_RESULT_UNKNOWN_COMMAND);
}

TEST(gsv_syncpt_area_has_the_header_the_sdk_checks)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    uint64_t b = heap + 0x100000;
    uint32_t tm[2];
    CHECK_EQ(t_svc(c, SVC_CREATE_TRANSFER_MEMORY, 0, b, 0x1000, 3, 0, 0), 0);
    tm[0] = (uint32_t)c->x[1];
    CHECK_EQ(t_svc(c, SVC_CREATE_TRANSFER_MEMORY, 0, b + 0x1000, 0x2000, 1, 0, 0), 0);
    tm[1] = (uint32_t)c->x[1];
    tc_req q = tc_new(204);
    q.tipc = true;
    q.ncopy = 2;
    q.copy[0] = tm[0];
    q.copy[1] = tm[1];
    tc_put32(&q, 1);
    tc_put32(&q, 0x1ff);
    tc_put64(&q, 0x1000);
    tc_put64(&q, 0x2000);
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, q);
    CHECK_EQ(r.svc_rc, 0);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.ncopy, 2);
    const uint32_t *hdr = (const uint32_t *)(const void *)(t_mem() + b + 0x1000);
    CHECK_EQ(hdr[0], 1);
    CHECK((hdr[2] + 64) / 64 - 1 < 64);
    CHECK(hdr[3] < 0x2000 && hdr[5] < 0x2000 && hdr[7] < 0x2000);
    CHECK(hdr[4] < 0x1000 && hdr[6] < 0x1000);
}

TEST(gsv_display_session_answers_nn_vi)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    CHECK_EQ(tipc(c, h, 301, NULL, 0, 0), 0);
    tc_req q = tc_new(305);
    q.tipc = true;
    tc_put64(&q, 0x300010000ull);
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.nmove, 1);
    uint32_t d = r.move[0];
    q = tc_new(3);
    q.tipc = true;
    r = tc_send(c, (tc_obj){ .handle = d }, q);
    CHECK_EQ(r.result, 0);
    CHECK(tc_u32(&r, 0) < 8);
    q = tc_new(1);
    q.tipc = true;
    r = tc_send(c, (tc_obj){ .handle = d }, q);
    CHECK_EQ(r.result, 0);
    CHECK(tc_u32(&r, 0) < 0x400);
    q = tc_new(5);
    q.tipc = true;
    r = tc_send(c, (tc_obj){ .handle = d }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 7);
    q = tc_new(11);
    q.tipc = true;
    tc_put32(&q, 0);
    r = tc_send(c, (tc_obj){ .handle = d }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.nmove, 1);
    q = tc_new(212);
    q.tipc = true;
    tc_put64(&q, 1);
    r = tc_send(c, (tc_obj){ .handle = d }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u64(&r, 0), 0);
    q = tc_new(31);
    q.tipc = true;
    tc_put32(&q, 0);
    r = tc_send(c, (tc_obj){ .handle = d }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.nmove, 1);
    CHECK_EQ(tipc(c, d, 101, NULL, 0, 3), 0);
    CHECK_EQ(tipc(c, d, 51, NULL, 0, 1), 0);
    CHECK_EQ(tipc(c, d, 999, NULL, 0, 0), SF_RESULT_UNKNOWN_COMMAND);
}

static uint32_t display_session(rl_ctx *c, uint64_t heap)
{
    uint32_t h = supervisor(c, heap);
    if (!h || tipc(c, h, 301, NULL, 0, 0) != 0)
        return 0;
    tc_req q = tc_new(305);
    q.tipc = true;
    tc_put64(&q, 0x300010000ull);
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, q);
    return r.result || r.nmove != 1 ? 0 : r.move[0];
}

static tc_res display_query(rl_ctx *c, uint32_t d, uint32_t cmd, uint64_t name)
{
    tc_req q = tc_new(cmd);
    q.tipc = true;
    tc_put64(&q, name);
    return tc_send(c, (tc_obj){ .handle = d }, q);
}

TEST(gsv_display_change_events_fire_when_bound_and_the_queries_answer)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t d = display_session(c, heap);
    CHECK(d != 0);
    tc_req q = tc_new(31);
    q.tipc = true;
    tc_put32(&q, 5);
    tc_res r = tc_send(c, (tc_obj){ .handle = d }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.nmove, 1);
    *(uint32_t *)(void *)(t_mem() + heap + 0x800) = r.move[0];
    q = tc_new(262);
    q.tipc = true;
    tc_put64(&q, 0x00746c7561666564ull);
    tc_put32(&q, 5);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = d }, q).result, 0);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), KR_TIMED_OUT);
    q = tc_new(265);
    q.tipc = true;
    tc_put64(&q, 0x00746c7561666564ull);
    tc_put32(&q, 5);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = d }, q).result, 0);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), 0);
    q = tc_new(31);
    q.tipc = true;
    tc_put32(&q, 16);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = d }, q).result, SF_RESULT_INVALID_HEADER);

    r = display_query(c, d, 103, 0x00746c7561666564ull);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 60);
    CHECK_EQ(tc_u32(&r, 4), 0);
    r = display_query(c, d, 104, 0x00746c7561666564ull);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u64(&r, 0), 1);
    CHECK_EQ(tc_u32(&r, 8), 400);
    r = display_query(c, d, 105, 0x00746c7561666564ull);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 203);
    r = display_query(c, d, 354, 0x00746c7561666564ull);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 60);
    CHECK_EQ(tc_u32(&r, 4), 0);
    r = display_query(c, d, 107, 0x00746c7561666564ull);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u64(&r, 0), 0);
    CHECK_EQ(tc_u64(&r, 8), 0);
    CHECK_EQ(tc_u64(&r, 16), 0);
}

TEST(gsv_display_buffer_max_resolution_follows_the_operation_mode)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t d = display_session(c, heap);
    CHECK(d != 0);
    tc_res r = display_query(c, d, 106, 0x00746c7561666564ull);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u64(&r, 0), 2);
    rl_am_set_operation_mode(true);
    r = display_query(c, d, 106, 0x00746c7561666564ull);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u64(&r, 0), 4);
    CHECK_EQ(display_query(c, d, 106, 0x6e69617274ull).result, SF_RESULT_NOT_SUPPORTED);
}

TEST(gsv_syncpt_slot_events_fire_when_a_counter_reaches_the_value)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    tc_req q = tc_new(202);
    q.tipc = true;
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.nmove, 1);
    tc_obj sp = { .handle = r.move[0] };
    uint32_t id = rl_gsv_counter_new();
    CHECK(id >= 192);
    q = tc_new(22);
    q.tipc = true;
    tc_put32(&q, 3);
    r = tc_send(c, sp, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.ncopy + r.nmove, 1);
    *(uint32_t *)(void *)(t_mem() + heap + 0x800) = r.ncopy ? r.copy[0] : r.move[0];
    q = tc_new(201);
    q.tipc = true;
    tc_put32(&q, 3);
    tc_put32(&q, ~id);
    tc_put64(&q, 2);
    tc_put32(&q, 1);
    CHECK_EQ(tc_send(c, sp, q).result, 0);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), KR_TIMED_OUT);
    rl_gsv_counter_signal(id, 1);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), KR_TIMED_OUT);
    rl_gsv_counter_signal(id, 2);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), 0);
    q = tc_new(103);
    q.tipc = true;
    tc_put32(&q, ~id);
    r = tc_send(c, sp, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u64(&r, 0), 2);
    q = tc_new(202);
    q.tipc = true;
    tc_put32(&q, 3);
    CHECK_EQ(tc_send(c, sp, q).result, 0);
}

static tc_obj syncpt_session(rl_ctx *c, uint32_t h)
{
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, (tc_req){ .cmd = 202, .tipc = true });
    return (tc_obj){ .handle = r.result == 0 && r.nmove == 1 ? r.move[0] : 0 };
}

static uint32_t syncpt_event(rl_ctx *c, tc_obj sp, uint32_t slot, uint32_t id, uint64_t value)
{
    tc_req q = tc_new(22);
    q.tipc = true;
    tc_put32(&q, slot);
    tc_res r = tc_send(c, sp, q);
    if (r.result != 0 || r.ncopy != 1)
        return 0;
    q = tc_new(201);
    q.tipc = true;
    tc_put32(&q, slot);
    tc_put32(&q, ~id);
    tc_put64(&q, value);
    tc_put32(&q, 1);
    return tc_send(c, sp, q).result == 0 ? r.copy[0] : 0;
}

static void *signal_service_counter(void *arg)
{
    rl_gsv_counter_signal(*(const uint32_t *)arg, 1);
    return NULL;
}

TEST(gsv_video_completion_does_not_wait_for_an_unrelated_nv_syncpoint_lock)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    tc_obj sp = syncpt_session(c, h);
    CHECK(sp.handle);
    nv_lock();
    uint32_t nv = nv_sync_alloc(true);
    uint32_t threshold = nv_sync_min(nv) + 1;
    nv_unlock();
    uint32_t completion = rl_gsv_counter_new();
    CHECK(nv && completion != UINT32_MAX);
    CHECK(syncpt_event(c, sp, 0, nv, threshold));
    uint32_t event = syncpt_event(c, sp, 1, completion, 1);
    CHECK(event);
    rl_st32(t_mem(), heap + 0x800, event);

    nv_lock();
    pthread_t worker;
    int started = pthread_create(&worker, NULL, signal_service_counter, &completion);
    uint32_t result = started ? KR_OUT_OF_RESOURCE : t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 500000000, 0, 0);
    nv_unlock();
    CHECK_EQ(started, 0);
    pthread_join(worker, NULL);
    CHECK_EQ(result, KR_SUCCESS);
}

TEST(gsv_counters_are_given_back_and_an_unknown_counter_never_fires)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    uint32_t ids[256];
    uint32_t n = 0;
    while (n < 256 && (ids[n] = rl_gsv_counter_new()) != UINT32_MAX)
        n++;
    CHECK(n > 0 && n < 256);
    uint32_t first = ids[0];
    rl_gsv_counter_free(first);
    CHECK_EQ(rl_gsv_counter_new(), first);
    rl_gsv_counter_free(UINT32_MAX);
    rl_gsv_counter_free(5);
    tc_req q = tc_new(202);
    q.tipc = true;
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, q);
    CHECK_EQ(r.result, 0);
    tc_obj sp = { .handle = r.move[0] };
    q = tc_new(22);
    q.tipc = true;
    tc_put32(&q, 3);
    r = tc_send(c, sp, q);
    CHECK_EQ(r.result, 0);
    *(uint32_t *)(void *)(t_mem() + heap + 0x800) = r.ncopy ? r.copy[0] : r.move[0];
    q = tc_new(201);
    q.tipc = true;
    tc_put32(&q, 3);
    tc_put32(&q, ~(first + 4096));
    tc_put64(&q, 1);
    tc_put32(&q, 1);
    CHECK_EQ(tc_send(c, sp, q).result, 0);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), KR_TIMED_OUT);
    for (uint32_t i = 1; i < n; i++)
        rl_gsv_counter_free(ids[i]);
    rl_gsv_counter_free(first);
}

TEST(gsv_decoder_image_pool_layout_is_nv12_in_128_row_planes)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    uint32_t pref[16] = { 0, 1, 1919u | (1079u << 16) };
    tc_req q = tc_new(991);
    q.tipc = true;
    for (int i = 0; i < 16; i++)
        tc_put32(&q, pref[i]);
    tc_put32(&q, 2);
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u64(&r, 0), 2ull * (1920ull * 1152 + 1920ull * 640));
    CHECK_EQ(tc_u64(&r, 8), 8192);
    q = tc_new(911);
    q.tipc = true;
    for (int i = 0; i < 16; i++)
        tc_put32(&q, pref[i]);
    tc_put32(&q, 2);
    tc_put32(&q, 1);
    r = tc_send(c, (tc_obj){ .handle = h }, q);
    CHECK_EQ(r.result, 0);
    uint32_t first = tc_u32(&r, 0);
    CHECK(first != 0);
    q = tc_new(961);
    q.tipc = true;
    tc_put32(&q, first + 1);
    r = tc_send(c, (tc_obj){ .handle = h }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.data[0], 10);
    CHECK_EQ(tc_u32(&r, 8), 1920u * 1152 + 1920u * 640);
    CHECK_EQ(tc_u64(&r, 0x10), 1920);
    CHECK_EQ(tc_u64(&r, 0x18), 1920ull * 1152 + 1920ull * 1152 + 1920ull * 640);
    q = tc_new(961);
    q.tipc = true;
    tc_put32(&q, 9999);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = h }, q).result, SF_RESULT_INVALID_HEADER);
}

TEST(gsv_decoder_images_the_gpu_reads_are_described_by_428_and_426)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    tc_req q = tc_new(111);
    q.tipc = true;
    tc_put32(&q, 0);
    tc_put64(&q, 0x100000);
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, q);
    CHECK_EQ(r.result, 0);
    uint32_t mem = tc_u32(&r, 0);
    CHECK(mem != 0);
    q = tc_new(114);
    q.tipc = true;
    tc_put32(&q, mem);
    tc_put64(&q, heap + 0x10000);
    tc_put64(&q, 0x100000);
    tc_put64(&q, 0);
    tc_put64(&q, 0);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = h }, q).result, 0);
    uint32_t pref[16] = { 0, 0, 255u | (127u << 16) };
    q = tc_new(911);
    q.tipc = true;
    for (int i = 0; i < 16; i++)
        tc_put32(&q, pref[i]);
    tc_put32(&q, 2);
    tc_put32(&q, mem);
    r = tc_send(c, (tc_obj){ .handle = h }, q);
    CHECK_EQ(r.result, 0);
    uint32_t first = tc_u32(&r, 0);
    q = tc_new(426);
    q.tipc = true;
    tc_put32(&q, first + 1);
    r = tc_send(c, (tc_obj){ .handle = h }, q);
    CHECK_EQ(r.result, 0);
    uint64_t size = 256ull * 4 * 128;
    CHECK_EQ(tc_u64(&r, 0), heap + 0x10000 + size);
    CHECK_EQ(tc_u64(&r, 8), heap + 0x10000 + 2 * size - 1);
    CHECK_EQ(tc_u32(&r, 16), 1);
    CHECK_EQ(tc_u32(&r, 24), 255u | (127u << 16));
    CHECK_EQ(tc_u32(&r, 48), 0x01000001);
    CHECK_EQ(tc_u32(&r, 52), 1);
    CHECK_EQ(tc_u32(&r, 56), 0);
    CHECK_EQ(tc_u32(&r, 60), size);
    q = tc_new(428);
    q.tipc = true;
    tc_put32(&q, first + 1);
    r = tc_send(c, (tc_obj){ .handle = h }, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 0);
    CHECK_EQ(tc_u32(&r, 56), size);
    uint64_t addr, len;
    CHECK(rl_gsv_native_image_region(first + 1, &addr, &len));
    CHECK_EQ(addr, heap + 0x10000 + size);
    CHECK_EQ(len, size);
    CHECK(!rl_gsv_native_image_region(9999, &addr, &len));
    q = tc_new(912);
    q.tipc = true;
    tc_put32(&q, first + 1);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = h }, q).result, 0);
    CHECK(!rl_gsv_native_image_region(first + 1, &addr, &len));
}

TEST(gsv_decoded_pixels_convert_with_bt709_limited_range_in_the_requested_order)
{
    uint8_t px[4];
    rl_gsv_yuv_to_rgba(63, 102, 240, false, px);
    CHECK(px[0] >= 253 && px[1] <= 2 && px[2] <= 2 && px[3] == 255);
    rl_gsv_yuv_to_rgba(63, 102, 240, true, px);
    CHECK(px[2] >= 253 && px[1] <= 2 && px[0] <= 2 && px[3] == 255);
    rl_gsv_yuv_to_rgba(16, 128, 128, false, px);
    CHECK(px[0] == 0 && px[1] == 0 && px[2] == 0);
    rl_gsv_yuv_to_rgba(235, 128, 128, false, px);
    CHECK(px[0] >= 254 && px[1] >= 254 && px[2] >= 254);
    rl_gsv_yuv_to_rgba(32, 240, 118, false, px);
    CHECK(px[2] > px[0] && px[2] > px[1]);
}

TEST(chat_u_gives_its_shim_and_event)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    tc_obj svc = tc_open_service(c, heap, "chat:u");
    CHECK(svc.handle != 0);
    CHECK_EQ(tc_to_domain(c, &svc), 0);
    tc_obj shim;
    CHECK_EQ(tc_sub(c, svc, tc_new(0), &shim), 0);
    tc_res r = tc_send(c, shim, tc_new(1));
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.ncopy, 1);
    *(uint32_t *)(void *)(t_mem() + heap + 0x800) = r.copy[0];
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), KR_TIMED_OUT);
    CHECK_EQ(tc_cmd(c, shim, 2), SF_RESULT_UNKNOWN_COMMAND);
    tc_req q = tc_new(23);
    tc_put32(&q, 1);
    CHECK_EQ(tc_send(c, svc, q).result, 0);
}

TEST(gsv_is_not_on_the_switch)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK_EQ(supervisor(c, heap), 0);
    CHECK_EQ(tc_open_service_result(c, heap, "chat:u"), SM_RESULT_NOT_REGISTERED);
}

static uint8_t g_pic[16 * 16 * 3 / 2];
static uint32_t g_decodes;

static void *fake_open(void) { return g_pic; }

static void fake_close(void *d) { (void)d; }

static int fake_decode(void *d, const uint8_t *data, size_t size, rl_video_image *out)
{
    (void)d;
    (void)data;
    (void)size;
    g_decodes++;
    *out = (rl_video_image){ .width = 16, .height = 16, .y = g_pic, .u = g_pic + 256, .v = g_pic + 320, .y_stride = 16,
                             .uv_stride = 8 };
    return 1;
}

static const rl_vp9_stream_backend g_fake = { "fake", fake_open, fake_close, fake_decode };

static uint32_t rgba_pool(rl_ctx *c, uint32_t h, uint64_t addr, uint32_t count);

TEST(gsv_video_drains_all_admitted_frames_in_order)
{
    rl_vp9_stream_backend_override(&g_fake);
    g_decodes = 0;
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x1200000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, (tc_req){ .cmd = 906, .tipc = true });
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.nmove, 1);
    tc_obj vs = { .handle = r.move[0] };
    memcpy(t_mem() + heap + 0x100, "video/vp9", 10);
    tc_req q = tc_new(101);
    q.tipc = true;
    q.na = 1;
    q.a_addr[0] = heap + 0x100;
    q.a_size[0] = 10;
    tc_put32(&q, 16);
    tc_put32(&q, 16);
    tc_put32(&q, 60);
    CHECK_EQ(tc_send(c, vs, q).result, 0);
    q = tc_new(109);
    q.tipc = true;
    q.na = 1;
    q.a_addr[0] = heap + 0x200;
    q.a_size[0] = (16u << 20) + 1;
    tc_put64(&q, 0);
    tc_put32(&q, 0);
    CHECK_EQ(tc_send(c, vs, q).result, KR_OUT_OF_RESOURCE);
    for (uint32_t i = 0; i < 20; i++) {
        if (i == 16)
            rl_gsv_video_settle();
        q = tc_new(109);
        q.tipc = true;
        q.na = 1;
        q.a_addr[0] = heap + 0x200;
        q.a_size[0] = 4;
        tc_put64(&q, 1000 * i);
        uint8_t end = i == 19;
        tc_put(&q, &end, 1);
        CHECK_EQ(tc_send(c, vs, q).result, 0);
    }
    rl_gsv_video_settle();
    CHECK_EQ(g_decodes, 16);
    uint32_t first = rgba_pool(c, h, heap + 0x100000, 2);
    CHECK(first);
    uint32_t frames = 0;
    bool end_seen = false;
    for (uint32_t i = 0; i < 40 && !end_seen; i++) {
        q = tc_new(311);
        q.tipc = true;
        tc_put32(&q, first + i % 2);
        CHECK_EQ(tc_send(c, vs, q).result, 0);
        q = tc_new(213);
        q.tipc = true;
        r = tc_send(c, vs, q);
        CHECK_EQ(r.result, 0);
        end_seen = tc_u32(&r, 32) == 1;
        CHECK_EQ(tc_u64(&r, 24), (end_seen ? 19u : i) * 1000000u);
        frames++;
    }
    CHECK(end_seen);
    CHECK_EQ(frames, 21);
    rl_gsv_video_settle();
    CHECK_EQ(g_decodes, 20);
    rl_vp9_stream_backend_override(NULL);
}

TEST(gsv_decoder_pools_and_memories_are_reused_once_freed)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    uint32_t pref[16] = { 0, 0, 255u | (127u << 16) };
    for (uint32_t round = 0; round < 200; round++) {
        tc_req q = tc_new(111);
        q.tipc = true;
        tc_put32(&q, 0);
        tc_put64(&q, 0x100000);
        tc_res r = tc_send(c, (tc_obj){ .handle = h }, q);
        CHECK_EQ(r.result, 0);
        uint32_t mem = tc_u32(&r, 0);
        CHECK(mem != 0);
        q = tc_new(911);
        q.tipc = true;
        for (int i = 0; i < 16; i++)
            tc_put32(&q, pref[i]);
        tc_put32(&q, 3);
        tc_put32(&q, mem);
        r = tc_send(c, (tc_obj){ .handle = h }, q);
        CHECK_EQ(r.result, 0);
        uint32_t first = tc_u32(&r, 0);
        CHECK(first != 0);
        for (uint32_t i = 0; i < 3; i++) {
            q = tc_new(912);
            q.tipc = true;
            tc_put32(&q, first + i);
            CHECK_EQ(tc_send(c, (tc_obj){ .handle = h }, q).result, 0);
        }
        q = tc_new(112);
        q.tipc = true;
        tc_put32(&q, mem);
        CHECK_EQ(tc_send(c, (tc_obj){ .handle = h }, q).result, 0);
    }
}

static void submit_frames(rl_ctx *c, tc_obj vs, uint64_t heap, uint32_t from, uint32_t n)
{
    for (uint32_t i = from; i < from + n; i++) {
        tc_req q = tc_new(109);
        q.tipc = true;
        q.na = 1;
        q.a_addr[0] = heap + 0x200;
        q.a_size[0] = 4;
        tc_put64(&q, 1000 * i);
        uint8_t end = 0;
        tc_put(&q, &end, 1);
        CHECK_EQ(tc_send(c, vs, q).result, 0);
    }
}

TEST(gsv_video_the_submission_ready_event_is_signaled_only_while_there_is_room)
{
    rl_vp9_stream_backend_override(&g_fake);
    g_decodes = 0;
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, (tc_req){ .cmd = 906, .tipc = true });
    CHECK_EQ(r.result, 0);
    tc_obj vs = { .handle = r.move[0] };
    memcpy(t_mem() + heap + 0x100, "video/vp9", 10);
    tc_req q = tc_new(101);
    q.tipc = true;
    q.na = 1;
    q.a_addr[0] = heap + 0x100;
    q.a_size[0] = 10;
    tc_put32(&q, 16);
    tc_put32(&q, 16);
    tc_put32(&q, 60);
    CHECK_EQ(tc_send(c, vs, q).result, 0);
    q = tc_new(3);
    q.tipc = true;
    r = tc_send(c, vs, q);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.ncopy, 1);
    rl_st32(t_mem(), heap + 0x800, r.copy[0]);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), 0);
    submit_frames(c, vs, heap, 0, 16);
    rl_gsv_video_settle();
    CHECK_EQ(g_decodes, 16);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), 0);
    submit_frames(c, vs, heap, 16, 15);
    rl_gsv_video_settle();
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), 0);
    submit_frames(c, vs, heap, 31, 1);
    rl_gsv_video_settle();
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), KR_TIMED_OUT);
    q = tc_new(109);
    q.tipc = true;
    q.na = 1;
    q.a_addr[0] = heap + 0x200;
    q.a_size[0] = 4;
    tc_put64(&q, 32000);
    tc_put32(&q, 0);
    CHECK_EQ(tc_send(c, vs, q).result, KR_OUT_OF_RESOURCE);
    q = tc_new(311);
    q.tipc = true;
    tc_put32(&q, 1);
    CHECK_EQ(tc_send(c, vs, q).result, 0);
    rl_gsv_video_settle();
    CHECK_EQ(g_decodes, 17);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), 0);
    submit_frames(c, vs, heap, 32, 1);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), KR_TIMED_OUT);
    rl_vp9_stream_backend_override(NULL);
}

/** @brief Makes a 16x16 decoder pool of count RGBA images over a new native memory at addr; its first image id. */
static uint32_t rgba_pool(rl_ctx *c, uint32_t h, uint64_t addr, uint32_t count)
{
    tc_req q = tc_new(111);
    q.tipc = true;
    tc_put32(&q, 0);
    tc_put64(&q, 0x100000);
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, q);
    uint32_t mem = tc_u32(&r, 0);
    q = tc_new(114);
    q.tipc = true;
    tc_put32(&q, mem);
    tc_put64(&q, addr);
    tc_put64(&q, 0x100000);
    tc_put64(&q, 0);
    tc_put64(&q, 0);
    tc_send(c, (tc_obj){ .handle = h }, q);
    uint32_t pref[16] = { 0, 0, 15u | (15u << 16) };
    q = tc_new(911);
    q.tipc = true;
    for (int i = 0; i < 16; i++)
        tc_put32(&q, pref[i]);
    tc_put32(&q, count);
    tc_put32(&q, mem);
    r = tc_send(c, (tc_obj){ .handle = h }, q);
    return r.result ? 0 : tc_u32(&r, 0);
}

/** @brief A 16x16 vp9 decoder session (906, 101) on supervisor h. */
static tc_obj video16(rl_ctx *c, uint32_t h, uint64_t heap)
{
    tc_res r = tc_send(c, (tc_obj){ .handle = h }, (tc_req){ .cmd = 906, .tipc = true });
    tc_obj vs = { .handle = r.move[0] };
    memcpy(t_mem() + heap + 0x100, "video/vp9", 10);
    tc_req q = tc_new(101);
    q.tipc = true;
    q.na = 1;
    q.a_addr[0] = heap + 0x100;
    q.a_size[0] = 10;
    tc_put32(&q, 16);
    tc_put32(&q, 16);
    tc_put32(&q, 60);
    tc_send(c, vs, q);
    return vs;
}

TEST(gsv_video_packet_byte_budget_reopens_after_flush)
{
    rl_vp9_stream_backend_override(&g_fake);
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 18u << 20);
    tc_obj vs = video16(c, supervisor(c, heap), heap);
    tc_res r = tc_send(c, vs, (tc_req){ .cmd = 3, .tipc = true });
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.ncopy, 1);
    rl_st32(t_mem(), heap + 0x800, r.copy[0]);
    submit_frames(c, vs, heap, 0, 16);
    rl_gsv_video_settle();
    tc_req q = tc_new(109);
    q.tipc = true;
    q.na = 1;
    q.a_addr[0] = heap + 0x1000;
    q.a_size[0] = 16u << 20;
    tc_put64(&q, 16000);
    tc_put32(&q, 0);
    CHECK_EQ(tc_send(c, vs, q).result, 0);
    q.a_size[0] = 4;
    CHECK_EQ(tc_send(c, vs, q).result, KR_OUT_OF_RESOURCE);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), KR_TIMED_OUT);
    CHECK_EQ(tc_send(c, vs, (tc_req){ .cmd = 8, .tipc = true }).result, 0);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), 0);
    CHECK_EQ(tc_send(c, vs, q).result, 0);
    rl_gsv_video_settle();
    rl_vp9_stream_backend_override(NULL);
}

static tc_res bind_video_image(rl_ctx *c, tc_obj vs, uint32_t image)
{
    tc_req q = tc_new(311);
    q.tipc = true;
    tc_put32(&q, image);
    return tc_send(c, vs, q);
}

TEST(gsv_video_rejects_an_output_image_when_no_queue_slot_exists)
{
    rl_vp9_stream_backend_override(&g_fake);
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    tc_obj vs = video16(c, h, heap);
    uint32_t first = rgba_pool(c, h, heap + 0x100000, 17);
    CHECK(first != 0);
    for (uint32_t i = 0; i < 16; i++) {
        tc_res r = bind_video_image(c, vs, first + i);
        CHECK_EQ(r.result, 0);
        CHECK_EQ(tc_u64(&r, 8), i + 1);
    }
    CHECK_EQ(bind_video_image(c, vs, first + 16).result, KR_OUT_OF_RESOURCE);
    tc_req q = tc_new(314);
    q.tipc = true;
    tc_put32(&q, first + 16);
    tc_put32(&q, 0);
    tc_put64(&q, 0);
    tc_put64(&q, 0);
    CHECK_EQ(tc_send(c, vs, q).result, KR_OUT_OF_RESOURCE);
    q = tc_new(212);
    q.tipc = true;
    tc_put32(&q, first + 15);
    CHECK_EQ(tc_send(c, vs, q).result, 0);
    tc_res r = bind_video_image(c, vs, first + 16);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u64(&r, 8), 17);
    rl_vp9_stream_backend_override(NULL);
}

TEST(gsv_video_never_signals_a_completion_it_cannot_deliver)
{
    rl_vp9_stream_backend_override(&g_fake);
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    tc_obj vs = video16(c, h, heap);
    uint32_t first = rgba_pool(c, h, heap + 0x100000, 17);
    CHECK(first != 0);
    tc_req q = tc_new(961);
    q.tipc = true;
    tc_put32(&q, first);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = h }, q).result, 0);
    for (uint32_t i = 0; i < 16; i++)
        CHECK_EQ(bind_video_image(c, vs, first + i).result, 0);
    submit_frames(c, vs, heap, 0, 16);
    rl_gsv_video_settle();
    tc_res fence = bind_video_image(c, vs, first + 16);
    CHECK_EQ(fence.result, 0);
    uint32_t counter = ~tc_u32(&fence, 0);
    CHECK_EQ(tc_u64(&fence, 8), 17);
    submit_frames(c, vs, heap, 16, 1);
    rl_gsv_video_settle();
    CHECK_EQ(rl_gsv_counter_get(counter), 16);
    for (uint32_t i = 0; i < 17; i++) {
        tc_res done = tc_send(c, vs, (tc_req){ .cmd = 213, .tipc = true });
        CHECK_EQ(done.result, 0);
        CHECK_EQ(tc_u32(&done, 0), first + i);
        CHECK_EQ(tc_u64(&done, 24), i * 1000000u);
    }
    CHECK_EQ(rl_gsv_counter_get(counter), 17);
    rl_vp9_stream_backend_override(NULL);
}

/** @brief Hands image to session vs, decodes one frame into it and takes it from GetFrame; the image id it names. */
static uint32_t decode_into(rl_ctx *c, tc_obj vs, uint64_t heap, uint32_t image)
{
    tc_req q = tc_new(311);
    q.tipc = true;
    tc_put32(&q, image);
    tc_send(c, vs, q);
    submit_frames(c, vs, heap, 0, 1);
    rl_gsv_video_settle();
    q = tc_new(213);
    q.tipc = true;
    tc_res r = tc_send(c, vs, q);
    return r.result ? 0 : tc_u32(&r, 0);
}

TEST(gsv_video_get_frame_reports_an_invalid_guest_destination)
{
    rl_vp9_stream_backend_override(&g_fake);
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    tc_obj vs = video16(c, h, heap);
    uint32_t image = rgba_pool(c, h, hos.vm.size + 0x100000, 1);
    CHECK(h && vs.handle && image);
    tc_req q = tc_new(961);
    q.tipc = true;
    tc_put32(&q, image);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = h }, q).result, 0);
    tc_res fence = bind_video_image(c, vs, image);
    CHECK_EQ(fence.result, 0);
    submit_frames(c, vs, heap, 0, 1);
    tc_res done = tc_send(c, vs, (tc_req){ .cmd = 213, .tipc = true });
    CHECK_EQ(done.result, KR_INVALID_MEM_STATE);
    CHECK_EQ(rl_gsv_counter_get(~tc_u32(&fence, 0)), tc_u64(&fence, 8));
    rl_vp9_stream_backend_override(NULL);
}

static uint64_t pending_image_page;

static void land_pending_image_page(uint64_t addr, uint64_t size, int content)
{
    if (content == RL_VM_KEEP && addr <= pending_image_page && size > pending_image_page - addr)
        rl_vm_host_access(&hos.vm, pending_image_page, hos.vm.host_page, true);
}

static void pending_image_write_done(void) {}

TEST(gsv_video_output_resolves_guest_pages_before_writing)
{
    static const rl_vm_change_hook hook = { land_pending_image_page, pending_image_write_done };
    rl_vp9_stream_backend_override(&g_fake);
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000), pixels = heap + 0x100000;
    uint32_t h = supervisor(c, heap);
    tc_obj vs = video16(c, h, heap);
    uint32_t image = rgba_pool(c, h, pixels, 1);
    CHECK(h && vs.handle && image);
    tc_req q = tc_new(961);
    q.tipc = true;
    tc_put32(&q, image);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = h }, q).result, 0);
    memset(t_mem() + pixels, 0x5a, 64);
    pending_image_page = pixels;
    CHECK_EQ(rl_vm_host_access(&hos.vm, pixels, hos.vm.host_page, false), 0);
    const rl_vm_change_hook *previous = __atomic_exchange_n(&hos.vm.change_hook, &hook, __ATOMIC_ACQ_REL);
    uint32_t done = decode_into(c, vs, heap, image);
    __atomic_store_n(&hos.vm.change_hook, previous, __ATOMIC_RELEASE);
    CHECK_EQ(done, image);
    CHECK(t_mem()[pixels] != 0x5a);
    rl_vp9_stream_backend_override(NULL);
}

TEST(gsv_video_deferred_conversion_reports_an_invalid_guest_destination)
{
    rl_vp9_stream_backend_override(&g_fake);
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t h = supervisor(c, heap);
    tc_obj vs = video16(c, h, heap);
    uint32_t image = rgba_pool(c, h, hos.vm.size + 0x100000, 1);
    CHECK(h && vs.handle && image);
    CHECK_EQ(decode_into(c, vs, heap, image), image);
    tc_req q = tc_new(961);
    q.tipc = true;
    tc_put32(&q, image);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = h }, q).result, KR_INVALID_MEM_STATE);
    rl_vp9_stream_backend_override(NULL);
}

TEST(gsv_video_release_waits_for_the_readers_fence_before_reusing_image)
{
    rl_vp9_stream_backend_override(&g_fake);
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000), pixels = heap + 0x100000;
    uint32_t h = supervisor(c, heap);
    tc_obj vs = video16(c, h, heap);
    uint32_t image = rgba_pool(c, h, pixels, 1);
    CHECK(h && vs.handle && image);
    tc_req q = tc_new(961);
    q.tipc = true;
    tc_put32(&q, image);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = h }, q).result, 0);
    nv_lock();
    uint32_t prior = nv_sync_alloc(true);
    uint32_t threshold = nv_sync_max_add(prior, 1);
    nv_unlock();
    CHECK(prior != 0);
    q = tc_new(314);
    q.tipc = true;
    tc_put32(&q, image);
    tc_put32(&q, 0);
    tc_put32(&q, ~prior);
    tc_put32(&q, 0);
    tc_put64(&q, threshold);
    tc_res release = tc_send(c, vs, q);
    CHECK_EQ(release.result, 0);
    memset(t_mem() + pixels, 0x5a, 64);
    submit_frames(c, vs, heap, 0, 1);
    rl_gsv_video_settle();
    tc_obj sp = syncpt_session(c, h);
    CHECK(sp.handle);
    uint32_t completion = ~tc_u32(&release, 0);
    uint64_t value = tc_u64(&release, 8);
    uint32_t event = syncpt_event(c, sp, 0, completion, value);
    CHECK(event);
    rl_st32(t_mem(), heap + 0x800, event);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), KR_TIMED_OUT);
    CHECK_EQ(t_mem()[pixels], 0x5a);
    nv_lock();
    nv_sync_complete(prior);
    nv_unlock();
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 500000000, 0, 0), KR_SUCCESS);
    CHECK_EQ(rl_gsv_counter_get(completion), value);
    CHECK(t_mem()[pixels] != 0x5a);
    nv_lock();
    nv_sync_release(prior);
    nv_unlock();
    rl_vp9_stream_backend_override(NULL);
}

/** @brief Whether the 16x16 image at addr holds g_pic (I420 planes, as fake_decode gives them) as RGBA, block-linear (16-GOB blocks, one GOB across) or pitch-linear. */
static bool holds_picture(uint64_t addr, bool block_linear)
{
    uint32_t (*gob)(uint32_t, uint32_t) = nvn_gob_offset_fn();
    for (uint32_t y = 0; y < 16; y++)
        for (uint32_t x = 0; x < 16; x++) {
            uint8_t want[4];
            rl_gsv_yuv_to_rgba(g_pic[y * 16 + x], g_pic[256 + (y / 2) * 8 + x / 2], g_pic[320 + (y / 2) * 8 + x / 2],
                               false, want);
            uint64_t at = block_linear ? (y / 8) * 512u + gob(x * 4, y % 8) : y * 64u + x * 4;
            if (memcmp(t_mem() + addr + at, want, 4))
                return false;
        }
    return true;
}

TEST(gsv_a_frame_decoded_before_the_client_says_how_it_reads_is_written_in_that_layout)
{
    rl_vp9_stream_backend_override(&g_fake);
    for (uint32_t i = 0; i < 256; i++)
        g_pic[i] = (uint8_t)(16 + (i * 37) % 200);
    for (uint32_t i = 256; i < sizeof g_pic; i++)
        g_pic[i] = (uint8_t)(100 + (i * 11) % 60);
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x400000);
    uint32_t h = supervisor(c, heap);
    CHECK(h != 0);
    uint64_t size = 64ull * 128, gpu_mem = heap + 0x100000, cpu_mem = heap + 0x200000;
    uint32_t gpu_pool = rgba_pool(c, h, gpu_mem, 2), cpu_pool = rgba_pool(c, h, cpu_mem, 1);
    CHECK(gpu_pool != 0 && cpu_pool != 0);
    tc_obj vs = video16(c, h, heap);
    /* The movie player's order: the frame is in the image before it asks for the image's native image. */
    CHECK_EQ(decode_into(c, vs, heap, gpu_pool), gpu_pool);
    static const uint8_t zero[64];
    CHECK(!memcmp(t_mem() + gpu_mem, zero, sizeof zero));
    tc_req q = tc_new(428);
    q.tipc = true;
    tc_put32(&q, gpu_pool);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = h }, q).result, 0);
    CHECK(holds_picture(gpu_mem, true));
    /* The pool's other image is read the same way from its first frame on. */
    CHECK_EQ(decode_into(c, vs, heap, gpu_pool + 1), gpu_pool + 1);
    CHECK(holds_picture(gpu_mem + size, true));
    /* An image read on the CPU gets the pool's pitch-linear layout once it asks for the CPU descriptor. */
    CHECK_EQ(decode_into(c, vs, heap, cpu_pool), cpu_pool);
    CHECK(!memcmp(t_mem() + cpu_mem, zero, sizeof zero));
    q = tc_new(961);
    q.tipc = true;
    tc_put32(&q, cpu_pool);
    CHECK_EQ(tc_send(c, (tc_obj){ .handle = h }, q).result, 0);
    CHECK(holds_picture(cpu_mem, false));
    rl_vp9_stream_backend_override(NULL);
}

TEST(gsv_display_buffer_max_resolution_follows_the_games_render_size)
{
    rl_settings_reset();
    unsetenv("RELIFT_RENDER_RESOLUTION");
    rl_switch_declare_settings();
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    cfg.program_id = UINT64_C(0x04007ef01f8ae000);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000);
    uint32_t d = display_session(c, heap);
    CHECK(d != 0);
    static const struct {
        uint32_t lines;
        bool docked;
        uint64_t mode;
    } want[] = {
        { 0, true, 4 },    { 1440, true, 4 },  { 1080, true, 2 }, { 900, true, 1 },    { 720, true, 1 },
        { 0, false, 2 },   { 1080, false, 2 }, { 720, false, 1 }, { 1440, false, 2 },
    };
    for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) {
        char v[16];
        snprintf(v, sizeof v, "%u", want[i].lines);
        CHECK_EQ(rl_settings_set("video.render_resolution", v), RL_SETTING_OK);
        rl_am_set_operation_mode(want[i].docked);
        tc_res r = display_query(c, d, 106, 0x00746c7561666564ull);
        CHECK_EQ(r.result, 0);
        CHECK_EQ(tc_u64(&r, 0), want[i].mode);
    }
    /* The settings screen's list for the game: the console's size first. */
    rl_render_size sizes[4];
    rl_am_set_operation_mode(true);
    CHECK_EQ(rl_render_sizes(sizes, 4), 3u);
    CHECK(sizes[0].console && sizes[0].lines == 1440u && !strcmp(sizes[0].label, "1440 lines (console)"));
    CHECK(sizes[2].lines == 720u && !sizes[2].console);
    rl_am_set_operation_mode(false);
    CHECK_EQ(rl_render_sizes(sizes, 4), 2u);
    CHECK(sizes[0].lines == 1080u && sizes[0].console);
    rl_settings_reset();
}
