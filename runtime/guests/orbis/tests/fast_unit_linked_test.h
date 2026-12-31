/** @file fast_unit_linked_test.h
 * @brief After the unitdraw fixtures. Real detached PM4 walks and private
 * binding 2, no live draw. Both seals come from the stage FlatPin test. */
#include "fast_unit_linked.h"
#include "unit_linked.inc"

static const uint32_t ul_context[] = {
    0xc0016900, 0x191, 0x400, 0xc0016900, 0x205, 0,
    0xc0026900, 0x1b3, 2, 2, 0xc0016900, 0x1b6, 1, 0xc0016900, 0x1b8, 0,
};

enum { UL_WORDS = UM_WORDS + sizeof ul_context / 4, UL_SIDE = 32, UL_AREA = UL_SIDE * UL_SIDE };

typedef struct {
    um_case base;
    rl_fast_unit_linked_match matched;
    rl_fast_unit_parameters params[2];
    rl_fast_unit_link_input link;
    uint32_t created[14], code[2][14], stream[2][UL_WORDS];
} ul_case;

static void ul_entry(rl_fast_unit_start *s, rl_fast_unit_parameters *params, const rl_fast_candidate *c)
{
    um_entry(s, c);
    const uint32_t half = 0x3f000000, minus_half = 0xbf000000;
    const uint32_t pos[2][3] = { { minus_half, 0, minus_half }, { minus_half, minus_half, half } };
    for (unsigned i = 0; i < 2; ++i)
        memcpy(s->vectors[i].value, pos[i], sizeof pos[i]);
    unsigned index = c->row_count == 6 ? 5 : 7;
    s->vectors[4].row.mask = c->rows[index].mask;
    const uint32_t color[4][3] = {
        { 0x3e800000, 0x3f800000, 0 }, { 0x3e000000, 0, 0x3f800000 },
        { 0x3f400000, 0, 0x3f800000 }, { 0x3f600000, 0x3f800000, 0 },
    };
    params->count = c->row_count - 5;
    for (unsigned i = 0; i < params->count; ++i) {
        unsigned reg = i == 3 ? 8 : 4 + i;
        params->row[i].row = (rl_fast_row){ reg, c->rows[reg].mask };
        for (unsigned j = 0; j < 64; ++j)
            params->row[i].value[j] = j < 3 ? color[i][j] : 0xdec0adde;
    }
}

static bool ul_capture(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    ul_case *u = user;
    um_case *f = &u->base;
    if (k->count != 2 || !k->body || ++f->calls != 1 ||
        !rl_orbis_read(WORDS, f->after[1], sizeof f->after[1]) ||
        !rl_orbis_read(SHADER, u->code[1], sizeof u->code[1]) ||
        !rl_orbis_read(UM_DCB, u->stream[1], sizeof u->stream[1]))
        return false;
    f->input.prepared.mapping = __atomic_load_n(&rl_orbis_vm()->map_gen, __ATOMIC_ACQUIRE);
    f->stop = rl_fast_unit_linked_compare(p, k, d, &f->input, &u->link, &u->matched);
    f->packet = *k;
    f->prepared = *d;
    memcpy(f->body, k->body, sizeof f->body);
    f->packet.body = f->body;
    return true;
}

