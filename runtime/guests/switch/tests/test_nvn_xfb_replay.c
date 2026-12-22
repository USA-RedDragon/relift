/** @file test_nvn_xfb_replay.c
 * @brief Replay transform-feedback draws and read back the host's
 * input-assembly vertex count.
 */
#include "hos.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "tc.h"
#include "xfb_replay_shaders.h"

#include <relift/settings.h>
#include <stdio.h>
#include <string.h>

static void write_table(const char *path, const void *data, size_t size)
{
    FILE *f = fopen(path, "wb");
    CHECK(f);
    CHECK_EQ(fwrite(data, 1, size, f), size);
    CHECK_EQ(fclose(f), 0);
}

enum store_mode { NO_STORE, DISJOINT, REDIRECT, PENDING };
enum report_mode { NO_REPORT, DEFERRED, SETTLED };

static void xfb_replay_report(bool mirror, enum report_mode report, enum store_mode mode, unsigned stride)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", mirror ? "mirror" : "import"), RL_SETTING_OK);
    if (!T_NEED_NVN_READY() ||
        !T_NEED_FEATURE("transform feedback byte-count draw",
                        g.draw_indirect_byte_count && g.xfb_draw_stride_limit >= 24) ||
        !T_NEED_FEATURE("pipeline statistics queries", g.query_ok) ||
        (!mirror && !T_NEED_FEATURE("host memory import", g.host_import)))
        return;

    char dir[PATH_MAX], path[PATH_MAX + 16], iface[PATH_MAX + 16];
    CHECK(t_mkdtemp(dir, sizeof dir, "xfb-replay-XXXXXX"));
    snprintf(path, sizeof path, "%s/table.rlspv", dir);
    snprintf(iface, sizeof iface, "%s/table.rlspi", dir);
    write_table(path, xfb_spv, sizeof xfb_spv);
    write_table(iface, xfb_spi, sizeof xfb_spi);
    CHECK(nvn_shader_added_read(dir) > 0);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(remove(iface), 0);
    CHECK_EQ(remove(dir), 0);

    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + hp - 1) / hp * hp, pool = heap + 0x200, code = heap + 0x2000;
    CHECK(nvn_pool_make(pool, at, 4 * hp, 0));
    uint64_t gpu = nvn_pool_gpu(pool), ctrl = gpu + 0x404;
    CHECK(gpu != at);
    CHECK_EQ(nvn_mirror_guest(at, 4 * hp), mirror);
    static const uint8_t end[16] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 };
    memcpy(t_mem() + code, end, sizeof end);
    rl_st32(t_mem(), code + 12, 6);
    uint64_t cs = code + 0x1000, ctl = cs + 0x1000, arg = at + 0x2000, other = gpu + 0x1404;
    if (mode != NO_STORE) {
        memcpy(t_mem() + cs, end, 16);
        rl_st32(t_mem(), cs + 12, 7);
        rl_st64(t_mem(), arg, other);
        rl_st32(t_mem(), arg + 8, stride);
        CHECK_EQ(other >> 32, ctrl >> 32);
        for (int i = 0; i < 3; i++)
            rl_st32(t_mem(), ctl + 0x58 + 4 * i, 1);
        t_mem()[ctl + 0xba] = 16;
    }

    static nvn_gfx st;
    nvn_gfx_init(&st);

    st.viewports[0][2] = st.viewports[0][3] = 8;
    st.xfb.stride0 = 24;
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    const nvn_cmd begin = { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK, .x = { 0, ctrl } };
    const nvn_cmd stop = { .op = NVN_CMD_END_TRANSFORM_FEEDBACK, .x = { 0, ctrl } };
    const nvn_cmd fill = { .op = NVN_CMD_CLEAR_BUFFER, .x = { 0, ctrl + 4, 4, 96 } };
    const nvn_cmd value = { .op = NVN_CMD_REPORT_VALUE, .x = { 0, 48, ctrl + 4 } };
    const nvn_cmd draw = { .op = NVN_CMD_DRAW_TRANSFORM_FEEDBACK, .x = { 0, 0, ctrl } };
    const nvn_cmd reset = { .op = NVN_CMD_RESET_COUNTER, .x = { 0, 2 } };
    const nvn_cmd read = { .op = NVN_CMD_REPORT_COUNTER, .x = { 0, 2, gpu + 0x600 } };
    nvn_lock();
    CHECK_EQ(nvn_vk_cmd(&r, &reset), RL_OK);
    CHECK_EQ(nvn_vk_cmd(&r, &begin), RL_OK);
    CHECK_EQ(nvn_vk_cmd(&r, &stop), RL_OK);
    st.code[0] = code;
    CHECK_EQ(nvn_vk_cmd(&r, &fill), RL_OK);
    if (mode != NO_STORE) {
        st.code[NVN_STAGE_COMPUTE] = cs;
        st.control[NVN_STAGE_COMPUTE] = ctl;
        st.consts[NVN_STAGE_COMPUTE].addr = arg;
        st.consts[NVN_STAGE_COMPUTE].size = 16;
        const nvn_cmd redirect = { .op = NVN_CMD_CLEAR_BUFFER, .x = { 0, gpu + 0x2000, 4, (uint32_t)ctrl } };
        const nvn_cmd dispatch = { .op = NVN_CMD_DISPATCH_COMPUTE, .x = { 0, 1, 1, 1 } };
        if (mode >= REDIRECT)
            CHECK_EQ(nvn_vk_cmd(&r, &redirect), RL_OK);
        if (mode == PENDING)
            CHECK(nvn_vk_submit(&r));
        uint64_t d0, c0, d1, c1, pre = nvn_vk_submitted();
        nvn_draw_c1_counts(&d0, &c0);
        CHECK_EQ(nvn_vk_recording_writes(arg, 16), mode == REDIRECT);
        CHECK_EQ(nvn_vk_pending_write(arg, 16), mode == PENDING);
        CHECK_EQ(nvn_vk_cmd(&r, &dispatch), RL_OK);
        nvn_draw_c1_counts(&d1, &c1);
        CHECK_EQ(d1 - d0, 1);
        CHECK_EQ(c1, c0);
        CHECK_EQ(nvn_vk_submitted(), pre);
    }
    if (report != NO_REPORT) {
        CHECK_EQ(nvn_vk_cmd(&r, &value), RL_OK);
        CHECK(nvn_counters_report_due(at + 0x408, 4));
        CHECK(!nvn_counters_report_due(at + 0x404, 4));
    }
    if (report == SETTLED) {
        CHECK(nvn_vk_flush(&r));
        CHECK(!nvn_counters_report_due(at + 0x408, 4));
        CHECK_EQ(rl_ld32(t_mem(), at + 0x408), 48);
    }

    uint64_t seq = nvn_vk_submitted();
    uint64_t a[NVN_XFB_AUTO_KINDS], b[NVN_XFB_AUTO_KINDS];
    nvn_xfb_autos(a);
    int rc = nvn_vk_cmd(&r, &draw);
    nvn_xfb_autos(b);
    bool device = mode < REDIRECT && report == NO_REPORT;
    bool rejected = mode >= REDIRECT && !stride;
    CHECK_EQ(rc, rejected ? RL_PENDING : RL_OK);
    if (rejected)
        CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    if (device)
        CHECK_EQ(nvn_vk_submitted(), seq);
    if (!rejected)
        CHECK_EQ(nvn_vk_cmd(&r, &read), RL_OK);
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_vk_reading_guest(at + 0x404, 8));
    CHECK(nvn_vk_reading_guest(at + 0x1404, 4));
    CHECK_EQ(rl_ld32(t_mem(), at + 0x404), mode >= REDIRECT ? stride : 24);
    CHECK_EQ(rl_ld32(t_mem(), at + 0x408), report ? 48 : 96);
    CHECK_EQ(rl_ld32(t_mem(), at + 0x1404), mode == DISJOINT ? stride : 0);
    if (!rejected) {
        uint64_t seen = rl_ld64(t_mem(), at + 0x600);
        unsigned expected = report ? 2 : mode >= REDIRECT ? 8 : 4;
        CHECK_EQ(seen, expected);
    }
    CHECK_EQ(b[NVN_XFB_AUTO_DEVICE] - a[NVN_XFB_AUTO_DEVICE], device);

    nvn_unlock();
    if (st.xfb.scratch.buf)
        nvn_vk_staging_free(&st.xfb.scratch);
    nvn_vk_staging_free(&st.xfb.counters);
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
}

