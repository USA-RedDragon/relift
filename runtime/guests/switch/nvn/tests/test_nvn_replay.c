/**
 * @file test_nvn_replay.c
 * @brief One recorded NVN2 command at a time through the command-buffer
 * replay (nvn_draw_cmd), for the commands that change only the replay's
 * state and make no Vulkan call.
 */
#include "hos.h"
#include "nvn_crumb.h"
#include <relift/settings.h>
#include "nvn_module.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

/** @brief Replays e against a zeroed replay and state; returns its result. */
static int replay_one(nvn_gfx *st, const nvn_cmd *e)
{
    replay r;
    memset(&r, 0, sizeof r);
    r.st = st;
    return nvn_draw_cmd(&r, e);
}

TEST(nvn_compute_separate_handles_are_recorded_in_the_compute_bank)
{
    static nvn_gfx st;
    static uint8_t mem[0x1000];
    replay r = { .st = &st, .mem = mem };
    const uint32_t cs = NVN_STAGE_COMPUTE;
    nvn_cmd tex = { .op = NVN_CMD_BIND_SEPARATE_TEXTURES_DEFERRED, .x = { 0, cs, 2, 2, 0x100 } };
    nvn_cmd smp = { .op = NVN_CMD_BIND_SEPARATE_SAMPLER, .x = { 0, cs, 1, 9u << 20 } };
    rl_st64(mem, 0x100, 31);
    rl_st64(mem, 0x108, 32);
    CHECK_EQ(nvn_draw_cmd(&r, &tex), RL_OK);
    CHECK_EQ(nvn_draw_cmd(&r, &smp), RL_OK);
    uint8_t bank[NVN_BANK2_BYTES];
    nvn_compute_bank2_v1(&st, bank);
    CHECK_EQ(rl_ld64(bank, NVN_BANK2_SEPARATE_TEXTURES + 16), 31u);
    CHECK_EQ(rl_ld64(bank, NVN_BANK2_SEPARATE_TEXTURES + 24), 32u);
    CHECK_EQ(rl_ld64(bank, NVN_BANK2_SEPARATE_SAMPLERS + 8), 9u << 20);
    CHECK_EQ(st.separate_bound[cs][0][0], 0xcu);
    CHECK_EQ(st.separate_bound[cs][1][0], 0x2u);
}

TEST(nvn_compute_table_packs_separate_handles_before_images)
{
    static nvn_gfx st;
    const uint32_t cs = NVN_STAGE_COMPUTE;
    rl_st64(st.bank2[cs], NVN_BANK2_TEXTURES, 0x123u);
    rl_st64(st.bank2[cs], NVN_BANK2_SEPARATE_TEXTURES, 31u);
    rl_st64(st.bank2[cs], NVN_BANK2_SEPARATE_TEXTURES + 8, 32u);
    rl_st64(st.bank2[cs], NVN_BANK2_SEPARATE_SAMPLERS, 7u << 20);
    st.image[cs][0] = 0x456;
    st.storage[0].addr = 0x12345678;
    st.push[cs][0][0] = 0x55;
    uint8_t c0[NVN_BANK2_BYTES];
    uint32_t image, end;
    CHECK(nvn_compute_table(&st, (uint32_t[3]){ 1, 1, 1 }, 0, 1, ((nvn_compute_handles){ 1, 2, 1, 1 }), 0x58, c0, &image, &end));
    CHECK_EQ(rl_ld64(c0, 0x10), 0x55u);
    CHECK_EQ(rl_ld64(c0, 0x20), 0x12345678u);
    CHECK_EQ(rl_ld64(c0, 0x30), 0x123u);
    CHECK_EQ(rl_ld64(c0, 0x38), 31u);
    CHECK_EQ(rl_ld64(c0, 0x40), 32u);
    CHECK_EQ(rl_ld64(c0, 0x48), 7u << 20);
    CHECK_EQ(image, 0x50u);
    CHECK_EQ(rl_ld64(c0, image), 0x456u);
    CHECK_EQ(end, 0x58u);
}

TEST(nvn_replay_set_viewport_and_depth_range_are_kept_in_the_state)
{
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_cmd v = { .op = NVN_CMD_SET_VIEWPORT, .x = { 0, 4, 8, 1280, 720 } };
    CHECK_EQ(replay_one(&st, &v), RL_OK);
    CHECK_EQ(st.viewports[0][0], 4.0f);
    CHECK_EQ(st.viewports[0][1], 8.0f);
    CHECK_EQ(st.viewports[0][2], 1280.0f);
    CHECK_EQ(st.viewports[0][3], 720.0f);
    nvn_cmd d = { .op = NVN_CMD_SET_DEPTH_RANGE };
    float a = 0.25f, b = 0.75f;
    memcpy(&d.d[0], &a, 4);
    memcpy(&d.d[1], &b, 4);
    CHECK_EQ(replay_one(&st, &d), RL_OK);
    CHECK_EQ(st.depth_ranges[0][0], 0.25f);
    CHECK_EQ(st.depth_ranges[0][1], 0.75f);
}

TEST(nvn_replay_indexed_viewports_clip_and_update_independently)
{
    nvn_gfx st = { 0 };
    nvn_gfx_init(&st);
    float boxes[] = { 0, 0, 50, 40, 50, 2, 50, 38 };
    float depths[] = { 0, 0.25f, 1, 0.5f };
    int32_t clips[] = { -3, 4, 33, 15, 60, 10, 70, 33 };
    uint32_t axes[] = { 1, 2, 4, 6, 2, 0, 4, 6 };
    nvn_cmdset set = { .bytes = (uint8_t *)boxes, .nbytes = sizeof boxes };
    replay r = { .st = &st, .s = &set };
    nvn_cmd e = { .op = NVN_CMD_SET_VIEWPORTS, .x = { 0, 0, 2, NVN_SNAP } };
    CHECK_EQ(nvn_draw_cmd(&r, &e), RL_OK);
    set.bytes = (uint8_t *)depths;
    e.op = NVN_CMD_SET_DEPTH_RANGES;
    CHECK_EQ(nvn_draw_cmd(&r, &e), RL_OK);
    set.bytes = (uint8_t *)clips;
    e.op = NVN_CMD_SET_SCISSORS;
    CHECK_EQ(nvn_draw_cmd(&r, &e), RL_OK);
    set.bytes = (uint8_t *)axes;
    e.op = NVN_CMD_SET_VIEWPORT_SWIZZLES;
    CHECK_EQ(nvn_draw_cmd(&r, &e), RL_OK);
    VkViewport vp[16] = { 0 };
    VkRect2D sc[16] = { 0 }, area = { { 0, 0 }, { 100, 40 } };
    CHECK_EQ(nvn_draw_viewports(&st, area, NVN_ORIGIN_UPPER_LEFT, vp, sc), 2u);
    CHECK_EQ(sc[0].extent.width, 30u);
    CHECK_EQ(sc[1].extent.width, 40u);
    CHECK_EQ(sc[1].extent.height, 30u);
    CHECK(vp[0].maxDepth == 0.25f);
    CHECK(vp[1].minDepth == 1.0f);
    CHECK(vp[1].maxDepth == 0.5f);
    CHECK(vp[1].height == -38.0f);
    CHECK_EQ(st.viewport_swizzle[0], 0x6421u);
    CHECK_EQ(st.viewport_swizzle[1], 0x6402u);
    e.x[1] = e.x[2] = 1;
    e.op = NVN_CMD_SET_SCISSORS;
    set.bytes = (uint8_t *)clips;
    clips[2] = 12;
    CHECK_EQ(nvn_draw_cmd(&r, &e), RL_OK);
    CHECK_EQ(nvn_draw_viewports(&st, area, NVN_ORIGIN_UPPER_LEFT, vp, sc), 2u);
    CHECK_EQ(sc[0].extent.width, 30u);
    CHECK_EQ(sc[1].extent.width, 9u);
}

TEST(nvn_replay_an_unhandled_command_is_not_a_raised_stop)
{
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_cmd e = { .op = NVN_CMD_NONE };
    int rc = replay_one(&st, &e);
    CHECK_EQ(rc, NVN_UNHANDLED);
    CHECK(rc != RL_PENDING);
    CHECK(rc != RL_OK);
}

TEST(nvn_lost_draws_keep_submitted_batches_separate_from_unsubmitted_work)
{
    nvn_draw_history h = { 0 };
    char out[4096];
    nvn_draw_crumb d = { .args = 0xabcd, .index = 0x1000, .vertex = 0x2000, .vertex_size = 128,
                        .instances = 14, .base = -12, .first = 3, .pipe = 0xbabe };
    nvn_draw_remember(&h, 1, &d);
    for (unsigned i = 0; i <= NVN_DRAW_TAIL; i++) {
        d.count = 100 + i;
        nvn_draw_remember(&h, 2, &d);
    }
    d.count = 999;
    nvn_draw_remember(&h, 3, &d);
    nvn_draw_history_text(&h, 1, 2, out, sizeof out);
    CHECK(!strstr(out, "batch 1 "));
    CHECK(strstr(out, "batch 2 submitted"));
    CHECK(!strstr(out, "count=100 "));
    CHECK(strstr(out, "count=101 instances=14 first=3 base=-12"));
    CHECK(strstr(out, "args=0xabcd index=0x1000 vertex=0x2000+128"));
    CHECK(strstr(out, "pipe=0xbabe"));
    CHECK(strstr(out, "batch 3 not submitted"));
    CHECK(strstr(out, "count=999 "));
    nvn_draw_history_text(&h, 3, 3, out, sizeof out);
    CHECK_EQ(out[0], 0);
}

static void crumb_put(nvn_crumb_ring *ring, uint64_t batch, const char *vs, const char *fs, char kind)
{
    nvn_crumb_entry e = { .batch = batch, .kind = kind, .cmd_pool = 0x1e0, .cmd_start = 0x4000, .cmd_pos = (uint32_t)ring->next };
    snprintf(e.draw.vs, sizeof e.draw.vs, "%s", vs);
    snprintf(e.draw.fs, sizeof e.draw.fs, "%s", fs);
    e.draw.count = 3 * (uint32_t)ring->next;
    e.draw.instances = 1;
    e.draw.pipe = 0xbee0 + ring->next;
    nvn_crumb_push(ring, &e);
}

