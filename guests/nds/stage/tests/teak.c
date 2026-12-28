#include "ndst.h"
#include "nds_int.h"

extern const rl_teak_upload rl_nds_teak_images[];

#define DSP 0x04004300u

static void upload(ndst *t)
{
    rl_nds_set_dsi(t->m, true);
    t->m->teak_images = rl_nds_teak_images;
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x8200);
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, DSP + 8, 2, 0x5003);
    w9(t, DSP + 4, 2, 0);
    const uint16_t program[] = {0x0480, 0x6dc2, 0x7dc0, 0x0503, 0x7dcc, 0x0400, 0x7d07, 0x57f0};
    for (unsigned i = 0; i < sizeof program / sizeof program[0]; ++i)
        w9(t, DSP, 2, program[i]);
    ndst_both(t, 1024);
    CHECK_EQ(r9(t, DSP + 12, 2) & 258, 256);
    CHECK_EQ(t->m->nwram[0x48008], 0xcc);
}

TEST(teak_compiled_host_mailbox)
{
    ndst *t = ndst_new();
    upload(t);
    w9(t, DSP + 32, 2, 0x4d42);
    w9(t, DSP + 8, 2, 0x200);
    ndst_both(t, 2048);
    CHECK(!rl_nds_stop_reason(t->m));
    CHECK_EQ(r9(t, DSP + 36, 2), 0x4d42);
    CHECK(r9(t, 0x04000214, 4) & (1u << 24));
    CHECK_EQ(t->m->nwram[0x8000e], 3);
    CHECK_EQ(t->m->nwram[0x8000f], 0);
    CHECK_EQ(r9(t, DSP + 28, 2), 3);
    CHECK_EQ(r9(t, DSP + 12, 2) & 0x2400, 0x400);
}

TEST(teak_compiled_host_refuses_modified_program)
{
    ndst *t = ndst_new();
    upload(t);
    t->m->nwram[0x48008] ^= 1;
    w9(t, DSP + 8, 2, 0x200);
    (void)r9(t, DSP + 12, 2);
    CHECK(rl_nds_stop_reason(t->m));
}
TEST(teak_compiled_host_remap_and_gate)
{
    ndst *t = ndst_new();
    upload(t);
    w9(t, DSP + 32, 2, 0x2154);
    w9(t, DSP + 8, 2, 0x200);
    ndst_both(t, 2048);
    CHECK_EQ(r9(t, DSP + 36, 2), 0x2154);
    w9(t, 0x04004004, 4, 0x10004);
    ndst_both(t, 3072);
    CHECK_EQ(r9(t, DSP + 28, 2), 0);
    w9(t, 0x04004004, 4, 0x10006);
    CHECK_EQ(r9(t, DSP + 28, 2), 3);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x82);
    ndst_both(t, 4096);
    (void)r9(t, DSP + 12, 2);
    CHECK(rl_nds_stop_reason(t->m));
}

TEST(teak_compiled_host_restart)
{
    ndst *t = ndst_new();
    upload(t);
    for (unsigned i = 0; i < 2; ++i) {
        w9(t, DSP + 32, 2, 0x4250 + i);
        w9(t, DSP + 8, 2, 0x200);
        ndst_both(t, 2048 + i * 1024);
        CHECK_EQ(r9(t, DSP + 36, 2), 0x4250 + i);
        w9(t, DSP + 24, 2, 3);
        CHECK_EQ(r9(t, DSP + 28, 2), 0);
        w9(t, DSP + 8, 2, 1);
    }
    CHECK(!rl_nds_stop_reason(t->m));
}
