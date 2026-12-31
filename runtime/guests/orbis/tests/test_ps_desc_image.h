#ifndef RELIFT_ORBIS_TEST_PS_DESC_IMAGE_H
#define RELIFT_ORBIS_TEST_PS_DESC_IMAGE_H

#include "ps_desc_image.h"

enum { DESC_TEX = BASE + 65536, DESC_OUT = BASE + 0x4000 };

typedef struct desc_fixture {
    rl_ps_refill bytes;
    rl_ps_desc_use uses[2];
    rl_ps_request requests[2];
    rl_ps_desc_pin pins[2];
    rl_ps_desc_plan plan;
    rl_ps_desc_table table;
    rl_ps_desc_image images[2];
    rl_orbis_pm4 *p;
    rl_orbis_pm4_packet packet;
    rl_orbis_pm4_draw draw;
} desc_fixture;

static void desc_init(desc_fixture *f)
{
    memset(f, 0, sizeof *f);
    f->p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(f->p);
    f->p->ordered_memory = true;
    f->p->read = read_mem;
    f->p->write = rectangle_write;
    CHECK(rl_orbis_pm4_set(f->p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    f->packet.opcode = RL_PM4_DRAW_INDEX_AUTO;
    f->draw = (rl_orbis_pm4_draw){ .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 8, .width = 8, .height = -8,
                    .max_depth = 1, .right = 8, .bottom = 8 },
        .color[0] = { .format = RL_ORBIS_RGBA8, .write_mask = 15, .image = { DESC_OUT, 8, 8, 32, 4, 0, 0, 8 } } };
    f->bytes.epoch = 11;
    f->bytes.count = f->bytes.site_count = 2;
    for (unsigned i = 0; i < 2; ++i) {
        f->uses[i] = (rl_ps_desc_use){ .node = 5 + i, .binding = 3 + i, .op = RL_PS_SAMPLE_2D,
                                       .image = { i, 0 }, .sampler = { i, 8 } };
        f->requests[i] = (rl_ps_request){ .claimed = 1, .kind = 2, .epoch_lo = 11, .attempt = i, .site = 5 + i };
        f->bytes.sites[i].words = 16;
        f->bytes.entries[i].site = i;
        f->bytes.entries[i].span.bytes = 64;
        uint32_t *t = f->bytes.entries[i].data;
        t[0] = (DESC_TEX + i * 65536) >> 8;
        t[1] = 56u << 20;
        t[2] = 0x80000000u;
        t[3] = 0x90000facu;
        t[8] = (1u << 27) | 18;
    }
    f->plan = (rl_ps_desc_plan){ .bytes = &f->bytes, .attempt = 2, .repeats = 2, .version = 7,
        .uses = f->uses, .use_count = 1, .capacity = 2, .requests = f->requests, .request_count = 1,
        .pins = f->pins, .pin_count = 1, .inert = { 1, 2 } };
}

static bool desc_prepare(desc_fixture *f, unsigned i)
{
    if (!rl_ps_desc_prepare(&f->plan, i, f->p, &f->packet, &f->draw, &f->images[i])) {
        fprintf(stderr, "checked image %u: %s\n", i, f->p->error);
        return false;
    }
    f->pins[i] = f->images[i].source;
    f->pins[i].image = &f->images[i];
    f->pins[i].pair = (rl_ps_desc_pair){ 101 + i, 201 + i };
    return true;
}

TEST(ps_desc_image_stale)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    uint32_t *t = f.bytes.entries[0].data;
    t[8] = 18;
    t[10] = 5u << 20;
    CHECK(desc_prepare(&f, 0));
    CHECK(!rl_ps_desc_build(&f.plan, &f.table));
    CHECK_EQ(f.table.rows[0].record[0], RL_PS_DESC_READY);
    f.pins[0].words[8] = t[8] = 0;
    const char *stop = rl_ps_desc_build(&f.plan, &f.table);
    CHECK(stop && !strcmp(stop, "PS descriptor stale image"));
    CHECK_EQ(f.table.count, 0);
    CHECK_EQ(f.table.rows[0].pair.view, 0);
    CHECK(desc_prepare(&f, 0));
    CHECK(!rl_ps_desc_build(&f.plan, &f.table));
    CHECK_EQ(f.table.rows[0].record[14], 0);
    f.pins[0].attempt = ++f.plan.attempt;
    ++f.plan.repeats;
    stop = rl_ps_desc_build(&f.plan, &f.table);
    CHECK(stop && !strcmp(stop, "PS descriptor stale image"));
    rl_orbis_pm4_free(f.p);
}