TEST(nvn_xfb_replay_direct_draw_observes_deferred_count) { xfb_replay_report(false, DEFERRED, NO_STORE, 24); }
TEST(nvn_xfb_replay_mirror_draw_observes_deferred_count) { xfb_replay_report(true, DEFERRED, NO_STORE, 24); }
TEST(nvn_xfb_replay_direct_draw_keeps_ordered_count_on_device) { xfb_replay_report(false, NO_REPORT, NO_STORE, 24); }
TEST(nvn_xfb_replay_mirror_draw_keeps_ordered_count_on_device) { xfb_replay_report(true, NO_REPORT, NO_STORE, 24); }
TEST(nvn_xfb_replay_direct_disjoint_12) { xfb_replay_report(false, NO_REPORT, DISJOINT, 12); }
TEST(nvn_xfb_replay_direct_redirect_12) { xfb_replay_report(false, NO_REPORT, REDIRECT, 12); }
TEST(nvn_xfb_replay_direct_redirect_0) { xfb_replay_report(false, NO_REPORT, REDIRECT, 0); }
TEST(nvn_xfb_replay_direct_pending_12) { xfb_replay_report(false, NO_REPORT, PENDING, 12); }
TEST(nvn_xfb_replay_direct_pending_0) { xfb_replay_report(false, NO_REPORT, PENDING, 0); }
TEST(nvn_xfb_replay_mirror_disjoint_12) { xfb_replay_report(true, NO_REPORT, DISJOINT, 12); }
TEST(nvn_xfb_replay_mirror_redirect_12) { xfb_replay_report(true, NO_REPORT, REDIRECT, 12); }
TEST(nvn_xfb_replay_mirror_redirect_0) { xfb_replay_report(true, NO_REPORT, REDIRECT, 0); }
TEST(nvn_xfb_replay_mirror_pending_12) { xfb_replay_report(true, NO_REPORT, PENDING, 12); }
TEST(nvn_xfb_replay_mirror_pending_0) { xfb_replay_report(true, NO_REPORT, PENDING, 0); }
TEST(nvn_xfb_replay_direct_settled) { xfb_replay_report(false, SETTLED, NO_STORE, 24); }
TEST(nvn_xfb_replay_mirror_settled) { xfb_replay_report(true, SETTLED, NO_STORE, 24); }