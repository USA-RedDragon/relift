/** @file test.h
 * @brief The reference captures a whole ordinary draw. Replay has no vertex catalog row or readable callback.
 */
#include "fast_ps_plan/plan.h"

enum { PSP_CODE = 0x600000, PSP_VS = PSP_CODE + 512, PSP_DATA = PSP_CODE + 1024,
       PSP_IMAGE = PSP_CODE + 4096, PSP_COLOR = PSP_CODE + 8192, PSP_N = 64 };

static unsigned psp_reads;

static bool psp_unavailable(uint64_t address, void *dst, size_t bytes)
{
    (void)address;
    (void)dst;
    (void)bytes;
    ++psp_reads;
    return false;
}

static void psp_misses(rl_orbis_program program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                       const rl_orbis_pm4_draw *d)
{
    const rl_orbis_graphics *ps = program.graphics;
    rl_fast_ps_plan out;
    const struct { unsigned reg, delta; const char *reason; } bad[] = {
        { 0x2C0B, 2, "PS selection" }, { 0x2C0B, 1, "PS resources" },
        { 0x2C0A, 1u << 20, "PS selection" }, { 0xA1B6, 0x8000, "PS selection" },
        { 0xA1B3, 1, "PS selection" }, { 0xA08F, 1, "PS target" },
        { 0xA08E, 1, "PS target" }, { 0xA1C5, 1, "PS selection" },
        { 0xA203, 64, "PS kill" }, { 0xA019, 1, "PS sample state" },
        { 0xA1B8, 1, "PS interpolation" }, { 0xA191, 1, "PS interpolation" },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        unsigned reg = bad[i].reg;
        rl_orbis_pm4_space space = reg < 0xA000 ? RL_PM4_SH : RL_PM4_CONTEXT;
        uint32_t *word = p->regs[space] + (reg - p->profile->ranges[space].first);
        *word ^= bad[i].delta;
        const char *stop = rl_fast_ps_derive(&program, p, k, d, &out);
        if (!same_reason(stop, bad[i].reason))
            fprintf(stderr, "PS miss %u: %s\n", i, stop ? stop : "accepted");
        CHECK(same_reason(stop, bad[i].reason) && !out.row && !out.programs.pixel);
        *word ^= bad[i].delta;
    }
    unsigned sh = p->profile->ranges[RL_PM4_SH].first;
    if (ps->dx10_clamp_key) {
        p->regs[RL_PM4_SH][0x2C0A - sh] ^= 1u << 21;
        CHECK(same_reason(rl_fast_ps_derive(&program, p, k, d, &out), "PS selection"));
        p->regs[RL_PM4_SH][0x2C0A - sh] ^= 1u << 21;
    }
    unsigned index = 0x2C0C - sh + (ps->user_sgprs > 1);
    p->written[RL_PM4_SH][index] = 0;
    CHECK(same_reason(rl_fast_ps_derive(&program, p, k, d, &out), "PS user unwritten"));
    p->written[RL_PM4_SH][index] = 1;
    rl_orbis_graphics rows[] = { *ps, *ps };
    program.graphics = rows;
    program.graphics_count = 2;
    CHECK(same_reason(rl_fast_ps_derive(&program, p, k, d, &out), "PS selection"));
    program.graphics_count = 1;
    rows[0].pixel_store = true;
    CHECK(same_reason(rl_fast_ps_derive(&program, p, k, d, &out), "PS effects"));
    rows[0] = *ps;
    if (program.indirect_count) {
        const rl_orbis_indirect *saved = program.indirect;
        if (program.indirect->load_count == 4) {
            rl_orbis_indirect over = *program.indirect;
            over.load_count = 5;
            program.indirect = &over;
            CHECK(same_reason(rl_fast_ps_derive(&program, p, k, d, &out), "PS snapshot metadata"));
            CHECK(!out.row && !out.programs.texture);
            fprintf(stderr, "PS_BOUND images=4 reject=5\n");
        }
        program.indirect_count = 0;
        CHECK(same_reason(rl_fast_ps_derive(&program, p, k, d, &out), "PS snapshot metadata"));
        program.indirect = saved;
        program.indirect_count = 1;
    }
    if (ps->pixel_load_count == 1 && !program.indirect_count && (ps->requirements & RL_ORBIS_PS_ARITHMETIC)) {
        rl_orbis_pixel_load loads[129];
        for (unsigned i = 0; i < 129; ++i)
            loads[i] = *ps->pixel_loads;
        rows[0].pixel_loads = loads;
        rows[0].pixel_load_count = 128;
        CHECK(!rl_fast_ps_derive(&program, p, k, d, &out));
        CHECK(out.shadow[127] == out.shadow[0] && out.shadow[0]);
        loads[127].words = 2;
        CHECK(same_reason(rl_fast_ps_derive(&program, p, k, d, &out), "PS shadow capacity"));
        loads[127].words = 1;
        rows[0].pixel_load_count = 129;
        CHECK(same_reason(rl_fast_ps_derive(&program, p, k, d, &out), "PS shadow capacity"));
        CHECK(!out.row && !out.programs.fragment_shadow);
        rows[0] = *ps;
        fprintf(stderr, "PS_BOUND words=128 reject=129\n");
    }
    if (ps->pixel_load_count) {
        rl_orbis_pm4_draw alias = *d;
        alias.color[0].image.address = PSP_DATA;
        CHECK(same_reason(rl_fast_ps_derive(&program, p, k, &alias, &out), "PS snapshot"));
        CHECK(strstr(p->error, "overlaps color") && !out.row && !out.programs.fragment_shadow);
        p->error[0] = 0;
    }
}

