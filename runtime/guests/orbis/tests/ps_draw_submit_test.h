#include "ps_draw_submit.h"
#include "ps_spans.h"
#include "vkdev.h"

static atomic_uint submit_pending;
static atomic_bool submit_cancel;

static const char *submit_begin(rl_ps_submit *s)
{
    return rl_ps_submit_begin(s, RL_PS_ISOLATED_FIXTURE, owner_ranges, 3, &submit_pending, &submit_cancel);
}

static rl_ps_spans *submit_output(uint32_t pixel, uint64_t addr)
{
    rl_ps_colors set = { .count = 1, .format = 4, .shader_mask = 15 };
    set.colors[0] = (rl_orbis_color){ .image = { addr, 1, 1, 4, 4, 0, 0, 1 }, .write_mask = 15 };
    rl_ps_spans *out = NULL;
    if (rl_ps_spans_begin(&out, RL_PS_ISOLATED_FIXTURE, &set) ||
        rl_ps_spans_collect(out, 0, (const uint8_t *)&pixel, sizeof pixel)) {
        rl_ps_spans_free(out);
        return NULL;
    }
    return out;
}

static bool submit_value(uint32_t value)
{
    uint32_t got;
    return rl_orbis_agc_read(owner_ranges[2].addr, &got, sizeof got) && got == value;
}

TEST(orbis_ps_submit_order)
{
    CHECK(owner_setup());
    rl_ps_submit s = {0}, other = {0};
    CHECK(same_reason(rl_ps_submit_begin(&s, RL_PS_UNPROVEN, owner_ranges, 3, &submit_pending, &submit_cancel),
                      "PS submit isolation"));
    CHECK(same_reason(rl_ps_submit_begin(&s, RL_PS_ISOLATED_FIXTURE, owner_ranges, 3, NULL, &submit_cancel),
                      "PS submit isolation"));
    submit_pending = 1;
    CHECK(same_reason(submit_begin(&s), "PS submit outstanding"));
    submit_pending = 0;
    CHECK(!submit_begin(&s));
    CHECK(same_reason(submit_begin(&other), "PS submit busy"));
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    rl_ps_spans *out = submit_output(17, owner_ranges[2].addr);
    CHECK(out);
    submit_pending = 1;
    CHECK(same_reason(rl_ps_submit_publish(&s, rl_ps_spans_publish_locked, out), "PS submit outstanding"));
    CHECK(submit_value(0));
    rl_ps_spans_free(out);
}

TEST(orbis_ps_submit_gap)
{
    uint64_t io = owner_setup(), addr = owner_ranges[1].addr;
    CHECK(io);
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    rl_ps_spans *old = submit_output(31, owner_ranges[2].addr);
    CHECK(old);
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    uint32_t packet[] = { 0xc0043700, 0x00100500, (uint32_t)addr, (uint32_t)(addr >> 32), 7, 19 };
    CHECK(rl_orbis_write(io, packet, sizeof packet));
    pthread_t worker;
    void *failed;
    CHECK_EQ(pthread_create(&worker, NULL, owner_queue, &io), 0);
    CHECK_EQ(pthread_join(worker, &failed), 0);
    CHECK(!failed);
    CHECK(!rl_ps_submit_publish(&s, rl_ps_spans_publish_locked, old));
    CHECK(submit_value(0));
    CHECK_EQ(s.action, RL_PS_RESTART);
    rl_ps_spans_free(old);
    CHECK(!submit_begin(&s));
    uint32_t word;
    CHECK(rl_orbis_agc_read(addr, &word, sizeof word));
    CHECK_EQ(word, 7);
    rl_ps_spans *fresh = submit_output(word, owner_ranges[2].addr);
    CHECK(fresh);
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    CHECK(!rl_ps_submit_publish(&s, rl_ps_spans_publish_locked, fresh));
    CHECK_EQ(s.action, RL_PS_COMMITTED);
    CHECK(submit_value(7));
    CHECK(rl_ps_submit_publish(&s, rl_ps_spans_publish_locked, fresh));
    rl_ps_spans_free(fresh);
}