TEST(nvn_crumbs_name_the_draws_the_device_started_and_did_not_finish)
{
    static nvn_crumb_ring ring;
    nvn_crumb_ring_init(&ring);
    char out[8192];
    nvn_crumb_text(&ring, 0, 0, out, sizeof out);
    CHECK_EQ(out[0], 0);
    crumb_put(&ring, 7, "vsAAAA", "fsAAAA", 'd');
    crumb_put(&ring, 7, "vsBBBB", "fsBBBB", 'd');
    crumb_put(&ring, 7, "csCCCC", "", 'c');
    crumb_put(&ring, 8, "vsDDDD", "fsDDDD", 'd');
    /* the device finished draw 1 and had started draws 2, 3 */
    nvn_crumb_text(&ring, 3, 1, out, sizeof out);
    CHECK(!strstr(out, "vsAAAA"));
    CHECK(strstr(out, "first not finished"));
    CHECK(strstr(out, "vsBBBB"));
    CHECK(strstr(out, "fsBBBB"));
    CHECK(strstr(out, "csCCCC"));
    CHECK(strstr(out, "dispatch"));
    CHECK(strstr(out, "cmd pool=0x1e0 start=0x4000 pos=2"));
    CHECK(!strstr(out, "vsDDDD"));
    CHECK(strstr(out, "batch=7"));
    /* everything finished: nothing to name */
    nvn_crumb_text(&ring, 4, 4, out, sizeof out);
    CHECK_EQ(out[0], 0);
    /* nothing started after the last finish */
    nvn_crumb_text(&ring, 2, 2, out, sizeof out);
    CHECK_EQ(out[0], 0);
}

TEST(nvn_crumbs_keep_a_ring_and_follow_the_markers_across_32_bit_wrap)
{
    static nvn_crumb_ring ring;
    nvn_crumb_ring_init(&ring);
    ring.next = 0xfffffff0ull;
    for (unsigned i = 0; i < 40; i++)
        crumb_put(&ring, 1, "vsWRAP", "fsWRAP", 'd');
    uint64_t last = ring.next - 1;
    CHECK(last > 0xffffffffull);
    char out[8192];
    /* started the last draw, finished the one before it: the report is that one draw (low 32 bits only on the device) */
    nvn_crumb_text(&ring, (uint32_t)last, (uint32_t)(last - 1), out, sizeof out);
    CHECK(strstr(out, "first not finished"));
    CHECK(strstr(out, "vsWRAP"));
    unsigned lines = 0;
    for (const char *p = out; (p = strstr(p, "vs=")) != NULL; p++)
        lines++;
    CHECK_EQ(lines, 1u);
    /* a hang so far behind the ring's tail that its draws are gone says so and still names the newest */
    for (unsigned i = 0; i < NVN_CRUMB_RING + 20; i++)
        crumb_put(&ring, 2, "vsLATE", "fsLATE", 'd');
    last = ring.next - 1;
    nvn_crumb_text(&ring, (uint32_t)last, (uint32_t)(last - NVN_CRUMB_RING - 5), out, sizeof out);
    CHECK(strstr(out, "older draws are no longer kept"));
    CHECK(strstr(out, "vsLATE"));
    /* the list is capped */
    unsigned shown = 0;
    for (const char *p = out; (p = strstr(p, "vs=")) != NULL; p++)
        shown++;
    CHECK(shown <= NVN_CRUMB_REPORT);
}

TEST(nvn_breadcrumbs_setting_auto_picks_amd_only)
{
    CHECK(nvn_crumb_wanted(0, 0x1002));
    CHECK(!nvn_crumb_wanted(0, 0x10de));
    CHECK(!nvn_crumb_wanted(0, 0x8086));
    CHECK(nvn_crumb_wanted(1, 0x10de));
    CHECK(!nvn_crumb_wanted(2, 0x1002));
    CHECK_EQ(rl_setting_choice("gpu.breadcrumbs", "auto"), 0);
    CHECK_EQ(rl_setting_choice("gpu.breadcrumbs", "on"), 1);
    CHECK_EQ(rl_setting_choice("gpu.breadcrumbs", "off"), 2);
    CHECK_EQ(rl_setting_enum("gpu.breadcrumbs"), 0u);
}

TEST(nvn_a_lost_device_report_names_the_unfinished_draw_by_its_markers)
{
    volatile uint32_t words[2] = { 0, 0 };
    nvn_crumb_test_reset();
    nvn_crumb_test_force(1);
    nvn_crumb_test_attach(words);
    nvn_draw_crumb d = { .count = 36, .instances = 1 };
    memcpy(d.vs, "vs0123456789abcd", 16);
    memcpy(d.fs, "fs0123456789abcd", 16);
    replay r;
    memset(&r, 0, sizeof r);
    uint64_t m1 = nvn_crumb_before(&r, 'd', &d);
    nvn_crumb_after(m1);
    memcpy(d.vs, "vsHANG0000000000", 16);
    memcpy(d.fs, "fsHANG0000000000", 16);
    uint64_t m2 = nvn_crumb_before(&r, 'd', &d);
    nvn_crumb_after(m2);
    CHECK_EQ(m1 + 1, m2);
    /* what the device wrote: it started the second draw and never finished it */
    words[0] = (uint32_t)m2;
    words[1] = (uint32_t)m1;
    nvn_vk_test_clear_lost();
    nvn_vk_lost_note("a test lost the device", NULL, NULL, NULL, 0);
    char text[8192];
    size_t n = nvn_vk_lost_stop_text("failed a chunk submit", text, sizeof text);
    CHECK(n > 0);
    CHECK(strstr(text, "the host device was lost: a test lost the device"));
    CHECK(strstr(text, "(then: failed a chunk submit)"));
    CHECK(strstr(text, "first not finished"));
    CHECK(strstr(text, "vsHANG0000000000"));
    CHECK(strstr(text, "fsHANG0000000000"));
    CHECK(!strstr(text, "vs0123456789abcd (first"));
    nvn_vk_test_clear_lost();
    nvn_crumb_test_attach(NULL);
    nvn_crumb_test_force(-1);
    nvn_crumb_test_reset();
}

TEST(nvn_indirect_draw_records_read_as_the_gl_commands)
{
    uint8_t rec[20];
    const uint32_t w[5] = { 36, 2, 100, (uint32_t)-4, 7 };
    memcpy(rec, w, sizeof w);
    nvn_indirect_draw d;
    nvn_indirect_record(rec, true, &d);
    CHECK_EQ(d.count, 36u);
    CHECK_EQ(d.instances, 2u);
    CHECK_EQ(d.first, 100u);
    CHECK_EQ(d.base_vertex, -4);
    CHECK_EQ(d.base_instance, 7u);
    nvn_indirect_record(rec, false, &d);
    CHECK_EQ(d.first, 100u);
    CHECK_EQ(d.base_vertex, 0);
    CHECK_EQ(d.base_instance, (uint32_t)-4);
    CHECK_EQ(nvn_indirect_stride(true, 0), 20u);
    CHECK_EQ(nvn_indirect_stride(false, 0), 16u);
    CHECK_EQ(nvn_indirect_stride(false, 32), 32u);
}

TEST(nvn_replay_conservative_raster_mode_is_kept_and_only_post_snap_runs)
{
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    CHECK_EQ(st.conservative_control, 0x00030000u);
    CHECK(nvn_conservative_control_is_post_snap(st.conservative_control));
    st.conservative_control |= 2u;
    nvn_cmd e = { .op = NVN_CMD_SET_CONSERVATIVE_RASTER_MODE, .x = { 0, 2, 0x13 } };
    CHECK_EQ(replay_one(&st, &e), RL_OK);
    CHECK_EQ(st.conservative_control, 0x00031102u);
    CHECK(!nvn_conservative_control_is_post_snap(st.conservative_control));
    CHECK_EQ(nvn_conservative_control(0, 1, 0), 0x1110u);
    CHECK(!nvn_conservative_control_is_post_snap(0x1110u));
    CHECK_EQ(nvn_conservative_control(0x30001u, 0, 1), 0x10001u);
    CHECK(nvn_conservative_control_is_post_snap(0x10001u));
}

TEST(nvn_replay_geometry_processing_mode_picks_the_pipeline_draws_run_in)
{
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    CHECK_EQ(st.geometry_mode, 0u);
    nvn_cmd e = { .op = NVN_CMD_SET_GEOMETRY_PROCESSING_MODE, .x = { 0, 2 } };
    CHECK_EQ(replay_one(&st, &e), RL_OK);
    CHECK_EQ(st.geometry_mode, 2u);
    CHECK(nvn_geometry_mode_draws(0, false));
    CHECK(!nvn_geometry_mode_draws(0, true));
    CHECK(nvn_geometry_mode_draws(1, true));
    CHECK(nvn_geometry_mode_draws(2, true));
    CHECK(!nvn_geometry_mode_draws(1, false));
    CHECK(!nvn_geometry_mode_draws(3, true));
    CHECK(!nvn_geometry_mode_draws(3, false));
}

TEST(nvn_replay_counts_geometry_pairings_at_the_draw_gate)
{
    CHECK_EQ(rl_hos_init(NULL), 0);
    rl_ctx *c = rl_hos_attach_thread(44, 0);
    CHECK(c);
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    nvn_gfx st = { 0 };
    nvn_gfx_init(&st);
    static replay r;
    r = (replay){ .c = c, .mem = hos.vm.base, .st = &st };
    static const nvn_cmd draws[] = { { .op = NVN_CMD_DRAW_ARRAYS, .x = { 0, 4, 0, 3 } },
                                     { .op = NVN_CMD_DRAW_MESH_TASKS, .x = { 0, 0, 1 } } };
    nvn_stats_reset(NULL, true);
    for (unsigned mode = 0; mode <= 3; mode++) {
        nvn_cmd set = { .op = NVN_CMD_SET_GEOMETRY_PROCESSING_MODE, .x = { 0, mode } };
        CHECK_EQ(nvn_draw_cmd(&r, &set), RL_OK);
        st.render_mode = NVN_RENDER_NEVER;
        for (unsigned i = 0; i < 2; i++)
            CHECK_EQ(nvn_draw_cmd(&r, &draws[i]), RL_OK);
        st.render_mode = NVN_RENDER_ALWAYS;
        for (unsigned i = 0; i < 2; i++)
            CHECK_EQ(nvn_draw_cmd(&r, &draws[i]), RL_PENDING);
    }
    char path[512];
    CHECK(snprintf(path, sizeof path, "%s/geometry-modes.tsv", t_tmpdir()) < (int)sizeof path);
    FILE *f = fopen(path, "w+");
    CHECK(f);
    nvn_stats_print(f);
    rewind(f);
    char table[4096];
    size_t n = fread(table, 1, sizeof table - 1, f);
    table[n] = 0;
    CHECK_EQ(fclose(f), 0);
    CHECK(strstr(table, "note\tgeometry.vertex_in_vertex\t1\n"));
    CHECK(strstr(table, "note\tgeometry.vertex_in_mesh\t2\n"));
    CHECK(strstr(table, "note\tgeometry.mesh_in_vertex\t1\n"));
    CHECK(strstr(table, "note\tgeometry.mesh_in_mesh\t2\n"));
    nvn_stats_reset(NULL, false);
}

