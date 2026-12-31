/** @file test_pix1.c
 * @brief Authored PM4 and sealed row fixtures. No GPU submission. */
#include "pix1.h"
#include "runner.h"
#include <stdlib.h>
#include <time.h>

static const uint32_t original[] = { 7, 19, 23 };
static const uint32_t vertex[] = { 13 };
static const uint32_t fragment[] = { 0x07230203, 0x10500, 0, 9, 0, 0x6000F, 4, 1, 0x6E69616D, 0, 2, 0x30010, 1, 7 };
static const uint32_t body[] = { 3, 2 };
static const uint32_t mapping[] = { 0 };
static const rl_pix1_site sites[] = { { 1, 1, 2, 4 }, { 2, 4, 3, 1 } };
static const rl_pix1_use uses[] = { { 1, 2, 36, 1, 0, 8 } };
static const rl_pix1_hint hints[] = { { 1, 0, 16 } };
static const rl_pix1_span spans[] = { { 0x10000, sizeof original, 1, 0 }, { 0x20000, sizeof vertex, 2, 0 },
                                      { 0x30000, 16, 3, 0 } };
static const rl_pix1_row pin = {
    .key = { .stage = 1, .original = { original, 3 },
             .sh = { { 8, 0 }, { 9, 0 }, { 10, 0xC0000 }, { 11, 4 } }, .sh_count = 4,
             .context = { { 0x1B3, 2 }, { 0x1B4, 2 }, { 0x1B6, 1 }, { 0x1B8, 0 }, { 0x1C4, 0 }, { 0x1C5, 4 } },
             .context_count = 6, .link = { mapping, 1 }, .user_mask = 3, .controls = { 2, 1, 2, 4, 15, 64, 0xC0000 },
             .layout_version = 1, .limits = { 1, 2, 100 } },
    .requirements = { .shader_mask = 15, .channels = { 3 }, .barycentric = true,
                      .sites = sites, .site_count = 2, .uses = uses, .use_count = 1, .hints = hints, .hint_count = 1 },
    .fragment = { fragment, sizeof fragment / 4 },
};

typedef struct {
    rl_orbis_pm4 *p;
    rl_orbis_pm4_packet packet;
    rl_orbis_pm4_draw draw;
    rl_orbis_graphics legacy[2];
    rl_orbis_program program;
    rl_pix1_row rows[2];
    rl_pix1_request request;
    rl_pix1_link out;
} fixture;

static bool read_code(uint64_t addr, void *dst, size_t n)
{
    if (addr == 0x20000 && n == sizeof vertex)
        memcpy(dst, vertex, n);
    else if (addr == 0x10000 && n == sizeof original)
        memcpy(dst, original, n);
    else
        return false;
    return true;
}