TEST(ps_desc_image_refusals)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    uint32_t *t = f.bytes.entries[0].data;
    CHECK(desc_prepare(&f, 0));
    const struct { unsigned word, value; const char *why; } bad[] = {
        { 1, 511u << 20, "unsupported texture FORMAT" },
        { 2, 0x80000000u | (64u << 14), "PS descriptor backing" },
        { 3, 0x90010fac, "BASE_LEVEL" }, { 3, 0xa0000fac, "requires a 2D texture" },
        { 8, (1u << 27) | 18 | (1u << 15), "PS descriptor coordinates" },
        { 0, DESC_OUT >> 8, "overlaps active attachment" },
        { 3, 0x90400fac, "SW_MODE" }, { 8, (1u << 27) | 7, "CLAMP_X" },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        uint32_t old = t[bad[i].word];
        t[bad[i].word] = bad[i].value;
        f.p->error[0] = 0;
        CHECK(!rl_ps_desc_prepare(&f.plan, 0, f.p, &f.packet, &f.draw, f.images));
        CHECK(strstr(f.p->error, bad[i].why));
        CHECK_EQ(f.images[0].source.epoch, 0);
        CHECK_EQ(f.images[0].texture.image.address, 0);
        t[bad[i].word] = old;
    }
    f.p->error[0] = 0;
    f.requests[0].lo = 1;
    CHECK(!rl_ps_desc_prepare(&f.plan, 0, f.p, &f.packet, &f.draw, f.images));
    CHECK(strstr(f.p->error, "PS descriptor request"));
    rl_orbis_pm4_free(f.p);
}

/** @brief Authored fragment witness: sample (X,0.5[,Z]) at level zero or
 * compare 0.5 against the depth texel. Cubes use the lowered array ABI. */
