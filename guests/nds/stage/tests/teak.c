#include "ndst.h"
#include "nds_int.h"

#include "cpu.h"
#include <string.h>

static rl_nds_run run;
static rl_nds_program cartridge;

int teak_entry(int argc, char **argv);
int teak_start(const rl_nds_program *p, int argc, char **argv);
int relift_info_main(void);

int relift_info_main(void) { return 1; }

int teak_start(const rl_nds_program *p, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    cartridge = *p;
    return rl_nds_run_init(&run, &cartridge);
}

static ndst *boot(void)
{
    static const rl_guest_desc guest = {
        .name = "nds-teak", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_NDS_TICK_HZ,
    };
    static ndst t;
    if (rl_core_init(&guest, rl_arm32_cpu()) || teak_entry(0, NULL) || !run.m) return NULL;
    t = (ndst){run.m, run.s, {run.cpu[0].k, run.cpu[1].k}};
    return &t;
}

#define DSP 0x04004300u

#if defined(TITLE_unused)
TEST(teak_unused_bad_resource_boots)
{
    ndst *t = boot();
    CHECK(t && t->m->teak_images);
    w9(t, 0x04004004, 4, 0x10006);
    ndst_both(t, 1024);
    CHECK_EQ(r9(t, DSP + 8, 2), 1);
    CHECK(!rl_nds_stop_reason(t->m));
}
#elif defined(TITLE_selected)
TEST(teak_selected_bad_resource_stops)
{
    ndst *t = boot();
    CHECK(t);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, DSP + 8, 2, 0x5003);
    w9(t, DSP + 4, 2, 0);
    w9(t, DSP, 2, 0x80c0);
    ndst_both(t, 1024);
    CHECK_EQ(r9(t, DSP + 12, 2) & 258, 256);
    CHECK(!rl_nds_stop_reason(t->m));
    w9(t, DSP + 8, 2, 0);
    (void)r9(t, DSP + 12, 2);
    CHECK(rl_nds_stop_reason(t->m));
    CHECK(strstr(rl_nds_stop_reason(t->m), "teak.image.no-entry: teak.fetch.extension"));
    CHECK(!t->m->dd.dsp.image);
}
#else
static void upload(ndst *t)
{
    CHECK(t->m->teak_images && t->m->teak_images->image);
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
    ndst *t = boot();
    CHECK(t);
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
    ndst *t = boot();
    CHECK(t);
    upload(t);
    t->m->nwram[0x48008] ^= 1;
    w9(t, DSP + 8, 2, 0x200);
    (void)r9(t, DSP + 12, 2);
    CHECK(rl_nds_stop_reason(t->m));
    CHECK(strstr(rl_nds_stop_reason(t->m), "no ahead-of-time Teak image"));
}
TEST(teak_compiled_host_remap_and_gate)
{
    ndst *t = boot();
    CHECK(t);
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
    CHECK(strstr(rl_nds_stop_reason(t->m), "teak.image.remapped"));
}

TEST(teak_compiled_host_restart)
{
    ndst *t = boot();
    CHECK(t);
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

TEST(teak_unused_bank_changes_do_not_invalidate_code)
{
    ndst *t = boot();
    CHECK(t);
    upload(t);
    w9(t, DSP + 32, 2, 0x2154);
    w9(t, DSP + 8, 2, 0x200);
    ndst_both(t, 2048);
    CHECK_EQ(r9(t, DSP + 36, 2), 0x2154);
    rl_nds_dsi_set_mbk(t->m, 3, RL_NDS_ARM9, 0x80);
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x8682);
    ndst_both(t, 3072);
    (void)r9(t, DSP + 12, 2);
    CHECK(!rl_nds_stop_reason(t->m));
}

TEST(teak_pending_mail_survives_core_reset)
{
    ndst *t = boot();
    CHECK(t);
    upload(t);
    w9(t, DSP + 8, 2, 0);
    w9(t, DSP + 32, 2, 0x4abc);
    w9(t, DSP + 8, 2, 1);
    CHECK(r9(t, DSP + 12, 2) & 0x2000);
    CHECK_EQ(t->m->dd.dsp.cpu.icu.request, 0x4000);
    w9(t, DSP + 8, 2, 0);
    ndst_both(t, 2048);
    CHECK_EQ(r9(t, DSP + 36, 2), 0x4abc);
    CHECK(!rl_nds_stop_reason(t->m));
}
#endif
