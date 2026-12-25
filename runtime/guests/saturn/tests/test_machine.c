/**
 * @file test_machine.c
 * @brief The Saturn machine without CPU threads: the memory map with its
 * cache-through mirror and width rules, SMPC commands with their timing,
 * INTBACK's status and pad reports, the RTC, SCU masking and DMA, timers 0
 * and 1, the VDP2 frame timing and TVSTAT, and SINIT/MINIT.
 */
#include "satt.h"

#define LINE (RL_SATURN_DOTS_320 * RL_SATURN_CLOCKS_PER_DOT)
#define HDISP (320u * RL_SATURN_CLOCKS_PER_DOT)

static uint16_t pad_state[2];

static uint16_t pads(void *o, unsigned port)
{
    (void)o;
    return pad_state[port & 1u];
}

static const rl_saturn_config fixed = {.rtc_epoch = 820454400, .pad = pads};

static uint64_t us(uint64_t n) { return (n * RL_SATURN_HZ_NTSC_320 + 999999u) / 1000000u; }

TEST(saturn_work_ram_and_its_cache_through_mirror)
{
    satt *t = satt_new(NULL, false, NULL, 0);
    CHECK(t != NULL);
    satt_w(t, 0x06001000u, 4, 0x11223344u);
    CHECK_EQ(satt_r(t, 0x26001000u, 4), 0x11223344u);
    CHECK_EQ(satt_r(t, 0x06001001u, 1), 0x22u);
    CHECK_EQ(satt_r(t, 0x06001002u, 2), 0x3344u);
    CHECK_EQ(satt_r(t, 0x06101000u, 4), 0x11223344u);
    satt_w(t, 0x20200010u, 2, 0xBEEFu);
    CHECK_EQ(satt_r(t, 0x00200010u, 2), 0xBEEFu);
    CHECK_EQ(rl_saturn_region(t->m, RL_SATURN_WRAM_L)[0x10], 0xBEu);
    CHECK_EQ(satt_r(t, 0x00000000u, 4), 0);
    CHECK_EQ(satt_r(t, 0x20000100u, 2), 0);
    satt_free(t);
}

TEST(saturn_backup_ram_answers_odd_bytes)
{
    satt *t = satt_new(NULL, false, NULL, 0);
    satt_w(t, 0x00180000u, 4, 0x11223344u);
    CHECK_EQ(satt_r(t, 0x00180000u, 4), 0xFF22FF44u);
    CHECK_EQ(rl_saturn_region(t->m, RL_SATURN_BACKUP)[0], 0x22u);
    CHECK_EQ(rl_saturn_region(t->m, RL_SATURN_BACKUP)[1], 0x44u);
    CHECK_EQ(satt_r(t, 0x20180003u, 1), 0x44u);
    satt_free(t);
}

TEST(saturn_video_memories_and_their_width_rules)
{
    satt *t = satt_new(NULL, false, NULL, 0);
    satt_w(t, 0x25E00000u, 4, 0xCAFEF00Du);
    CHECK_EQ(satt_r(t, 0x05E80000u, 4), 0xCAFEF00Du);
    satt_w(t, 0x25F00002u, 2, 0x7FFFu);
    CHECK_EQ(satt_r(t, 0x25F00002u, 2), 0x7FFFu);
    uint64_t drops = t->m->width_drops;
    satt_w(t, 0x25F00002u, 1, 0x12u);
    CHECK_EQ(satt_r(t, 0x25F00002u, 2), 0x7FFFu);
    CHECK_EQ(t->m->width_drops, drops + 1u);
    satt_w(t, 0x25C00000u, 2, 0x1234u);
    CHECK_EQ(satt_r(t, 0x05C00000u, 2), 0x1234u);
    satt_w(t, 0x25C80000u, 2, 0x8000u);
    CHECK_EQ(satt_r(t, 0x05C80000u, 2), 0x8000u);
    satt_w(t, 0x25A00000u, 4, 0xDEADBEEFu);
    CHECK_EQ(satt_r(t, 0x25A80000u, 4), 0xDEADBEEFu);
    satt_w(t, 0x25D00000u, 2, 0x0008u);
    CHECK_EQ(satt_r(t, 0x25D00000u, 2), 0x0008u);
    satt_w(t, 0x25D00000u, 1, 0xFFu);
    CHECK_EQ(satt_r(t, 0x25D00000u, 2), 0x0008u);
    satt_w(t, 0x25F80010u, 2, 0x0101u);
    CHECK_EQ(satt_r(t, 0x05F80010u, 2), 0x0101u);
    satt_w(t, 0x25F80010u, 1, 0xFFu);
    CHECK_EQ(satt_r(t, 0x25F80010u, 2), 0x0101u);
    satt_w(t, 0x25B00400u, 2, 0x0207u);
    CHECK_EQ(satt_r(t, 0x25B00400u, 2), 0x0207u);
    CHECK_EQ(satt_r(t, 0x25FE00C8u, 4), 4u);
    CHECK_EQ(satt_r(t, 0x25890008u, 2), 0);
    CHECK_EQ(satt_r(t, 0x22000000u, 2), 0xFFFFu);
    satt_free(t);
}