static size_t desc_fragment(uint32_t *dst, const rl_orbis_texture *t, rl_ps_desc_op op, unsigned binding, bool outside)
{
    uint32_t dim = t->line ? 0 : t->volume ? 2 : 1;
    uint32_t xy = t->line ? 12 : (t->volume || t->array) ? 16 : 15;
    const uint32_t code[] = {
        0x07230203, 0x10000, 0, 33, 0,
        0x20011, 1, 0x20011, 43, 0x3000e, 0, 1,
        0x6000f, 4, 17, 0x6e69616d, 0, 7, 0x30010, 17, 7,
        0x40047, 7, 30, 0, 0x40047, 11, 34, 1, 0x40047, 11, 33, binding,
        0x20013, 1, 0x30021, 2, 1, 0x30016, 3, 32, 0x40017, 4, 3, 2,
        0x40017, 5, 3, 4, 0x40020, 6, 3, 5, 0x4003b, 6, 7, 3,
        0x90019, 8, 3, dim, t->depth_compare, t->array, 0, 1, 0,
        0x3001b, 9, 8, 0x40020, 10, 0, 9, 0x4003b, 10, 11, 0,
        0x4002b, 3, 12, outside ? 0xbf400000u : 0x3f000000u,
        0x4002b, 3, 13, 0x3f000000, 0x4002b, 3, 14, 0,
        0x5002c, 4, 15, 12, 13, 0x40017, 21, 3, 3, 0x4002b, 3, 22, 0x3f800000,
        0x4002b, 3, 24, 0x3f400000, 0x6002c, 21, 16, 12, 13, t->array ? 22 : 24,
        0x40015, 25, 32, 1, 0x4002b, 25, 26, 0, 0x4002b, 25, 27, 1,
        0x40017, 28, 25, 2, 0x40017, 29, 25, 3,
        0x5002c, 28, 30, 26, 26, 0x6002c, 29, 31, 26, 26, 27,
        0x50036, 1, 17, 0, 2, 0x200f8, 18, 0x4003d, 9, 19, 11,
    };
    const uint32_t compare[] = { 0x8005a, 3, 23, 19, 15, 13, 2, 14, 0x70050, 5, 20, 23, 23, 23, 23 };
    const uint32_t sample[] = { 0x70058, 5, 20, 19, xy, 2, 14 };
    const uint32_t implicit[] = { 0x50057, 5, 20, 19, xy };
    const uint32_t end[] = { 0x3003e, 7, 20, 0x100fd, 0x10038 };
    const uint32_t fetch[] = { 0x40064, 8, 32, 19, 0x7005f, 5, 20, 32, t->array ? 31 : 30, 2, 26 };
    bool load = rl_ps_desc_load(op), native = op == RL_PS_SAMPLE_2D;
    const uint32_t *body = load ? fetch : t->depth_compare ? compare : native ? implicit : sample;
    size_t bytes = load ? sizeof fetch : t->depth_compare ? sizeof compare : native ? sizeof implicit : sizeof sample;
    memcpy(dst, code, sizeof code);
    memcpy((uint8_t *)dst + sizeof code, body, bytes);
    memcpy((uint8_t *)dst + sizeof code + bytes, end, sizeof end);
    return sizeof code + bytes + sizeof end;
}

static void desc_pixels(desc_fixture *f, unsigned slot, bool outside, uint32_t expected)
{
    rl_orbis_texture textures[2];
    CHECK(!rl_ps_desc_build(&f->plan, &f->table));
    for (unsigned i = 0; i < f->table.count; ++i) {
        const rl_ps_desc_row *row = &f->table.rows[i];
        CHECK_EQ(row->record[0], RL_PS_DESC_READY);
        CHECK_EQ(row->pair.view, 101 + i);
        CHECK_EQ(row->pair.sampler, 201 + i);
        CHECK(!memcmp(row->record + 6, f->bytes.entries[i].data, 12 * sizeof(uint32_t)));
        CHECK(row->image == &f->images[i]);
        textures[i] = row->image->texture;
    }
    uint32_t frag[192], abi[2][36] = { { 0x3f800000 } }, shadow[128] = { 0 };
    size_t bytes = desc_fragment(frag, &textures[slot], f->uses[slot].op, f->table.rows[slot].binding, outside);
    rl_orbis_draw_programs programs = { mip_diagonal_vert, frag, sizeof mip_diagonal_vert, bytes, rl_vkdev(),
        .abi = abi, .texture = textures, .texture_count = f->table.count, .texture_version = 7, .fragment_shadow = shadow };
    uint32_t *out = g_mem + (DESC_OUT - BASE) / 4;
    memset(out, 0x55, 256);
    if (!rl_orbis_draw_execute(&programs, f->p, &f->packet, &f->draw)) {
        fprintf(stderr, "descriptor draw: %s\n", f->p->error);
        CHECK(false);
    }
    for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x)
            CHECK_EQ(out[8 * y + x], x >= 2 && x < 6 && y >= 2 && y < 6 ? expected : 0x55555555u);
}