static bool setup(fixture *f)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (!p)
        return false;
    p->read = read_code;
    static const rl_pix1_reg regs[] = {
        { 0x2C08, 0x100 }, { 0x2C0A, 0xC0000 }, { 0x2C0B, 4 }, { 0x2C0C, 6 }, { 0x2C0D, 9 },
        { 0x2C48, 0x200 }, { 0x2C4A, 0xC0000 }, { 0xC242, 4 }, { 0xC24D, 1 },
        { 0xA00D, 0x400040 }, { 0xA082, 0x400040 }, { 0xA091, 0x400040 },
        { 0xA08E, 15 }, { 0xA08F, 15 }, { 0xA1B3, 2 }, { 0xA1B4, 2 }, { 0xA1B6, 1 },
        { 0xA1C3, 4 }, { 0xA1C5, 4 }, { 0xA202, 0xCC0010 }, { 0xA204, 0x80000 }, { 0xA206, 63 },
        { 0xA10F, 0x42000000 }, { 0xA110, 0x42000000 }, { 0xA111, 0x42000000 }, { 0xA112, 0x42000000 },
        { 0xA113, 0x3F800000 }, { 0xA318, 0x400 }, { 0xA31C, 0x8028 }, { 0xA3B0, (63 << 14) | 63 },
        { 0xA3B8, 1 << 24 },
    };
    for (unsigned i = RL_PM4_SH; i < RL_PM4_SPACES; i++)
        memset(p->written[i], 1, p->profile->ranges[i].count);
    for (size_t i = 0; i < sizeof regs / sizeof *regs; i++) {
        uint32_t reg = regs[i].index;
        rl_orbis_pm4_space space = reg < 0xA000 ? RL_PM4_SH : reg < 0xC000 ? RL_PM4_CONTEXT : RL_PM4_UCONFIG;
        if (!rl_orbis_pm4_set(p, space, reg, &regs[i].value, 1))
            return false;
    }
    f->p = p;
    f->packet = (rl_orbis_pm4_packet){ .addr = 0x80000, .header = 0xC0012D00, .opcode = RL_PM4_DRAW_INDEX_AUTO,
                                      .count = 2, .body = body };
    f->draw = (rl_orbis_pm4_draw){ .addr = f->packet.addr, .opcode = f->packet.opcode, .count = 3, .initiator = 2 };
    f->legacy[0] = (rl_orbis_graphics){ .stage = 3, .code = vertex, .code_bytes = sizeof vertex,
        .spv = fragment, .spv_bytes = sizeof fragment, .wave_size = 64, .requirements = 0x202,
        .param_channels = { 3 }, .rsrc1_mode = 0xC0000 };
    f->legacy[1] = (rl_orbis_graphics){ .stage = 1, .code = original, .code_bytes = sizeof original,
        .spv = fragment, .spv_bytes = sizeof fragment, .wave_size = 64, .user_sgprs = 2,
        .ps_input_addr = 2, .color_format = 4, .rsrc1_mode = 0xC0000 };
    f->program = (rl_orbis_program){ .gfx10 = true, .graphics = f->legacy, .graphics_count = 1 };
    f->rows[0] = f->rows[1] = pin;
    f->request = (rl_pix1_request){ .pin = &pin, .rows = f->rows, .count = 1, .bytes = sizeof pin,
        .code = { original, 3 }, .ticket = 5, .inputs = spans, .input_count = 3,
        .target = { 0x40000, 16384, 4, 0 }, .proof = RL_PIX1_REQUIRED };
    return p->profile->prepare_draw(p, &f->packet, &f->draw);
}

static const char *match(fixture *f)
{
    return rl_pix1_match(f->p, &f->packet, &f->draw, f->legacy, &f->request, &f->out);
}

static bool refuses(fixture *f, const char *reason)
{
    unsigned char before[sizeof f->out];
    memset(&f->out, 0xA5, sizeof f->out);
    memcpy(before, &f->out, sizeof before);
    const char *stop = match(f);
    return stop && !strcmp(stop, reason) && !memcmp(before, &f->out, sizeof before);
}

TEST(orbis_pix1_backing)
{
    fixture f = { 0 };
    CHECK(setup(&f));
    CHECK(!match(&f));
    rl_orbis_color *c = &f.draw.color[0];
    c->format = RL_ORBIS_RGBA16F;
    c->image.bytes_per_pixel = 8;
    c->image.pitch = 512;
    f.request.target.bytes = 32768;
    CHECK(refuses(&f, "PIX1 target state"));
    CHECK(rl_orbis_pm4_set(f.p, RL_PM4_CONTEXT, 0xA31C, (uint32_t[]){ 0x730 }, 1));
    CHECK(!match(&f));
    c->image.pitch = 256;
    CHECK(refuses(&f, "PIX1 target extent"));
    c->image.pitch = 512;
    f.request.target.bytes--;
    CHECK(refuses(&f, "PIX1 target extent"));
    f.request.target.bytes++;
    c->image.bytes_per_pixel = 4;
    CHECK(refuses(&f, "PIX1 linear RGBA16F"));
    c->image.bytes_per_pixel = 8;
    c->image.mode = 1;
    CHECK(refuses(&f, "PIX1 tiled target"));
    c->image.mode = 0;
    c->dcc_bytes = 4096;
    CHECK(refuses(&f, "PIX1 compressed target"));
    c->dcc_bytes = 0;
    c->format = RL_ORBIS_RGBA16_UNORM;
    CHECK(refuses(&f, "PIX1 backing format"));
    rl_orbis_pm4_free(f.p);
}

