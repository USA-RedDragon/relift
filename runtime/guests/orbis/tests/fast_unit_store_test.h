/** @file fast_unit_store_test.h
 * @brief Gate-only, after the unit draw fixture. One fresh VM per test. */
#include "fast_unit_store.h"
#include "unit_store.inc"

static const uint64_t us_buffer = UINT64_C(0x200030000), us_picture = UINT64_C(0x200040000);
static uint32_t us_expected[2][RL_ORBIS_PAGE / 4];
static atomic_bool us_cancel;
static bool us_target, us_cancel_late;

static rlvk_result RLVK_CALL us_wait(rlvk_handle dev, uint32_t n, const rlvk_handle *fences,
                                     uint32_t all, uint64_t timeout)
{
    rlvk_result rc = ur_wait(dev, n, fences, all, timeout);
    if (!rc && ur.waits == 2) {
        if (us_target) {
            uint32_t last = us_expected[1][UD_AREA - 1] ^ 1u;
            ur.changed = rl_orbis_agc_write(us_picture + 4 * (UD_AREA - 1), &last, 4);
            us_expected[1][UD_AREA - 1] = last;
        }
        if (us_cancel_late)
            atomic_store(&us_cancel, true);
    }
    return rc;
}

static bool us_map(uint64_t addr, uint64_t offset, unsigned rights)
{
    return rl_orbis_write(ur.io, &addr, sizeof addr) &&
           !rl_orbis_direct_map2_inferred(ur.io, RL_ORBIS_PAGE, rights, RL_ORBIS_MAP_FIXED, offset, RL_ORBIS_PAGE);
}

static bool us_views(const rl_fast_store_plan *plan)
{
    unsigned rw = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    uint64_t temp = ur_span + 4 * RL_ORBIS_PAGE;
    ur.io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    if (!ur.io || rl_orbis_direct_allocate(65536, 131072, 65536, 65536, 12, ur.io) ||
        !us_map(ur_span, 65536, RL_ORBIS_PROT_GPU_READ) ||
        !us_map(temp, 65536, rw | RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) ||
        !rl_orbis_write(temp, plan->descriptor, 16) || rl_orbis_munmap(temp, RL_ORBIS_PAGE))
        return false;
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t offset = (i + 2) * 65536, addr = i ? us_picture : us_buffer;
        uint32_t *p = us_expected[i];
        for (unsigned j = 0; j < RL_ORBIS_PAGE / 4; ++j)
            p[j] = (i ? 0x63452900u : 0xbad00000u) + j;
        if (rl_orbis_direct_allocate(offset, offset + 65536, 65536, 65536, 12, ur.io) ||
            !us_map(addr, offset, rw) || !rl_orbis_agc_write(addr, p, RL_ORBIS_PAGE))
            return false;
        uint32_t before = p[0];
        p[0] ^= 1;
        if (rl_orbis_draw_publish(addr, (const uint8_t *)&before, (const uint8_t *)p, 4, false))
            return false;
    }
    rl_orbis_versions_enable(true);
    return true;
}

static void us_entry(rl_fast_unit_start *s, const rl_fast_candidate *c)
{
    s->row_count = 6;
    s->values[3] = (uint32_t)ur_span;
    s->values[4] = (uint32_t)(ur_span >> 32);
    s->values[5] = 2;
    s->values[6] = 0xcafef00d;
    s->vectors[5] = s->vectors[4];
    s->vectors[5].row = c->rows[5];
    s->vectors[4].row = c->rows[4];
    for (unsigned lane = 0; lane < 64; ++lane)
        s->vectors[4].value[lane] = lane;
}

enum us_case { US_EXACT, US_FRAGMENT, US_INPUT, US_TARGET, US_OVERLAP, US_CANCEL, US_ISSUE };