TEST(saturn_smpc_type_b_command_completes_after_its_time)
{
    satt *t = satt_new(&fixed, false, NULL, 0);
    satt_to(t, 1000);
    satt_cmd(t, 0x19);
    CHECK_EQ(satt_smpc(t, 49), 1);
    satt_to(t, 1000 + us(30) - 1u);
    CHECK_EQ(satt_smpc(t, 49), 1);
    satt_to(t, 1000 + us(30));
    CHECK_EQ(satt_smpc(t, 49), 0);
    CHECK_EQ(satt_smpc(t, 16 + 31), 0x19);
    CHECK(!t->m->smpc.resd);
    satt_cmd(t, 0x06);
    satt_to(t, satt_now(t) + us(30));
    CHECK(t->m->smpc.sound_on);
    CHECK(!rl_saturn_slave_on(t->m));
    satt_cmd(t, 0x02);
    satt_to(t, satt_now(t) + us(30));
    CHECK(rl_saturn_slave_on(t->m));
    satt_cmd(t, 0x03);
    satt_to(t, satt_now(t) + us(30));
    CHECK(!rl_saturn_slave_on(t->m));
    CHECK(rl_saturn_cpu(t->m, RL_SATURN_SOUND) == NULL);
    satt_free(t);
}

TEST(saturn_smpc_intback_status_then_pads_after_continue)
{
    pad_state[0] = RL_SATURN_PAD_A | RL_SATURN_PAD_START;
    pad_state[1] = RL_SATURN_PAD_LEFT | RL_SATURN_PAD_L;
    satt *t = satt_new(&fixed, false, NULL, 0);
    satt_w(t, 0x25FE00A0u, 4, 0xBF7Fu);
    satt_smpc_w(t, 0, 0x01);
    satt_smpc_w(t, 1, 0x08);
    satt_smpc_w(t, 2, 0xF0);
    uint64_t at = satt_now(t);
    satt_cmd(t, 0x10);
    satt_to(t, at + us(300) - 1u);
    CHECK_EQ(t->m->scu.ist & 0x80u, 0);
    satt_to(t, at + us(300));
    CHECK(t->m->scu.ist & 0x80u);
    CHECK_EQ(satt_smpc(t, 49), 1);
    CHECK_EQ(satt_smpc(t, 48), 0x60u);
    CHECK_EQ(satt_smpc(t, 16 + 0), 0x40u);
    CHECK_EQ(satt_smpc(t, 16 + 1), 0x19u);
    CHECK_EQ(satt_smpc(t, 16 + 2), 0x96u);
    CHECK_EQ(satt_smpc(t, 16 + 3), 0x11u);
    CHECK_EQ(satt_smpc(t, 16 + 4), 0x01u);
    CHECK_EQ(satt_smpc(t, 16 + 5), 0x00u);
    CHECK_EQ(satt_smpc(t, 16 + 9), 4u);
    CHECK_EQ(satt_smpc(t, 16 + 10) & 0x40u, 0);
    CHECK_EQ(satt_smpc(t, 16 + 31), 0x10u);
    CHECK_EQ(t->m->scu.ist & 0x80u, 0x80u);
    satt_w(t, 0x25FE00A4u, 4, ~0x80u);
    satt_smpc_w(t, 0, 0x80);
    at = satt_now(t);
    satt_to(t, at + us(1000));
    CHECK(t->m->scu.ist & 0x80u);
    CHECK_EQ(satt_smpc(t, 49), 0);
    CHECK_EQ(satt_smpc(t, 48), 0xC0u);
    CHECK_EQ(satt_smpc(t, 16 + 0), 0xF1u);
    CHECK_EQ(satt_smpc(t, 16 + 1), 0x02u);
    CHECK_EQ(satt_smpc(t, 16 + 2), 0xF3u);
    CHECK_EQ(satt_smpc(t, 16 + 3), 0xFFu);
    CHECK_EQ(satt_smpc(t, 16 + 4), 0xF1u);
    CHECK_EQ(satt_smpc(t, 16 + 5), 0x02u);
    CHECK_EQ(satt_smpc(t, 16 + 6), 0xBFu);
    CHECK_EQ(satt_smpc(t, 16 + 7), 0xF7u);
    pad_state[0] = pad_state[1] = 0;
    satt_free(t);
}