TEST(orbis_pix1_identity)
{
    fixture f = { 0 };
    CHECK(setup(&f));
    CHECK(!match(&f));
    CHECK(f.out.ticket == 5 && f.out.row == &pin && f.out.vertex == f.legacy && f.out.written == 3);
    CHECK(f.out.users[0] == 6 && f.out.users[1] == 9 && !f.out.users[2]);
    f.rows[0].key.layout_version = 2;
    bool stale_version = refuses(&f, "PIX1 version");
    CHECK(stale_version);
    f.rows[0] = pin;
    f.request.bytes--;
    CHECK(refuses(&f, "PIX1 row extent"));
    f.request.bytes++;
    f.request.count = 2;
    f.request.bytes *= 2;
    CHECK(refuses(&f, "PIX1 duplicate"));
    f.rows[1].requirements.channels[0] ^= 1;
    CHECK(refuses(&f, "PIX1 conflict"));
    f.rows[1] = pin;
    f.rows[0].requirements.channels[0] ^= 1;
    CHECK(refuses(&f, "PIX1 conflict"));
    f.request.count = 1;
    f.request.bytes = sizeof pin;
#define DIFFER(field, name) do { \
        f.rows[0] = pin; \
        f.rows[0].field ^= 1; \
        CHECK(refuses(&f, "PIX1 " name)); \
    } while (0)
    DIFFER(key.stage, "stage");
    DIFFER(key.sh_count, "SH extent");
    DIFFER(key.context_count, "context extent");
    DIFFER(key.original.count, "original");
    DIFFER(key.link.count, "link");
    DIFFER(key.user_mask, "user mask");
    DIFFER(key.math_bank, "math bank");
    DIFFER(key.controls.users, "controls.users");
    DIFFER(key.controls.declared, "controls.declared");
    DIFFER(key.controls.inputs, "controls.inputs");
    DIFFER(key.controls.colour, "controls.colour");
    DIFFER(key.controls.shader_mask, "controls.shader_mask");
    DIFFER(key.controls.wave, "controls.wave");
    DIFFER(key.controls.mode, "controls.mode");
    DIFFER(key.limits.ranges, "limits.ranges");
    DIFFER(key.limits.slots, "limits.slots");
    DIFFER(key.limits.fuel, "limits.fuel");
    DIFFER(requirements.shader_mask, "shader mask");
    DIFFER(requirements.channels[3], "channels");
    DIFFER(requirements.barycentric, "barycentric");
    DIFFER(requirements.site_count, "site extent");
    DIFFER(requirements.use_count, "use extent");
    DIFFER(requirements.hint_count, "hint extent");
    DIFFER(fragment.count, "fragment");
    for (unsigned i = 0; i < 4; i++) {
        DIFFER(key.sh[i].index, "SH");
        DIFFER(key.sh[i].value, "SH");
        DIFFER(requirements.channels[i], "channels");
    }
    for (unsigned i = 0; i < 6; i++) {
        DIFFER(key.context[i].index, "context");
        DIFFER(key.context[i].value, "context");
    }
#undef DIFFER
    f.rows[0] = pin;
    uint32_t copy[sizeof fragment / 4];
    memcpy(copy, fragment, sizeof fragment);
    copy[sizeof copy / 4 - 1]++;
    f.rows[0].fragment.data = copy;
    CHECK(refuses(&f, "PIX1 fragment"));
    f.rows[0] = pin;
    memcpy(copy, original, sizeof original);
    copy[2]++;
    f.rows[0].key.original.data = copy;
    CHECK(refuses(&f, "PIX1 original"));
    f.rows[0] = pin;
    f.rows[0].key.link.data = copy;
    CHECK(refuses(&f, "PIX1 link"));
    f.rows[0] = pin;
    rl_pix1_site site[2];
    rl_pix1_use use;
    rl_pix1_hint hint;
    memcpy(site, sites, sizeof site);
    use = *uses;
    hint = *hints;
    f.rows[0].requirements.sites = site;
    f.rows[0].requirements.uses = &use;
    f.rows[0].requirements.hints = &hint;
    CHECK(!match(&f));
