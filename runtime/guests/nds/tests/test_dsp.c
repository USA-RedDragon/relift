/** @file test_dsp.c
 * @brief DSP host port transfers without executing any firmware.
 */
#include "ndst.h"
#include "nds_int.h"

#define P 0x04004300u

static ndst *ports(void)
{
    ndst *t = ndst_new();
    rl_nds_set_dsi(t->m, true);
    return t;
}

static void reply_irq(unsigned slot)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    for (unsigned i = 0; i < 3; ++i) {
        w9(t, P + 8, 2, 0x1001 | (0x200u << i));
        w9(t, P + 4, 2, 0x80c0 + 4 * slot);
        w9(t, P, 2, 0x7210 + i);
        ndst_both(t, (i + 1) * 128);
        CHECK_EQ(r9(t, P + 36 + 8 * slot, 2), 0x7210 + i);
        CHECK_EQ(r9(t, 0x04000214, 4) & (1u << 24), i == slot ? 1u << 24 : 0);
        w9(t, 0x04000214, 4, 1u << 24);
    }
    CHECK(!rl_nds_stop_reason(t->m));
}

TEST(dsi_dsp_irq_reply1) { reply_irq(1); }
TEST(dsi_dsp_irq_reply2) { reply_irq(2); }

static void semaphore_irq(bool masked)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 8, 2, 0x1001);
    w9(t, P + 4, 2, 0x80cc);
    w9(t, P + 20, 2, masked ? 0xa10 : 0);
    w9(t, P, 2, 0xa10);
    ndst_both(t, 128);
    CHECK_EQ(r9(t, P + 28, 2), 0xa10);
    CHECK_EQ(r9(t, 0x04000214, 4) & (1u << 24), masked ? 0 : 1u << 24);
    CHECK(!rl_nds_stop_reason(t->m));
}

TEST(dsi_dsp_irq_semaphore_masked) { semaphore_irq(true); }
TEST(dsi_dsp_irq_semaphore_unmasked) { semaphore_irq(false); }

static void fifo_irq(unsigned enable)
{
    ndst *t = ports();
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    for (unsigned i = 0; i < 2; ++i) {
        unsigned cfg = i ? enable : 0;
        uint64_t when = i * 512;
        w9(t, P + 8, 2, 3 | cfg);
        w9(t, P + 4, 2, 0);
        for (unsigned n = 0; n < 15; ++n) w9(t, P, 2, 0xab00 + n);
        CHECK_EQ(r9(t, 0x04000214, 4) & (1u << 24), 0);
        w9(t, P, 2, 0xab0f);
        CHECK_EQ(r9(t, P + 12, 2) & 128, 128);
        CHECK_EQ(r9(t, 0x04000214, 4) & (1u << 24), cfg == 128 ? 1u << 24 : 0);
        w9(t, 0x04000214, 4, 1u << 24);
        ndst_both(t, when + 128);
        CHECK_EQ(r9(t, P + 12, 2) & 256, 256);
        CHECK_EQ(r9(t, 0x04000214, 4) & (1u << 24), cfg == 256 ? 1u << 24 : 0);
        w9(t, 0x04000214, 4, 1u << 24);
        w9(t, P + 4, 2, 0);
        w9(t, P + 8, 2, 0x1b | cfg);
        ndst_both(t, when + 256);
        CHECK_EQ(r9(t, P + 12, 2) & 32, 32);
        CHECK_EQ(r9(t, 0x04000214, 4) & (1u << 24), cfg == 32 ? 1u << 24 : 0);
        for (unsigned n = 0; n < 16; ++n) CHECK_EQ(r9(t, P, 2), 0xab00 + n);
        w9(t, 0x04000214, 4, 1u << 24);
        ndst_both(t, when + 512);
    }
    CHECK(!rl_nds_stop_reason(t->m));
}

TEST(dsi_dsp_irq_tx_full) { fifo_irq(128); }
TEST(dsi_dsp_irq_tx_empty) { fifo_irq(256); }
TEST(dsi_dsp_irq_rx_full) { fifo_irq(32); }