static void us_check(enum us_case which, const char *expected)
{
    CHECK(rl_orbis_draw_require() && rl_orbis_compute_require());
    g_c = boot_profile(NULL, true);
    CHECK(g_c);
    rl_fast_store_plan plan = { .groups = 1, .waves = 1, .capacity = 1, .mask = { 1 },
        .descriptor = { (uint32_t)us_buffer, (uint32_t)(us_buffer >> 32) | (16u << 16), 4, 0x14fac },
        .issue = { { 2, { 0xcafef00d, 4096, 1 } } },
        .picture = which == US_OVERLAP ? us_buffer + 32 : us_picture, .bytes = UD_AREA * 4 };
    rl_ps_draw_range ranges[] = { { ur_span, 16, false }, { us_buffer, 64, true }, { plan.picture, plan.bytes, true } };
    CHECK(us_views(&plan));
    uint32_t commands[UM_WORDS];
    memcpy(commands, um_commands, sizeof commands);
    commands[15] = (uint32_t)ur_span;
    commands[16] = (uint32_t)(ur_span >> 32);
    commands[17] = 2;
    commands[18] = 0xcafef00d;
    um_case f = { 0 };
    CHECK(um_prepare(&f, &store_build, &store_offer, commands, 24, 6, true));
    us_entry(&f.sealed, &store_build.candidate);
    us_entry(&f.start, &store_offer.candidate);
    CHECK(um_replay(&f));
    if (f.stop)
        fprintf(stderr, "UNITSTORE match: %s\n", f.stop);
    CHECK(!f.stop && f.out.open == RL_FAST_UNIT_SEPARATE_OBSERVATIONS);
    ur.real = rl_vkdev();
    CHECK(ur.real && strstr(ur.real->name, "llvmpipe"));
    fprintf(stderr, "UNITSTORE_DEVICE %s\n", ur.real->name);
    ur.device = *ur.real;
    ur.device.vkCmdDispatch = ur_dispatch;
    ur.device.checked_WaitForFences = us_wait;
    ur.device.vkCmdFillBuffer = ud_fill;
    orbis_ci_test_device(&ur.device);
    rl_fast_inputs in = { .count = 1, .cancelled = &us_cancel, .span = { { ur_span, 16 } } };
    const rl_fast_candidate *c = &f.out.pin->candidate;
    rl_orbis_graphics ps = { .spv = ud_pos_bound, .spv_bytes = sizeof ud_pos_bound };
    pair_fixture binding;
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
    rl_fast_unit_draw_input draw = { .match = &f.out, .pixel = &binding.pin, .raster = raster };
    if (which == US_EXACT) {
        const char *stop = rl_fast_unit_store(RL_PS_UNPROVEN, &draw, &in, &plan, ranges);
        CHECK(stop && !strcmp(stop, "FAST store unit"));
        rl_fast_token token = { 0 };
        stop = rl_fast_unit_run(&f.out, &in, &token);
        CHECK(stop && !strcmp(stop, "FAST store requires picture") && !token.data && !token.words);
        rl_fast_pixels pixels = { 0 };
        rl_fast_target target = { (const uint8_t *)us_expected[1], plan.bytes, true, true };
        stop = rl_fast_unit_draw(&draw, &in, &target, &pixels);
        CHECK(stop && !strcmp(stop, "FAST store requires owner") && !pixels.pixels && !pixels.bytes);
        CHECK(!ur.calls && !ur.waits && !ur.reads);
    }
    ud_poison = which == US_FRAGMENT;
    ur.change = which == US_INPUT;
    us_target = which == US_TARGET;
    us_cancel_late = which == US_CANCEL;
    if (which == US_ISSUE)
        plan.issue[0].data[1] ^= 1;
    const char *why = rl_fast_unit_store(RL_PS_ISOLATED_FIXTURE, &draw, &in, &plan, ranges);
    fprintf(stderr, "UNITSTORE %s: %s\n", expected ? expected : "exact", why ? why : "committed");
    CHECK(expected ? why && !strcmp(why, expected) : !why);
    CHECK(!ur.bad && ur.calls == (which == US_OVERLAP ? 0u : 1u));
    CHECK(ur.waits == (which == US_OVERLAP ? 0u : which == US_INPUT ? 1u : 2u));
    CHECK(ur.reads == (which == US_OVERLAP ? 0u : which == US_INPUT ? 2u : which == US_FRAGMENT ? 3u : 4u));
    CHECK(ur.changed == (ur.change || us_target) && ud_injected == (unsigned)ud_poison);
    CHECK(atomic_load(&us_cancel) == us_cancel_late);
    if (!expected) {
        const uint32_t xyz[] = { 0xcafef00d, 4096, 1 };
        memcpy(us_expected[0] + 8, xyz, sizeof xyz);
        unsigned red = 0;
        for (unsigned i = 0; i < UD_AREA; ++i) {
            unsigned x = i % UD_SIDE, y = i / UD_SIDE;
            if (2 * (2 * x + 1) + 2 * y + 1 < 2 * UD_SIDE) {
                us_expected[1][i] = 0xff0000ffu;
                ++red;
            }
        }
        CHECK_EQ(red, 64);
    }
    uint32_t seen[RL_ORBIS_PAGE / 4];
    CHECK(rl_orbis_agc_read(us_picture, seen, sizeof seen) && !memcmp(seen, us_expected[1], sizeof seen));
    CHECK(rl_orbis_agc_read(us_buffer, seen, sizeof seen));
    bool store_intact = !memcmp(seen, us_expected[0], sizeof seen);
    CHECK(store_intact);
    orbis_ci_test_device(NULL);
    um_end(&f);
}

TEST(orbis_unitstore_exact) { us_check(US_EXACT, NULL); }
TEST(orbis_unitstore_fault) { us_check(US_FRAGMENT, "FAST fragment fault"); }
TEST(orbis_unitstore_input) { us_check(US_INPUT, "FAST input changed"); }
TEST(orbis_unitstore_target) { us_check(US_TARGET, "PIX1 stale version"); }
TEST(orbis_unitstore_overlap) { us_check(US_OVERLAP, "PS owner overlap or order"); }
TEST(orbis_unitstore_cancel) { us_check(US_CANCEL, "FAST cancelled"); }
TEST(orbis_unitstore_issue) { us_check(US_ISSUE, "FAST store issue"); }
