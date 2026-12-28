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
static void tx_reg(ndst *t, unsigned addr, unsigned value)
{
    w9(t, DSP + 8, 2, 0x1001);
    w9(t, DSP + 4, 2, addr);
    w9(t, DSP, 2, value);
}

#if defined(TITLE_dma)
#include "teak_dma.h"

static void run_port(const uint16_t *code, unsigned count, unsigned control, unsigned reg, unsigned value, unsigned mask, unsigned expected)
{
    ndst *t = boot();
    CHECK(t);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x82);
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, DSP + 8, 2, 3);
    w9(t, DSP + 4, 2, 0);
    w9(t, DSP, 2, control);
    w9(t, DSP + 8, 2, 0x5003);
    w9(t, DSP + 4, 2, 0);
    for (unsigned i = 0; i < count; ++i) w9(t, DSP, 2, code[i]);
    ndst_both(t, 256);
    tx_reg(t, reg, value);
    ndst_both(t, 512);
    w9(t, DSP + 8, 2, 0);
    ndst_both(t, 1024);
    (void)r9(t, DSP + 12, 2);
    CHECK(!rl_nds_stop_reason(t->m));
    CHECK_EQ((t->m->nwram[0x8000e] | (unsigned)t->m->nwram[0x8000f] << 8) & mask, expected);
}

TEST(teak_icu_software_edge_and_pending_mirror)
{
    const uint16_t code[] = {0x0400, 0x6d00, 0x0482, 0x7d0e, 0x7d04, 0, 0, 0x6d7e, 0x0400, 0x7d07, 0x57f0};
    run_port(code, sizeof code / sizeof code[0], 3, 0x8252, 2, 3, 1);
}

static void empty_transmitter(unsigned clock)
{
    const uint16_t code[] = {
        0x5e0d, 0x0100, 0x0037, 0x0280, 0x57f0, 0x0400, 0x6d00, 0x0482,
        0x7dc6, 0x7dc6, 0x7d02, 0x45c0, 0, 0, 0x4180, 5,
    };
    ndst *t = boot();
    CHECK(t);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x82);
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    w7(t, 0x04004700, 2, 0x8000);
    w9(t, DSP + 8, 2, 3);
    w9(t, DSP + 4, 2, 0);
    w9(t, DSP, 2, 0x0800);
    ndst_both(t, 128);
    w9(t, DSP + 8, 2, 0x5003);
    w9(t, DSP + 4, 2, 0);
    for (unsigned i = 0; i < sizeof code / sizeof code[0]; ++i) w9(t, DSP, 2, code[i]);
    ndst_both(t, 512);
    tx_reg(t, 0x82a0, 0x010f);
    if (clock) tx_reg(t, 0x82a2, clock);
    tx_reg(t, 0x82ca, 4);
    tx_reg(t, 0x8208, 0x0800);
    tx_reg(t, 0x8202, 0x0800);
    tx_reg(t, 0x82be, 0x8000);
    ndst_both(t, 768);
    w9(t, DSP + 8, 2, 0);
    for (unsigned i = 1; i <= (clock ? 3u : 4u); ++i) {
        int16_t pcm[2];
        ndst_both(t, i * RL_NDS_AUDIO_TICKS);
        (void)r9(t, DSP + 12, 2);
        (void)r7(t, 0x04000500, 4);
        if (clock == 0x2004) {
            CHECK(rl_nds_stop_reason(t->m));
            CHECK(strstr(rl_nds_stop_reason(t->m), "DSi DSP: unsupported BTDMP0 clock"));
            return;
        }
        CHECK(!rl_nds_stop_reason(t->m));
        if (!clock && i == 1) {
            w9(t, DSP + 8, 2, 0x1000);
            w9(t, DSP + 4, 2, 0x82a2);
            w9(t, DSP, 2, 0x1004);
        }
        CHECK_EQ(rl_nds_audio_take(t->m, pcm, 1), 1);
        CHECK_EQ(pcm[0], i <= (clock ? 1u : 2u) ? 0 : 2048);
        CHECK_EQ(pcm[1], i <= (clock ? 1u : 2u) ? 0 : 2048);
    }
}

TEST(teak_audio_refill_from_empty_int1) { empty_transmitter(0x1004); }
TEST(teak_audio_clock_after_enable) { empty_transmitter(0); }
TEST(teak_audio_empty_unsupported_clock) { empty_transmitter(0x2004); }