TEST(nvn_replay_shading_rate_table_select_follows_the_driver)
{
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    CHECK_EQ(st.shading.mode, 1u);
    nvn_cmd e = { .op = NVN_CMD_SET_SHADING_RATE_PALETTE_MODE, .x = { 0, 1 } };
    CHECK_EQ(replay_one(&st, &e), RL_OK);
    CHECK_EQ(st.shading.mode, 0u);
    e.x[1] = 0;
    CHECK_EQ(replay_one(&st, &e), RL_OK);
    CHECK_EQ(st.shading.mode, 1u);
    CHECK(!nvn_shading_rate_khr_has(0));
    CHECK(!nvn_shading_rate_khr_has(4));
    CHECK(nvn_shading_rate_khr_has(5));
    CHECK(nvn_shading_rate_khr_has(11));
    CHECK(!nvn_shading_rate_khr_has(12));
}

TEST(nvn_replay_depth_bounds_are_kept_in_the_state)
{
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_cmd e = { .op = NVN_CMD_SET_DEPTH_BOUNDS, .x = { 0, 1 } };
    float lo = 0.25f, hi = 0.75f;
    memcpy(&e.d[0], &lo, 4);
    memcpy(&e.d[1], &hi, 4);
    CHECK_EQ(replay_one(&st, &e), RL_OK);
    CHECK(st.depth_bounds);
    CHECK_EQ(st.depth_bounds_range[0], 0.25f);
    CHECK_EQ(st.depth_bounds_range[1], 0.75f);
    e.x[1] = 0x100;
    CHECK_EQ(replay_one(&st, &e), RL_OK);
    CHECK(!st.depth_bounds);
}

TEST(nvn_replay_depth_clamp_is_kept_in_the_state)
{
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_cmd e = { .op = NVN_CMD_SET_DEPTH_CLAMP, .x = { 0, 1 } };
    bool native = g.depth_clamp;
    g.depth_clamp = false;
    int rc = replay_one(&st, &e);
    g.depth_clamp = native;
    CHECK_EQ(rc, RL_OK);
    CHECK(st.depth_clamp);
    e.x[1] = 0;
    CHECK_EQ(replay_one(&st, &e), RL_OK);
    CHECK(!st.depth_clamp);
}

TEST(nvn_compute_table_puts_pushes_then_buffers_then_handles)
{
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    for (uint32_t i = 0; i < 0x70; i++)
        st.push[NVN_STAGE_COMPUTE][0][i] = (uint8_t)(0x80 + i);
    st.push_used[NVN_STAGE_COMPUTE] = 1;
    for (uint32_t i = 0; i < 2; i++) {
        st.ubo[NVN_STAGE_COMPUTE][i].addr = 0x1000 + i;
        st.ubo[NVN_STAGE_COMPUTE][i].size = 0x100 + i;
    }
    for (uint32_t i = 0; i < 5; i++) {
        st.storage[i].addr = 0x2000 + i;
        st.storage[i].size = 0x200 + i;
    }
    st.image[NVN_STAGE_COMPUTE][0] = 0x443;
    const uint32_t groups[3] = { 20, 12, 16 };
    uint8_t c0[NVN_BANK2_BYTES];
    uint32_t img_lo = 0, end = 0;
    CHECK(nvn_compute_table(&st, groups, 2, 5, ((nvn_compute_handles){ .images = 1 }), 0xf8, c0, &img_lo, &end));
    CHECK_EQ(img_lo, 0xf0);
    CHECK_EQ(end, 0xf8);
    CHECK_EQ(c0[0], 0);
    CHECK_EQ(c0[NVN_C0_GROUPS], 20);
    CHECK_EQ(c0[NVN_C0_GROUPS + 4], 12);
    CHECK_EQ(c0[NVN_C0_GROUPS + 8], 16);
    CHECK_EQ(c0[0x10], 0x80);
    CHECK_EQ(c0[0x7f], 0x80 + 0x6f);
    uint64_t a;
    uint32_t sz;
    memcpy(&a, c0 + 0x80, 8);
    memcpy(&sz, c0 + 0x88, 4);
    CHECK_EQ(a, 0x1000);
    CHECK_EQ(sz, 0x100);
    memcpy(&a, c0 + 0xa0, 8);
    memcpy(&sz, c0 + 0xa8, 4);
    CHECK_EQ(a, 0x2000);
    CHECK_EQ(sz, 0x200);
    memcpy(&a, c0 + 0xe0, 8);
    CHECK_EQ(a, 0x2004);
    memcpy(&sz, c0 + 0xf0, 4);
    CHECK_EQ(sz, 0x443);
    CHECK(!nvn_compute_table(&st, groups, 2, 5, ((nvn_compute_handles){ .images = 1 }), 0x80, c0, &img_lo, &end));
    st.push_used[NVN_STAGE_COMPUTE] = 3;
    CHECK(!nvn_compute_table(&st, groups, 2, 5, ((nvn_compute_handles){ .images = 1 }), 0xf8, c0, &img_lo, &end));
}

TEST(nvn_compute_table_v1_puts_groups_uniforms_and_storage_where_the_switch1_driver_does)
{
    /* Scarlet's first compute dispatch (program dbbf1482, frame trace at present 300): the game's binds before it and
     * the c[0] bytes the dispatch got, every nonzero 16 bytes of them. */
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    st.ubo[NVN_STAGE_COMPUTE][0].addr = 0xe015785300ull;
    st.ubo[NVN_STAGE_COMPUTE][0].size = 0xe60;
    st.ubo[NVN_STAGE_COMPUTE][2].addr = 0xe015720c00ull;
    st.ubo[NVN_STAGE_COMPUTE][2].size = 0x220;
    st.ubo[NVN_STAGE_COMPUTE][3].addr = 0xe01577c000ull;
    st.ubo[NVN_STAGE_COMPUTE][3].size = 0x330;
    static const uint64_t ssbo[5][2] = { { 0xe015d0e1e0ull, 0x8010 }, { 0xe015cc6180ull, 0x40000 },
                                         { 0xe0158c6180ull, 0x400000 }, { 0xe015886180ull, 0x40000 },
                                         { 0xe015786180ull, 0x100000 } };
    for (uint32_t i = 0; i < 5; i++) {
        st.storage[i].addr = ssbo[i][0];
        st.storage[i].size = ssbo[i][1];
    }
    st.push_used[NVN_STAGE_COMPUTE] = 1; /* Switch 2 pushes have no place in the Switch 1 table */
    static const uint8_t seen[][17] = {
        { 0x00, 0x02, 0, 0, 0, 0x01, 0, 0, 0, 0x01, 0, 0, 0, 0, 0, 0, 0 },
        { 0x10, 0x00, 0x53, 0x78, 0x15, 0xe0, 0, 0, 0, 0x60, 0x0e, 0, 0, 0, 0, 0, 0 },
        { 0x30, 0x00, 0x0c, 0x72, 0x15, 0xe0, 0, 0, 0, 0x20, 0x02, 0, 0, 0, 0, 0, 0 },
        { 0x40, 0x00, 0xc0, 0x77, 0x15, 0xe0, 0, 0, 0, 0x30, 0x03, 0, 0, 0, 0, 0, 0 },
        { 0x10, 0xe0, 0xe1, 0xd0, 0x15, 0xe0, 0, 0, 0, 0x10, 0x80, 0, 0, 0, 0, 0, 0 },
        { 0x20, 0x80, 0x61, 0xcc, 0x15, 0xe0, 0, 0, 0, 0x00, 0x00, 0x04, 0, 0, 0, 0, 0 },
        { 0x30, 0x80, 0x61, 0x8c, 0x15, 0xe0, 0, 0, 0, 0x00, 0x00, 0x40, 0, 0, 0, 0, 0 },
        { 0x40, 0x80, 0x61, 0x88, 0x15, 0xe0, 0, 0, 0, 0x00, 0x00, 0x04, 0, 0, 0, 0, 0 },
        { 0x50, 0x80, 0x61, 0x78, 0x15, 0xe0, 0, 0, 0, 0x00, 0x00, 0x10, 0, 0, 0, 0, 0 },
    };
    /* the first byte is the line's offset: 0x200 + it for the first four, 0x300 + it for the storage buffers */
    const uint32_t groups[3] = { 2, 1, 1 };
    uint8_t c0[NVN_BANK2_BYTES], want[NVN_BANK2_BYTES];
    memset(want, 0, sizeof want);
    for (uint32_t i = 0; i < sizeof seen / sizeof seen[0]; i++)
        memcpy(want + (i < 4 ? 0x200u : 0x300u) + seen[i][0], seen[i] + 1, 16);
    nvn_compute_table_v1(&st, groups, c0);
    for (uint32_t o = 0; o < sizeof c0; o += 4)
        CHECK_EQ(rl_ld32(c0, o), rl_ld32(want, o));
}

TEST(nvn_compute_bank2_v1_holds_the_drivers_words_then_textures_and_images)
{
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    rl_st32(st.bank2[NVN_STAGE_COMPUTE], NVN_BANK2_TEXTURES + 8, 0x00500123);
    st.image[NVN_STAGE_COMPUTE][2] = 0x77;
    st.image[NVN_STAGE_COMPUTE][8] = 0x99; /* past the 8 the driver's bank holds */
    uint8_t b2[NVN_BANK2_BYTES];
    nvn_compute_bank2_v1(&st, b2);
    for (uint32_t i = 0; i < 8; i++)
        CHECK_EQ(rl_ld32(b2, 4 * i), i);
    CHECK_EQ(rl_ld32(b2, NVN_BANK2_TEXTURES + 8), 0x00500123);
    CHECK_EQ(rl_ld32(b2, NVN_BANK2_IMAGES + 16), 0x77);
    CHECK_EQ(rl_ld32(b2, NVN_BANK2_IMAGES + 64), 0);
}