TEST(saturn_smpc_intback_status_only_and_break)
{
    satt *t = satt_new(&fixed, false, NULL, 0);
    satt_smpc_w(t, 0, 0x01);
    satt_smpc_w(t, 1, 0x00);
    satt_smpc_w(t, 2, 0xF0);
    satt_cmd(t, 0x10);
    satt_to(t, satt_now(t) + us(300));
    CHECK_EQ(satt_smpc(t, 49), 0);
    CHECK_EQ(satt_smpc(t, 48), 0x40u);
    satt_smpc_w(t, 1, 0x08);
    satt_cmd(t, 0x10);
    satt_to(t, satt_now(t) + us(300));
    CHECK_EQ(satt_smpc(t, 49), 1);
    satt_smpc_w(t, 0, 0x40);
    CHECK_EQ(satt_smpc(t, 49), 0);
    CHECK_EQ(t->m->smpc.phase, SMPC_IDLE);
    satt_free(t);
}

TEST(saturn_smpc_settime_setsmem_and_the_rtc_running)
{
    satt *t = satt_new(&fixed, false, NULL, 0);
    static const uint8_t when[7] = {0x20, 0x26, 0x5C, 0x25, 0x23, 0x59, 0x58};
    for (unsigned i = 0; i < 7; i++)
        satt_smpc_w(t, i, when[i]);
    satt_cmd(t, 0x16);
    uint64_t done = satt_now(t) + us(70);
    satt_to(t, done);
    CHECK(t->m->smpc.ste);
    satt_to(t, done + 3u * RL_SATURN_HZ_NTSC_320);
    uint8_t rtc[7];
    sat_smpc_rtc(t->m, satt_now(t), rtc);
    CHECK_EQ(rtc[0], 0x20u);
    CHECK_EQ(rtc[1], 0x26u);
    CHECK_EQ(rtc[2], 0x6Cu);
    CHECK_EQ(rtc[3], 0x26u);
    CHECK_EQ(rtc[4], 0x00u);
    CHECK_EQ(rtc[5], 0x00u);
    CHECK_EQ(rtc[6], 0x01u);
    for (unsigned i = 0; i < 4; i++)
        satt_smpc_w(t, i, (uint8_t)(0xA0u + i));
    satt_cmd(t, 0x17);
    satt_to(t, satt_now(t) + us(40));
    CHECK_EQ(t->m->smpc.smem[3], 0xA3u);
    satt_free(t);
}