TEST(teak_receive_fifo_status_after_flush)
{
    const uint16_t code[] = {0x0400, 0x6d00, 0x0482, 0x7dc8, 0x6dc0, 0x0400, 0x7d07, 0x57f0};
    run_port(code, sizeof code / sizeof code[0], 4, 0x8280, 0x020d, 24, 16);
}

TEST(teak_miu_page_size_masks)
{
    const uint16_t code[] = {0x0400, 0x6d00, 0x0481, 0x7d18, 0x6d18, 0x0400, 0x7d07, 0x57f0};
    run_port(code, sizeof code / sizeof code[0], 0xffff, 0x8100, 0xffff, 255, 63);
}

TEST(teak_cru_fetch_match)
{
    const uint16_t code[] = {0x0400, 0x6d00, 0x0481, 0x7d7e, 0x6d7e, 0x0400, 0x7d07, 0x57f0};
    run_port(code, sizeof code / sizeof code[0], 0xc000, 0x817c, 4, 0xffff, 0xfe00);
}

TEST(teak_sio_master_transfer_done)
{
    const uint16_t code[] = {0x0400, 0x6d00, 0x0480, 0x7d56, 0x7d54, 0, 0, 0, 0, 0x6d58, 0x0400, 0x7d07, 0x57f0};
    run_port(code, sizeof code / sizeof code[0], 1, 0x8050, 0x1002, 0xffff, 1);
}

TEST(teak_ocem_register)
{
    const uint16_t code[] = {0x0400, 0x6d00, 0x0480, 0x7d63, 0x6d63, 0x0400, 0x7d07, 0x57f0};
    run_port(code, sizeof code / sizeof code[0], 0xfabc, 0x8062, 7, 0xffff, 0x0a00);
}

TEST(teak_pmu_register)
{
    const uint16_t code[] = {0x0400, 0x6d00, 0x0480, 0x7d90, 0x6d90, 0x0400, 0x7d07, 0x57f0};
    run_port(code, sizeof code / sizeof code[0], 0xffff, 0x8082, 1, 0xffff, 0x06bf);
}

TEST(teak_jam_glue_parity)
{
    const uint16_t code[] = {0x0400, 0x6d00, 0x0480, 0x7d18, 0x6d18, 0x0400, 0x7d07, 0x57f0};
    run_port(code, sizeof code / sizeof code[0], 0x9e61, 0x8004, 0xffff, 0xffff, 0xdc71);
}

TEST(teak_timer_force_pause)
{
    const uint16_t code[] = {0x0400, 0x6d00, 0x0480, 0x7d30, 0x6d20, 0x0400, 0x7d07, 0x57f0};
    run_port(code, sizeof code / sizeof code[0], 0x2000, 0x8020, 0, 0xffff, 0x100);
}

TEST(teak_timer_force_update)
{
    const uint16_t code[] = {0x0400, 0x6d00, 0x0480, 0x7d20, 0x6d30, 0x0400, 0x7d07, 0x57f0};
    run_port(code, sizeof code / sizeof code[0], 0x2000, 0x8030, 0, 0xffff, 0x200);
}

TEST(teak_timer_reserved_single_count)
{
    const uint16_t code[] = {0x0400, 0x6d00, 0x0480, 0x7d20, 0, 0x6d28, 0x0400, 0x7d07, 0x57f0};
    run_port(code, sizeof code / sizeof code[0], 0x61c, 0x8024, 5, 0xffff, 3);
}