#define FLIP(field, name) do { \
        field ^= 1; \
        CHECK(refuses(&f, "PIX1 " name)); \
        field ^= 1; \
    } while (0)
    FLIP(site[1].id, "site");
    FLIP(site[1].kind, "site");
    FLIP(site[1].node, "site");
    FLIP(site[1].dwords, "site");
    FLIP(use.id, "use");
    FLIP(use.site, "use");
    FLIP(use.opcode, "use");
    FLIP(use.dmask, "use");
    FLIP(use.image_sgpr, "use");
    FLIP(use.sampler_sgpr, "use");
    FLIP(hint.site, "hint");
    FLIP(hint.pair, "hint");
    FLIP(hint.bytes, "hint");
    FLIP(f.request.code.count, "code copy");
    rl_orbis_pm4_free(f.p);
}

TEST(orbis_pix1_launch)
{
    fixture f = { 0 };
    CHECK(setup(&f));
    rl_pix1_row trusted = pin;
    f.request.pin = &trusted;
    f.request.rows = &f.rows[0];
    trusted.key.controls.users = 32;
    trusted.key.user_mask = UINT32_MAX;
    trusted.key.sh[3].value = 1u << 27;
    trusted.key.controls.wave = 32;
    trusted.key.controls.declared = 0;
    trusted.key.context[2].value = 0x8000;
    trusted.key.link = (rl_pix1_words){ 0 };
    trusted.requirements.channels[0] = 0;
    trusted.requirements.barycentric = false;
    f.rows[0] = trusted;
    f.legacy[0].requirements = 0x100;
    f.legacy[0].param_channels[0] = 0;
    CHECK(rl_orbis_pm4_set(f.p, RL_PM4_CONTEXT, 0xA1B6, &trusted.key.context[2].value, 1));
    CHECK(rl_orbis_pm4_set(f.p, RL_PM4_CONTEXT, 0xA1B1, (uint32_t[]){ 0x80 }, 1));
    CHECK(rl_orbis_pm4_set(f.p, RL_PM4_SH, 0x2C0B, &trusted.key.sh[3].value, 1));
    CHECK(rl_orbis_pm4_set(f.p, RL_PM4_SH, 0x2C2B, (uint32_t[]){ 17 }, 1));
    CHECK(!match(&f));
    CHECK(f.out.users[31] == 17 && f.out.written == UINT32_MAX);
    f.p->written[RL_PM4_SH][0x2B] = 0;
    CHECK(refuses(&f, "PIX1 unwritten user"));
    f.p->written[RL_PM4_SH][0x2B] = 1;
    trusted.key.user_mask >>= 1;
    f.rows[0] = trusted;
    CHECK(refuses(&f, "PIX1 users"));
    trusted.key.user_mask = UINT32_MAX;
    trusted.key.math_bank = true;
    f.rows[0] = trusted;
    CHECK(refuses(&f, "PIX1 numeric mode"));
    trusted.key.math_bank = false;
    trusted.key.limits.fuel = 0;
    f.rows[0] = trusted;
    CHECK(refuses(&f, "PIX1 limits"));
    trusted.key.limits.fuel = 1;
    trusted.requirements.shader_mask = 3;
    f.rows[0] = trusted;
    CHECK(refuses(&f, "PIX1 center export"));
    trusted.requirements.shader_mask = 15;
    trusted.requirements.sites = NULL;
    CHECK(refuses(&f, "PIX1 manifest extent"));
    trusted.requirements.sites = sites;
    trusted.fragment.count = 4;
    CHECK(refuses(&f, "PIX1 fragment header"));
    trusted.fragment = pin.fragment;
    trusted.key.sh_count = 5;
    CHECK(refuses(&f, "PIX1 key shape"));
    trusted.key.sh_count = 4;
    f.rows[0] = trusted;
    f.request.ticket = 0;
    CHECK(refuses(&f, "PIX1 ticket"));
    f.request.ticket = 1;
    f.request.input_count = 1;
    CHECK(refuses(&f, "PIX1 span evidence"));
    f.request.input_count = 3;
    f.request.count = SIZE_MAX;
    CHECK(refuses(&f, "PIX1 row extent"));
    rl_orbis_pm4_free(f.p);
}