TEST(nvn_control_layout_follows_the_sections_header_word)
{
    uint8_t h[8] = { 0x34, 0x12, 0x76, 0x98, 1, 0, 0, 0 };
    nvn_control_layout l = nvn_control_layout_of(h);
    CHECK_EQ(l.gen, 1);
    CHECK_EQ(l.workgroup, 0x748);
    CHECK_EQ(l.shared, 0x754);
    h[4] = 0xc9;
    l = nvn_control_layout_of(h);
    CHECK_EQ(l.gen, 2);
    CHECK_EQ(l.workgroup, 0x58);
    CHECK_EQ(l.shared, NVN_CONTROL_SHARED_BYTES);
}

/* Warm-up makes a compute pipeline at the workgroup size the program's own control section holds: a Switch 1
 * section keeps it at +0x748, a Switch 2 section at +0x58. */
TEST(nvn_warm_workgroup_reads_the_sections_own_layout)
{
    static uint8_t m[0x800];
    memset(m, 0, sizeof m);
    rl_st32(m, 4, NVN_CONTROL_V1_FORMAT);
    rl_st32(m, 0x748, 64);
    rl_st32(m, 0x74c, 2);
    rl_st32(m, 0x750, 1);
    uint32_t wg[3];
    nvn_warm_workgroup(m, 0, wg);
    CHECK_EQ(wg[0], 64u);
    CHECK_EQ(wg[1], 2u);
    CHECK_EQ(wg[2], 1u);
    memset(m, 0, sizeof m);
    rl_st32(m, 4, 0xc9);
    rl_st32(m, 0x58, 32);
    rl_st32(m, 0x5c, 4);
    rl_st32(m, 0x60, 1);
    nvn_warm_workgroup(m, 0, wg);
    CHECK_EQ(wg[0], 32u);
    CHECK_EQ(wg[1], 4u);
    CHECK_EQ(wg[2], 1u);
}

TEST(nvn_graphics_table_puts_storage_buffers_where_the_drivers_table_does)
{
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    st.gstorage[0][0].addr = 0x1111;
    st.gstorage[0][0].size = 0x10;
    st.gstorage[0][3].addr = 0x2222;
    st.gstorage[0][3].size = 0x30;
    st.gstorage[1][1].addr = 0x3333;
    st.gstorage[1][1].size = 0x40;
    uint8_t c0[NVN_GFX_C0_BYTES];
    uint64_t a;
    uint32_t sz;
    nvn_graphics_table(&st, 0, c0);
    memcpy(&a, c0 + 0x110, 8);
    memcpy(&sz, c0 + 0x118, 4);
    CHECK_EQ(a, 0x1111);
    CHECK_EQ(sz, 0x10);
    memcpy(&a, c0 + 0x140, 8);
    CHECK_EQ(a, 0x2222);
    nvn_graphics_table(&st, 1, c0);
    memcpy(&a, c0 + 0x520, 8);
    memcpy(&sz, c0 + 0x528, 4);
    CHECK_EQ(a, 0x3333);
    CHECK_EQ(sz, 0x40);
    memcpy(&a, c0 + 0x110, 8);
    CHECK_EQ(a, 0);
}

TEST(nvn_copy_pitch_follows_the_drivers_strides)
{
    nvn_copy_pitch p;
    nvn_region rg = { 0, 0, 0, 10, 3, 2 };
    CHECK(nvn_copy_pitch_of(37, &rg, 0, 0, &p));
    CHECK_EQ(p.row_bytes, 40);
    CHECK_EQ(p.image_bytes, 120);
    CHECK_EQ(p.row_texels, 10);
    CHECK_EQ(p.image_rows, 3);
    CHECK_EQ(p.span, 120 + 80 + 40);
    CHECK(nvn_copy_pitch_of(37, &rg, 64, 256, &p));
    CHECK_EQ(p.row_texels, 16);
    CHECK_EQ(p.image_rows, 4);
    CHECK_EQ(p.span, 256 + 128 + 40);
    CHECK(!nvn_copy_pitch_of(37, &rg, 42, 0, &p));
    CHECK(!nvn_copy_pitch_of(37, &rg, 36, 0, &p));
    CHECK(!nvn_copy_pitch_of(37, &rg, 64, 100, &p));
    nvn_region bc = { 0, 0, 0, 10, 6, 1 };
    CHECK(nvn_copy_pitch_of(65, &bc, 0, 0, &p));
    CHECK_EQ(p.row_bytes, 24);
    CHECK_EQ(p.row_texels, 12);
    CHECK_EQ(p.image_rows, 8);
    CHECK_EQ(p.span, 48);
}

/** @brief A fragment program (spirv-as) reading inputs at locations 0 and 1 and writing output 0. */
static const uint32_t two_inputs_frag[] = {
    0x07230203u, 0x00010600u, 0x00070000u, 0x0000000fu, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0008000fu, 0x00000004u,
    0x00000001u, 0x6e69616du, 0x00000000u, 0x00000002u, 0x00000003u, 0x00000004u,
    0x00030010u, 0x00000001u, 0x00000007u, 0x00040047u, 0x00000002u, 0x0000001eu,
    0x00000000u, 0x00040047u, 0x00000003u, 0x0000001eu, 0x00000001u, 0x00040047u,
    0x00000004u, 0x0000001eu, 0x00000000u, 0x00020013u, 0x00000005u, 0x00030021u,
    0x00000006u, 0x00000005u, 0x00030016u, 0x00000007u, 0x00000020u, 0x00040017u,
    0x00000008u, 0x00000007u, 0x00000004u, 0x00040020u, 0x00000009u, 0x00000001u,
    0x00000008u, 0x00040020u, 0x0000000au, 0x00000003u, 0x00000008u, 0x0004003bu,
    0x00000009u, 0x00000002u, 0x00000001u, 0x0004003bu, 0x00000009u, 0x00000003u,
    0x00000001u, 0x0004003bu, 0x0000000au, 0x00000004u, 0x00000003u, 0x00050036u,
    0x00000005u, 0x00000001u, 0x00000000u, 0x00000006u, 0x000200f8u, 0x0000000bu,
    0x0004003du, 0x00000008u, 0x0000000cu, 0x00000002u, 0x0004003du, 0x00000008u,
    0x0000000du, 0x00000003u, 0x00050081u, 0x00000008u, 0x0000000eu, 0x0000000cu,
    0x0000000du, 0x0003003eu, 0x00000004u, 0x0000000eu, 0x000100fdu, 0x00010038u,
};

/** @brief True when spirv-val is on the path and accepts the n words at w; false when it rejects them. Hosts that cannot start a process (iOS) accept. */
static bool spirv_valid(const uint32_t *w, size_t n, bool *ran)
{
    *ran = false;
#if defined(__APPLE__) && TARGET_OS_IPHONE
    (void)w;
    (void)n;
    return true;
#else
    if (system("spirv-val --version >/dev/null 2>&1") != 0)
        return true;
    *ran = true;
    FILE *f = popen("spirv-val --target-env vulkan1.3 - >/dev/null 2>&1", "w");
    if (!f)
        return false;
    bool wrote = fwrite(w, sizeof *w, n, f) == n;
    return pclose(f) == 0 && wrote;
#endif
}

/** @brief A fragment program (spirv-as) reading input 0 whole and the x component of input 1 through an access chain. */
static const uint32_t chained_input_frag[] = {
    0x07230203u, 0x00010600u, 0x00070000u, 0x00000013u, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0008000fu, 0x00000004u,
    0x00000001u, 0x6e69616du, 0x00000000u, 0x00000002u, 0x00000003u, 0x00000004u,
    0x00030010u, 0x00000001u, 0x00000007u, 0x00040047u, 0x00000002u, 0x0000001eu,
    0x00000000u, 0x00040047u, 0x00000003u, 0x0000001eu, 0x00000001u, 0x00040047u,
    0x00000004u, 0x0000001eu, 0x00000000u, 0x00020013u, 0x00000005u, 0x00030021u,
    0x00000006u, 0x00000005u, 0x00030016u, 0x00000007u, 0x00000020u, 0x00040015u,
    0x00000008u, 0x00000020u, 0x00000000u, 0x0004002bu, 0x00000008u, 0x00000009u,
    0x00000000u, 0x00040017u, 0x0000000au, 0x00000007u, 0x00000004u, 0x00040020u,
    0x0000000bu, 0x00000001u, 0x0000000au, 0x00040020u, 0x0000000cu, 0x00000001u,
    0x00000007u, 0x00040020u, 0x0000000du, 0x00000003u, 0x0000000au, 0x0004003bu,
    0x0000000bu, 0x00000002u, 0x00000001u, 0x0004003bu, 0x0000000bu, 0x00000003u,
    0x00000001u, 0x0004003bu, 0x0000000du, 0x00000004u, 0x00000003u, 0x00050036u,
    0x00000005u, 0x00000001u, 0x00000000u, 0x00000006u, 0x000200f8u, 0x0000000eu,
    0x0004003du, 0x0000000au, 0x0000000fu, 0x00000002u, 0x00050041u, 0x0000000cu,
    0x00000010u, 0x00000003u, 0x00000009u, 0x0004003du, 0x00000007u, 0x00000011u,
    0x00000010u, 0x0005008eu, 0x0000000au, 0x00000012u, 0x0000000fu, 0x00000011u,
    0x0003003eu, 0x00000004u, 0x00000012u, 0x000100fdu, 0x00010038u,
};

TEST(nvn_demoted_inputs_leave_valid_spirv)
{
    size_t n = sizeof two_inputs_frag / 4, dn = 0;
    uint32_t *d = nvn_spirv_demote_inputs(two_inputs_frag, n, 1u << 1, &dn);
    CHECK(d != NULL);
    bool decorated = false, nop = false;
    for (size_t i = 5; d && i < dn;) {
        uint32_t op = d[i] & 0xffff, len = d[i] >> 16;
        CHECK(len != 0);
        if (!len)
            break;
        nop |= op == 0;
        decorated |= op == 71 && d[i + 1] == 3;
        i += len;
    }
    CHECK(!nop);
    CHECK(!decorated);
    bool ran;
    CHECK(spirv_valid(d, dn, &ran));
    free(d);
    d = nvn_spirv_demote_inputs(chained_input_frag, sizeof chained_input_frag / 4, 1u << 1, &dn);
    CHECK(d != NULL);
    bool input_chain = false;
    for (size_t i = 5; d && i < dn;) {
        uint32_t op = d[i] & 0xffff, len = d[i] >> 16;
        if (!len)
            break;
        if (op == 65)
            for (size_t j = 5; j < dn;) {
                uint32_t op2 = d[j] & 0xffff, len2 = d[j] >> 16;
                if (!len2)
                    break;
                input_chain |= op2 == 32 && d[j + 1] == d[i + 1] && d[j + 2] == 1;
                j += len2;
            }
        i += len;
    }
    CHECK(!input_chain);
    CHECK(spirv_valid(d, dn, &ran));
    free(d);
}