static bool ul_begin(ul_case *u, const rl_fast_unit_link *link, const rl_fast_unit_pin *offer)
{
    um_case *f = &u->base;
    const rl_fast_unit_pin *pin = link->geometry;
    uint32_t stream[UL_WORDS];
    memcpy(stream, um_commands, (UM_WORDS - 3) * 4);
    memcpy(stream + UM_WORDS - 3, ul_context, sizeof ul_context);
    memcpy(stream + UL_WORDS - 3, um_commands + UM_WORDS - 3, 12);
    f->prefix = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    f->draw = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ .user = u, .draw = ul_capture });
    if (!f->prefix || !f->draw || pin->header.count != 63 || pin->candidate.original.count != 14 ||
        pin->candidate.row_count != (link->key[3] == 1 ? 6u : 9u) || offer->candidate.row_count != pin->candidate.row_count ||
        rl_orbis_map_fixed(UM_DCB, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) ||
        !rl_fast_writer_begin() || !rl_fast_writer_attach(f->prefix) ||
        !rl_orbis_write(UM_DCB, stream, sizeof stream) ||
        !rl_orbis_write(WORDS, pin->header.data, sizeof f->before) ||
        !rl_orbis_write(SHADER, pin->candidate.original.data, sizeof u->created) ||
        !rl_orbis_read(WORDS, f->before, sizeof f->before) || !rl_orbis_read(SHADER, u->created, sizeof u->created) ||
        H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER))
        return false;
    uint64_t map = __atomic_load_n(&rl_orbis_vm()->map_gen, __ATOMIC_ACQUIRE);
    if (!rl_orbis_read(UM_DCB, u->stream[0], sizeof u->stream[0]) || !rl_orbis_pm4_run(f->prefix, UM_DCB, UL_WORDS - 3) ||
        rl_fast_writer_snapshot(f->prefix, &f->creation) || !rl_orbis_read(WORDS, f->after[0], sizeof f->after[0]) ||
        !rl_orbis_read(SHADER, u->code[0], sizeof u->code[0]))
        return false;
    f->creation.original = (rl_fast_words){ f->before, 63 };
    f->creation.created = (rl_fast_words){ u->created, 14 };
    f->creation.relocated = (rl_fast_words){ f->after[0], 63 };
    f->creation.bound = (rl_fast_words){ u->code[0], 14 };
    f->offer = *offer;
    ul_entry(&f->sealed, &u->params[0], &pin->candidate);
    ul_entry(&f->start, &u->params[1], &offer->candidate);
    u->link = (rl_fast_unit_link_input){ link, &u->params[0], &u->params[1] };
    f->input = (rl_fast_unit_input){
        .no_system_debugger = true, .exports_enabled = true, .pin = pin, .pins = 1,
        .offer = &f->offer, .offers = 1, .history = f->prefix, .creation = &f->creation,
        .prefix = { map, UM_DCB, { u->stream[0], UL_WORDS } }, .prepared = { 0, UM_DCB, { u->stream[1], UL_WORDS } },
        .relocated = { f->after[1], 63 }, .bound = { u->code[1], 14 }, .sealed = &f->sealed, .start = &f->start,
        .group = { .contract = 2, .groups = 1, .waves = 1, .wave_size = 64, .primitives = 1,
                   .vertex_lane = { 0, 1, 2 }, .indices = { 0, 1, 2 }, .declared = { 3, 1 }, .reserved = { 3, 1 } },
    };
    return rl_orbis_pm4_run(f->draw, UM_DCB, UL_WORDS) && f->calls == 1;
}

static const char *ul_retry(ul_case *u)
{
    um_case *f = &u->base;
    return rl_fast_unit_linked_compare(f->draw, &f->packet, &f->prepared, &f->input, &u->link, &u->matched);
}

