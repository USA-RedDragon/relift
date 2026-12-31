/** @file fast_unit_draw_test.h
 * @brief Include after the unit matcher and runner fixtures. The stage test
 * supplies two separately compiled no-input PixelBinding records. */
#include "fast_unit_draw.h"
#include "fast_pair/bind.inc"
#include "unit_pixel.inc"

enum { UD_SIDE = 16, UD_AREA = UD_SIDE * UD_SIDE };

static bool ud_poison;
static unsigned ud_injected;

static void RLVK_CALL ud_fill(rlvk_handle cmd, rlvk_handle buffer, uint64_t offset, uint64_t bytes, uint32_t value)
{
    if (ud_poison && !offset && bytes == 36 * 4 && !value) {
        ++ud_injected;
        ur.real->vkCmdFillBuffer(cmd, buffer, 0, 33 * 4, 0);
        ur.real->vkCmdFillBuffer(cmd, buffer, 33 * 4, 4, 1);
        ur.real->vkCmdFillBuffer(cmd, buffer, 34 * 4, 8, 0);
    } else {
        ur.real->vkCmdFillBuffer(cmd, buffer, offset, bytes, value);
    }
}

TEST(orbis_fast_unit_pixels)
{
    um_case f = { 0 };
    CHECK(rl_orbis_draw_require() && rl_orbis_compute_require());
    g_c = boot_profile(NULL, true);
    CHECK(g_c);
    ur.io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    CHECK(ur.io && !rl_orbis_direct_allocate(65536, 131072, 65536, 65536, 12, ur.io));
    CHECK(rl_orbis_write(ur.io, &ur_span, sizeof ur_span));
    CHECK(!rl_orbis_direct_map2_inferred(ur.io, RL_ORBIS_PAGE, RL_ORBIS_PROT_GPU_READ,
                                         RL_ORBIS_MAP_FIXED, 65536, RL_ORBIS_PAGE));
    rl_orbis_versions_enable(true);
    CHECK(ur_seed(41));
    CHECK(um_prefix_booted(&f) && um_replay(&f));
    if (f.stop)
        fprintf(stderr, "UNITDRAW match: %s\n", f.stop);
    CHECK(!f.stop && f.out.open == RL_FAST_UNIT_SEPARATE_OBSERVATIONS);
    ur.real = rl_vkdev();
    CHECK(ur.real && strstr(ur.real->name, "llvmpipe"));
    fprintf(stderr, "UNITDRAW_DEVICE %s\n", ur.real->name);
    ur.device = *ur.real;
    ur.device.vkCmdDispatch = ur_dispatch;
    ur.device.checked_WaitForFences = ur_wait;
    ur.device.vkCmdFillBuffer = ud_fill;
    orbis_ci_test_device(&ur.device);
    atomic_bool cancelled = false;
    rl_fast_inputs in = { .count = 1, .cancelled = &cancelled, .span = { { ur_span, 4 } } };
    const rl_fast_candidate *c = &f.out.pin->candidate;
    rl_orbis_graphics ps = { .spv = ud_pos_bound, .spv_bytes = sizeof ud_pos_bound };
    rl_orbis_graphics other = { .spv = ud_clip_bound, .spv_bytes = sizeof ud_clip_bound };
    pair_fixture binding, alternate;
    rl_fast_pair_input raster = {
        .candidate = c, .variant = f.out.variant, .reader = c->reader, .complete = 1,
        .fragment = { ps.spv, ps.spv_bytes / 4 }, .topology = RL_ORBIS_PRIM_TRIANGLES,
        .samples = 1, .sample_mask = 1, .colors = 1, .color_format = 9, .target_mask = 15,
        .shader_mask = 15, .unorm8 = 1, .width = UD_SIDE, .height = UD_SIDE, .max_outputs = 4,
        .private_abi = 1, .fragment_atomics = 1, .int64 = 1,
        .raster = { .viewport_enabled = true, .w0_format = true, .dx_clip = true, .width = UD_SIDE,
                    .height = UD_SIDE, .max_depth = 1, .right = UD_SIDE, .bottom = UD_SIDE },
    };
    CHECK(bind_fixture(&raster, &ps, &binding, ud_pos_bind, sizeof ud_pos_bind / 4));
    rl_fast_pair_input crossed = raster;
    crossed.fragment = (rl_fast_words){ other.spv, other.spv_bytes / 4 };
    CHECK(bind_fixture(&crossed, &other, &alternate, ud_clip_bind, sizeof ud_clip_bind / 4));
    CHECK(other.code_bytes != ps.code_bytes && !raster.input_count && !crossed.input_count);
    rl_fast_unit_draw_input draw = { .match = &f.out, .pixel = &binding.pin, .raster = raster };
    uint32_t seed[UD_AREA], original[UD_AREA];
    for (unsigned i = 0; i < UD_AREA; ++i)
        original[i] = seed[i] = 0x63452900u + i;
    rl_fast_target target = { (const uint8_t *)seed, sizeof seed, true, true };
    rl_fast_pixels result = { 0 };
    const char *why = rl_fast_unit_draw(&draw, &in, &target, &result);
    if (why)
        fprintf(stderr, "UNITDRAW exact: %s\n", why);
    CHECK(!why && result.pixels && result.bytes == sizeof seed);
    CHECK(!ur.bad && ur.calls == 1 && ur.waits == 2 && ur.reads == 4);
    /** @brief Screen vertices (0,0), (8,0), (0,16). No center lies on
     * 2x + y = 16: the left side at each center is a half integer. */
    unsigned covered = 0;
    for (unsigned i = 0; i < UD_AREA; ++i) {
        unsigned x = i % UD_SIDE, y = i / UD_SIDE;
        bool inside = 2 * (2 * x + 1) + (2 * y + 1) < 2 * UD_SIDE;
        uint32_t actual;
        memcpy(&actual, result.pixels + 4 * i, sizeof actual);
        CHECK_EQ(actual, inside ? 0xff0000ffu : original[i]);
        covered += inside;
    }
    CHECK_EQ(covered, 64);
    CHECK(!memcmp(seed, original, sizeof seed));
    fprintf(stderr, "UNITDRAW exact: %u red, %u unchanged\n", covered, UD_AREA - covered);
    free(result.pixels);
    result = (rl_fast_pixels){ 0 };
#define UD_REFUSE(reason, dispatches, waits_expected, reads_expected) do { \
        unsigned before_calls = ur.calls, before_waits = ur.waits; \
        ur.reads = 0; \
        ur.inject = false; \
        why = rl_fast_unit_draw(&draw, &in, &target, &result); \
        fprintf(stderr, "UNITDRAW expected %s: %s\n", reason, why ? why : "accepted"); \
        CHECK(why && !strcmp(why, reason) && !result.pixels && !result.bytes); \
        CHECK(!ur.bad && ur.calls == before_calls + dispatches && ur.waits == before_waits + waits_expected); \
        CHECK(ur.reads == reads_expected && (!ur.target || ur.inject)); \
        CHECK(!memcmp(seed, original, sizeof seed)); \
    } while (0)
    rl_fast_unit_match changed = f.out;
    draw.match = &changed;
    changed.open = 0;
    UD_REFUSE("FAST unit observations", 0, 0, 0);
    changed = f.out;
    changed.snapshot.launch.count = 1;
    UD_REFUSE("FAST unit input count", 0, 0, 0);
    changed = f.out;
    changed.snapshot.launch.primitive = RL_ORBIS_PRIM_POINTS;
    UD_REFUSE("FAST unit input topology", 0, 0, 0);
    changed = f.out;
    changed.snapshot.launch.out_primitive = 0;
    UD_REFUSE("FAST unit output topology", 0, 0, 0);
    draw.match = &f.out;
    draw.raster.topology = RL_ORBIS_PRIM_POINTS;
    UD_REFUSE("FAST unit output topology", 0, 0, 0);
    draw.raster = crossed;
    UD_REFUSE("FAST unit pixel pin", 0, 0, 0);
    draw.raster = raster;
    binding.payload[raster.original.count - 1] ^= 1;
    UD_REFUSE("PS original", 0, 0, 0);
    binding.payload[raster.original.count - 1] ^= 1;
    ur.target = 2;
    ur.word = 513;
    ur.value = 2;
    UD_REFUSE("FAST unit index order", 1, 1, 2);
    ur.word = 896;
    ur.value = 6;
    UD_REFUSE("FAST indirect record", 1, 1, 2);
    ur.target = 0;
    ud_poison = true;
    UD_REFUSE("FAST fragment fault", 1, 2, 3);
    CHECK_EQ(ud_injected, 1);
#undef UD_REFUSE
    uint32_t seen;
    CHECK(rl_orbis_agc_read(ur_span, &seen, sizeof seen) && seen == 41);
    CHECK(!um_retry(&f));
    orbis_ci_test_device(NULL);
    um_end(&f);
}