/** @brief A vertex program (spirv-as) writing Position and the vec4 output at location 0 only. */
static const uint32_t one_output_vert[] = {
    0x07230203u, 0x00010600u, 0x00070000u, 0x0000000cu, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0007000fu, 0x00000000u,
    0x00000001u, 0x6e69616du, 0x00000000u, 0x00000002u, 0x00000003u, 0x00040047u,
    0x00000002u, 0x0000000bu, 0x00000000u, 0x00040047u, 0x00000003u, 0x0000001eu,
    0x00000000u, 0x00020013u, 0x00000004u, 0x00030021u, 0x00000005u, 0x00000004u,
    0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u,
    0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u, 0x0004002bu,
    0x00000006u, 0x00000009u, 0x3f800000u, 0x0007002cu, 0x00000007u, 0x0000000au,
    0x00000009u, 0x00000009u, 0x00000009u, 0x00000009u, 0x0004003bu, 0x00000008u,
    0x00000002u, 0x00000003u, 0x0004003bu, 0x00000008u, 0x00000003u, 0x00000003u,
    0x00050036u, 0x00000004u, 0x00000001u, 0x00000000u, 0x00000005u, 0x000200f8u,
    0x0000000bu, 0x0003003eu, 0x00000002u, 0x0000000au, 0x0003003eu, 0x00000003u,
    0x0000000au, 0x000100fdu, 0x00010038u,
};

TEST(nvn_swizzle_reorders_and_negates_the_final_position)
{
    uint32_t axes[] = { 0x6403 };
    size_t count = 0;
    uint32_t *words = nvn_spirv_swizzle(one_output_vert, sizeof one_output_vert / 4, axes, 1, &count);
    CHECK(words != NULL);
    unsigned stores = 0, negates = 0;
    for (size_t i = 5; i < count; i += words[i] >> 16) {
        CHECK(words[i] >> 16);
        if ((words[i] & 65535) == 62 && words[i + 1] == 2)
            stores++;
        if ((words[i] & 65535) == 127)
            negates++;
    }
    free(words);
    CHECK_EQ(stores, 2u);
    CHECK_EQ(negates, 1u);
}

TEST(nvn_a_vertex_program_gets_the_outputs_its_fragment_program_reads_as_never_written)
{
    CHECK(nvn_spirv_float_inputs(chained_input_frag, sizeof chained_input_frag / 4));
    size_t dn = 0;
    uint32_t *d = nvn_spirv_add_outputs(one_output_vert, sizeof one_output_vert / 4, 1u << 1 | 1u << 3, &dn);
    CHECK(d != NULL);
    uint32_t loc[2] = { 0 }, nloc = 0, interface = 0, stores = 0, init = 0;
    for (size_t i = 5; d && i < dn;) {
        uint32_t op = d[i] & 0xffff, len = d[i] >> 16;
        CHECK(len != 0);
        if (!len)
            break;
        if (op == 71 && d[i + 2] == 30 && d[i + 3] != 0 && nloc < 2)
            loc[nloc++] = d[i + 3];
        if (op == 15)
            interface = len - 5;
        if (op == 62)
            stores++;
        if (op == 59 && len == 5 && d[i + 3] == 3) {
            for (size_t j = 5; j < dn;) {
                uint32_t op2 = d[j] & 0xffff, len2 = d[j] >> 16;
                if (!len2)
                    break;
                if (op2 == 44 && d[j + 2] == d[i + 4])
                    for (uint32_t k = 0; k < 4; k++)
                        for (size_t c = 5; c < dn;) {
                            uint32_t op3 = d[c] & 0xffff, len3 = d[c] >> 16;
                            if (!len3)
                                break;
                            init += op3 == 43 && d[c + 2] == d[j + 3 + k] && d[c + 3] == UNWRITTEN_VARYING[k];
                            c += len3;
                        }
                j += len2;
            }
        }
        i += len;
    }
    CHECK_EQ(nloc, 2u);
    CHECK(loc[0] == 1 && loc[1] == 3);
    CHECK_EQ(interface, 4u);
    CHECK_EQ(stores, 2u);
    CHECK_EQ(init, 8u);
    bool ran;
    CHECK(spirv_valid(d, dn, &ran));
    free(d);
}

TEST(nvn_copy_plan_without_flags_copies_texels_or_blits_nearest)
{
    nvn_region a = { 2, 3, 0, 10, 6, 1 }, b = { 0, 0, 0, 20, 12, 1 };
    nvn_copy_plan p;
    const char *why = "";
    CHECK(nvn_copy_plan_of(&a, &a, 0, 4, 1, 1, 4, 1, 1, true, true, &p, &why));
    CHECK(p.texel_copy);
    CHECK(nvn_copy_plan_of(&a, &b, 0, 4, 1, 1, 4, 1, 1, true, true, &p, &why));
    CHECK(!p.texel_copy);
    CHECK(!p.linear);
    CHECK_EQ(p.src[0][0], 2);
    CHECK_EQ(p.src[1][0], 12);
    CHECK_EQ(p.src[0][1], 3);
    CHECK_EQ(p.src[1][1], 9);
    CHECK_EQ(p.dst[1][0], 20);
    CHECK_EQ(p.dst[1][1], 12);
}

TEST(nvn_copy_plan_linear_filter_bit_filters_color_only)
{
    nvn_region a = { 0, 0, 0, 10, 6, 1 }, b = { 0, 0, 0, 20, 12, 1 };
    nvn_copy_plan p;
    const char *why = "";
    CHECK(nvn_copy_plan_of(&a, &b, NVN_COPY_LINEAR_FILTER, 4, 1, 1, 4, 1, 1, true, true, &p, &why));
    CHECK(p.linear);
    CHECK(nvn_copy_plan_of(&a, &b, NVN_COPY_LINEAR_FILTER, 4, 1, 1, 4, 1, 1, true, false, &p, &why));
    CHECK(!p.linear);
    CHECK(nvn_copy_plan_of(&a, &a, NVN_COPY_LINEAR_FILTER, 4, 1, 1, 4, 1, 1, true, true, &p, &why));
    CHECK(p.texel_copy);
}

TEST(nvn_copy_plan_mirror_x_bit_turns_the_source_around_in_x)
{
    nvn_region a = { 2, 3, 0, 10, 6, 1 };
    nvn_copy_plan p;
    const char *why = "";
    CHECK(nvn_copy_plan_of(&a, &a, NVN_COPY_MIRROR_X, 4, 1, 1, 4, 1, 1, true, true, &p, &why));
    CHECK(!p.texel_copy);
    CHECK_EQ(p.src[0][0], 12);
    CHECK_EQ(p.src[1][0], 2);
    CHECK_EQ(p.src[0][1], 3);
    CHECK_EQ(p.src[1][1], 9);
    CHECK_EQ(p.dst[0][0], 2);
    CHECK_EQ(p.dst[1][0], 12);
}

TEST(nvn_copy_plan_mirror_y_bit_turns_the_source_around_in_y)
{
    nvn_region a = { 2, 3, 0, 10, 6, 1 }, b = { 0, 0, 0, 20, 12, 1 };
    nvn_copy_plan p;
    const char *why = "";
    CHECK(nvn_copy_plan_of(&a, &b, NVN_COPY_LINEAR_FILTER | NVN_COPY_MIRROR_Y, 4, 1, 1, 4, 1, 1, true, true, &p, &why));
    CHECK(p.linear);
    CHECK_EQ(p.src[0][0], 2);
    CHECK_EQ(p.src[1][0], 12);
    CHECK_EQ(p.src[0][1], 9);
    CHECK_EQ(p.src[1][1], 3);
}

TEST(nvn_copy_plan_mirror_z_bit_does_nothing_to_one_slice)
{
    nvn_region a = { 0, 0, 0, 10, 6, 1 };
    nvn_copy_plan p;
    const char *why = "";
    CHECK(nvn_copy_plan_of(&a, &a, NVN_COPY_MIRROR_Z, 4, 1, 1, 4, 1, 1, true, true, &p, &why));
    CHECK(p.texel_copy);
}

TEST(nvn_copy_plan_mirrors_skip_compressed_formats_and_unknown_bits_stop)
{
    nvn_region a = { 0, 0, 0, 16, 8, 1 };
    nvn_copy_plan p;
    const char *why = "";
    CHECK(nvn_copy_plan_of(&a, &a, NVN_COPY_MIRROR_X | NVN_COPY_MIRROR_Y, 8, 4, 4, 8, 4, 4, true, true, &p, &why));
    CHECK(p.texel_copy);
    CHECK(!nvn_copy_plan_of(&a, &a, 0x2, 4, 1, 1, 4, 1, 1, true, true, &p, &why));
    CHECK(!strcmp(why, "flags"));
    nvn_region b = { 0, 0, 0, 32, 16, 1 };
    CHECK(!nvn_copy_plan_of(&a, &b, 0, 8, 4, 4, 8, 4, 4, true, true, &p, &why));
    CHECK(!strcmp(why, "formats"));
}

/** @brief The command set of one 8 byte handle array, for the bulk binds that snapshot their array. */
static nvn_cmdset *handle_set(const uint64_t *v, uint32_t n)
{
    nvn_cmdset *s = calloc(1, sizeof *s);
    s->bytes = malloc(8u * n);
    memcpy(s->bytes, v, 8u * n);
    s->nbytes = 8u * n;
    return s;
}

static uint32_t word_at(const nvn_gfx *st, uint32_t stage, uint32_t at)
{
    uint32_t w;
    memcpy(&w, st->bank2[stage] + at, 4);
    return w;
}