TEST(orbis_pix1_packet)
{
    fixture f = { 0 };
    CHECK(setup(&f));
    CHECK(!match(&f));
    rl_orbis_pm4 *p = f.p;
    static const struct { unsigned reg; const char *reason; } controls[] = {
        { 0xA000, "PIX1 depth state" },
        { 0xA010, "PIX1 depth state" },
        { 0xA200, "PIX1 depth state" },
        { 0xA203, "PIX1 depth state" },
        { 0xA2DC, "PIX1 depth state" },
        { 0xA019, "PIX1 sample state" },
        { 0xA201, "PIX1 sample state" },
        { 0xA212, "PIX1 sample state" },
        { 0xA292, "PIX1 sample state" },
        { 0xA293, "PIX1 sample state" },
        { 0xA2A6, "PIX1 sample state" },
        { 0xA2AF, "PIX1 sample state" },
        { 0xA2F8, "PIX1 sample state" },
        { 0xC263, "PIX1 sample state" },
        { 0xA102, "PIX1 vertex state" },
        { 0xA1C2, "PIX1 vertex state" },
        { 0xA1C3, "PIX1 vertex state" },
        { 0xA207, "PIX1 vertex state" },
        { 0xA210, "PIX1 vertex state" },
        { 0xA2D5, "PIX1 vertex state" },
        { 0xA2E5, "PIX1 vertex state" },
        { 0xC24A, "PIX1 vertex state" },
        { 0xC24B, "PIX1 vertex state" },
        { 0xC25A, "PIX1 vertex state" },
        { 0xC25F, "PIX1 vertex state" },
        { 0xC262, "PIX1 vertex state" },
        { 0xA00C, "PIX1 raster state" },
        { 0xA080, "PIX1 raster state" },
        { 0xA081, "PIX1 raster state" },
        { 0xA090, "PIX1 raster state" },
        { 0xA204, "PIX1 raster state" },
        { 0xA205, "PIX1 raster state" },
        { 0xA206, "PIX1 raster state" },
        { 0xA113, "PIX1 raster state" },
        { 0xA114, "PIX1 raster state" },
        { 0xA08E, "PIX1 target state" },
        { 0xA08F, "PIX1 target state" },
        { 0xA1E0, "PIX1 target state" },
        { 0xA202, "PIX1 target state" },
        { 0xA31B, "PIX1 target state" },
        { 0xA31C, "PIX1 target state" },
        { 0xA31D, "PIX1 target state" },
        { 0xA31E, "PIX1 target state" },
        { 0xA325, "PIX1 target state" },
        { 0xA3A8, "PIX1 target state" },
        { 0xA3B8, "PIX1 target state" },
        { 0x2C08, "PIX1 PS address" },
        { 0x2C09, "PIX1 PS address" },
        { 0x2C0A, "PIX1 PS resource" },
        { 0x2C0B, "PIX1 PS resource" },
        { 0x2C48, "PIX1 vertex launch" },
        { 0x2C49, "PIX1 vertex launch" },
        { 0x2C4A, "PIX1 vertex launch" },
        { 0x2C4B, "PIX1 vertex launch" },
        { 0xA1B3, "PIX1 PS control" },
        { 0xA1B4, "PIX1 PS control" },
        { 0xA1B6, "PIX1 PS control" },
        { 0xA1B8, "PIX1 PS control" },
        { 0xA1C4, "PIX1 PS control" },
        { 0xA1C5, "PIX1 PS control" },
        { 0xA191, "PIX1 parameter mapping" },
        { 0xA1B1, "PIX1 parameter layout" },
        { 0xC242, "PIX1 primitive" },
        { 0xC24D, "PIX1 primitive" },
        { 0xA318, "PIX1 target extent" },
        { 0xA390, "PIX1 target extent" },
        { 0xA3B0, "PIX1 target extent" },
        { 0xA00D, "PIX1 scissor" },
        { 0xA082, "PIX1 scissor" },
        { 0xA091, "PIX1 scissor" },
        { 0xA10F, "PIX1 viewport" },
        { 0xA110, "PIX1 viewport" },
        { 0xA111, "PIX1 viewport" },
        { 0xA112, "PIX1 viewport" },
    };
    for (size_t i = 0; i < sizeof controls / sizeof *controls; i++) {
        unsigned reg = controls[i].reg;
        unsigned s = reg < 0xA000 ? RL_PM4_SH : reg < 0xC000 ? RL_PM4_CONTEXT : RL_PM4_UCONFIG;
        unsigned n = reg - p->profile->ranges[s].first;
        p->regs[s][n] ^= 1;
        CHECK(refuses(&f, controls[i].reason));
        p->regs[s][n] ^= 1;
        p->written[s][n] = 0;
        CHECK(refuses(&f, controls[i].reason));
        p->written[s][n] = 1;
    }
    for (unsigned i = 0; i < 2; i++) {
        FLIP(p->written[RL_PM4_SH][12 + i], "unwritten user");
        p->regs[RL_PM4_SH][12 + i] = 0;
        CHECK(!match(&f));
        CHECK(!f.out.users[i] && f.out.written == 3);
    }
    rl_pix1_span inputs[3];
    memcpy(inputs, spans, sizeof inputs);
    f.request.inputs = inputs;
    inputs[2].address = f.request.target.address - 15;
    CHECK(refuses(&f, "PIX1 address alias"));
    inputs[2].address--;
    CHECK(!match(&f));
    inputs[2].backing = f.request.target.backing;
    inputs[2].offset = f.request.target.bytes - 1;
    CHECK(refuses(&f, "PIX1 backing alias"));
    inputs[2].offset++;
    CHECK(!match(&f));
    inputs[2].offset = UINT64_MAX;
    CHECK(refuses(&f, "PIX1 input span"));
    f.request.inputs = spans;
    static const char *const proof[] = {
        "PIX1 capabilities", "PIX1 capabilities", "PIX1 capabilities", "PIX1 capabilities", "PIX1 query",
        "PIX1 effects", "PIX1 private target", "PIX1 private target", "PIX1 span evidence", "PIX1 center proof",
    };
    for (unsigned i = 0; i < sizeof proof / sizeof *proof; i++) {
        f.request.proof ^= 1u << i;
        CHECK(refuses(&f, proof[i]));
        f.request.proof ^= 1u << i;
    }
    FLIP(f.packet.header, "direct packet");
    FLIP(f.packet.opcode, "direct packet");
    FLIP(f.packet.count, "direct packet");
    FLIP(f.packet.addr, "direct packet");
    FLIP(f.packet.predicate, "direct packet");
    FLIP(f.packet.compute, "direct packet");
    FLIP(f.draw.opcode, "direct packet");
    FLIP(f.draw.addr, "direct packet");
    FLIP(f.draw.count, "direct packet");
    FLIP(f.draw.initiator, "direct packet");
    FLIP(f.draw.index_addr, "direct packet");
    FLIP(f.draw.index_max, "direct packet");
    FLIP(f.draw.index_stride, "direct packet");
    FLIP(f.draw.restart, "direct packet");
    FLIP(f.draw.primitive, "primitive");
    FLIP(f.draw.instances, "primitive");
    FLIP(f.draw.depth.test, "depth stencil");
    FLIP(f.draw.depth.write, "depth stencil");
    FLIP(f.draw.depth.bounds, "depth stencil");
    FLIP(f.draw.depth.stencil_test, "depth stencil");
    FLIP(f.draw.depth.stencil_write, "depth stencil");
    FLIP(f.draw.depth.image.address, "depth stencil");
    FLIP(f.draw.depth.stencil.address, "depth stencil");
    FLIP(f.draw.depth.htile.address, "depth stencil");
    FLIP(f.draw.depth.htile_zs, "depth stencil");
    FLIP(f.draw.depth.htile_tc, "depth stencil");
    FLIP(f.draw.depth.extra_layers, "depth stencil");
    FLIP(f.draw.color[0].format, "backing format");
    FLIP(f.draw.color[0].write_mask, "linear RGBA8");
    FLIP(f.draw.color[0].swap_rb, "linear RGBA8");
    FLIP(f.draw.color[0].srgb, "linear RGBA8");
    FLIP(f.draw.color[0].blend, "linear RGBA8");
    FLIP(f.draw.color[0].extra_layers, "linear RGBA8");
    FLIP(f.draw.color[0].dcc_base, "compressed target");
    FLIP(f.draw.color[0].dcc_bytes, "compressed target");
    FLIP(f.draw.color[0].image.mode, "tiled target");
    FLIP(f.draw.color[0].image.pipe_bank_xor, "tiled target");
    FLIP(f.draw.color[0].image.bytes_per_pixel, "linear RGBA8");
    FLIP(f.draw.color[0].image.width, "target extent");
    FLIP(f.draw.color[0].image.height, "target extent");
    FLIP(f.draw.color[0].image.pitch, "target extent");
    FLIP(f.draw.color[0].image.storage_rows, "target extent");
    FLIP(f.draw.color[0].image.address, "target extent");
    FLIP(f.draw.color[7].write_mask, "extra target");
    FLIP(f.draw.color[7].image.address, "extra target");
    FLIP(f.draw.color[7].dcc_base, "extra target");
    FLIP(f.draw.color[7].dcc_bytes, "extra target");
    FLIP(f.draw.color[7].blend, "extra target");
    FLIP(f.draw.raster.cull_front, "raster");
    FLIP(f.draw.raster.cull_back, "raster");
    FLIP(f.draw.raster.clockwise, "raster");
    FLIP(f.draw.raster.dx_clip, "raster");
    FLIP(f.draw.raster.viewport_enabled, "raster");
    FLIP(f.draw.raster.w0_format, "raster");
    FLIP(f.draw.raster.wireframe, "raster");
    FLIP(f.draw.raster.discard, "raster");
    FLIP(f.draw.raster.provoking_last, "raster");
    FLIP(f.draw.raster.depth_clamp, "raster");
    FLIP(f.draw.raster.left, "raster");
    FLIP(f.draw.raster.top, "raster");
    FLIP(f.draw.raster.right, "raster");
    FLIP(f.draw.raster.bottom, "raster");
    FLIP(f.legacy[0].stage, "vertex launch");
    FLIP(f.legacy[0].user_sgprs, "vertex launch");
    FLIP(f.legacy[0].wave_size, "vertex launch");
    FLIP(f.legacy[0].rsrc1_mode, "vertex launch");
    FLIP(f.legacy[0].code_bytes, "vertex launch");
    FLIP(f.legacy[0].raw_pair, "vertex effects");
    FLIP(f.legacy[0].raw_quads, "vertex effects");
    FLIP(f.legacy[0].formatted_fetch, "vertex effects");
    FLIP(f.legacy[0].ngg_wide[0], "vertex effects");
    FLIP(f.legacy[0].pixel_store, "vertex effects");
    FLIP(f.legacy[0].write_count, "vertex effects");
    FLIP(f.legacy[0].pixel_load_count, "vertex effects");
    FLIP(f.legacy[0].logexp_abi, "vertex effects");
    FLIP(f.legacy[0].requirements, "parameter layout");
    FLIP(f.legacy[0].param_channels[0], "parameter channels");
    FLIP(f.request.target.address, "target extent");
    FLIP(f.request.target.bytes, "target extent");
#undef FLIP
    float *coords[] = { &f.draw.raster.bias_constant, &f.draw.raster.bias_slope, &f.draw.raster.x, &f.draw.raster.y,
                        &f.draw.raster.width, &f.draw.raster.height, &f.draw.raster.min_depth, &f.draw.raster.max_depth };
    for (size_t i = 0; i < sizeof coords / sizeof *coords; i++) {
        float saved = *coords[i];
        *coords[i] += 1;
        CHECK(refuses(&f, "PIX1 raster"));
        *coords[i] = saved;
    }
    CHECK(!match(&f));
    rl_orbis_pm4_free(p);
}