TEST(saturn_smpc_clock_change_takes_100_ms_and_switches_dots)
{
    satt *t = satt_new(&fixed, false, NULL, 0);
    CHECK_EQ(rl_saturn_hz(t->m), RL_SATURN_HZ_NTSC_320);
    uint64_t at = satt_now(t);
    satt_cmd(t, 0x0E);
    satt_to(t, at + us(100000) - 1u);
    CHECK(!t->m->smpc.dotsel352);
    satt_to(t, at + us(100000));
    CHECK(t->m->smpc.dotsel352);
    CHECK_EQ(rl_saturn_hz(t->m), RL_SATURN_HZ_NTSC_352);
    CHECK(t->m->smpc.mshnmi);
    CHECK(t->m->sh[0].nmi_pin);
    satt_free(t);
}

TEST(saturn_vblank_in_out_and_frame_length_ntsc)
{
    satt *t = satt_new(NULL, false, NULL, 0);
    uint64_t vin = 224u * LINE, frame = 263u * LINE;
    satt_to(t, vin - 1u);
    CHECK_EQ(t->m->scu.ist & 1u, 0);
    CHECK_EQ(satt_r(t, 0x25F80004u, 2) & 8u, 0);
    satt_to(t, vin);
    CHECK_EQ(t->m->scu.ist & 1u, 1u);
    CHECK_EQ(satt_r(t, 0x25F80004u, 2) & 8u, 8u);
    CHECK_EQ(satt_r(t, 0x25F8000Au, 2), 224u);
    satt_to(t, frame - 1u);
    CHECK_EQ(t->m->scu.ist & 2u, 0);
    satt_to(t, frame);
    CHECK_EQ(t->m->scu.ist & 2u, 2u);
    CHECK_EQ(t->m->vdp2.frames, 1u);
    CHECK_EQ(satt_r(t, 0x25F8000Au, 2), 0);
    satt_to(t, frame + HDISP + 8u);
    CHECK_EQ(satt_r(t, 0x25F80004u, 2) & 0xFu, 6u);
    CHECK_EQ(satt_r(t, 0x25F80008u, 2), (322u << 1) & 0x3FFu);
    satt_w(t, 0x25FE00A4u, 4, 0);
    satt_to(t, 2u * frame);
    CHECK_EQ(t->m->vdp2.frames, 2u);
    CHECK_EQ(t->m->scu.ist & 3u, 3u);
    satt_free(t);
}

TEST(saturn_timer0_fires_at_the_compare_line)
{
    satt *t = satt_new(NULL, false, NULL, 0);
    satt_w(t, 0x25FE0090u, 4, 5);
    satt_w(t, 0x25FE0098u, 4, 1);
    uint64_t at = 5u * LINE + HDISP;
    satt_to(t, at - 1u);
    CHECK_EQ(t->m->scu.ist & 8u, 0);
    satt_to(t, at);
    CHECK_EQ(t->m->scu.ist & 8u, 8u);
    satt_w(t, 0x25FE00A4u, 4, ~8u);
    satt_to(t, 263u * LINE + 4u * LINE + HDISP);
    CHECK_EQ(t->m->scu.ist & 8u, 0);
    satt_to(t, 263u * LINE + 5u * LINE + HDISP);
    CHECK_EQ(t->m->scu.ist & 8u, 8u);
    satt_free(t);
}

TEST(saturn_timer1_counts_dots_after_hblank_each_line_or_timer0s)
{
    satt *t = satt_new(NULL, false, NULL, 0);
    satt_w(t, 0x25FE0094u, 4, 100);
    satt_w(t, 0x25FE0098u, 4, 1);
    satt_to(t, HDISP + 400u - 1u);
    CHECK_EQ(t->m->scu.ist & 0x10u, 0);
    satt_to(t, HDISP + 400u);
    CHECK_EQ(t->m->scu.ist & 0x10u, 0x10u);
    satt_w(t, 0x25FE00A4u, 4, ~0x10u);
    satt_to(t, LINE + HDISP + 400u);
    CHECK_EQ(t->m->scu.ist & 0x10u, 0x10u);
    satt_w(t, 0x25FE00A4u, 4, 0);
    satt_w(t, 0x25FE0090u, 4, 7);
    satt_w(t, 0x25FE0098u, 4, 0x101u);
    satt_to(t, 6u * LINE + HDISP + 400u);
    CHECK_EQ(t->m->scu.ist & 0x10u, 0);
    satt_to(t, 7u * LINE + HDISP + 400u);
    CHECK_EQ(t->m->scu.ist & 0x18u, 0x18u);
    satt_free(t);
}

