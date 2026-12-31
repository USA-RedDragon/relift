#include "compute_image_publish.h"

static uint64_t ci_io;
static bool ci_intervened;

static void ci_stale_input(void)
{
    uint8_t value = 0x42;
    ci_intervened = rl_orbis_agc_write(ci_table + 8191, &value, 1);
}

static void ci_stale_target(void)
{
    uint8_t value = 0x71;
    ci_intervened = rl_orbis_agc_write(ci_store + 65535, &value, 1);
}

static void ci_remap_target(void)
{
    uint32_t rights = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    ci_intervened = !rl_orbis_munmap(ci_store, 4 * page_bytes) &&
                    !ps_map(ci_io, ci_store, 8 * page_bytes, 4, rights);
}

static void ci_publish_case(bool reverse, enum ci_case action, void (*intervene)(void),
                            rl_ci_position position, const char *stop)
{
    static uint8_t seed[2][65536], snapshot[2][65536], expected[65536], after[65536];
    rl_ci_plan p = ci_plan();
    p.user[0] = (uint32_t)(ci_table >> 8);
    if (reverse) {
        uint32_t temp[8];
        memcpy(temp, p.user, sizeof temp);
        memcpy(p.user, p.user + 8, sizeof temp);
        memcpy(p.user + 8, temp, sizeof temp);
    }
    rl_ci_witness w;
    CHECK(rl_ps_versions_lock());
    const char *why = rl_ci_check_locked(&p, &w);
    rl_ps_versions_unlock();
    CHECK(!why);
    memset(seed, 0xa5, sizeof seed);
    memset(expected, 0xa5, sizeof expected);
    for (unsigned y = 0; y < 17; ++y) {
        for (unsigned x = 0; x < 33; ++x) {
            uint32_t value = w.input[16] + y * 33 + x;
            uint32_t source = value ^ (action == CI_FAULT && x == 32 && y == 16);
            uint64_t offset;
            CHECK(ci_pixel(&w.level[0], x, y, &offset));
            memcpy(seed[0] + offset, &source, 4);
            if (!(x & 1)) {
                CHECK(ci_pixel(&w.level[1], x, y, &offset));
                memcpy(expected + offset, &value, 4);
            }
        }
    }
    for (unsigned i = 0; i < 2; ++i)
        CHECK(rl_orbis_agc_write(w.level[i].view.address, seed[i], w.level[i].slice_stride));
    CHECK(rl_ps_versions_lock());
    why = rl_ci_check_locked(&p, &w);
    bool copied = !why;
    for (unsigned i = 0; copied && i < 2; ++i)
        copied = rl_orbis_compute_view_read_locked(w.level[i].view.address, snapshot[i], w.level[i].slice_stride);
    rl_ps_versions_unlock();
    CHECK(copied);
    memset(&ci_probe, 0, sizeof ci_probe);
    ci_probe.real = rl_vkdev();
    CHECK(ci_probe.real);
    ci_probe.proxy = *ci_probe.real;
    ci_probe.proxy.checked_WaitForFences = ci_wait;
    ci_probe.proxy.vkCmdDispatch = ci_dispatch;
    ci_probe.action = action;
    ci_probe.intervene = intervene;
    ci_intervened = false;
    rl_ci_request request = {
        .witness = &w, .grid = { 33, 17, 1 }, .local_size = 1,
        .spv = ci_both_code, .spv_bytes = sizeof ci_both_code,
        .input_words = w.input_words, .sampled = true, .storage = true,
        .snapshot = { snapshot[0], snapshot[1] },
        .bytes = { w.level[0].slice_stride, w.level[1].slice_stride }, .cancelled = ci_cancelled
    };
    orbis_ci_test_device(&ci_probe.proxy);
    why = rl_ci_run_publish(&request, RL_PS_ISOLATED_FIXTURE, position);
    orbis_ci_test_device(NULL);
    if (action == CI_WAIT)
        rl_vkdev_reap();
    if (!same_reason(why, stop))
        fprintf(stderr, "CI publication: expected %s got %s\n", stop ? stop : "success", why ? why : "success");
    CHECK(same_reason(why, stop));
    CHECK_EQ(ci_probe.dispatches, position == RL_CI_GROUP_XY);
    CHECK_EQ(ci_probe.waits, ci_probe.dispatches);
    CHECK(!ci_probe.mismatch);
    CHECK_EQ(ci_intervened, intervene != NULL);
    CHECK(rl_ps_versions_lock());
    const char *state = rl_ci_recheck_locked(&w);
    bool exact = true;
    for (unsigned i = 0; i < 2; ++i) {
        size_t size = w.level[i].slice_stride;
        exact = exact && !memcmp(seed[i], snapshot[i], size);
        if (!i && intervene == ci_stale_input)
            seed[i][8191] = 0x42;
        if (i && intervene == ci_stale_target)
            seed[i][65535] = 0x71;
        exact = exact && rl_orbis_compute_view_read_locked(w.level[i].view.address, after, size) &&
                !memcmp(after, i && !stop ? expected : seed[i], size);
    }
    rl_ps_versions_unlock();
    CHECK(exact);
    CHECK_EQ(state != NULL, !stop || intervene != NULL);
}