TEST(orbis_ps_submit_restart)
{
    CHECK(owner_setup());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    uint32_t change = 7;
    CHECK(rl_orbis_agc_write(owner_ranges[1].addr, &change, sizeof change));
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_REPEAT));
    CHECK_EQ(s.action, RL_PS_RESTART);
    CHECK(!submit_begin(&s));
    CHECK(rl_orbis_agc_write(owner_ranges[1].addr, &change, sizeof change));
    CHECK(same_reason(rl_ps_submit_recheck(&s, RL_PS_COMPLETE), "PS retry version changed"));
    CHECK_EQ(s.action, RL_PS_STOP);
    CHECK(submit_begin(&s));
    CHECK(submit_value(0));
    rl_ps_submit b = {0};
    CHECK(!submit_begin(&b));
    for (unsigned i = 0; i < RL_PS_REPEATS; ++i)
        CHECK(!rl_ps_submit_recheck(&b, RL_PS_REPEAT));
    CHECK(rl_orbis_agc_write(owner_ranges[1].addr, &change, sizeof change));
    CHECK(same_reason(rl_ps_submit_recheck(&b, RL_PS_COMPLETE), "PS retry limit 32"));
}

TEST(orbis_ps_submit_cancel)
{
    CHECK(owner_setup());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    rl_ps_spans *out = submit_output(47, owner_ranges[2].addr);
    CHECK(out);
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    submit_cancel = true;
    CHECK(same_reason(rl_ps_submit_publish(&s, rl_ps_spans_publish_locked, out), "PS submit cancelled"));
    submit_cancel = false;
    CHECK(rl_ps_submit_publish(&s, rl_ps_spans_publish_locked, out));
    CHECK(submit_value(0));
    rl_ps_spans_free(out);
    rl_ps_submit b = {0};
    CHECK(!submit_begin(&b));
    CHECK(same_reason(rl_ps_submit_recheck(&b, RL_PS_STOP), "PS submit aborted"));
    CHECK_EQ(b.action, RL_PS_STOP);
}

TEST(orbis_ps_submit_loss)
{
    CHECK(owner_setup());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    rl_ps_spans *out = submit_output(51, owner_ranges[2].addr);
    CHECK(out);
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    CHECK_EQ(rl_vkdev_result(RLVK_ERROR_DEVICE_LOST), RLVK_ERROR_DEVICE_LOST);
    CHECK(same_reason(rl_ps_submit_publish(&s, rl_ps_spans_publish_locked, out), "PS submit device lost"));
    CHECK(submit_value(0));
    rl_ps_spans_free(out);
}

TEST(orbis_ps_submit_video)
{
    CHECK(owner_setup());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    rl_video_range range = { owner_ranges[2].addr, 4 };
    CHECK(rl_orbis_video_register(1, 0, 1, &range));
    CHECK(rl_orbis_video_enqueue(1, 0, 0));
    CHECK(rl_orbis_video_begin(1, 0, 0));
    CHECK(rl_orbis_video_cancel(1));
    CHECK(same_reason(rl_ps_submit_recheck(&s, RL_PS_COMPLETE), "PS owner observer"));
    CHECK(rl_orbis_video_end(1, 0));
    CHECK(submit_value(0));
}

static bool holder_ready(void)
{
    rl_ps_submit s = {0};
    return !submit_begin(&s) && same_reason(rl_ps_submit_recheck(&s, RL_PS_STOP), "PS submit aborted");
}

static bool submit_dispatch(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet,
                            const rl_orbis_pm4_dispatch *dispatch)
{
    (void)packet;
    rl_ps_submit s = {0};
    if (!same_reason(submit_begin(&s), "PS submit PM4"))
        return false;
    *(bool *)user = true;
    return p->write(owner_ranges[1].addr, &dispatch->x, sizeof dispatch->x);
}