static void psp_draw(const char *name, const rl_orbis_graphics *ps, const uint32_t *user,
                     const rl_orbis_indirect *record, uint32_t expected, bool killed)
{
    const uint32_t vs[] = { 0xbf810000 };
    bool flat = ps->requirements == RL_ORBIS_PS_FLAT_PARAM0;
    bool discard = (ps->requirements & RL_ORBIS_PS_DISCARD) != 0;
    size_t words = 0;
    uint32_t *module = fast_file(flat ? "flat.ordinary" : "pos.ordinary", &words);
    CHECK(module && words >= 5);
    const rl_orbis_graphics rows[] = { *ps,
        { vs, module, sizeof vs, words * 4, 3, 0, 0, 0, 0, 32,
          .requirements = flat ? RL_ORBIS_GS_PARAM0 | (2u << 8) : 0 } };
    rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 2,
                                 .indirect = record, .indirect_count = !!record };
    CHECK(ps->code_bytes <= 512 && rl_orbis_write(PSP_CODE, ps->code, ps->code_bytes));
    CHECK(rl_orbis_write(PSP_VS, vs, sizeof vs));
    uint32_t seed[PSP_N], ordinary[PSP_N], actual[PSP_N];
    for (unsigned i = 0; i < PSP_N; ++i)
        seed[i] = 0x27550000u + i;
    CHECK(rl_orbis_write(PSP_COLOR, seed, sizeof seed));
    rl_orbis_pm4 *src = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(src);
    src->ordered_memory = true;
    src->read = rl_orbis_read;
    const uint32_t header[] = { PSP_CODE >> 8, 0, ps->rsrc1_mode | 7, ps->user_sgprs << 1 };
    CHECK(rl_orbis_pm4_set(src, RL_PM4_SH, 0x2C08, header, 4));
    CHECK(rl_orbis_pm4_set(src, RL_PM4_SH, 0x2C0C, user, ps->user_sgprs));
    CHECK(rl_orbis_pm4_set(src, RL_PM4_SH, 0x2C48, (uint32_t[]){ PSP_VS >> 8, 0, 0, 0 }, 4));
    const uint32_t controls[][2] = {
        { 0xA000, 0 }, { 0xA010, 0 }, { 0xA019, 0 }, { 0xA08E, 15 }, { 0xA08F, 15 },
        { 0xA191, flat ? 1024 : 0 }, { 0xA1B1, flat ? 0 : 128 }, { 0xA1B3, ps->ps_input_addr },
        { 0xA1B4, ps->ps_input_addr }, { 0xA1B6, (ps->wave_size == 32 ? 0x8000u : 0) | flat },
        { 0xA1B8, ps->ps_input_addr == 2 ? 1u << 24 : 0 }, { 0xA1C2, 0 }, { 0xA1C3, 4 },
        { 0xA1C4, 0 }, { 0xA1C5, ps->color_format }, { 0xA1E0, 0 }, { 0xA200, 0 },
        { 0xA201, 0 }, { 0xA202, 0xCC0010 }, { 0xA203, discard ? 64 : 0 }, { 0xA207, 0 },
        { 0xA212, 0 }, { 0xA292, 0 }, { 0xA293, 0 }, { 0xA2A6, 0 }, { 0xA2AF, 0 },
        { 0xA2D5, 1u << 23 }, { 0xA2DC, 0 }, { 0xA2F8, 0 }, { 0xA31D, 0 }, { 0xC263, 0 },
    };
    for (unsigned i = 0; i < sizeof controls / sizeof *controls; ++i)
        CHECK(rl_orbis_pm4_set(src, controls[i][0] >= 0xC000 ? RL_PM4_UCONFIG : RL_PM4_CONTEXT,
                               controls[i][0], controls[i] + 1, 1));
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    const rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .count = 3, .instances = 1,
        .raster = { .viewport_enabled = true, .w0_format = true, .dx_clip = true, .width = 8,
                    .height = 8, .max_depth = 1, .right = 7, .bottom = 8 },
        .color[0] = { .image = { PSP_COLOR, 8, 8, 32, 4, 0, 0, 8 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    rl_ps_inputs *inputs = rl_ps_inputs_new();
    CHECK(inputs);
    if (!rl_orbis_draw_isolated(&program, src, &k, &d, inputs, ordinary, sizeof ordinary)) {
        fprintf(stderr, "%s reference: %s\n", name, src->error);
        CHECK(false);
    }
    for (unsigned i = 0; i < PSP_N; ++i)
        CHECK_EQ(ordinary[i], killed || i % 8 == 7 ? seed[i] : expected);
    rl_orbis_pm4_free(src);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    rl_draw_capture capture = { .inputs = inputs, .replay = true, .color = actual, .bytes = sizeof actual };
    p->ordered_memory = true;
    p->isolated_draw = &capture;
    p->read = psp_unavailable;
    p->write = NULL;
    program.graphics_count = 1;
    rl_fast_ps_plan plan;
    const char *stop = rl_fast_ps_build(&program, p, &k, &d, &plan);
    if (stop)
        fprintf(stderr, "%s plan: %s %s\n", name, stop, p->error);
    CHECK(!stop && plan.row == rows && plan.programs.pixel == ps->spv && !plan.programs.vertex);
    CHECK(plan.written == (1u << ps->user_sgprs) - 1 && plan.rsrc1 == header[2] && plan.rsrc2 == header[3]);
    CHECK(!memcmp(plan.users, user, ps->user_sgprs * 4));
    CHECK(plan.programs.texture_count == (record ? record->load_count : 0));
    CHECK(!!plan.programs.fragment_shadow == !!ps->pixel_load_count);
    rl_orbis_draw_programs raster = plan.programs;
    raster.vertex = module;
    raster.vertex_bytes = words * 4;
    if (!rl_orbis_draw_execute(&raster, p, &k, &plan.draw)) {
        fprintf(stderr, "%s raster: %s\n", name, p->error);
        CHECK(false);
    }
    bool exact_planned_pixels = !memcmp(ordinary, actual, sizeof actual);
    CHECK(exact_planned_pixels);
    CHECK(!capture.stop && !psp_reads);
    CHECK(rl_orbis_read(PSP_COLOR, actual, sizeof actual) && !memcmp(actual, seed, sizeof actual));
    psp_misses(program, p, &k, &d);
    CHECK(!capture.stop && !psp_reads);
    fprintf(stderr, "PS_PLAN %s exact=%u wave=%u clamp=%u\n", name, PSP_N, ps->wave_size, ps->dx10_clamp_key);
    p->isolated_draw = NULL;
    rl_orbis_pm4_free(p);
    rl_ps_inputs_free(inputs);
    free(module);
}

TEST(orbis_fast_ps_capacity)
{
    const uint32_t code[] = { 0xbf810000 }, spv[] = { 0x07230203, 0x10000, 0, 1, 0 };
    rl_orbis_pixel_load loads[129];
    for (unsigned i = 0; i < 129; ++i)
        loads[i] = (rl_orbis_pixel_load){ .root = 1, .words = 1 };
    rl_orbis_graphics row = { code, spv, sizeof code, sizeof spv, 1, 3, 0xc0000, 2, 4, 64,
        .requirements = RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_TEXTURE |
                        RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_INDIRECT,
        .dx10_clamp_key = 1, .pixel_loads = loads, .pixel_load_count = 128 };
    rl_orbis_indirect record = { .version = 7, .load_count = 4 };
    for (unsigned i = 0; i < 4; ++i)
        record.samples[i].dimension = 1;
    const rl_orbis_program program = { .gfx10 = true, .graphics = &row, .graphics_count = 1,
                                       .indirect = &record, .indirect_count = 1 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    rl_draw_capture capture = { .inputs = rl_ps_inputs_new(), .replay = true };
    CHECK(capture.inputs);
    const rl_ps_input key = { RL_PS_SHADER, PSP_CODE, sizeof code };
    CHECK(!rl_ps_inputs_add(capture.inputs, key, code));
    CHECK(!rl_ps_inputs_seal(capture.inputs));
    p->isolated_draw = &capture;
    p->read = psp_unavailable;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ PSP_CODE >> 8, 0, 0xc0000, 6 }, 4));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    rl_orbis_graphics_pair pair;
    CHECK(!rl_fast_ps_choose(&program, p, &pair));
    record.load_count = 5;
    CHECK(same_reason(rl_fast_ps_choose(&program, p, &pair), "PS snapshot metadata"));
    record.load_count = 4;
    loads[127].words = 2;
    CHECK(same_reason(rl_fast_ps_choose(&program, p, &pair), "PS shadow capacity"));
    loads[127].words = 1;
    row.pixel_load_count = 129;
    CHECK(same_reason(rl_fast_ps_choose(&program, p, &pair), "PS shadow capacity"));
    CHECK(!capture.stop && !psp_reads);
    p->isolated_draw = NULL;
    rl_ps_inputs_free(capture.inputs);
    rl_orbis_pm4_free(p);
    fprintf(stderr, "PS_CAPACITY 4/5 images, 128/129 words and loads\n");
}

