#ifndef RELIFT_ORBIS_TEST_PS_DESC_VIEWS_H
#define RELIFT_ORBIS_TEST_PS_DESC_VIEWS_H

static rl_ps_desc_op view_tag(unsigned code, unsigned dim, unsigned mask)
{
    return (rl_ps_desc_op)(0x10000u | (code << 7) | (dim << 4) | mask);
}

TEST(ps_desc_view_shape)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    f.uses[0].op = view_tag(34, 1, 15);
    CHECK(desc_prepare(&f, 0));
    CHECK(!rl_ps_desc_build(&f.plan, &f.table));
    CHECK_EQ(f.table.rows[0].record[0], RL_PS_DESC_READY);
    f.images[0].texture.array = true;
    const char *stop = rl_ps_desc_build(&f.plan, &f.table);
    CHECK(stop && !strcmp(stop, "PS descriptor prepared view mismatch"));
    CHECK_EQ(f.table.count, 0);
    f.images[0].texture.array = false;
    f.uses[0].op = f.pins[0].op = view_tag(37, 1, 15);
    stop = rl_ps_desc_build(&f.plan, &f.table);
    CHECK(stop && !strcmp(stop, "PS descriptor prepared operation mismatch"));
    CHECK_EQ(f.table.count, 0);
    f.uses[0].op = view_tag(37, 5, 15);
    CHECK(!rl_ps_desc_prepare(&f.plan, 0, f.p, &f.packet, &f.draw, f.images));
    CHECK(strstr(f.p->error, "PS descriptor view dimension mismatch"));
    CHECK_EQ(f.images[0].texture.image.address, 0);
    rl_orbis_pm4_free(f.p);
}

TEST(ps_desc_view_controls)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    const unsigned bad[][3] = {
        { 8, 1, 1 }, { 15, 1, 1 }, { 82, 1, 1 }, { 66, 1, 1 }, { 96, 2, 1 }, { 96, 1, 4 },
        { 32, 3, 1 }, { 39, 0, 1 }, { 32, 4, 1 }, { 32, 6, 1 }, { 32, 7, 1 }, { 32, 1, 0 },
        { 14, 1, 4 }, { 47, 2, 1 }, { 47, 1, 2 }, { 71, 2, 1 }, { 71, 1, 3 }, { 165, 5, 1 },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        f.uses[0].op = view_tag(bad[i][0], bad[i][1], bad[i][2]);
        f.p->error[0] = 0;
        CHECK(!rl_ps_desc_prepare(&f.plan, 0, f.p, &f.packet, &f.draw, f.images));
        CHECK(strstr(f.p->error, "PS descriptor metadata"));
    }
    uint32_t *t = f.bytes.entries[0].data;
    for (unsigned i = 0; i < 2; ++i) {
        f.uses[0].op = i ? view_tag(71, 1, 4) : view_tag(35, 1, 15);
        t[8] = 18;
        t[10] = 1u << 20;
        f.p->error[0] = 0;
        CHECK(!rl_ps_desc_prepare(&f.plan, 0, f.p, &f.packet, &f.draw, f.images));
        CHECK(strstr(f.p->error, "PS descriptor clamp requires equal filters"));
        t[10] = 5u << 20;
        f.p->error[0] = 0;
        CHECK(desc_prepare(&f, 0));
        t[3] |= 1u << 16;
        CHECK(!rl_ps_desc_prepare(&f.plan, 0, f.p, &f.packet, &f.draw, f.images));
        CHECK(strstr(f.p->error, "PS descriptor single level"));
        t[3] &= ~(1u << 16);
    }
    rl_orbis_pm4_free(f.p);
}

#endif