TEST(saturn_scu_mask_and_priority)
{
    satt *t = satt_new(NULL, false, NULL, 0);
    CHECK_EQ(satt_r(t, 0x25FE00A0u, 4), 0xBFFFu);
    sat_scu_raise(t->m, SCU_TIMER0, 0);
    sat_scu_raise(t->m, SCU_SMPC, 0);
    CHECK_EQ(sat_scu_top(t->m), -1);
    CHECK_EQ(t->m->sh[0].irl, 0);
    satt_w(t, 0x25FE00A0u, 4, 0xBF77u);
    CHECK_EQ(sat_scu_top(t->m), SCU_TIMER0);
    CHECK_EQ(t->m->sh[0].irl, 0xCu);
    satt_w(t, 0x25FE00A0u, 4, 0xBF7Fu);
    CHECK_EQ(t->m->sh[0].irl, 0x8u);
    CHECK_EQ(sat_scu_vector(t->m, 8), 0x47u);
    CHECK_EQ(t->m->scu.ist & 0x80u, 0);
    CHECK_EQ(t->m->sh[0].irl, 0);
    sat_scu_raise(t->m, 16, 0);
    CHECK_EQ(sat_scu_top(t->m), -1);
    satt_w(t, 0x25FE00A0u, 4, 0x3F7Fu);
    CHECK_EQ(sat_scu_top(t->m), 16);
    CHECK_EQ(t->m->sh[0].irl, 7u);
    satt_w(t, 0x25FE00A4u, 2, 0x0000u);
    CHECK_EQ(t->m->scu.ist & 0xFFFF0000u, 0);
    CHECK_EQ(t->m->scu.ist & 8u, 8u);
    satt_free(t);
}

TEST(saturn_scu_direct_dma_level0_and_b_bus_split)
{
    satt *t = satt_new(NULL, false, NULL, 0);
    for (uint32_t i = 0; i < 16; i++)
        satt_w(t, 0x26010000u + 4u * i, 4, 0x01020304u * (i + 1u));
    satt_w(t, 0x25FE0000u, 4, 0x06010000u);
    satt_w(t, 0x25FE0004u, 4, 0x06020000u);
    satt_w(t, 0x25FE0008u, 4, 64);
    satt_w(t, 0x25FE000Cu, 4, 0x102u);
    satt_w(t, 0x25FE0014u, 4, 0x00010107u);
    satt_w(t, 0x25FE0010u, 4, 0x101u);
    for (uint32_t i = 0; i < 16; i++)
        CHECK_EQ(satt_r(t, 0x26020000u + 4u * i, 4), 0x01020304u * (i + 1u));
    CHECK_EQ(t->m->scu.ist & 0x800u, 0x800u);
    CHECK_EQ(satt_r(t, 0x25FE0000u, 4), 0x06010040u);
    CHECK_EQ(satt_r(t, 0x25FE0004u, 4), 0x06020040u);
    satt_w(t, 0x25FE0020u, 4, 0x06010000u);
    satt_w(t, 0x25FE0024u, 4, 0x05E00000u);
    satt_w(t, 0x25FE0028u, 4, 8);
    satt_w(t, 0x25FE002Cu, 4, 0x101u);
    satt_w(t, 0x25FE0034u, 4, 7);
    satt_w(t, 0x25FE0030u, 4, 0x101u);
    CHECK_EQ(satt_r(t, 0x25E00000u, 4), 0x01020304u);
    CHECK_EQ(satt_r(t, 0x25E00004u, 4), 0x02040608u);
    CHECK_EQ(t->m->scu.ist & 0x400u, 0x400u);
    satt_free(t);
}