TEST(teak_timer_divided_reload)
{
    const uint16_t code[] = {0x0400, 0x6d00, 0x0480, 0x7d20, 0, 0x6d28, 0x0400, 0x7d07, 0x57f0};
    run_port(code, sizeof code / sizeof code[0], 0x601, 0x8024, 5, 255, 4);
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

static void padded_upload(bool extra)
{
    ndst *t = boot();
    CHECK(t);
    rl_nds_dsi_set_ext(t->m, t->m->dsi.ext9, t->m->dsi.ext7 | 0x02000000);
    rl_nds_dsi_set_mbk(t->m, 6, RL_NDS_ARM9, 0);
    rl_nds_dsi_set_mbk(t->m, 7, RL_NDS_ARM9, 0x403000);
    rl_nds_dsi_set_mbk(t->m, 8, RL_NDS_ARM9, 0x803040);
    memset(t->m->nwram + 0x40000, 0xaa, 0x80000);
    for (unsigned i = 2; i <= 5; ++i)
        rl_nds_dsi_set_mbk(t->m, i, RL_NDS_ARM9, i & 1 ? 0x9c989490 : 0x8c888480);
    for (unsigned i = 0; i < 0x80000; i += 4) w9(t, 0x03000000 + i, 4, 0);
    CHECK_EQ(t->m->nwram[0x7ffff], 0);
    CHECK_EQ(t->m->nwram[0xbffff], 0);
    const uint32_t code[] = {0x6dc20480, 0x05037dc0, 0x04007dcc, 0x57f07d07};
    for (unsigned i = 0; i < 4; ++i) w9(t, 0x03000000 + 4 * i, 4, code[i]);
    if (extra) w9(t, 0x0303ffff, 1, 1);
    for (unsigned i = 2; i <= 5; ++i)
        rl_nds_dsi_set_mbk(t->m, i, RL_NDS_ARM9, i & 1 ? 0x9e9a9692 : 0x8e8a8682);
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, DSP + 32, 2, 0x3648);
    w9(t, DSP + 8, 2, 0x200);
    ndst_both(t, 2048);
    (void)r9(t, DSP + 12, 2);
    if (extra) {
        CHECK(rl_nds_stop_reason(t->m));
        CHECK(strstr(rl_nds_stop_reason(t->m), "no ahead-of-time Teak image"));
        return;
    }
    CHECK(!rl_nds_stop_reason(t->m));
    CHECK_EQ(r9(t, DSP + 36, 2), 0x3648);
    CHECK_EQ(t->m->nwram[0x8000e], 3);
}

TEST(teak_compiled_zero_then_copy) { padded_upload(false); }
TEST(teak_compiled_nonzero_padding) { padded_upload(true); }

static void mixed_upload(bool complete)
{
    ndst *t = boot();
    CHECK(t);
    w9(t, 0x04004004, 4, 0x10006);
    rl_nds_dsi_set_ext(t->m, t->m->dsi.ext9, t->m->dsi.ext7 | 0x02000000);
    rl_nds_dsi_set_mbk(t->m, 6, RL_NDS_ARM9, 0);
    rl_nds_dsi_set_mbk(t->m, 7, RL_NDS_ARM9, 0x80000);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x8000);
    w9(t, 0x03000000, 4, 0x6dc20480);
    w9(t, 0x03000004, 2, 0x7dc0);
    w9(t, 0x03000006, 1, 0x03);
    if (complete) w9(t, 0x03000007, 1, 0x05);
    else t->m->nwram[0x48007] = 5;
    CHECK_EQ(r9(t, 0x03000004, 4), 0x05037dc0);
    CHECK_EQ(t->m->nwram[0x48000], 0x80);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x8200);
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x82);
    w9(t, DSP + 8, 2, 0x5003);
    w9(t, DSP + 4, 2, 4);
    const uint16_t tail[] = {0x7dcc, 0x0400, 0x7d07, 0x57f0};
    for (unsigned i = 0; i < 4; ++i) w9(t, DSP, 2, tail[i]);
    ndst_both(t, 1024);
    CHECK_EQ(r9(t, DSP + 12, 2) & 258, 256);
    w9(t, DSP + 32, 2, 0x5147);
    w9(t, DSP + 8, 2, 0x200);
    ndst_both(t, 2048);
    if (!complete) {
        CHECK(rl_nds_stop_reason(t->m));
        CHECK(strstr(rl_nds_stop_reason(t->m), "no ahead-of-time Teak image"));
        CHECK(!t->m->dd.dsp.image);
        return;
    }
    CHECK(!rl_nds_stop_reason(t->m));
    CHECK_EQ(r9(t, DSP + 36, 2), 0x5147);
    CHECK_EQ(t->m->nwram[0x8000e], 3);
}

TEST(teak_compiled_mixed_upload) { mixed_upload(true); }
TEST(teak_compiled_stale_byte) { mixed_upload(false); }