TEST(nvn_replay_graphics_pushes_fill_the_slot_the_game_names)
{
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    const uint64_t words[2] = { 0x3f8000003f000000ull, 0x4000000040400000ull };
    nvn_cmdset *s = handle_set(words, 2);
    replay r;
    memset(&r, 0, sizeof r);
    r.st = &st;
    r.s = s;
    nvn_cmd p = { .op = NVN_CMD_PUSH_GRAPHICS_CONSTANTS, .x = { 0, 2, 0x40, 16, NVN_SNAP } };
    CHECK_EQ(nvn_draw_cmd(&r, &p), RL_OK);
    CHECK_EQ(memcmp(st.gfx_push[2] + 0x40, words, 16), 0);
    CHECK_EQ(st.gfx_push_used, 1u << 2);
    for (uint32_t i = 0; i < NVN_STAGES; i++)
        CHECK_EQ(st.push_used[i], 0u);
    nvn_cmd q = { .op = NVN_CMD_PUSH_GRAPHICS_CONSTANTS, .x = { 0, 8 + 1, 0, 8, NVN_SNAP } };
    CHECK_EQ(nvn_draw_cmd(&r, &q), RL_OK);
    CHECK_EQ(memcmp(st.gfx_push[1], words, 8), 0);
    CHECK_EQ(st.gfx_push_used, (1u << 2) | (1u << 1));
    free(s->bytes);
    free(s);
}

TEST(nvn_replay_separate_binds_land_where_the_driver_writes_them)
{
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_cmd t = { .op = NVN_CMD_BIND_SEPARATE_TEXTURE, .x = { 0, 4, 3, 0x1234 } };
    CHECK_EQ(replay_one(&st, &t), RL_OK);
    nvn_cmd m = { .op = NVN_CMD_BIND_SEPARATE_SAMPLER, .x = { 0, 4, 5, 7u << 20 } };
    CHECK_EQ(replay_one(&st, &m), RL_OK);
    CHECK_EQ(word_at(&st, 4, 0x168 + 8 * 3), 0x1234u);
    CHECK_EQ(word_at(&st, 4, 0x568 + 8 * 5), 7u << 20);
    CHECK_EQ(word_at(&st, 4, 0x20 + 8 * 3), 0u);
    CHECK_EQ(word_at(&st, 4, 0x120), 0u);
    CHECK_EQ(st.separate_bound[4][0][0], 1u << 3);
    CHECK_EQ(st.separate_bound[4][1][0], 1u << 5);
    CHECK_EQ(st.separate_bound[0][0][0], 0u);
    nvn_cmd last = { .op = NVN_CMD_BIND_SEPARATE_TEXTURE, .x = { 0, 0, 127, 9 } };
    CHECK_EQ(replay_one(&st, &last), RL_OK);
    CHECK_EQ(word_at(&st, 0, 0x168 + 8 * 127), 9u);
    CHECK_EQ(st.separate_bound[0][0][3], 1u << 31);
    CHECK(0x168 + 8 * 127 + 4 <= NVN_BANK2_BYTES);
    CHECK(0x568 + 8 * 127 + 4 <= NVN_BANK2_BYTES);
}

TEST(nvn_replay_bulk_separate_binds_bind_each_slot)
{
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    const uint64_t textures[3] = { 11, 12, 13 }, samplers[2] = { 3u << 20, 4u << 20 };
    nvn_cmdset *ts = handle_set(textures, 3), *ss = handle_set(samplers, 2);
    replay r;
    memset(&r, 0, sizeof r);
    r.st = &st;
    r.s = ts;
    nvn_cmd t = { .op = NVN_CMD_BIND_SEPARATE_TEXTURES, .x = { 0, 1, 2, 3, NVN_SNAP } };
    CHECK_EQ(nvn_draw_cmd(&r, &t), RL_OK);
    r.s = ss;
    nvn_cmd m = { .op = NVN_CMD_BIND_SEPARATE_SAMPLERS, .x = { 0, 1, 9, 2, NVN_SNAP } };
    CHECK_EQ(nvn_draw_cmd(&r, &m), RL_OK);
    for (uint32_t i = 0; i < 3; i++)
        CHECK_EQ(word_at(&st, 1, 0x168 + 8 * (2 + i)), 11 + i);
    CHECK_EQ(word_at(&st, 1, 0x168 + 8 * 1), 0u);
    CHECK_EQ(word_at(&st, 1, 0x168 + 8 * 5), 0u);
    CHECK_EQ(word_at(&st, 1, 0x568 + 8 * 9), 3u << 20);
    CHECK_EQ(word_at(&st, 1, 0x568 + 8 * 10), 4u << 20);
    CHECK_EQ(st.separate_bound[1][0][0], 0x1cu);
    CHECK_EQ(st.separate_bound[1][1][0], 0x600u);
    free(ts->bytes);
    free(ts);
    free(ss->bytes);
    free(ss);
}

TEST(nvn_replay_deferred_binds_read_their_array_when_replayed)
{
    static nvn_gfx st;
    static uint8_t mem[0x1000];
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.st = &st;
    r.mem = mem;
    nvn_cmd t = { .op = NVN_CMD_BIND_TEXTURES_DEFERRED, .x = { 0, 4, 1, 2, 0x100 } };
    CHECK_EQ(word_at(&st, 4, 0x20 + 8 * 1), 0u);
    const uint64_t handles[2] = { 31, 32 };
    memcpy(mem + 0x100, handles, sizeof handles);
    CHECK_EQ(nvn_draw_cmd(&r, &t), RL_OK);
    CHECK_EQ(word_at(&st, 4, 0x20 + 8 * 1), 31u);
    CHECK_EQ(word_at(&st, 4, 0x20 + 8 * 2), 32u);
    CHECK_EQ(word_at(&st, 4, 0x20), 0u);
    nvn_cmd i = { .op = NVN_CMD_BIND_IMAGES_DEFERRED, .x = { 0, 4, 0, 2, 0x100 } };
    CHECK_EQ(nvn_draw_cmd(&r, &i), RL_OK);
    CHECK_EQ(word_at(&st, 4, 0x120), 31u);
    CHECK_EQ(word_at(&st, 4, 0x128), 32u);
    nvn_cmd c = { .op = NVN_CMD_BIND_IMAGES_DEFERRED, .x = { 0, NVN_STAGE_COMPUTE, 2, 2, 0x100 } };
    CHECK_EQ(nvn_draw_cmd(&r, &c), RL_OK);
    CHECK_EQ(st.image[NVN_STAGE_COMPUTE][2], 31u);
    CHECK_EQ(st.image[NVN_STAGE_COMPUTE][3], 32u);
    nvn_cmd ts = { .op = NVN_CMD_BIND_SEPARATE_TEXTURES_DEFERRED, .x = { 0, 4, 6, 2, 0x100 } };
    CHECK_EQ(nvn_draw_cmd(&r, &ts), RL_OK);
    CHECK_EQ(word_at(&st, 4, 0x168 + 8 * 6), 31u);
    CHECK_EQ(word_at(&st, 4, 0x168 + 8 * 7), 32u);
    CHECK_EQ(st.separate_bound[4][0][0], 0xc0u);
    nvn_cmd ms = { .op = NVN_CMD_BIND_SEPARATE_SAMPLERS_DEFERRED, .x = { 0, 4, 0, 2, 0x100 } };
    CHECK_EQ(nvn_draw_cmd(&r, &ms), RL_OK);
    CHECK_EQ(word_at(&st, 4, 0x568), 31u);
    CHECK_EQ(st.separate_bound[4][1][0], 3u);
    uint64_t ranges[4] = { 0x5000, 0x40, 0x6000, 0x80 };
    memcpy(mem + 0x200, ranges, sizeof ranges);
    nvn_cmd ub = { .op = NVN_CMD_BIND_UNIFORM_BUFFERS_DEFERRED, .x = { 0, 1, 3, 2, 0x200 } };
    CHECK_EQ(nvn_draw_cmd(&r, &ub), RL_OK);
    CHECK_EQ(st.ubo[1][3].addr, 0x5000u);
    CHECK_EQ(st.ubo[1][3].size, 0x40u);
    CHECK_EQ(st.ubo[1][4].addr, 0x6000u);
    CHECK_EQ(st.ubo[1][4].size, 0x80u);
    nvn_cmd sb = { .op = NVN_CMD_BIND_STORAGE_BUFFERS_DEFERRED, .x = { 0, NVN_STAGE_COMPUTE, 1, 2, 0x200 } };
    CHECK_EQ(nvn_draw_cmd(&r, &sb), RL_OK);
    CHECK_EQ(st.storage[1].addr, 0x5000u);
    CHECK_EQ(st.storage[2].size, 0x80u);
    nvn_cmd none = { .op = NVN_CMD_BIND_TEXTURES_DEFERRED, .x = { 0, 4, 0, 0, 0 } };
    CHECK_EQ(nvn_draw_cmd(&r, &none), RL_OK);
}

/**
 * The deferred binds of a submit's snapshot bind the bytes copied at the submit, whether the replay reaches them in
 * snapshot order (the cursor) or not (a search), and a deferred texture bind stores the same slots as the single
 * binds did.
 */
