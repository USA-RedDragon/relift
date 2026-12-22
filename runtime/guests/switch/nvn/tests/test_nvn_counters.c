/**
 * @file test_nvn_counters.c
 * @brief The GPU counters a report writes: both timestamp locations write
 * the guest clock, and a type the layer does not count stops the replay.
 */
#include "nvn_test_vm.h"
#include "nvn_priv.h"
#include "nvn_rec.h"
#include "nvn_vk.h"
#include "nvn_stats.h"
#include "runner.h"

#include <stdlib.h>
#include <string.h>

TEST(nvn_timestamps_of_both_pipe_locations_write_the_guest_clock)
{
    static rl_ctx c;
    static uint8_t mem[0x1000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    uint32_t types[2] = { 0, NVN_COUNTER_TIMESTAMP_TOP };
    for (unsigned i = 0; i < 2; i++) {
        uint64_t at = 0x100 + 0x20 * i;
        rl_st64(mem, at, 0xdeadull);
        CHECK_EQ(nvn_counters_report(&r, types[i], at), RL_OK);
        CHECK_EQ(rl_ld64(mem, at), 0);
        CHECK(rl_ld64(mem, at + 8) != 0);
    }
}

TEST(nvn_report_value_writes_a_zero_extended_word_and_timestamp_in_order)
{
    static rl_ctx c;
    static uint8_t mem[0x1000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st = { 0 };
    replay r = { .c = &c, .mem = mem, .st = &st };
    CHECK(strcmp(nvn_cmd_name(NVN_CMD_REPORT_VALUE), "nvnCommandBufferReportValue") == 0);
    nvn_probes probes;
    bool deferred = T_NEED_NVN(&probes) && g.timestamp_period_ns > 0 && !hos_fixed();
    const uint64_t at = 0x100;
    memset(mem + at - 8, 0xaa, 40);
    rl_st64(mem, at + 16, 0xfeedbeef);
    st.render_mode = NVN_RENDER_IF_EQUAL;
    st.render_addr = at;
    nvn_cmd report = { .op = NVN_CMD_REPORT_VALUE, .x = { 0, 42, at } };
    CHECK_EQ(nvn_draw_cmd(&r, &report), RL_OK);
    if (deferred) {
        uint64_t value;
        CHECK_EQ(nvn_counters_known(at, &value), 1);
        CHECK_EQ(value, 42);
        CHECK(nvn_counters_report_due(at, 1));
        CHECK(nvn_counters_report_due(at + 15, 1));
        CHECK(!nvn_counters_report_due(at + 16, 1));
    }
    bool run = true;
    CHECK_EQ(nvn_draw_render_enabled(&r, &run), RL_OK);
    CHECK(!run);
    report.x[1] = 0x12345678feedbeefull;
    CHECK_EQ(nvn_draw_cmd(&r, &report), RL_OK);
    CHECK_EQ(nvn_draw_render_enabled(&r, &run), RL_OK);
    CHECK(run);
    if (deferred && nvn_draw_cond_known_on())
        CHECK_EQ(rl_ld64(mem, at), 0xaaaaaaaaaaaaaaaaull);
    CHECK(nvn_vk_flush(&r));
    CHECK(!nvn_counters_report_due(at, 16));
    CHECK_EQ(rl_ld64(mem, at - 8), 0xaaaaaaaaaaaaaaaaull);
    CHECK_EQ(rl_ld64(mem, at), 0xfeedbeef);
    CHECK(rl_ld64(mem, at + 8) != 0xaaaaaaaaaaaaaaaaull && rl_ld64(mem, at + 8) != 0);
    CHECK_EQ(rl_ld64(mem, at + 16), 0xfeedbeef);
}

TEST(nvn_render_target_views_may_name_the_srgb_or_linear_twin)
{
    CHECK_EQ(nvn_vk_color_twin(VK_FORMAT_R8G8B8A8_UNORM), VK_FORMAT_R8G8B8A8_SRGB);
    CHECK_EQ(nvn_vk_color_twin(VK_FORMAT_R8G8B8A8_SRGB), VK_FORMAT_R8G8B8A8_UNORM);
    CHECK_EQ(nvn_vk_color_twin(VK_FORMAT_B8G8R8A8_UNORM), VK_FORMAT_B8G8R8A8_SRGB);
    CHECK_EQ(nvn_vk_color_twin(VK_FORMAT_R16G16B16A16_SFLOAT), VK_FORMAT_UNDEFINED);
}

TEST(nvn_eight_bit_indices_widen_and_keep_their_restart)
{
    const uint8_t src[4] = { 0, 7, 0xff, 200 };
    uint16_t dst[4];
    nvn_widen_indices(src, 4, true, 0xffffffffu, dst);
    CHECK_EQ(dst[1], 7);
    CHECK_EQ(dst[2], 0xffff);
    CHECK_EQ(dst[3], 200);
    nvn_widen_indices(src, 4, false, 0xffffffffu, dst);
    CHECK_EQ(dst[2], 0xff);
}

TEST(nvn_eight_bit_indices_widen_around_a_marker_that_is_not_all_ones)
{
    const uint8_t src[4] = { 0, 0x80, 0xff, 200 };
    uint16_t dst[4];
    nvn_widen_indices(src, 4, true, 0x80, dst);
    CHECK_EQ(dst[1], 0xffff);
    CHECK_EQ(dst[2], 0xff);
    CHECK_EQ(dst[3], 200);
}

TEST(nvn_restart_stats_keep_unknown_values_out_of_the_last_bucket)
{
    nvn_stats_reset(NULL, true);
    for (uint32_t i = 0; i < 34; i++)
        nvn_stats_restart(i);
    nvn_stats_restart(31);
    nvn_stats_restart(32);
    CHECK_EQ(nvn_stats_restart_count(31), 2);
    CHECK_EQ(nvn_stats_restart_count(32), 0);
    for (int pass = 0; pass < 2; pass++) {
        char *text = NULL;
        size_t size = 0;
        FILE *f = open_memstream(&text, &size);
        CHECK(f != NULL);
        nvn_stats_print(f);
        CHECK_EQ(fclose(f), 0);
        if (!pass)
            CHECK(strstr(text, "restart\tother\t3\n") != NULL);
        else
            CHECK(strstr(text, "restart\tother") == NULL);
        free(text);
        nvn_stats_reset(NULL, false);
    }
}

TEST(nvn_primitive_restart_takes_any_index_and_the_stats_count_it)
{
    static rl_ctx c;
    static uint8_t mem[0x1000];
    nvn_gfx st = { 0 };
    replay r = { .c = &c, .mem = mem, .st = &st };
    nvn_stats_reset(NULL, true);
    uint32_t seen[4] = { 0xffffffffu, 0xffffu, 0x1234u, 0x80u };
    for (unsigned i = 0; i < 4; i++) {
        nvn_cmd cmd = { .op = NVN_CMD_SET_PRIMITIVE_RESTART, .x = { 0, 1, seen[i] } };
        CHECK_EQ(nvn_draw_cmd(&r, &cmd), RL_OK);
        CHECK(st.primitive_restart);
        CHECK_EQ(st.restart_index, seen[i]);
    }
    nvn_cmd again = { .op = NVN_CMD_SET_PRIMITIVE_RESTART, .x = { 0, 1, 0x1234 } };
    CHECK_EQ(nvn_draw_cmd(&r, &again), RL_OK);
    CHECK_EQ(nvn_stats_restart_count(0x1234), 2);
    CHECK_EQ(nvn_stats_restart_count(0xffffu), 1);
    CHECK_EQ(nvn_stats_restart_count(0x99), 0);
    nvn_stats_reset(NULL, false);
}

static PFN_vkCmdPipelineBarrier predicate_barrier;
static PFN_vkCmdDispatch predicate_dispatch;
static unsigned predicate_events, predicate_ran, predicate_host, predicate_marker;

static void observe_predicate_dispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{
    predicate_dispatch(cb, x, y, z);
    predicate_ran = ++predicate_events;
}

static void observe_predicate_barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                                      VkDependencyFlags dep, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb,
                                      const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i)
{
    unsigned seq = ++predicate_events;
    if (predicate_ran && !predicate_marker && src == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT &&
        dst == VK_PIPELINE_STAGE_TRANSFER_BIT)
        predicate_marker = seq;
    if (predicate_ran && (src & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) && (dst & VK_PIPELINE_STAGE_HOST_BIT))
        for (uint32_t k = 0; k < nm; ++k)
            if ((m[k].srcAccessMask & VK_ACCESS_SHADER_WRITE_BIT) && (m[k].dstAccessMask & VK_ACCESS_HOST_READ_BIT))
                predicate_host = seq;
    predicate_barrier(cb, src, dst, dep, nm, m, nb, b, ni, i);
}

TEST(nvn_gpu_predicate_publishes_to_the_host_before_slot_completion)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p) || !T_NEED_FEATURE("conditional rendering", p.conditional_rendering))
        return;
    nvn_lock();
    nvn_gfx st = { 0 };
    nvn_gfx_init(&st);
    replay r = { .st = &st };
    predicate_events = predicate_ran = predicate_host = predicate_marker = 0;
    predicate_barrier = (PFN_vkCmdPipelineBarrier)g.fns.f[VKG_vkCmdPipelineBarrier];
    predicate_dispatch = (PFN_vkCmdDispatch)g.fns.f[VKG_vkCmdDispatch];
    g.fns.f[VKG_vkCmdPipelineBarrier] = (void (*)(void))observe_predicate_barrier;
    g.fns.f[VKG_vkCmdDispatch] = (void (*)(void))observe_predicate_dispatch;
    uint32_t pred = UINT32_MAX;
    const uint64_t values[] = { 0xffffffffu, 1 };
    int rc = nvn_counters_cond_gpu_check(&r, values, 2, 1ull << 32, true, &pred);
    nvn_rec_sync();
    g.fns.f[VKG_vkCmdDispatch] = (void (*)(void))predicate_dispatch;
    g.fns.f[VKG_vkCmdPipelineBarrier] = (void (*)(void))predicate_barrier;
    nvn_unlock();
    CHECK_EQ(rc, 0);
    CHECK_EQ(pred, 1u);
    CHECK(predicate_ran != 0);
    CHECK(predicate_marker > predicate_ran);
    CHECK(predicate_host > predicate_ran && predicate_host < predicate_marker);
}