TEST(dsi_dsp_mirrors_commands_and_gates_registers)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 8, 2, 1);
    w9(t, P + 0x10, 2, 0x1801);
    w9(t, P + 0x14, 2, 0x8050);
    CHECK_EQ(r9(t, P + 0x50, 2), 0x1801);
    CHECK_EQ(r9(t, P + 0x54, 2), 0x8050);
    for (unsigned i = 0; i < 3; i++) {
        w9(t, P + 0x20 + 8 * i, 2, 0x120 + i);
        CHECK_EQ(r9(t, P + 0x60 + 8 * i, 2), 0x120 + i);
        CHECK_EQ(r9(t, P + 0x24 + 8 * i, 2), 0);
    }
    w9(t, 0x04004004, 4, 0x10004);
    CHECK_EQ(r9(t, P + 0x10, 2), 0);
    w9(t, 0x04004004, 4, 6);
    w9(t, 0x04004004, 4, 0x10006);
    CHECK_EQ(r9(t, P + 0x10, 2), 0);
}

TEST(dsi_dsp_apbp_reply_and_masked_semaphore)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    CHECK_EQ(r9(t, P + 12, 2) & 0x1c00, 0);
    w9(t, P + 8, 2, 0x1E01);
    w9(t, P + 0x14, 2, 2);
    w9(t, P + 4, 2, 0x80CC);
    w9(t, P, 2, 2);
    ndst_both(t, 1024);
    CHECK_EQ(r9(t, P + 0x1C, 2), 2);
    CHECK_EQ(r9(t, P + 12, 2) & 512, 0);
    w9(t, P + 0x14, 2, 0);
    CHECK(r9(t, P + 12, 2) & 512);
    CHECK(r9(t, 0x04000214, 4) & (1u << 24));
    w9(t, P + 0x18, 2, 2);
    CHECK_EQ(r9(t, P + 0x1C, 2), 0);
    w9(t, 0x04000214, 4, 1u << 24);
    for (unsigned i = 0; i < 3; i++) {
        w9(t, P + 4, 2, 0x80C0 + 4 * i);
        w9(t, P, 2, 0x1200 + i);
    }
    ndst_both(t, 2048);
    CHECK(r9(t, 0x04000214, 4) & (1u << 24));
    for (unsigned i = 0; i < 3; i++) {
        CHECK_EQ(r9(t, P + 12, 2) & 0x1c00, (0x1c00u << i) & 0x1c00);
        CHECK_EQ(r9(t, P + 0x24 + i * 8, 2), 0x1200 + i);
    }
    CHECK_EQ(r9(t, P + 12, 2) & 0x1c00, 0);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x83);
    w9(t, P + 8, 2, 0x5001);
    w9(t, P + 4, 2, 3);
    w9(t, P, 2, 0xBCDE);
    ndst_both(t, 3072);
    (void)r9(t, P + 12, 2);
    CHECK_EQ(t->m->nwram[0x40006], 0xDE);
    CHECK_EQ(t->m->nwram[0x40007], 0xBC);
}

TEST(dsi_dsp_host_data_fifo_uses_mapped_words_and_signals_arm9)
{
    ndst *t = ports();
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 8, 2, 3);
    w9(t, P + 4, 2, 7);
    for (unsigned n = 0; n < 16; n++)
        w9(t, P, 2, 0xAB00 + n);
    ndst_both(t, 1024);
    (void)r9(t, P + 12, 2);
    CHECK_EQ(t->m->nwram[0x8000F], 0xAB);
    CHECK_EQ(t->m->nwram[0x8002C], 15);
    w9(t, P + 4, 2, 7);
    w9(t, P + 8, 2, 0x3B);
    ndst_both(t, 2048);
    CHECK_EQ(r9(t, P + 12, 2) & 0x60, 0x60);
    CHECK(r9(t, 0x04000214, 4) & (1u << 24));
    for (unsigned n = 0; n < 16; n++)
        CHECK_EQ(r9(t, P, 2), 0xAB00 + n);
    CHECK_EQ(r9(t, P + 12, 2) & 0x60, 0);
}

TEST(dsi_dsp_extended_hpi_reads_and_writes_both_timer_register_banks)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 8, 2, 0x1001);
    w9(t, P + 4, 2, 0x8024);
    w9(t, P, 2, 0x2602);
    w9(t, P + 4, 2, 0x8034);
    w9(t, P, 2, 0x3517);
    ndst_both(t, 1024);
    w9(t, P + 4, 2, 0x8024);
    w9(t, P + 8, 2, 0x1011);
    ndst_both(t, 2048);
    CHECK_EQ(r9(t, P, 2), 0x2602);
    w9(t, P + 4, 2, 0x8034);
    w9(t, P + 8, 2, 0x1011);
    ndst_both(t, 3072);
    CHECK_EQ(r9(t, P, 2), 0x3517);
    CHECK(!rl_nds_stop_reason(t->m));
}