TEST(orbis_ps_submit_packets)
{
    uint64_t io = owner_setup(), dst = owner_ranges[2].addr;
    CHECK(io);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDcbDmaData,sceAgcDcbCopyData", 1), 0);
    bool called = false;
    rl_orbis_pm4_callbacks cb = { .user = &called, .dispatch = submit_dispatch };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(p);
    p->ordered_memory = true;
    p->read = rl_orbis_agc_read;
    p->write = rl_orbis_agc_write;
    uint32_t dispatch[] = { 0xc0031502, 3, 1, 1, 0x8001 };
    CHECK(rl_orbis_write(io, dispatch, sizeof dispatch));
    CHECK(holder_ready());
    CHECK(rl_orbis_pm4_run(p, io, 5));
    CHECK(called);
    uint32_t transfers[][7] = {
        { 0xc0044000, 0x100205, 23, 0, (uint32_t)dst, (uint32_t)(dst >> 32) },
        { 0xc0055000, 0xc0000000, 29, 0, (uint32_t)dst, (uint32_t)(dst >> 32), 4 }
    };
    rl_ps_submit s = {0};
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(!submit_begin(&s));
        CHECK(rl_orbis_write(io, transfers[i], sizeof transfers[i]));
        CHECK(!rl_orbis_pm4_run(p, io, 6 + i));
        CHECK(strstr(p->error, "unwritable DMA_DATA destination"));
        const char *why = rl_ps_submit_recheck(&s, RL_PS_COMPLETE);
        CHECK(same_reason(why, i ? "PS retry version changed" : NULL));
        CHECK_EQ(s.action, i ? RL_PS_STOP : RL_PS_RESTART);
        CHECK(submit_value(0));
    }
    rl_orbis_pm4_free(p);
}

TEST(orbis_ps_submit_targets)
{
    CHECK(owner_setup());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    rl_ps_spans *old = submit_output(99, owner_ranges[2].addr);
    CHECK(old);
    uint32_t change = 3;
    CHECK(rl_orbis_agc_write(owner_ranges[1].addr, &change, sizeof change));
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    CHECK_EQ(s.action, RL_PS_RESTART);
    CHECK(!submit_begin(&s));
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    CHECK(same_reason(rl_ps_submit_publish(&s, rl_ps_spans_publish_locked, old), "PS spans epoch"));
    rl_ps_spans_free(old);
    rl_ps_submit b = {0};
    CHECK(!submit_begin(&b));
    rl_ps_spans *wrong = submit_output(71, owner_ranges[1].addr);
    CHECK(wrong);
    CHECK(!rl_ps_submit_recheck(&b, RL_PS_COMPLETE));
    CHECK(same_reason(rl_ps_submit_publish(&b, rl_ps_spans_publish_locked, wrong), "PS spans target"));
    uint32_t word;
    CHECK(rl_orbis_agc_read(owner_ranges[1].addr, &word, sizeof word));
    CHECK_EQ(word, 3);
    CHECK(submit_value(0));
    rl_ps_spans_free(wrong);
}

static const char *submit_inject(void *arg, const rl_ps_draw_owner *owner, const atomic_bool *cancelled)
{
    uint32_t change = 57;
    if (rl_ps_draw_owned_locked(owner) || !rl_orbis_compute_view_write_locked(owner_ranges[1].addr, &change, sizeof change))
        return "missing locked injection";
    return rl_ps_spans_publish_locked(arg, owner, cancelled);
}

TEST(orbis_ps_submit_locked)
{
    CHECK(owner_setup());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    rl_ps_spans *out = submit_output(37, owner_ranges[2].addr);
    CHECK(out);
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    const char *why = rl_ps_submit_publish(&s, submit_inject, out);
    CHECK(submit_value(0));
    CHECK(!why);
    CHECK_EQ(s.action, RL_PS_RESTART);
    CHECK(same_reason(rl_ps_submit_recheck(&s, RL_PS_STOP), "PS submit aborted"));
    uint32_t word;
    CHECK(rl_orbis_agc_read(owner_ranges[1].addr, &word, sizeof word));
    CHECK_EQ(word, 57);
    rl_ps_spans_free(out);
}

TEST(orbis_ps_submit_pin)
{
    uint64_t io = owner_setup(), token;
    CHECK(io);
    rl_ps_submit s = {0};
    rl_orbis_direct_run run;
    size_t count;
    CHECK_EQ(rl_orbis_direct_pin(owner_ranges[2].addr, 4, &run, 1, &count, &token), RL_DIRECT_OK);
    CHECK(same_reason(submit_begin(&s), "PS retry writers"));
    CHECK(rl_orbis_direct_unpin(token));
    CHECK(!submit_begin(&s));
    CHECK_EQ(rl_orbis_munmap(ps_gpu, 2 * page_bytes), 0);
    CHECK_EQ(ps_map(io, ps_gpu, 2 * page_bytes, 2, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    CHECK_EQ(s.action, RL_PS_RESTART);
    CHECK(same_reason(rl_ps_submit_begin(&s, RL_PS_ISOLATED_FIXTURE, owner_ranges, 2, &submit_pending, &submit_cancel),
                      "PS submit changed command"));
    CHECK(submit_value(0));
}