TEST(nvn_replay_deferred_binds_take_their_snapshot_bytes_in_and_out_of_order)
{
    static nvn_gfx st;
    static uint8_t mem[0x1000];
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.st = &st;
    r.mem = mem;
    nvn_cmd cmds[3] = {
        { .op = NVN_CMD_BIND_TEXTURES_DEFERRED, .x = { 0, 4, 1, 2, 0x100 } },
        { .op = NVN_CMD_BIND_TEXTURES_DEFERRED, .x = { 0, 0, 3, 3, 0x100 } },
        { .op = NVN_CMD_BIND_UNIFORM_BUFFERS_DEFERRED, .x = { 0, 1, 2, 1, 0x200 } },
    };
    /* the snapshot holds other bytes than memory does now: the binds must take the snapshot's */
    uint64_t bytes[2 + 3 + 2] = { 41, 42, 51, 52, 53, 0x7000, 0x30 };
    const nvn_cmd *es[3] = { &cmds[0], &cmds[1], &cmds[2] };
    uint64_t at[3] = { 0, 2 * 8, 5 * 8 };
    nvn_deferred_snap snap = { .e = es, .at = at, .bytes = (uint8_t *)bytes, .n = 3 };
    memset(mem, 0xee, sizeof mem);
    nvn_deferred_now = &snap;
    uint64_t hit0, searched0, slots0, hit1, searched1, slots1;
    nvn_draw_defer_counts(&hit0, &searched0, &slots0);
    /* out of order first: the second entry, then the first, then the third */
    CHECK_EQ(nvn_draw_cmd(&r, &cmds[1]), RL_OK);
    CHECK_EQ(nvn_draw_cmd(&r, &cmds[0]), RL_OK);
    CHECK_EQ(nvn_draw_cmd(&r, &cmds[2]), RL_OK);
    CHECK_EQ(word_at(&st, 0, 0x20 + 8 * 3), 51u);
    CHECK_EQ(word_at(&st, 0, 0x20 + 8 * 4), 52u);
    CHECK_EQ(word_at(&st, 0, 0x20 + 8 * 5), 53u);
    CHECK_EQ(word_at(&st, 4, 0x20 + 8 * 1), 41u);
    CHECK_EQ(word_at(&st, 4, 0x20 + 8 * 2), 42u);
    CHECK_EQ(st.ubo[1][2].addr, 0x7000u);
    CHECK_EQ(st.ubo[1][2].size, 0x30u);
    CHECK_EQ(st.bank2_dirty & 0x11u, 0x11u);
    /* the next submit's snapshot, replayed in order: every one at the cursor */
    nvn_deferred_snap next = snap;
    nvn_deferred_now = &next;
    memset(&st, 0, sizeof st);
    bytes[0] = 61;
    bytes[4] = 63;
    for (uint32_t i = 0; i < 3; i++)
        CHECK_EQ(nvn_draw_cmd(&r, &cmds[i]), RL_OK);
    CHECK_EQ(word_at(&st, 4, 0x20 + 8 * 1), 61u);
    CHECK_EQ(word_at(&st, 4, 0x20 + 8 * 2), 42u);
    CHECK_EQ(word_at(&st, 0, 0x20 + 8 * 5), 63u);
    CHECK_EQ(word_at(&st, 0, 0x20 + 8 * 2), 0u);
    CHECK_EQ(st.ubo[1][2].addr, 0x7000u);
    nvn_draw_defer_counts(&hit1, &searched1, &slots1);
    nvn_deferred_now = NULL;
    /* RELIFT_NVN_DEFER_FAST (on by default): the in-order pass found all three at the cursor, and the texture binds'
     * ten slots were stored directly */
    CHECK(hit1 - hit0 >= 3);
    CHECK(searched1 - searched0 >= 1);
    CHECK_EQ(slots1 - slots0, 10u);
}

TEST(nvn_separate_handles_of_unregistered_textures_read_a_null_texture)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    CHECK(nvn_texset_layout());
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    uint32_t tex = 9, smp = 3u << 20;
    memcpy(st.bank2_host[4] + NVN_BANK2_SEPARATE_TEXTURES + 8, &tex, 4);
    memcpy(st.bank2_host[4] + NVN_BANK2_SEPARATE_SAMPLERS, &smp, 4);
    st.separate_bound[4][0][0] = 1u << 1;
    st.separate_bound[4][1][0] = 1u;
    replay r;
    memset(&r, 0, sizeof r);
    r.st = &st;
    CHECK_EQ(nvn_separate_handles(&r, 4), RL_OK);
    uint32_t w;
    memcpy(&w, st.bank2_host[4] + NVN_BANK2_SEPARATE_TEXTURES + 8, 4);
    CHECK_EQ(w, 0u);
    memcpy(&w, st.bank2_host[4] + NVN_BANK2_SEPARATE_SAMPLERS, 4);
    CHECK_EQ(w, smp);
}

TEST(nvn_replay_binds_reach_the_task_and_mesh_stages)
{
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_cmd t = { .op = NVN_CMD_BIND_TEXTURE, .x = { 0, NVN_STAGE_MESH, 6, 0x777 } };
    CHECK_EQ(replay_one(&st, &t), RL_OK);
    CHECK_EQ(word_at(&st, NVN_STAGE_MESH, 0x20 + 8 * 6), 0x777u);
    CHECK_EQ(word_at(&st, NVN_STAGE_TASK, 0x20 + 8 * 6), 0u);
    nvn_cmd s = { .op = NVN_CMD_BIND_STORAGE_BUFFER, .x = { 0, NVN_STAGE_TASK, 0, 0x4000, 0x80 } };
    CHECK_EQ(replay_one(&st, &s), RL_OK);
    nvn_cmd u = { .op = NVN_CMD_BIND_UNIFORM_BUFFER, .x = { 0, NVN_STAGE_MESH, 2, 0x5000, 0x40 } };
    CHECK_EQ(replay_one(&st, &u), RL_OK);
    CHECK_EQ(st.ubo[NVN_STAGE_MESH][2].addr, 0x5000u);
    uint8_t c0[NVN_GFX_C0_BYTES];
    uint64_t a;
    uint32_t sz;
    nvn_graphics_table(&st, NVN_STAGE_TASK, c0);
    memcpy(&a, c0 + 0x670, 8);
    memcpy(&sz, c0 + 0x678, 4);
    CHECK_EQ(a, 0x4000u);
    CHECK_EQ(sz, 0x80u);
}

TEST(nvn_a_mesh_pipeline_reads_back_from_its_interface_records)
{
    nvn_iface_rec recs[] = {
        { NVN_IFACE_TEXTURE, 2, 0x20, 0 },
        { NVN_IFACE_MESH, 7 | 1u << 8 | 1u << 9, 2, 3 },
        { NVN_IFACE_MESH_LIMITS, 64, 126, 36 },
        { NVN_IFACE_MESH_RECORD, 500, 378, 32 | 32u << 16 },
    };
    nvn_mesh_info m;
    CHECK(nvn_mesh_info_of(recs, 4, &m));
    CHECK(m.stage == 7 && m.native && m.indexed);
    CHECK(m.slots == 2 && m.topology == 3);
    CHECK(m.max_vertices == 64 && m.max_primitives == 126 && m.payload_words == 36);
    CHECK(m.record_words == 500 && m.index_words == 378 && m.task_lanes == 32 && m.mesh_lanes == 32);
    CHECK(!m.first_tasks);
    recs[1].bank |= 1u << 10;
    CHECK(nvn_mesh_info_of(recs, 4, &m) && m.first_tasks && m.native && m.indexed && m.stage == 7);
    CHECK(!nvn_mesh_info_of(recs, 1, &m));
}

TEST(nvn_graphics_table_gives_a_vertex_program_the_draws_first_instance)
{
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    st.inst_base = 4;
    uint8_t c0[NVN_GFX_C0_BYTES];
    uint32_t w;
    nvn_graphics_table(&st, 0, c0);
    memcpy(&w, c0 + 0x644, 4);
    CHECK_EQ(w, 4u);
    nvn_graphics_table(&st, 1, c0);
    memcpy(&w, c0 + 0x644, 4);
    CHECK_EQ(w, 0u);
}

TEST(nvn_a_compressed_texture_is_drawn_through_an_integer_texture_of_its_blocks)
{
    nvn_tex_desc bc4 = { .target = NVN_TARGET_3D, .format = 73, .width = 64, .height = 64, .depth = 64, .levels = 1 };
    CHECK(nvn_tex_layout(&bc4));
    CHECK_EQ(bc4.size, 0x20000);
    nvn_tex_desc ad;
    CHECK(nvn_vk_block_alias(&bc4, 44, &ad));
    CHECK_EQ(ad.format, 44);
    CHECK_EQ(ad.width, 16);
    CHECK_EQ(ad.height, 16);
    CHECK_EQ(ad.depth, 64);
    CHECK_EQ(ad.target, NVN_TARGET_3D);
    CHECK_EQ(ad.size, bc4.size);
    CHECK(!nvn_vk_block_alias(&bc4, 47, &ad));
    CHECK(!nvn_vk_block_alias(&bc4, 37, &ad));
    CHECK(!nvn_vk_block_alias(&bc4, 73, &ad));
    nvn_tex_desc bc7 = { .target = 1, .format = 77, .width = 128, .height = 64, .depth = 1, .levels = 1 };
    CHECK(nvn_tex_layout(&bc7));
    CHECK(nvn_vk_block_alias(&bc7, 47, &ad));
    CHECK_EQ(ad.width, 32);
    CHECK_EQ(ad.height, 16);
    CHECK_EQ(ad.size, bc7.size);
    CHECK(!nvn_vk_block_alias(&bc7, 44, &ad));
    bc7.levels = 3;
    CHECK(nvn_tex_layout(&bc7));
    CHECK(!nvn_vk_block_alias(&bc7, 47, &ad));
    nvn_tex_desc plain = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1 };
    CHECK(nvn_tex_layout(&plain));
    CHECK(!nvn_vk_block_alias(&plain, 44, &ad));
}

TEST(nvn_a_render_target_view_may_name_one_layer_or_another_target_of_its_shape)
{
    bool single = true;
    /* Scarlet: a 2D view of layer 0 of a 2D array draws that layer alone */
    CHECK(nvn_vk_rt_view_target(4, 1, &single));
    CHECK(single);
    CHECK(nvn_vk_rt_view_target(4, 4, &single));
    CHECK(!single);
    CHECK(nvn_vk_rt_view_target(NVN_TARGET_CUBEMAP, 1, &single));
    CHECK(single);
    CHECK(nvn_vk_rt_view_target(NVN_TARGET_CUBEMAP_ARRAY, 4, &single));
    CHECK(!single);
    CHECK(nvn_vk_rt_view_target(NVN_TARGET_3D, 1, &single));
    CHECK(single);
    CHECK(nvn_vk_rt_view_target(1, 4, &single));
    CHECK(!single);
    CHECK(nvn_vk_rt_view_target(1, 7, &single));
    CHECK(single);
    CHECK(nvn_vk_rt_view_target(NVN_TARGET_2D_MULTISAMPLE_ARRAY, NVN_TARGET_2D_MULTISAMPLE, &single));
    CHECK(single);
    CHECK(nvn_vk_rt_view_target(3, 0, &single));
    CHECK(single);
    /* other sample counts, a 3D view of a non-3D texture, and buffers are not the same drawing shape */
    CHECK(!nvn_vk_rt_view_target(4, NVN_TARGET_2D_MULTISAMPLE, &single));
    CHECK(!nvn_vk_rt_view_target(NVN_TARGET_2D_MULTISAMPLE, 1, &single));
    CHECK(!nvn_vk_rt_view_target(4, NVN_TARGET_3D, &single));
    CHECK(!nvn_vk_rt_view_target(1, 0, &single));
    CHECK(!nvn_vk_rt_view_target(NVN_TARGET_BUFFER, NVN_TARGET_BUFFER, &single));
}

TEST(nvn_eight_null_color_slots_bind_no_target)
{
    rt color[MAX_RT];
    memset(color, 0, sizeof color);
    /* Scarlet: SetRenderTargets with 8 NULL color slots and no depth, then a draw for its image stores */
    CHECK(nvn_vk_no_targets(8, color, NULL));
    CHECK(nvn_vk_no_targets(0, color, NULL));
    vimg v;
    memset(&v, 0, sizeof v);
    CHECK(!nvn_vk_no_targets(0, color, &v));
    color[5].v = &v;
    CHECK(!nvn_vk_no_targets(8, color, NULL));
    CHECK(nvn_vk_no_targets(5, color, NULL));
}