TEST(saturn_scu_dma_on_vblank_in_factor)
{
    satt *t = satt_new(NULL, false, NULL, 0);
    satt_w(t, 0x26010000u, 4, 0xA5A5A5A5u);
    satt_w(t, 0x25FE0040u, 4, 0x06010000u);
    satt_w(t, 0x25FE0044u, 4, 0x06030000u);
    satt_w(t, 0x25FE0048u, 4, 4);
    satt_w(t, 0x25FE0054u, 4, 0);
    satt_w(t, 0x25FE0050u, 4, 0x100u);
    satt_to(t, 224u * LINE - 1u);
    CHECK_EQ(satt_r(t, 0x26030000u, 4), 0);
    satt_to(t, 224u * LINE);
    CHECK_EQ(satt_r(t, 0x26030000u, 4), 0xA5A5A5A5u);
    CHECK_EQ(t->m->scu.ist & 0x200u, 0x200u);
    satt_free(t);
}

TEST(saturn_scu_dsp_ports_store)
{
    satt *t = satt_new(NULL, false, NULL, 0);
    satt_w(t, 0x25FE0080u, 4, 0x10u);
    satt_w(t, 0x25FE0084u, 4, 0x12345678u);
    satt_w(t, 0x25FE0084u, 4, 0x9ABCDEF0u);
    CHECK_EQ(t->m->scu.prog[0x10], 0x12345678u);
    CHECK_EQ(t->m->scu.prog[0x11], 0x9ABCDEF0u);
    satt_w(t, 0x25FE0088u, 4, 0x41u);
    satt_w(t, 0x25FE008Cu, 4, 0xCAFEu);
    satt_w(t, 0x25FE0088u, 4, 0x41u);
    CHECK_EQ(satt_r(t, 0x25FE008Cu, 4), 0xCAFEu);
    CHECK_EQ(t->m->scu.data[1][1], 0xCAFEu);
    satt_free(t);
}

TEST(saturn_sinit_and_minit_capture_the_frt)
{
    satt *t = satt_new(NULL, false, NULL, 0);
    CHECK_EQ(rl_saturn_read(t->m, RL_SATURN_SLAVE, 0xFFFFFE11u, 1) & 0x80u, 0);
    satt_w(t, 0x21000000u, 2, 0);
    CHECK_EQ(rl_saturn_read(t->m, RL_SATURN_SLAVE, 0xFFFFFE11u, 1) & 0x80u, 0x80u);
    CHECK_EQ(satt_r(t, 0xFFFFFE11u, 1) & 0x80u, 0);
    rl_saturn_write(t->m, RL_SATURN_SLAVE, 0x21800000u, 2, 0);
    CHECK_EQ(satt_r(t, 0xFFFFFE11u, 1) & 0x80u, 0x80u);
    satt_free(t);
}

TEST(saturn_onchip_registers_are_per_cpu)
{
    satt *t = satt_new(NULL, false, NULL, 0);
    satt_w(t, 0xFFFFFE62u, 2, 0x1234u);
    rl_saturn_write(t->m, RL_SATURN_SLAVE, 0xFFFFFE62u, 2, 0x5678u);
    CHECK_EQ(satt_r(t, 0xFFFFFE62u, 2), 0x1234u & 0x7F7Fu);
    CHECK_EQ(rl_saturn_read(t->m, RL_SATURN_SLAVE, 0xFFFFFE62u, 2), 0x5678u & 0x7F7Fu);
    rl_saturn_write(t->m, RL_SATURN_SLAVE, 0xC0000010u, 4, 0xABCDEF01u);
    CHECK_EQ(rl_saturn_read(t->m, RL_SATURN_SLAVE, 0xC0000010u, 4), 0xABCDEF01u);
    CHECK_EQ(satt_r(t, 0xC0000010u, 4), 0);
    satt_free(t);
}