#ifdef RL_ORBIS_PIX1_DIAGNOSTIC
static const char *select_draw(fixture *f)
{
    return rl_orbis_graphics_pix1(&f->program, f->p, &f->packet, &f->draw, &f->request, &f->out);
}

TEST(orbis_pix1_ordinary)
{
    fixture f = { 0 };
    CHECK(setup(&f));
    rl_orbis_graphics_pair pair;
    const char *miss = rl_orbis_graphics_select_draw(&f.program, f.p, f.draw.primitive, &pair);
    CHECK(miss && strstr(miss, "no AOT code match: pixel;") == miss && pair.diagnostic_vertex == f.legacy);
    CHECK(!select_draw(&f));
    CHECK(f.out.row == &pin);
    f.program.graphics_count = 2;
    f.legacy[1].user_sgprs++;
    miss = rl_orbis_graphics_select_draw(&f.program, f.p, f.draw.primitive, &pair);
    CHECK(miss && strstr(miss, "AOT state mismatch: pixel;") == miss && pair.diagnostic_vertex == f.legacy);
    CHECK(!select_draw(&f));
    CHECK(f.out.row == &pin);
    f.legacy[1].user_sgprs--;
    f.request.pin = NULL;
    f.out.ticket = 49;
    const char *stop = select_draw(&f);
    CHECK(stop && !strcmp(stop, "PIX1 ordinary pixel") && f.out.ticket == 49);
    f.program.graphics_count = 0;
    stop = select_draw(&f);
    CHECK(stop && !strcmp(stop, "PIX1 vertex selection") && f.out.ticket == 49);
    rl_orbis_pm4_free(f.p);
}
#endif