TEST(orbis_ci_publish_cold)
{
    ci_io = ci_setup();
    CHECK(ci_io);
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    for (unsigned i = 0; i < 2; ++i)
        ci_publish_case(false, CI_OK, NULL, RL_CI_GROUP_XY, "PIX1 cold backing");
}

TEST(orbis_ci_publish_bytes)
{
    ci_io = ci_setup();
    CHECK(ci_io);
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    uint8_t before[4] = {0}, after[4] = {1};
    CHECK(!rl_orbis_compute_publish(ci_store, before, after, sizeof after, false));
    ci_publish_case(false, CI_OK, NULL, RL_CI_GROUP_XY, NULL);
    ci_publish_case(true, CI_OK, NULL, RL_CI_GROUP_XY, NULL);
}

TEST(orbis_ci_publish_rollback)
{
    ci_io = ci_setup();
    CHECK(ci_io);
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    uint8_t before[4] = {0}, after[4] = {1};
    CHECK(!rl_orbis_compute_publish(ci_store, before, after, sizeof after, false));
    ci_publish_case(false, CI_OK, NULL, RL_CI_UNPROVED, "image_store_position");
    ci_publish_case(false, CI_OK, NULL, RL_CI_LOCAL_XY, "image_store_position");
    ci_publish_case(false, CI_FAULT, NULL, RL_CI_GROUP_XY, "image_witness_mismatch");
    ci_publish_case(false, CI_CANCEL, NULL, RL_CI_GROUP_XY, "image_cancelled");
    ci_publish_case(false, CI_WAIT, NULL, RL_CI_GROUP_XY, "image_fence");
    ci_publish_case(false, CI_OK, ci_stale_input, RL_CI_GROUP_XY, "PIX1 stale version");
    ci_publish_case(false, CI_OK, ci_stale_target, RL_CI_GROUP_XY, "PIX1 stale version");
    ci_publish_case(false, CI_OK, ci_remap_target, RL_CI_GROUP_XY, "PIX1 unavailable");
    rl_ci_plan p = ci_plan();
    p.sites[0].user = 8;
    static uint8_t before_alias[65536], after_alias[65536];
    CHECK(rl_ps_versions_lock());
    bool seen = rl_orbis_compute_view_read_locked(ci_store, before_alias, sizeof before_alias);
    rl_ps_versions_unlock();
    CHECK(seen);
    CHECK(ci_reason(&p, "image_feedback"));
    CHECK(rl_ps_versions_lock());
    seen = rl_orbis_compute_view_read_locked(ci_store, after_alias, sizeof after_alias);
    rl_ps_versions_unlock();
    CHECK(seen && !memcmp(before_alias, after_alias, sizeof before_alias));
}
