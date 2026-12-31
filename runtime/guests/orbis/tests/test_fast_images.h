#ifndef RELIFT_ORBIS_TEST_FAST_IMAGES_H
#define RELIFT_ORBIS_TEST_FAST_IMAGES_H

#include "fast_images.h"

TEST(fast_image_descriptor)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    rl_fast_image_witness source = { .epoch = 7, .version = 9, .producer = 0, .node = 2, .base = 24 };
    uint32_t *t = source.words;
    memcpy(t, f.bytes.entries[0].data, sizeof source.words);
    t[1] |= 2u << 30;
    t[3] = 0x80000facu;
    rl_ps_desc_image image;
    rl_fast_image_site site = { 0, 2, 24, view_tag(0, 0, 15) };
    const rl_ps_desc_op ops[] = { site.op, view_tag(0, 0, 7), view_tag(14, 0, 1), view_tag(0, 1, 3) };
    for (unsigned i = 0; i < sizeof ops / sizeof *ops; ++i) {
        site.op = ops[i];
        bool line = !rl_ps_desc_dim(site.op);
        t[3] = line ? 0x80000facu : 0x90000facu;
        t[2] = line ? 0x80000000u : 0x80004000u;
        CHECK(rl_fast_image_prepare(f.p, &f.packet, &f.draw, &site, &source, 7, 9, UINT64_C(1) << 63, &image));
        CHECK_EQ(image.source.op, site.op);
        CHECK_EQ(image.source.epoch, 7);
        CHECK_EQ(image.source.version, 9);
        CHECK(!memcmp(image.source.words, t, sizeof source.words));
        CHECK_EQ(image.texture.image.address, DESC_TEX);
        CHECK_EQ(image.texture.line, line);
        CHECK_EQ(image.texture.image.width, 3);
        CHECK_EQ(image.texture.image.height, line ? 1 : 2);
        CHECK_EQ(image.texture.image.pitch, 256);
    }
    site.op = ops[0];
    t[2] = 0x80000000u;
    t[3] = 0x80000facu;
    const struct { unsigned producer, node, base, epoch, version, exec; } bad[] = {
        { 1, 2, 24, 7, 9, 1 }, { 0, 3, 24, 7, 9, 1 }, { 0, 2, 28, 7, 9, 1 },
        { 0, 2, 24, 8, 9, 1 }, { 0, 2, 24, 7, 8, 1 }, { 0, 2, 24, 7, 9, 0 },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        f.p->error[0] = 0;
        rl_fast_image_witness stale = source;
        stale.producer = bad[i].producer;
        stale.node = bad[i].node;
        stale.base = bad[i].base;
        CHECK(!rl_fast_image_prepare(f.p, &f.packet, &f.draw, &site, &stale,
                                     bad[i].epoch, bad[i].version, bad[i].exec, &image));
        CHECK(strstr(f.p->error, bad[i].exec ? "witness mismatch" : "active ordered"));
        CHECK_EQ(image.texture.image.address, 0);
    }
    const rl_ps_desc_op wrong[] = { view_tag(32, 0, 15), view_tag(14, 0, 2), view_tag(0, 5, 1), view_tag(0, 0, 0) };
    for (unsigned i = 0; i < sizeof wrong / sizeof *wrong; ++i) {
        f.p->error[0] = 0;
        site.op = wrong[i];
        CHECK(!rl_fast_image_prepare(f.p, &f.packet, &f.draw, &site, &source, 7, 9, 1, &image));
        CHECK(strstr(f.p->error, "FAST image operation"));
    }
    site.op = ops[0];
    const struct { uint32_t word; const char *reason; } views[] = {
        { 0x90000facu, "dimension mismatch" }, { 0x80010facu, "single level" }, { 0x80000000u, "identity RGBA8" },
    };
    for (unsigned i = 0; i < sizeof views / sizeof *views; ++i) {
        f.p->error[0] = 0;
        t[3] = views[i].word;
        CHECK(!rl_fast_image_prepare(f.p, &f.packet, &f.draw, &site, &source, 7, 9, 1, &image));
        CHECK(strstr(f.p->error, views[i].reason));
        CHECK_EQ(image.texture.image.address, 0);
    }
    rl_orbis_pm4_free(f.p);
}

#endif