static void mirrored_irq(unsigned base, bool enabled)
{
    ndst *t = boot();
    CHECK(t);
    upload(t);
    uint32_t bit = 1u << 24;
    w9(t, 0x04000208, 4, 1);
    w9(t, 0x04000210, 4, 0);
    w9(t, base + 20, 2, 3);
    CHECK_EQ(r9(t, DSP + 20, 2), 3);
    w9(t, base + 32, 2, 0x3a61);
    CHECK_EQ(r9(t, DSP + 32, 2), 0x3a61);
    w9(t, base + 8, 2, enabled ? 0x200 : 0);
    ndst_both(t, 2048);
    CHECK_EQ(r9(t, base + 12, 2) & 0x2600, 0x400);
    CHECK_EQ(r9(t, base + 28, 2), 3);
    CHECK_EQ(r9(t, 0x04000214, 4) & bit, enabled ? bit : 0);
    CHECK_EQ(r7(t, 0x04000214, 4) & bit, 0);
    CHECK(!rl_nds_irq_line(t->m, RL_NDS_ARM9));
    w9(t, 0x04000210, 4, bit);
    ndst_both(t, 2304);
    CHECK_EQ(rl_nds_irq_line(t->m, RL_NDS_ARM9), enabled);
    CHECK_EQ(r9(t, base + 36, 2), 0x3a61);
    CHECK_EQ(r9(t, DSP + 12, 2) & 0x400, 0);
    CHECK_EQ(r9(t, 0x04000214, 4) & bit, enabled ? bit : 0);
    w9(t, 0x04000214, 4, bit);
    CHECK(!rl_nds_irq_line(t->m, RL_NDS_ARM9));
    w9(t, base + 20, 2, 0);
    CHECK_EQ(r9(t, 0x04000214, 4) & bit, bit);
    w9(t, base + 24, 2, 3);
    CHECK_EQ(r9(t, DSP + 28, 2), 0);
    w9(t, 0x04000214, 4, bit);
    w9(t, base + 4, 2, 7);
    w9(t, base + 8, 2, 0x50);
    ndst_both(t, 2560);
    CHECK_EQ(r9(t, base, 2), 3);
    CHECK_EQ(r9(t, 0x04000214, 4) & bit, bit);
    CHECK(!rl_nds_stop_reason(t->m));
}

TEST(teak_compiled_mirror_first) { mirrored_irq(DSP + 0x40, false); }
TEST(teak_compiled_mirror_second) { mirrored_irq(DSP + 0x80, true); }
TEST(teak_compiled_mirror_third) { mirrored_irq(DSP + 0xc0, true); }

TEST(teak_compiled_wait_for_reply)
{
    ndst *t = boot();
    CHECK(t);
    upload(t);
    w9(t, DSP + 32, 2, 0x4789);
    w9(t, DSP + 8, 2, 0x200);
    ndst_both(t, 2048);
    CHECK(r9(t, 0x04000214, 4) & (1u << 24));
    CHECK_EQ(r9(t, DSP + 12, 2) & 0x2000, 0);
    CHECK_EQ(t->m->dd.dsp.cpu.apbp.to_host.data[0], 0x4789);
    unsigned polls = 0;
    while (polls < 64 && !(r9(t, DSP + 12, 2) & 0x400)) {
        ++polls;
        ndst_both(t, 2048 + polls * 16);
    }
    CHECK(!rl_nds_stop_reason(t->m));
    CHECK_EQ(polls, 0);
    CHECK_EQ(r9(t, DSP + 36, 2), 0x4789);
    CHECK_EQ(r9(t, DSP + 12, 2) & 0x400, 0);
}

TEST(teak_compiled_bidirectional_semaphores)
{
    ndst *t = boot();
    CHECK(t);
    upload(t);
    w9(t, DSP + 16, 2, 0x12ab);
    w9(t, DSP + 17, 1, 0x40);
    CHECK_EQ(r9(t, DSP + 16, 2), 0x40ab);
    tx_reg(t, 0x80cc, 0x8000);
    ndst_both(t, 1152);
    CHECK_EQ(r9(t, DSP + 28, 2), 0x8000);
    w9(t, DSP + 32, 2, 0x4e17);
    w9(t, DSP + 8, 2, 0);
    ndst_both(t, 2048);
    CHECK_EQ(r9(t, DSP + 36, 2), 0x4e17);
    CHECK_EQ(r9(t, DSP + 28, 2), 3);
    w9(t, DSP + 24, 2, 1);
    CHECK_EQ(r9(t, DSP + 28, 2), 2);
    CHECK_EQ(r9(t, DSP + 16, 2), 0x40ab);
    w9(t, DSP + 24, 2, 2);
    CHECK_EQ(r9(t, DSP + 28, 2), 0);
    CHECK_EQ(r9(t, DSP + 12, 2) & 512, 0);
    w9(t, DSP + 16, 2, 0);
    CHECK_EQ(r9(t, DSP + 16, 2), 0);
    CHECK(!rl_nds_stop_reason(t->m));
}