TEST(ps_desc_image_pixels)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, 2 * 65536, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    uint32_t *t = f.bytes.entries[0].data, *data = g_mem + (DESC_TEX - BASE) / 4;
    const struct { unsigned fmt, selectors; uint32_t texel[4], pixel; } formats[] = {
        { 1, 0x204, { 0x44 }, 0xff000044 }, { 7, 0x204, { 0x3333 }, 0xff000033 },
        { 14, 0x22c, { 0x1234 }, 0xff001234 }, { 36, 0x3ac, { 0x3c0 }, 0xff0000ff },
        { 56, 0xfac, { 0x44332211 }, 0x44332211 }, { 56, 0xf2e, { 0x44332211 }, 0x44112233 },
        { 130, 0xfac, { 0x77005500 }, 0x77001700 }, { 71, 0xfac, { 0x3c00, 0x3c000000 }, 0xff0000ff },
        { 77, 0xfac, { 0, 0x3f800000, 0, 0x3f800000 }, 0xff00ff00 },
        { 169, 0xfac, { 0xf800 }, 0xff0000ff }, { 170, 0xfac, { 0x2a0 }, 0xff001700 },
        { 171, 0xfac, { ~0u, ~0u, 0xf800 }, 0xff0000ff }, { 172, 0xfac, { ~0u, ~0u, 0x2a0 }, 0xff001700 },
        { 173, 0xfac, { 255, 0, 0xf800 }, 0xff0000ff }, { 174, 0xfac, { 255, 0, 0x2a0 }, 0xff001700 },
        { 175, 0x204, { 65 }, 0xff000041 }, { 177, 0x22c, { 64, 0, 255 }, 0xff00ff40 },
        { 181, 0xfac, { 0x1fffc0, 0xfffe0000, 1 }, 0xff0101ff },
        { 182, 0xfac, { 0x1fffc0, 0xfffe0000, 1 }, 0xff0000ff },
    };
    for (unsigned i = 0; i < sizeof formats / sizeof *formats; ++i) {
        unsigned format = formats[i].fmt;
        t[1] = format << 20;
        t[3] = 0x90000000u | formats[i].selectors | (format >= 169 ? RL_ORBIS_4KB_S << 20 : 0);
        memcpy(data, formats[i].texel, sizeof formats[i].texel);
        CHECK(desc_prepare(&f, 0));
        desc_pixels(&f, 0, false, formats[i].pixel);
    }
    t[1] = 22u << 20;
    t[3] = 0x90000804u;
    t[8] |= 1u << 12;
    f.uses[0].op = RL_PS_COMPARE_2D_LZ;
    data[0] = 0x3f800000;
    CHECK(desc_prepare(&f, 0));
    desc_pixels(&f, 0, false, UINT32_MAX);
    data[0] = 0;
    desc_pixels(&f, 0, false, 0);
    rl_orbis_pm4_free(f.p);
}