static uint16_t hpi_read(ndst *t, unsigned addr, unsigned tick)
{
    w9(t, P + 4, 2, addr);
    w9(t, P + 8, 2, 0x1011);
    ndst_both(t, tick);
    return (uint16_t)r9(t, P, 2);
}

static void hpi_write(ndst *t, unsigned addr, unsigned value)
{
    w9(t, P + 8, 2, 0x1001);
    w9(t, P + 4, 2, addr);
    w9(t, P, 2, value);
}

TEST(dsi_dsp_reset_hpi_sees_live_command_and_reply)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 32, 2, 0xabcd);
    hpi_write(t, 0x80c4, 0x4567);
    CHECK_EQ(hpi_read(t, 0x80d6, 1024), 0x140);
    CHECK_EQ(hpi_read(t, 0x80d8, 2048), 0x2901);
    CHECK_EQ(hpi_read(t, 0x80c2, 3072), 0xabcd);
    CHECK_EQ(r9(t, P + 44, 2), 0x4567);
    CHECK_EQ(hpi_read(t, 0x80d8, 4096), 0x101);
    CHECK(!rl_nds_stop_reason(t->m));
}

TEST(dsi_dsp_semaphore_overwrite_and_ack)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 16, 2, 0xf);
    hpi_write(t, 0x80cc, 0xf0);
    hpi_write(t, 0x80cc, 0x5);
    CHECK_EQ(hpi_read(t, 0x80cc, 1024), 5);
    CHECK_EQ(r9(t, P + 28, 2), 5);
    hpi_write(t, 0x80d0, 3);
    CHECK_EQ(hpi_read(t, 0x80d2, 2048), 12);
    CHECK_EQ(r9(t, P + 28, 2), 5);
    w9(t, P + 24, 2, 4);
    CHECK_EQ(hpi_read(t, 0x80cc, 3072), 1);
    CHECK_EQ(hpi_read(t, 0x80d2, 4096), 12);
    w9(t, P + 16, 2, 0);
    CHECK_EQ(hpi_read(t, 0x80d6, 5120) & 512, 0);
    CHECK(!rl_nds_stop_reason(t->m));
}

TEST(dsi_dsp_clear_is_not_a_second_signal)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 16, 2, 3);
    CHECK_EQ(hpi_read(t, 0x80d6, 1024), 0x200);
    CHECK_EQ(hpi_read(t, 0x8200, 2048), 0x4000);
    hpi_write(t, 0x8202, 0x4000);
    hpi_write(t, 0x80d0, 1);
    CHECK_EQ(hpi_read(t, 0x8200, 3072), 0);
    CHECK_EQ(r9(t, P + 16, 2), 2);
    hpi_write(t, 0x80d0, 2);
    CHECK_EQ(hpi_read(t, 0x80d6, 4096), 0);
    CHECK_EQ(r9(t, P + 16, 2), 0);
    CHECK(!rl_nds_stop_reason(t->m));
}

TEST(dsi_dsp_fifo_uses_independent_channel_zero_address_halves)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x9282);
    t->m->nwram[0x80000] = 0x77;
    hpi_write(t, 0x81c6, 1);
    w9(t, P + 4, 2, 0);
    w9(t, P + 8, 2, 1);
    w9(t, P, 2, 0x9876);
    ndst_both(t, 1024);
    w9(t, P + 8, 2, 17);
    ndst_both(t, 2048);
    CHECK_EQ(r9(t, P, 2), 0x77);
    hpi_write(t, 0x81c2, 1);
    w9(t, P + 4, 2, 0);
    w9(t, P + 8, 2, 17);
    ndst_both(t, 3072);
    CHECK_EQ(r9(t, P, 2), 0x9876);
    CHECK_EQ(t->m->nwram[0x88000], 0x76);
    CHECK(!rl_nds_stop_reason(t->m));
}