TEST(teak_compiled_disconnected_data_slot)
{
    ndst *t = boot();
    CHECK(t);
    upload(t);
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x80);
    w9(t, DSP + 32, 2, 0x401a);
    w9(t, DSP + 8, 2, 0);
    ndst_both(t, 2048);
    CHECK_EQ(r9(t, DSP + 36, 2), 0x401a);
    CHECK_EQ(t->m->nwram[0x8000e], 0);
    CHECK(!rl_nds_stop_reason(t->m));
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
    CHECK_EQ(r9(t, DSP + 12, 2) & 0xfc00, 0x400);
    CHECK_EQ(r9(t, DSP + 36, 2), 0x4d42);
    CHECK(r9(t, 0x04000214, 4) & (1u << 24));
    CHECK_EQ(t->m->nwram[0x8000e], 3);
    CHECK_EQ(t->m->nwram[0x8000f], 0);
    CHECK_EQ(r9(t, DSP + 28, 2), 3);
    CHECK_EQ(r9(t, DSP + 12, 2) & 0xfc00, 0);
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

static const int16_t source[] = {32767, -32768, 400, -800, 280, -136, 18, -48, 3, -3, -4, 4, 62, 82, -512, 1024};

static void start_audio(ndst *t)
{
    CHECK(t);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x82);
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    w7(t, 0x04004700, 2, 0x8000);
    CHECK_EQ(r7(t, 0x04004700, 2), 0x8000);
    w9(t, DSP + 8, 2, 3);
    w9(t, DSP + 4, 2, 0);
    for (unsigned i = 0; i < 16; ++i) w9(t, DSP, 2, (uint16_t)source[i]);
    ndst_both(t, 128);
    w9(t, DSP + 8, 2, 0x5003);
    w9(t, DSP + 4, 2, 0);
    for (unsigned i = 0; i < 16; ++i) {
        w9(t, DSP, 2, 0x0400);
        w9(t, DSP, 2, 0x6d00 + i);
        w9(t, DSP, 2, 0x0482);
        w9(t, DSP, 2, 0x7dc6);
        ndst_both(t, 160 + i * 32);
    }
    w9(t, DSP, 2, 0x57f0);
    tx_reg(t, 0x82a0, 0x010f);
    tx_reg(t, 0x82a2, 0x1004);
    tx_reg(t, 0x82be, 0x8000);
    ndst_both(t, 768);
    w9(t, DSP + 8, 2, 0);
    ndst_both(t, 1536);
    (void)r9(t, DSP + 12, 2);
    CHECK(!rl_nds_stop_reason(t->m));
    rl_teak_cpu *cpu = &t->m->dd.dsp.cpu;
    CHECK_EQ(rl_teak_data_read(cpu, 0x82c2), 8);
}

TEST(teak_audio_reset_after_playback)
{
    ndst *t = boot();
    start_audio(t);
    int16_t pcm[2];
    ndst_both(t, RL_NDS_AUDIO_TICKS);
    (void)r7(t, 0x04000500, 4);
    CHECK_EQ(rl_nds_audio_take(t->m, pcm, 1), 1);
    CHECK_EQ(pcm[0], 32767);
    CHECK_EQ(pcm[1], -32768);
    w9(t, DSP + 8, 2, 1);
    tx_reg(t, 0x82a2, 0x1004);
    tx_reg(t, 0x82be, 0x8000);
    tx_reg(t, 0x82c6, 42);
    tx_reg(t, 0x82c6, 43);
    for (unsigned i = 2; i <= 6; ++i) {
        ndst_both(t, i * RL_NDS_AUDIO_TICKS);
        (void)r7(t, 0x04000500, 4);
        CHECK_EQ(rl_nds_audio_take(t->m, pcm, 1), 1);
        CHECK_EQ(pcm[0], 0);
        CHECK_EQ(pcm[1], 0);
        CHECK_EQ(t->m->dd.dsp.cpu.btdmp[0].count, 2);
        CHECK(!rl_nds_stop_reason(t->m));
    }
}