#ifdef RL_PIX1_TIMING
TEST(orbis_pix1_timing)
{
    fixture f = { 0 };
    CHECK(setup(&f));
    const unsigned sizes[] = { 0,
#ifdef RL_ORBIS_PIX1_DIAGNOSTIC
                               1, 256, 4096,
#endif
    };
    for (size_t s = 0; s < sizeof sizes / sizeof *sizes; s++) {
        unsigned n = sizes[s], reps = n == 4096 ? 256 : 4096;
        rl_pix1_row *rows = calloc(n + 1, sizeof *rows);
        uint32_t (*codes)[3] = calloc(n + 1, sizeof *codes);
        CHECK(rows && codes);
        for (unsigned i = 0; i < n; i++) {
            rows[i] = pin;
            memcpy(codes[i], original, sizeof original);
            codes[i][2] += n - i - 1;
            rows[i].key.original.data = codes[i];
        }
        f.request.rows = rows;
        f.request.count = n;
        f.request.bytes = n * sizeof *rows;
        for (unsigned sample = 0; sample < 13; sample++) {
            unsigned ok = 0;
            clock_t begin = clock();
            for (unsigned i = 0; i < reps; i++) {
#ifdef RL_ORBIS_PIX1_DIAGNOSTIC
                if (n) {
                    ok += !select_draw(&f) && f.out.row == &pin;
                    continue;
                }
#endif
                rl_orbis_graphics_pair pair;
                const char *error = rl_orbis_graphics_select_draw(&f.program, f.p, f.draw.primitive, &pair);
                ok += error && !pair.diagnostic_pixel && pair.diagnostic_vertex == f.legacy;
            }
            clock_t end = clock();
            CHECK(begin != (clock_t)-1 && end > begin && ok == reps);
            if (sample)
                fprintf(stderr, "PIX1_CPU %u %u %.3f\n", n, sample, (double)(end - begin) * 1e9 / CLOCKS_PER_SEC / reps);
        }
        free(codes);
        free(rows);
    }
    rl_orbis_pm4_free(f.p);
}
#endif