TEST(ps_desc_image_views)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, 2 * 65536, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    uint32_t *t = f.bytes.entries[0].data, *data = g_mem + (DESC_TEX - BASE) / 4;
    const uint32_t red = 0xff0000ff, green = 0xff00ff00;
    data[0] = red;
    f.uses[0].op = RL_PS_SAMPLE_1D;
    t[3] = 0x80000fac;
    CHECK(desc_prepare(&f, 0));
    desc_pixels(&f, 0, false, red);
    f.uses[0].op = RL_PS_SAMPLE_3D;
    t[3] = 0xa0000fac;
    t[4] = 1;
    data[64] = green;
    CHECK(desc_prepare(&f, 0));
    desc_pixels(&f, 0, false, green);
    f.uses[0].op = RL_PS_SAMPLE_ARRAY;
    t[3] = 0xd0000fac;
    t[4] = (1u << 16) | 2;
    data[128] = red;
    CHECK(desc_prepare(&f, 0));
    desc_pixels(&f, 0, false, red);
    f.uses[0].op = RL_PS_SAMPLE_CUBE;
    t[3] = 0xb0000facu | (RL_ORBIS_4KB_S << 20);
    t[4] = 5;
    t[8] |= 1u << 28;
    data[1024] = green;
    CHECK(desc_prepare(&f, 0));
    desc_pixels(&f, 0, false, green);
    f.uses[0].op = RL_PS_SAMPLE_2D;
    t[3] = 0x90000facu | (RL_ORBIS_64KB_R_X << 20);
    t[4] = 0;
    t[8] = 2u << 9;
    t[10] = (15u << 20) | (2u << 24) | (2u << 26);
    CHECK(desc_prepare(&f, 0));
    CHECK_EQ(f.images[0].texture.anisotropy, 4);
    desc_pixels(&f, 0, false, red);
    t[6] = 0x6b0000;
    t[7] = (DESC_TEX + 65536) >> 16;
    memset(data + 16384, 0x40, 4096);
    CHECK(desc_prepare(&f, 0));
    CHECK_EQ(f.images[0].texture.dcc_base, DESC_TEX + 65536);
    desc_pixels(&f, 0, false, 0xff000000);
    t[6] = t[7] = 0;
    f.uses[0].op = RL_PS_SAMPLE_2D_LZ;
    t[1] = 173u << 20;
    t[3] = 0x90000facu | (RL_ORBIS_4KB_S << 20);
    t[5] = 7u << 20;
    t[9] = 4095u << 12;
    memcpy(data, (uint32_t[]){ 255, 0, 0x07e0, 0 }, 16);
    CHECK(desc_prepare(&f, 0));
    CHECK_EQ(f.images[0].texture.anisotropy, 4);
    desc_pixels(&f, 0, false, green);
    t[1] = (1u << 30) | (56u << 20);
    t[2] |= 1u << 14;
    t[3] = 0x90010fac;
    t[5] = 1u << 4;
    t[8] = (1u << 27) | 18;
    t[9] = 256 | (256u << 12);
    t[10] = 1u << 26;
    data[0] = red;
    data[64] = data[65] = data[128] = data[129] = green;
    CHECK(desc_prepare(&f, 0));
    CHECK_EQ(f.images[0].texture.mip_levels, 2);
    desc_pixels(&f, 0, false, red);
    t[3] |= 1u << 12;
    t[9] = t[10] = 0;
    f.uses[0].op = RL_PS_SAMPLE_2D_LOD;
    CHECK(desc_prepare(&f, 0));
    CHECK_EQ(f.images[0].texture.mip_levels, 1);
    desc_pixels(&f, 0, false, red);
    t[9] = 256 | (256u << 12);
    t[3] = 0x90010facu | (RL_ORBIS_4KB_S << 20);
    t[10] = 2u << 26;
    memset(data, 0, 4096);
    uint64_t offset;
    CHECK(rl_orbis_gfx10_4kb_s_2d_offset(4, 32, 8, 16, &offset));
    data[offset / 4] = green;
    CHECK(desc_prepare(&f, 0));
    CHECK_EQ(f.images[0].texture.mip_levels, 2);
    desc_pixels(&f, 0, false, green);
    rl_orbis_pm4_free(f.p);
}