TEST(nvn_a_draw_without_targets_is_skipped_only_when_nothing_observes_it)
{
    /* Scarlet: a full-screen triangle whose programs write no memory, no query, no capture */
    CHECK(nvn_draw_unobservable(false, false, false));
    /* any of a memory write, an open counter query or a transform feedback capture observes it */
    CHECK(!nvn_draw_unobservable(true, false, false));
    CHECK(!nvn_draw_unobservable(false, true, false));
    CHECK(!nvn_draw_unobservable(false, false, true));
    nvn_module m;
    memset(&m, 0, sizeof m);
    CHECK(!nvn_draw_module_writes(&m));
    m.stores_guest = true;
    CHECK(nvn_draw_module_writes(&m));
    memset(&m, 0, sizeof m);
    m.images = true;
    CHECK(nvn_draw_module_writes(&m));
    memset(&m, 0, sizeof m);
    m.global_store = true;
    CHECK(nvn_draw_module_writes(&m));
}

TEST(nvn_replay_khr_rate_palette_encodes_tile_grid)
{
    static const uint8_t oot[16] = { 5, 5, 5, 5, 7, 7, 7, 7, 8, 8, 8, 10, 10, 11, 8, 11 };
    static const uint8_t indices[8] = { 0, 4, 8, 11, 15, 14, 6, 2 };
    static const uint8_t expected[8] = { 0, 1, 5, 6, 10, 5, 1, 0 };
    uint8_t lut[16];
    CHECK(nvn_khr_palette(oot, 0xfffu, lut));
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(lut[indices[i]], expected[i]);
    CHECK(!nvn_khr_palette(oot, 0, lut));
    CHECK(!nvn_khr_palette(oot, 0x7ffu, lut));
    uint8_t other[16] = { 6, 9 };
    memset(other + 2, 5, 14);
    CHECK(nvn_khr_palette(other, 0xfffu, lut));
    CHECK_EQ(lut[0], 4);
    CHECK_EQ(lut[1], 9);
    other[2] = 0;
    CHECK(!nvn_khr_palette(other, 0xfffu, lut));
}

TEST(nvn_khr_rate_requires_attachment_feature_format_and_16px_tiles)
{
    VkExtent2D lo = { 8, 8 }, hi = { 16, 16 };
    CHECK(nvn_khr_rate_supported(true, true, 0x40000000u, lo, hi));
    CHECK(!nvn_khr_rate_supported(false, true, 0x40000000u, lo, hi));
    CHECK(!nvn_khr_rate_supported(true, false, 0x40000000u, lo, hi));
    CHECK(!nvn_khr_rate_supported(true, true, 0, lo, hi));
    CHECK(!nvn_khr_rate_supported(true, true, 0x40000000u, lo, lo));
    lo.height = 32;
    CHECK(!nvn_khr_rate_supported(true, true, 0x40000000u, lo, hi));
}

TEST(nvn_replay_shading_rate_palettes_fill_the_rest_with_full_rate)
{
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_cmdset *s = calloc(1, sizeof *s);
    static const uint32_t rates[2] = { 8, 6 };
    s->bytes = malloc(sizeof rates);
    memcpy(s->bytes, rates, sizeof rates);
    s->nbytes = sizeof rates;
    replay r;
    memset(&r, 0, sizeof r);
    r.st = &st;
    r.s = s;
    nvn_cmd p = { .op = NVN_CMD_SHADING_RATE_IMAGE_PALETTE, .x = { 0, 1, 2, NVN_SNAP } };
    CHECK_EQ(nvn_draw_cmd(&r, &p), RL_OK);
    CHECK_EQ(st.shading.enabled, 1u << 1);
    CHECK_EQ(st.shading.palette[1][0], 8);
    CHECK_EQ(st.shading.palette[1][1], 6);
    for (uint32_t i = 2; i < 16; i++)
        CHECK_EQ(st.shading.palette[1][i], 5);
    nvn_cmd off = { .op = NVN_CMD_SHADING_RATE_IMAGE_PALETTE, .x = { 0, 1, 0, 0 } };
    CHECK_EQ(nvn_draw_cmd(&r, &off), RL_OK);
    CHECK_EQ(st.shading.enabled, 0);
    CHECK_EQ(st.shading.palette[1][0], 5);
    nvn_cmd bind = { .op = NVN_CMD_BIND_SHADING_RATE_IMAGE, .x = { 0, 0x1234, 0 } };
    CHECK_EQ(nvn_draw_cmd(&r, &bind), RL_OK);
    CHECK_EQ(st.shading.image, 0x1234u);
    st.shading.attachment = (VkImageView)(uintptr_t)1;
    bind.x[1] = 0;
    CHECK_EQ(nvn_draw_cmd(&r, &bind), RL_OK);
    CHECK_EQ(st.shading.image, 0);
    CHECK(!st.shading.attachment);
    nvn_cmd mode = { .op = NVN_CMD_SET_SHADING_RATE_PALETTE_MODE, .x = { 0, 1 } };
    CHECK_EQ(nvn_draw_cmd(&r, &mode), RL_OK);
    CHECK_EQ(st.shading.mode, 0u);
    free(s->bytes);
    free(s);
}

TEST(nvn_arena_marks_only_written_chunks_and_zeroes_only_padding)
{
    enum { chunk = 256, size = 192 * chunk };
    uint8_t bytes[size], expected[size];
    uint64_t dirty[3] = { 0 };
    nvn_arena_mark(dirty, 13, 0);
    CHECK_EQ(dirty[0], 0);
    memset(bytes, 0, sizeof bytes);
    memset(bytes + 62 * chunk, 0xab, 68 * chunk);
    nvn_arena_mark(dirty, 62 * chunk, 68 * chunk);
    CHECK_EQ(dirty[0], UINT64_C(3) << 62);
    CHECK_EQ(dirty[1], UINT64_MAX);
    CHECK_EQ(dirty[2], 3);
    memcpy(expected, bytes, sizeof bytes);
    memset(expected + 62 * chunk + 17, 0, 67 * chunk - 13);
    nvn_arena_zero(dirty, bytes, 62 * chunk + 17, 129 * chunk + 4);
    CHECK_EQ(memcmp(bytes, expected, sizeof bytes), 0);
    CHECK_EQ(dirty[0], UINT64_C(1) << 62);
    CHECK_EQ(dirty[1], 0);
    CHECK_EQ(dirty[2], 2);
    nvn_arena_zero(dirty, bytes, 1, size);
    CHECK_EQ(dirty[0] | dirty[1] | dirty[2], 0);
    /* Separated runs in one word, including a partial chunk needing a second clear. */
    bytes[chunk + 1] = bytes[4 * chunk] = bytes[63 * chunk] = 1;
    nvn_arena_mark(dirty, chunk + 1, 1);
    nvn_arena_mark(dirty, 4 * chunk, 1);
    nvn_arena_mark(dirty, 63 * chunk, 1);
    nvn_arena_zero(dirty, bytes, chunk + 1, chunk + 2);
    CHECK_EQ(dirty[0], (UINT64_C(1) << 63) | 18);
    CHECK_EQ(bytes[chunk + 1], 0);
    CHECK_EQ(bytes[4 * chunk], 1);
    nvn_arena_zero(dirty, bytes, 0, 64 * chunk);
    CHECK_EQ(dirty[0], 0);
    memset(expected, 0, sizeof expected);
    CHECK_EQ(memcmp(bytes, expected, sizeof bytes), 0);
}

TEST(nvn_bank_hash_sees_every_byte_and_the_length)
{
    static uint8_t b[4096];
    for (uint32_t i = 0; i < sizeof b; i++)
        b[i] = (uint8_t)(i * 37 + 11);
    static const uint32_t lens[] = { 0, 1, 7, 8, 31, 32, 33, 256, 0x968, 4096 };
    for (uint32_t li = 0; li < sizeof lens / sizeof *lens; li++) {
        uint32_t n = lens[li];
        uint64_t base = nvn_bank_hash(b, n);
        CHECK_EQ(base, nvn_bank_hash(b, n));
        for (uint32_t i = 0; i < n; i++) {
            b[i] ^= 0x10;
            CHECK(nvn_bank_hash(b, n) != base);
            b[i] ^= 0x10;
        }
        if (n)
            CHECK(nvn_bank_hash(b, n - 1) != base);
    }
}

/**
 * @brief CPU time of the calling thread, in ns: time spent descheduled under load does not count, so the comparison
 * below holds at any load.
 */
static double thread_cpu_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

TEST(nvn_bank_hash_is_faster_than_one_serial_chain_positive_control)
{
    static uint8_t b[NVN_BANK2_BYTES];
    for (uint32_t i = 0; i < sizeof b; i++)
        b[i] = (uint8_t)(i * 7);
    volatile uint64_t sink = 0;
    enum { ROUNDS = 7, ITERS = 20000 };
    /* The two loops alternate and each keeps its best round: a round hit by a cache or frequency disturbance is
     * dropped for both, so the comparison does not depend on the machine being quiet. */
    double fast = 1e30, serial = 1e30;
    for (uint32_t r = 0; r < ROUNDS; r++) {
        double t0 = thread_cpu_ns();
        for (uint32_t k = 0; k < ITERS; k++) {
            b[0] = (uint8_t)k;
            sink += nvn_bank_hash(b, sizeof b);
        }
        double t1 = thread_cpu_ns();
        for (uint32_t k = 0; k < ITERS; k++) {
            b[0] = (uint8_t)k;
            uint64_t h = 0x9e3779b97f4a7c15ull ^ sizeof b, w;
            for (uint32_t i = 0; i < sizeof b; i += 8) {
                memcpy(&w, b + i, 8);
                h = (h ^ w) * 0xff51afd7ed558ccdull;
                h ^= h >> 32;
            }
            sink += h;
        }
        double t2 = thread_cpu_ns();
        if (t1 - t0 < fast)
            fast = t1 - t0;
        if (t2 - t1 < serial)
            serial = t2 - t1;
    }
    t_note("bank2 hash: %.0f ns serial, %.0f ns four chains (thread CPU time, best of %d)\n", serial / ITERS,
            fast / ITERS, (int)ROUNDS);
    CHECK(fast < serial);
}