static void ul_pixels(const rl_fast_unit_link *link, const rl_fast_unit_pin *offer,
                      const rl_fast_ps_pin *alternate, uint32_t rgba)
{
    ul_case u = { 0 };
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
    CHECK(ul_begin(&u, link, offer));
    if (u.base.stop)
        fprintf(stderr, "UNITLINKED match: %s\n", u.base.stop);
    CHECK(!u.base.stop && u.matched.unit.open == RL_FAST_UNIT_SEPARATE_OBSERVATIONS);
    const char *why = um_retry(&u.base);
    CHECK(why && !strcmp(why, "SPI_VS_OUT_CONFIG"));
    ur.real = rl_vkdev();
    CHECK(ur.real && strstr(ur.real->name, "llvmpipe"));
    fprintf(stderr, "UNITLINKED_DEVICE %s\n", ur.real->name);
    ur.device = *ur.real;
    ur.device.vkCmdDispatch = ur_dispatch;
    ur.device.checked_WaitForFences = ur_wait;
    ur.record_words = 1422;
    orbis_ci_test_device(&ur.device);
    atomic_bool cancelled = false;
    rl_fast_inputs in = { .count = 1, .cancelled = &cancelled, .span = { { ur_span, 4 } } };
    const rl_fast_candidate *c = &link->geometry->candidate;
    const rl_fast_ps_pin *ps = link->pixel;
    uint32_t header[48], original[9];
    CHECK(ps->header.count == 48 && ps->payload.count == 9 && ps->reachable.count == 8);
    memcpy(header, ps->header.data, sizeof header);
    memcpy(original, ps->payload.data, sizeof original);
    rl_fast_pair_input d = {
        .candidate = c, .variant = u.matched.unit.variant, .reader = c->reader, .complete = 1,
        .fragment = { ps->pixel->spv, ps->pixel->spv_bytes / 4 }, .topology = RL_ORBIS_PRIM_TRIANGLES,
        .samples = 1, .sample_mask = 1, .colors = 1, .color_format = 9, .target_mask = 15,
        .shader_mask = 15, .unorm8 = 1, .width = UL_SIDE, .height = UL_SIDE, .max_outputs = 8, .max_inputs = 4,
        .private_abi = 1, .fragment_atomics = 1, .int64 = 1,
        .raster = { .viewport_enabled = true, .w0_format = true, .dx_clip = true, .width = UL_SIDE,
                    .height = UL_SIDE, .max_depth = 1, .right = UL_SIDE, .bottom = UL_SIDE },
        .version = RL_FAST_PAIR_VERSION, .profile = RL_FAST_PS_CATALOG, .pixel = ps->pixel, .pixel_count = 1,
        .pins = ps, .pin_count = 1, .header = { header, 48 }, .original = { original, 9 },
        .rsrc1 = 0xc0000, .input_addr = 2, .input_ena = 2, .input_count = 1, .input_written = 1, .controls = { 0x400 },
    };
    uint32_t seed[UL_AREA], saved[UL_AREA];
    for (unsigned i = 0; i < UL_AREA; ++i)
        saved[i] = seed[i] = 0x63452900u + i;
    rl_fast_target target = { (const uint8_t *)seed, sizeof seed, true, true };
    rl_fast_pixels result = { 0 };
    why = rl_fast_unit_linked_draw(&u.matched, &d, &in, &target, &result);
    if (why)
        fprintf(stderr, "UNITLINKED exact: %s\n", why);
    CHECK(!why && result.pixels && result.bytes == sizeof seed);
    CHECK(!ur.bad && ur.calls == 1 && ur.waits == 2 && ur.reads == 4);
    /** @brief (8,8), (16,8), (8,24). No center lies on 2x+y=40. */
    unsigned covered = 0;
    for (unsigned i = 0; i < UL_AREA; ++i) {
        unsigned x = i % UL_SIDE, y = i / UL_SIDE;
        bool inside = x >= 8 && y >= 8 && 2 * (2 * x + 1) + (2 * y + 1) < 80;
        uint32_t actual;
        memcpy(&actual, result.pixels + 4 * i, sizeof actual);
        CHECK_EQ(actual, inside ? rgba : saved[i]);
        covered += inside;
    }
    CHECK_EQ(covered, 64);
    CHECK(!memcmp(seed, saved, sizeof seed));
    fprintf(stderr, "UNITLINKED exact: %08x %u covered %u unchanged\n", rgba, covered, UL_AREA - covered);
    free(result.pixels);
    result = (rl_fast_pixels){ 0 };
    unsigned char prior[sizeof u.matched];
    memcpy(prior, &u.matched, sizeof prior);
#define UL_MATCH_FLIP(field, bit, reason) do { \
        (field) ^= bit; \
        why = ul_retry(&u); \
        (field) ^= bit; \
        fprintf(stderr, "UNITLINKED match expected %s: %s\n", reason, why ? why : "accepted"); \
        CHECK(why && !strcmp(why, reason) && !memcmp(prior, &u.matched, sizeof prior)); \
        CHECK(!result.pixels && !result.bytes && !memcmp(seed, saved, sizeof seed)); \
        CHECK(ur.calls == 1 && ur.waits == 2); \
    } while (0)
    uint32_t *context = u.base.draw->regs[RL_PM4_CONTEXT];
    UL_MATCH_FLIP(context[0x191], 1u, "FAST unit input slot");
    UL_MATCH_FLIP(context[0x191], 0x40u, "FAST unit input control");
    UL_MATCH_FLIP(context[0x191], 0x400u, "FAST unit smooth input");
    UL_MATCH_FLIP(context[0x205], (1u << 19), "FAST unit provoking vertex");
    UL_MATCH_FLIP(context[0x1b3], 1u, "FAST unit pixel launch");
    UL_MATCH_FLIP(u.base.offer.candidate.link_key[7], 1u, "unit pin link_key");
    UL_MATCH_FLIP(u.params[1].row[0].value[63], 1u, "unit start lane value");