TEST(ps_desc_image_special)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, 262144, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    uint32_t *t = f.bytes.entries[0].data, *data = g_mem + (DESC_TEX - BASE) / 4;
    f.uses[0].op = RL_PS_LOAD_2D;
    f.uses[0].sampler.site = UINT32_MAX;
    t[4] = 127;
    t[8] = 0;
    data[0] = 0xff229944;
    CHECK(desc_prepare(&f, 0));
    CHECK_EQ(f.images[0].texture.image.pitch, 512);
    desc_pixels(&f, 0, false, 0xff229944);
    f.uses[0].op = RL_PS_LOAD_ARRAY;
    t[1] = (3u << 30) | (7u << 20);
    t[2] = (63u << 14) | 15;
    t[3] = 0xd0000204u | (RL_ORBIS_4KB_S << 20);
    t[4] = 31;
    t[5] = 7u << 20;
    data[2048] = 0x7777;
    CHECK(desc_prepare(&f, 0));
    desc_pixels(&f, 0, false, 0xff000077);
    f.uses[0].op = RL_PS_SAMPLE_LAYERED;
    f.uses[0].sampler.site = 0;
    t[1] = (3u << 30) | (77u << 20);
    t[2] = 63;
    t[3] = 0x90000fac;
    t[4] = 255;
    t[8] = 0x92;
    t[9] = 4095u << 12;
    t[10] = (5u << 20) | (2u << 24) | (2u << 26);
    for (unsigned i = 0; i < 256; ++i)
        memcpy(data + 4 * i, (uint32_t[]){ 0, 0, 0x3f800000, 0x3f800000 }, 16);
    CHECK(desc_prepare(&f, 0));
    desc_pixels(&f, 0, false, 0xffff0000);
    f.uses[0].op = RL_PS_SAMPLE_VOLUME_TEXEL;
    t[1] = 56u << 20;
    t[2] = t[4] = 0;
    t[3] = 0xa0000facu | (RL_ORBIS_4KB_S << 20);
    data[0] = 0xff443322;
    CHECK(desc_prepare(&f, 0));
    desc_pixels(&f, 0, false, 0xff443322);
    f.uses[0].op = RL_PS_SAMPLE_MULTI_R8;
    t[1] = 1u << 20;
    t[3] = 0x90000204;
    CHECK(desc_prepare(&f, 0));
    desc_pixels(&f, 0, false, 0xff000022);
    f.uses[0].op = RL_PS_QUERY_LOD;
    t[2] = 0x80000000u;
    CHECK(desc_prepare(&f, 0));
    CHECK(f.images[0].texture.mip_linear);
    t[10] &= ~(3u << 26);
    CHECK(!rl_ps_desc_prepare(&f.plan, 0, f.p, &f.packet, &f.draw, f.images));
    CHECK(strstr(f.p->error, "PS descriptor query"));
    rl_orbis_pm4_free(f.p);
}

TEST(ps_desc_image_pair)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, 2 * 65536, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    f.plan.use_count = f.plan.pin_count = f.plan.request_count = 2;
    uint32_t *s = f.bytes.entries[1].data + 8;
    s[0] = 6 | (2u << 3);
    s[2] = 5u << 20;
    s[3] = 2u << 30;
    g_mem[(DESC_TEX - BASE) / 4] = 0xff332211;
    g_mem[(DESC_TEX - BASE + 65536) / 4] = 0xff112233;
    CHECK(desc_prepare(&f, 0));
    CHECK(desc_prepare(&f, 1));
    desc_pixels(&f, 0, true, 0xff332211);
    desc_pixels(&f, 1, true, UINT32_MAX);
    desc_pixels(&f, 1, false, 0xff112233);
    s[0] |= 1u << 27;
    s[2] = s[3] = 0;
    CHECK(desc_prepare(&f, 1));
    desc_pixels(&f, 1, true, 0);
    uint32_t *t = f.bytes.entries[1].data;
    t[1] |= 1u << 30;
    uint32_t *pair = g_mem + (DESC_TEX - BASE + 65536) / 4;
    pair[0] = 0xff000080;
    pair[1] = 0xff008000;
    s[0] = 1 | (2u << 3);
    s[2] = 1u << 20;
    CHECK(desc_prepare(&f, 1));
    CHECK(f.images[1].texture.mag_linear && !f.images[1].texture.min_linear);
    desc_pixels(&f, 1, false, 0xff004040);
    s[0] |= 1u << 27;
    s[2] = 0;
    CHECK(desc_prepare(&f, 1));
    desc_pixels(&f, 1, true, 0xff008000);
    s[0] &= ~7u;
    CHECK(desc_prepare(&f, 1));
    desc_pixels(&f, 1, true, 0xff000080);
    rl_orbis_pm4_free(f.p);
}

#endif