static void dsp_slots(bool program)
{
    ndst *t = ports();
    unsigned cfg = program ? 0x5001 : 1;
    unsigned bank = program ? 2 : 4;
    unsigned offset = program ? 0x40000 : 0x80000;
    w9(t, 0x04004004, 4, 0x10006);
    rl_nds_dsi_set_mbk(t->m, bank, RL_NDS_ARM9, 0x8c888480);
    rl_nds_dsi_set_mbk(t->m, bank + 1, RL_NDS_ARM9, 0x9c989490);
    for (unsigned phase = 0; phase < 2; ++phase) {
        if (phase) {
            rl_nds_dsi_set_mbk(t->m, bank, RL_NDS_ARM9, 0x92979a9f);
            rl_nds_dsi_set_mbk(t->m, bank + 1, RL_NDS_ARM9, 0x82878a8f);
        }
        for (unsigned i = 0; i < 8; ++i) {
            unsigned now = (phase * 8 + i) * 512;
            unsigned addr = i * 0x4000 + 0x3fff;
            hpi_write(t, 0x81c6, addr >> 16);
            hpi_write(t, 0x81c2, addr >> 16);
            w9(t, P + 8, 2, cfg);
            w9(t, P + 4, 2, addr & 0xffff);
            w9(t, P, 2, 0x6370 + i);
            ndst_both(t, now + 128);
            CHECK_EQ(r9(t, P + 12, 2) & 258, 256);
            w9(t, P + 8, 2, cfg | 16);
            ndst_both(t, now + 512);
            CHECK_EQ(r9(t, P, 2), phase ? 0x6370 + i : 0);
            CHECK(!rl_nds_stop_reason(t->m));
            unsigned end = offset + (7 - i) * 0x8000 + 0x7ffe;
            CHECK_EQ(t->m->nwram[end], phase ? 0x70 + i : 0);
            CHECK_EQ(t->m->nwram[end + 1], phase ? 0x63 : 0);
        }
    }
}

TEST(dsi_dsp_wram_b_slots) { dsp_slots(true); }
TEST(dsi_dsp_wram_c_slots) { dsp_slots(false); }

TEST(dsi_dsp_binds_only_the_current_upload)
{
    static const rl_teak_image images[2] = {0};
    static const rl_teak_word words[] = {{0, 0}, {1, 0}};
    static const rl_teak_upload choices[] = {{images, words, 1, NULL, "FAT[3]"}, {images + 1, words, 2, NULL, "ARM9+0x48"}, {0}};
    ndst *t = ports();
    t->m->teak_images = choices;
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    for (unsigned k = 0; k < 2; ++k) {
        w9(t, P + 8, 2, 0x5003);
        w9(t, P + 4, 2, 0);
        w9(t, P, 2, 0);
        if (!k) w9(t, P, 2, 0);
        ndst_both(t, (k + 1) * 1024);
        w9(t, P + 8, 2, 0);
        (void)r9(t, P + 12, 2);
        CHECK(!rl_nds_stop_reason(t->m));
        CHECK(t->m->dd.dsp.image == images + (1 - k));
        w9(t, P + 8, 2, 1);
    }
}

TEST(dsi_dsp_btdmp_controls_do_not_run_in_reset)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    rl_teak_cpu *cpu = &t->m->dd.dsp.cpu;
    rl_teak_data_write(cpu, 0x82be, 1);
    CHECK_EQ(rl_teak_data_read(cpu, 0x82be), 0);
    rl_teak_data_write(cpu, 0x82c6, 123);
    rl_teak_data_write(cpu, 0x82ca, 0);
    CHECK_EQ(rl_teak_data_read(cpu, 0x82c2), 0);
    rl_teak_data_write(cpu, 0x82ca, 4);
    CHECK_EQ(rl_teak_data_read(cpu, 0x82c2), 16);
    w7(t, 0x04004700, 2, 0xa000);
    rl_teak_data_write(cpu, 0x82a2, 0x1004);
    rl_teak_data_write(cpu, 0x82be, 0x8000);
    rl_teak_data_write(cpu, 0x82c6, 42);
    rl_teak_data_write(cpu, 0x82c6, 43);
    ndst_both(t, RL_NDS_AUDIO_TICKS);
    (void)r7(t, 0x04000500, 4);
    CHECK(!rl_nds_stop_reason(t->m));
    CHECK_EQ(cpu->btdmp[0].count, 2);
}
static void mapped_upload(bool full)
{
    static const rl_teak_image images[2] = {0};
    static const rl_teak_word words[] = {{0, 0x1234}, {1, 0x5678}};
    static const rl_teak_upload choices[] = {{images, words, 1, NULL, "FAT[3]"}, {images + 1, words, 2, NULL, "ARM9+0x48"}, {0}};
    ndst *t = ports();
    t->m->teak_images = choices;
    rl_nds_dsi_set_mbk(t->m, 7, RL_NDS_ARM9, 0x80000);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x80);
    w9(t, 0x03000000, 4, full ? 0x56781234 : 0xdead1234);
    CHECK_EQ(t->m->nwram[0x40001], 0x12);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 8, 2, 0);
    (void)r9(t, P + 12, 2);
    if (full) {
        CHECK(!rl_nds_stop_reason(t->m));
        CHECK(t->m->dd.dsp.image == images + 1);
    } else {
        CHECK(rl_nds_stop_reason(t->m));
        CHECK(!t->m->dd.dsp.image);
    }
}