#undef UL_MATCH_FLIP
    CHECK(!ul_retry(&u));
#define UL_REFUSE(reason, dispatches, reads_expected) do { \
        unsigned before_calls = ur.calls, before_waits = ur.waits; \
        ur.reads = 0; \
        ur.inject = false; \
        why = rl_fast_unit_linked_draw(&u.matched, &d, &in, &target, &result); \
        fprintf(stderr, "UNITLINKED expected %s: %s\n", reason, why ? why : "accepted"); \
        CHECK(why && !strcmp(why, reason) && !result.pixels && !result.bytes); \
        CHECK(!ur.bad && ur.calls == before_calls + dispatches && ur.waits == before_waits + dispatches); \
        CHECK(ur.reads == reads_expected && (!ur.target || ur.inject)); \
        CHECK(!memcmp(seed, saved, sizeof seed)); \
    } while (0)
    u.matched.link.version ^= 1;
    UL_REFUSE("FAST unit linked profile", 0, 0);
    u.matched.link.version ^= 1;
    u.matched.link.key[7] ^= 1;
    UL_REFUSE("FAST unit channel mask", 0, 0);
    u.matched.link.key[7] ^= 1;
    d.controls[0] = 0x401;
    UL_REFUSE("FAST unit input slot", 0, 0);
    d.controls[0] = 0x440;
    UL_REFUSE("FAST unit input control", 0, 0);
    d.controls[0] = 0x420;
    UL_REFUSE("FAST unit default input", 0, 0);
    d.controls[0] = 0;
    UL_REFUSE("FAST unit smooth input", 0, 0);
    d.controls[0] = 0x400;
    d.raster.provoking_last = true;
    UL_REFUSE("FAST unit provoking vertex", 0, 0);
    d.raster.provoking_last = false;
    CHECK(alternate->payload.count == 9 && alternate->pixel->spv_bytes == ps->pixel->spv_bytes);
    CHECK(!memcmp(alternate->pixel->spv, ps->pixel->spv, ps->pixel->spv_bytes));
    CHECK(!memcmp(original, alternate->payload.data, 8 * 4) && original[8] != alternate->payload.data[8]);
    original[8] = alternate->payload.data[8];
    UL_REFUSE("PS original", 0, 0);
    d.pins = alternate;
    d.pixel = alternate->pixel;
    d.fragment.data = alternate->pixel->spv;
    UL_REFUSE("FAST unit pixel identity", 0, 0);
    d.pins = ps;
    d.pixel = ps->pixel;
    d.fragment.data = ps->pixel->spv;
    original[8] = ps->payload.data[8];
    ur.target = 1;
    ur.word = 1936;
    ur.value = link->key[3] ^ 1;
    UL_REFUSE("FAST unit parameter mask", 1, 1);
    ur.target = 2;
    ur.word = 910;
    ur.value = 0;
    UL_REFUSE("FAST unit parameter value", 1, 2);
    ur.word = 1421;
    ur.value = 1;
    UL_REFUSE("FAST unit stray parameter", 1, 2);
    ur.word = 907;
    ur.value = 0;
    UL_REFUSE("FAST publication key", 1, 2);
#undef UL_REFUSE
    uint32_t seen;
    CHECK(rl_orbis_agc_read(ur_span, &seen, sizeof seen) && seen == 41);
    orbis_ci_test_device(NULL);
    um_end(&u.base);
}

TEST(orbis_fast_unit_linked_single)
{
    ul_pixels(&ul_link1, &ul_offer1, &ul_other1, 0xff000040);
}

TEST(orbis_fast_unit_linked_full)
{
    ul_pixels(&ul_link15, &ul_offer15, &ul_other15, 0xdfbf2040);
}