TEST(orbis_fast_ps_plan)
{
#include "../graphics_spv.inc"
#include "../point_spv.inc"
#include "../pixel_snapshot_spv.inc"
#include "../pixel_discard_nested_spv.inc"
    CHECK(rl_orbis_compute_require() && rl_orbis_draw_require());
    CHECK(rl_vkdev() && strstr(rl_vkdev()->name, "llvmpipe"));
    fprintf(stderr, "PS_PLAN_DEVICE %s\n", rl_vkdev()->name);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(PSP_CODE, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint32_t direct[] = { 0x7e000200, 0x7e020201, 0x7e040202, 0x7e060203, 0xf800180f, 0x03020100, 0xbf810000 };
    const uint32_t one = 0x3f800000;
    CHECK(Vertex[0] == 0x07230203);
    const rl_orbis_graphics users = { direct, Pixel, sizeof direct, sizeof Pixel, 1, 4, 0x8f0000, 0, 9, 32, .source = PSP_CODE };
    psp_draw("users", &users, (uint32_t[]){ one, 0, one, one }, NULL, 0xffff00ffu, false);
    const uint32_t flat_code[] = { 0xbefc0380, 0xc8020002, 0x7e020200, 0x7e0402f2, 0xf800180f, 0x02020100, 0xbf810000 };
    size_t size = 0;
    uint32_t *fragment = fast_file("user.frag", &size);
    CHECK(fragment);
    const rl_orbis_graphics flat = { flat_code, fragment, sizeof flat_code, size * 4, 1, 1, 0xc0000, 2, 9, 64,
        .requirements = RL_ORBIS_PS_FLAT_PARAM0, .param_channels = { 1 } };
    psp_draw("flat", &flat, &one, NULL, 0xffffff04u, false);
    free(fragment);
    const uint32_t synthetic[] = { 0xbf810000 };
    const rl_orbis_pixel_load scalar = { .root = 1, .words = 1 };
    CHECK(rl_orbis_write(PSP_DATA, &one, sizeof one));
    const uint32_t root[] = { PSP_DATA, 0, 1 };
    const uint32_t material = RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_DX10_CLAMP;
    rl_orbis_graphics constant = { synthetic, SnapshotPixel0, sizeof synthetic, sizeof SnapshotPixel0, 1, 3, 0xc0000, 2, 4, 64,
        .requirements = material, .dx10_clamp_key = 1, .pixel_loads = &scalar, .pixel_load_count = 1 };
    psp_draw("clamp-clear", &constant, root, NULL, 0xff00ff00u, false);
    constant.dx10_clamp_key = 2;
    constant.rsrc1_mode |= 1u << 21;
    psp_draw("clamp-set", &constant, root, NULL, 0xff00ff00u, false);
    const uint32_t half = 0x3f000000;
    CHECK(rl_orbis_write(PSP_DATA, &half, sizeof half));
    psp_draw("constant", &constant, root, NULL, 0x80008000u, false);
    CHECK(rl_orbis_write(PSP_DATA, &one, sizeof one));
    const rl_orbis_graphics point = { synthetic, Point, sizeof synthetic, sizeof Point, 1, 12, 0xc0000, 0x302, 4, 64,
        .requirements = RL_ORBIS_PS_POSITION_XY | RL_ORBIS_PS_TEXTURE };
    const uint32_t texture[] = { PSP_IMAGE >> 8, (3u << 30) | (56u << 20), 0x80000001u | (7u << 14),
                                 0x90000fac, 63, 0, 0, 0, 18 | (1u << 27), 0, 0, 0 };
    uint32_t texels[512];
    for (unsigned i = 0; i < 512; ++i)
        texels[i] = 0xff672413u;
    CHECK(rl_orbis_write(PSP_IMAGE, texels, sizeof texels));
    psp_draw("private-texture", &point, texture, NULL, texels[0], false);
    const struct { const uint32_t *module; size_t bytes; uint32_t rgba; const char *name; } variants[] = {
        { SnapshotPixel1, sizeof SnapshotPixel1, 0xff0000ff, "texture" },
        { SnapshotPixel2, sizeof SnapshotPixel2, 0xff0055ff, "two-images" },
        { SnapshotPixel3, sizeof SnapshotPixel3, 0xffff55ff, "three-images" },
        { SnapshotPixel4, sizeof SnapshotPixel4, 0x80ff55ff, "four-images" },
    };
    const uint32_t values[] = { 0xff0000ff, 0xff000055, 0xff0000ff, 0xff000080 };
    rl_orbis_pixel_load loads[9] = { scalar };
    rl_orbis_indirect record = { .row = 0, .version = 7 };
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t offset = 32 + 64 * i, address = PSP_IMAGE + i * 256;
        uint32_t descriptor[] = { address >> 8, 56u << 20, 1u << 31, 0x90000fac, 0, 0, 0, 0, 18 | (1u << 27), 0, 0, 0 };
        CHECK(rl_orbis_write(PSP_DATA + offset, descriptor, sizeof descriptor));
        CHECK(rl_orbis_write(address, values + i, 4));
        loads[1 + 2 * i] = (rl_orbis_pixel_load){ .root = 1, .words = 8, .byte_offset = offset };
        loads[2 + 2 * i] = (rl_orbis_pixel_load){ .root = 1, .words = 4, .byte_offset = offset + 32, .guard = 3, .value = 1 };
        record.samples[i].image_sgpr = 1 + 12 * i;
        record.samples[i].dimension = 1;
        record.samples[i].inline_sampler[0] = UINT32_MAX;
        if (i) {
            record.samples[i - 1].inline_sampler[0] = 9 + 12 * (i - 1);
            loads[2 * i].guard = 0;
        }
        record.load_count = i + 1;
        rl_orbis_graphics image = constant;
        image.spv = variants[i].module;
        image.spv_bytes = variants[i].bytes;
        image.pixel_loads = loads;
        image.pixel_load_count = 3 + 2 * i;
        image.requirements |= RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_INDIRECT;
        psp_draw(variants[i].name, &image, root, &record, variants[i].rgba, false);
    }
    const uint32_t kill = RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_NO_LIVE_INPUTS | RL_ORBIS_PS_DX10_CLAMP;
    const rl_orbis_graphics discard = { DiscardSurvivorsCode, DiscardSurvivors, sizeof DiscardSurvivorsCode,
        sizeof DiscardSurvivors, 1, 3, 0xc0000, 0, 9, 64, .requirements = kill, .dx10_clamp_key = 1,
        .pixel_loads = &scalar, .pixel_load_count = 1 };
    psp_draw("survive", &discard, (uint32_t[]){ PSP_DATA, 0, one }, NULL, UINT32_MAX, false);
    psp_draw("discard", &discard, (uint32_t[]){ PSP_DATA, 0, 0xbf800000 }, NULL, 0, true);
    const rl_orbis_pixel_load guarded[] = {
        { .root = 1, .words = 1, .guard = 3, .value = 1, .equal = 1 },
        { .root = 1, .words = 1, .byte_offset = 4, .guard = 3, .value = 1, .equal = 1, .inner_guard = 33 },
    };
    const rl_orbis_graphics nested = { DiscardNestedCode, DiscardNested, sizeof DiscardNestedCode,
        sizeof DiscardNested, 1, 3, 0xc0000, 0, 9, 64, .requirements = kill, .dx10_clamp_key = 1,
        .pixel_loads = guarded, .pixel_load_count = 2 };
    CHECK(rl_orbis_write(PSP_DATA + 4, &one, 4));
    psp_draw("guarded", &nested, root, NULL, UINT32_MAX, false);
}