TEST(teak_audio_external_fast_clock)
{
    ndst *t = boot();
    start_audio(t);
    w7(t, 0x04004700, 2, 0);
    w7(t, 0x04004700, 2, 0xa000);
    w7(t, 0x04004700, 2, 0x8000);
    CHECK_EQ(r7(t, 0x04004700, 2), 0xa000);
    static const int16_t expected[][2] = {{0, 0}, {32767, -32768}, {280, -136}, {18, -48}, {-4, 4}, {62, 82}, {0, 0}};
    for (unsigned i = 0; i < 7; ++i) {
        int16_t pcm[2];
        ndst_both(t, (i + 1) * RL_NDS_AUDIO_TICKS);
        (void)r7(t, 0x04000500, 4);
        CHECK(!rl_nds_stop_reason(t->m));
        CHECK_EQ(rl_nds_audio_take(t->m, pcm, 1), 1);
        CHECK_EQ(pcm[0], expected[i][0]);
        CHECK_EQ(pcm[1], expected[i][1]);
        if (i == 5) {
            CHECK_EQ(t->m->dd.dsp.cpu.icu.request & 0x800, 0);
            ndst_both(t, 12798);
            (void)r9(t, DSP + 12, 2);
            CHECK_EQ(t->m->dd.dsp.cpu.btdmp[0].count, 2);
            ndst_both(t, 12800);
            (void)r9(t, DSP + 12, 2);
            CHECK_EQ(t->m->dd.dsp.cpu.btdmp[0].count, 0);
            CHECK_EQ(t->m->dd.dsp.cpu.icu.request & 0x800, 0x800);
        }
    }
}

TEST(teak_audio_nitro_and_dsp)
{
    ndst *t = boot();
    start_audio(t);
    for (unsigned i = 0; i < 8; ++i) w9(t, 0x02000000 + 2 * i, 2, 0x4000);
    w7(t, 0x04000500, 4, 0x807f);
    w7(t, 0x04000404, 4, 0x02000000);
    w7(t, 0x04000408, 4, 0xfe00);
    w7(t, 0x0400040c, 4, 4);
    w7(t, 0x04000400, 4, 0xa800007f);
    w7(t, 0x04004700, 2, 0x8002);
    ndst_both(t, 8 * RL_NDS_AUDIO_TICKS);
    (void)r7(t, 0x04000500, 4);
    int16_t pcm[16];
    CHECK_EQ(rl_nds_audio_take(t->m, pcm, 8), 8);
    CHECK_EQ(pcm[14], 3712);
    CHECK_EQ(pcm[15], 768);
    CHECK(!rl_nds_stop_reason(t->m));
}

TEST(teak_lifted_fifo_reaches_dsi_pcm)
{
    ndst *t = boot();
    start_audio(t);
    rl_teak_cpu *cpu = &t->m->dd.dsp.cpu;
    for (unsigned i = 0; i < 9; ++i) {
        if (i == 1) w7(t, 0x04004700, 2, 0x8004);
        if (i == 2) w7(t, 0x04004700, 2, 0x8008);
        if (i == 3) w7(t, 0x04004700, 2, 0x8000);
        ndst_both(t, (i + 1) * RL_NDS_AUDIO_TICKS);
        (void)r7(t, 0x04000500, 4);
        int16_t pcm[2];
        CHECK_EQ(rl_nds_audio_take(t->m, pcm, 1), 1);
        CHECK_EQ(pcm[0], i == 8 || i == 2 ? 0 : i == 1 ? 200 : source[i * 2]);
        CHECK_EQ(pcm[1], i == 8 || i == 2 ? 0 : i == 1 ? -400 : source[i * 2 + 1]);
        CHECK_EQ(cpu->icu.request & 0x800, i == 7 ? 0x800 : 0);
        if (i == 7) rl_teak_data_write(cpu, 0x8202, 0x800);
    }
    CHECK_EQ(rl_teak_data_read(cpu, 0x82c2), 16);
    CHECK(!rl_nds_stop_reason(t->m));
}

#endif
#endif