TEST(dsi_dsp_mapped_full_before_release) { mapped_upload(true); }
TEST(dsi_dsp_mapped_false_prefix) { mapped_upload(false); }

TEST(dsi_dsp_zero_tail_is_ambiguous)
{
    static const rl_teak_image images[2] = {0};
    static const rl_teak_word words[] = {{0, 0x1234}, {1, 0}};
    static const rl_teak_upload choices[] = {{images, words, 1, NULL, "FAT[3]"}, {images + 1, words, 2, NULL, "ARM9+0x48"}, {0}};
    ndst *t = ports();
    t->m->teak_images = choices;
    rl_nds_dsi_set_mbk(t->m, 7, RL_NDS_ARM9, 0x80000);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x80);
    for (unsigned i = 0; i < 0x8000; i += 4) w9(t, 0x03000000 + i, 4, 0);
    w9(t, 0x03000000, 2, 0x1234);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 8, 2, 0);
    (void)r9(t, P + 12, 2);
    CHECK(rl_nds_stop_reason(t->m));
    CHECK(strstr(rl_nds_stop_reason(t->m), "teak.image.ambiguous"));
    CHECK(strstr(rl_nds_stop_reason(t->m), "FAT[3] (words=1)"));
    CHECK(strstr(rl_nds_stop_reason(t->m), "ARM9+0x48 (words=2)"));
    CHECK(!t->m->dd.dsp.image);
}

TEST(dsi_dsp_zero_fill_is_not_a_program)
{
    static const rl_teak_word words[] = {{0, 0}};
    static const rl_teak_upload choices[] = {{NULL, words, 1, "unselected zero candidate", "ARM9+0x70"}, {0}};
    ndst *t = ports();
    t->m->teak_images = choices;
    rl_nds_dsi_set_mbk(t->m, 7, RL_NDS_ARM9, 0x80000);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x80);
    for (unsigned i = 0; i < 0x8000; i += 4) w9(t, 0x03000000 + i, 4, 0);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 8, 2, 0);
    (void)r9(t, P + 12, 2);
    CHECK(rl_nds_stop_reason(t->m));
    CHECK(strstr(rl_nds_stop_reason(t->m), "no ahead-of-time Teak image"));
}

TEST(dsi_dsp_short_fifo_replaces_nonzero_tail)
{
    static const rl_teak_image images[2] = {0};
    static const rl_teak_word words[] = {{0, 0x1234}, {1, 0x5678}};
    static const rl_teak_upload choices[] = {{images, words, 1, NULL, "FAT[3]"}, {images + 1, words, 2, NULL, "ARM9+0x48"}, {0}};
    ndst *t = ports();
    t->m->teak_images = choices;
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    for (unsigned k = 0; k < 2; ++k) {
        w9(t, P + 8, 2, 0x5003);
        w9(t, P + 4, 2, 0);
        w9(t, P, 2, 0x1234);
        if (!k) w9(t, P, 2, 0x5678);
        ndst_both(t, (k + 1) * 1024);
        w9(t, P + 8, 2, 0);
        (void)r9(t, P + 12, 2);
        CHECK_EQ(t->m->nwram[0x40002], 0x78);
        CHECK(!rl_nds_stop_reason(t->m));
        CHECK(t->m->dd.dsp.image == images + (1 - k));
        w9(t, P + 8, 2, 1);
    }
}
