/**
 * @file devices_test.c
 * @brief The on-chip modules and Holly: TMU underflow timing, reload, UNF
 * and TUNI0; INTC priority and INTEVT codes; Holly's ISTNRM masks driving
 * IRL 9, 11 and 13; the SCIF capture, sink, receive FIFO and loopback; the
 * SPG line counter's vertical blank interrupt. Expected values follow the
 * SH7750 manual sections 12, 15 and 19 and KallistiOS asic.h.
 */
#include "runner.h"
#include "dc_test.h"

static uint32_t tcnt(dct *t, uint32_t ch) { return rl_dc_read32(t->m, RL_DC_TCOR0 + 12u * ch + 4u); }

TEST(dc_tmu_counts_on_pphi_over_4_and_underflows_after_n_plus_1)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    rl_dc_write32(t.m, RL_DC_TCOR0, 9);
    rl_dc_write32(t.m, RL_DC_TCOR0 + 4u, 9);
    rl_dc_write16(t.m, RL_DC_TCOR0 + 8u, 0x0020u);
    rl_dc_write16(t.m, RL_DC_IPRA, 0x5000u);
    rl_dc_write8(t.m, RL_DC_TSTR, 1);
    dct_advance(&t, 16);
    CHECK_EQ(tcnt(&t, 0), 8);
    dct_advance(&t, 16 * 9 - 1);
    CHECK_EQ(tcnt(&t, 0), 0);
    CHECK(!dct_line(&t));
    CHECK_EQ(rl_dc_read16(t.m, RL_DC_TCOR0 + 8u) & 0x100u, 0);
    dct_advance(&t, 1);
    CHECK_EQ(tcnt(&t, 0), 9);
    CHECK_EQ(rl_dc_read16(t.m, RL_DC_TCOR0 + 8u) & 0x100u, 0x100u);
    CHECK(dct_line(&t));
    uint32_t level = 0;
    CHECK_EQ(rl_dc_intc_next(t.m, 0, &level), 0x400u);
    CHECK_EQ(level, 5);
    rl_dc_write16(t.m, RL_DC_TCOR0 + 8u, 0x0020u);
    CHECK(!dct_line(&t));
    dct_advance(&t, 160);
    CHECK(dct_line(&t));
    CHECK_EQ(t.stops, 0);
    dct_free(&t);
}

TEST(dc_tmu_prescaler_and_stop_hold_the_count)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    rl_dc_write32(t.m, RL_DC_TCOR0 + 12u + 4u, 1000);
    rl_dc_write16(t.m, RL_DC_TCOR0 + 12u + 8u, 0x0002u);
    rl_dc_write8(t.m, RL_DC_TSTR, 2);
    dct_advance(&t, 256 * 3 + 255);
    CHECK_EQ(tcnt(&t, 1), 997);
    rl_dc_write8(t.m, RL_DC_TSTR, 0);
    dct_advance(&t, 100000);
    CHECK_EQ(tcnt(&t, 1), 997);
    CHECK_EQ(tcnt(&t, 0), 0xFFFFFFFFu);
    dct_free(&t);
}

TEST(dc_intc_priority_picks_the_highest_level_then_table_order)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    rl_dc_intc_set(t.m, RL_DC_IRQ_TUNI1, true);
    rl_dc_intc_set(t.m, RL_DC_IRQ_SCIF_RXI, true);
    CHECK_EQ(rl_dc_intc_next(t.m, 0, NULL), 0);
    CHECK(!dct_line(&t));
    rl_dc_write16(t.m, RL_DC_IPRA, 0x0300u);
    rl_dc_write16(t.m, RL_DC_IPRC, 0x0070u);
    uint32_t level = 0;
    CHECK_EQ(rl_dc_intc_next(t.m, 0, &level), 0x720u);
    CHECK_EQ(level, 7);
    CHECK(dct_line(&t));
    CHECK_EQ(rl_dc_intc_next(t.m, 7, NULL), 0);
    CHECK_EQ(rl_dc_intc_next(t.m, 6, NULL), 0x720u);
    rl_dc_intc_set(t.m, RL_DC_IRQ_SCIF_RXI, false);
    CHECK_EQ(rl_dc_intc_next(t.m, 0, &level), 0x420u);
    CHECK_EQ(level, 3);
    rl_dc_intc_accept(t.m, 0x420u);
    CHECK_EQ(rl_dc_read32(t.m, RL_DC_INTEVT), 0x420u);
    rl_dc_write16(t.m, RL_DC_IPRA, 0x0000u);
    CHECK(!dct_line(&t));
    CHECK_EQ(rl_dc_read16(t.m, RL_DC_IPRC), 0x0070u);
    dct_free(&t);
}

TEST(dc_holly_masks_drive_irl_9_11_13)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    CHECK_EQ(rl_dc_irl(t.m), 15);
    rl_dc_holly_raise(t.m, RL_DC_NRM_VBLANK_IN);
    CHECK_EQ(rl_dc_irl(t.m), 15);
    CHECK_EQ(rl_dc_read32(t.m, 0xA05F6900u), RL_DC_NRM_VBLANK_IN);
    rl_dc_write32(t.m, 0xA05F6910u, RL_DC_NRM_VBLANK_IN);
    CHECK_EQ(rl_dc_irl(t.m), 13);
    uint32_t level = 0;
    CHECK_EQ(rl_dc_intc_next(t.m, 0, &level), 0x3A0u);
    CHECK_EQ(level, 2);
    rl_dc_write32(t.m, 0xA05F6920u, RL_DC_NRM_VBLANK_IN);
    CHECK_EQ(rl_dc_irl(t.m), 11);
    CHECK_EQ(rl_dc_intc_next(t.m, 0, &level), 0x360u);
    CHECK_EQ(level, 4);
    rl_dc_write32(t.m, 0xA05F6930u, RL_DC_NRM_VBLANK_IN);
    CHECK_EQ(rl_dc_irl(t.m), 9);
    CHECK_EQ(rl_dc_intc_next(t.m, 0, &level), 0x320u);
    CHECK_EQ(level, 6);
    CHECK(dct_line(&t));
    rl_dc_write32(t.m, 0xA05F6900u, RL_DC_NRM_VBLANK_IN);
    CHECK_EQ(rl_dc_irl(t.m), 15);
    CHECK(!dct_line(&t));
    rl_dc_holly_ext(t.m, 1);
    CHECK_EQ(rl_dc_read32(t.m, 0xA05F6900u), 1u << 30);
    rl_dc_write32(t.m, 0xA05F6924u, 1);
    CHECK_EQ(rl_dc_irl(t.m), 11);
    rl_dc_holly_error(t.m, 4);
    CHECK_EQ(rl_dc_read32(t.m, 0xA05F6900u), 3u << 30);
    rl_dc_write32(t.m, 0xA05F6908u, 4);
    CHECK_EQ(rl_dc_read32(t.m, 0xA05F6908u), 0);
    CHECK_EQ(t.stops, 0);
    dct_free(&t);
}

TEST(dc_sb_registers_store_and_dma_start_stops)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    rl_dc_write32(t.m, 0xA05F6884u, 1);
    CHECK_EQ(rl_dc_read32(t.m, 0xA05F6884u), 1);
    (void)rl_dc_read16(t.m, 0xA05F6884u);
    CHECK(dct_stopped(&t, "dreamcast-bad-size"));
    rl_dc_write32(t.m, 0xA05F6808u, 1);
    CHECK(dct_stopped(&t, "dreamcast-unimplemented"));
    CHECK_EQ(rl_dc_read32(t.m, 0xA05F8000u), 0x17FD11DBu);
    dct_free(&t);
}

typedef struct sink {
    uint8_t buf[32];
    uint32_t n;
} sink;

static void sink_byte(void *user, uint8_t b)
{
    sink *s = user;
    if (s->n < sizeof s->buf)
        s->buf[s->n++] = b;
}

TEST(dc_scif_captures_transmit_and_receives_into_the_fifo)
{
    dct t;
    sink s = { 0 };
    dct_new(&t, RL_DC_CABLE_VGA);
    rl_dc_set_scif_sink(t.m, sink_byte, &s);
    rl_dc_write8(t.m, RL_DC_SCFTDR2, 'x');
    size_t len = 1;
    (void)rl_dc_scif_output(t.m, &len);
    CHECK_EQ(len, 0);
    rl_dc_write16(t.m, RL_DC_SCSCR2, 0x30u);
    const char *msg = "ok\n";
    for (const char *p = msg; *p; p++)
        rl_dc_write8(t.m, RL_DC_SCFTDR2, (uint8_t)*p);
    const uint8_t *out = rl_dc_scif_output(t.m, &len);
    CHECK_EQ(len, 3);
    CHECK(memcmp(out, "ok\n", 3) == 0);
    CHECK_EQ(s.n, 3);
    CHECK_EQ(rl_dc_read16(t.m, RL_DC_SCFSR2) & 0x60u, 0x60u);
    CHECK(rl_dc_scif_receive(t.m, 'a'));
    CHECK(rl_dc_scif_receive(t.m, 'b'));
    CHECK_EQ(rl_dc_read16(t.m, RL_DC_SCFDR2), 2);
    CHECK_EQ(rl_dc_read16(t.m, RL_DC_SCFSR2) & 2u, 2u);
    CHECK_EQ(rl_dc_read8(t.m, RL_DC_SCFRDR2), 'a');
    CHECK_EQ(rl_dc_read8(t.m, RL_DC_SCFRDR2), 'b');
    CHECK_EQ(rl_dc_read16(t.m, RL_DC_SCFDR2), 0);
    for (uint32_t i = 0; i < 16; i++)
        CHECK(rl_dc_scif_receive(t.m, (uint8_t)i));
    CHECK(!rl_dc_scif_receive(t.m, 0xFF));
    CHECK_EQ(rl_dc_read16(t.m, RL_DC_SCLSR2) & 1u, 1u);
    rl_dc_write16(t.m, RL_DC_SCFCR2, 0x02u);
    CHECK_EQ(rl_dc_read16(t.m, RL_DC_SCFDR2), 0);
    rl_dc_write16(t.m, RL_DC_SCFCR2, 0x01u);
    rl_dc_write8(t.m, RL_DC_SCFTDR2, 'L');
    CHECK_EQ(rl_dc_read8(t.m, RL_DC_SCFRDR2), 'L');
    rl_dc_write16(t.m, RL_DC_SCSCR2, 0xF0u);
    rl_dc_write16(t.m, RL_DC_SCFSR2, 0);
    rl_dc_write16(t.m, RL_DC_SCLSR2, 0);
    rl_dc_write16(t.m, RL_DC_IPRC, 0x00A0u);
    CHECK_EQ(rl_dc_intc_next(t.m, 0, NULL), 0x760u);
    CHECK_EQ(t.stops, 0);
    dct_free(&t);
}

TEST(dc_spg_raises_vblank_in_once_per_frame)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    rl_dc_write32(t.m, 0xA05F8044u, 0x00800000u);
    rl_dc_write32(t.m, RL_DC_SPG_VBLANK_INT | 0xA0000000u, 0x00150104u);
    rl_dc_write32(t.m, RL_DC_SPG_LOAD | 0xA0000000u, 0x020C0359u);
    rl_dc_write32(t.m, 0xA05F6910u, RL_DC_NRM_VBLANK_IN);
    uint64_t num = 858ull * RL_DC_CPU_HZ;
    uint64_t at = 0x104u * num / 27000000u;
    dct_advance(&t, at - 1u);
    CHECK_EQ(rl_dc_vblanks(t.m), 0);
    CHECK(!dct_line(&t));
    dct_advance(&t, 1);
    CHECK_EQ(rl_dc_vblanks(t.m), 1);
    CHECK(dct_line(&t));
    CHECK_EQ(rl_dc_read32(t.m, RL_DC_SPG_STATUS | 0xA0000000u) & 0x3FFu, 0x104u);
    rl_dc_write32(t.m, 0xA05F6900u, RL_DC_NRM_VBLANK_IN);
    CHECK(!dct_line(&t));
    dct_advance(&t, (0x104u + 525u) * num / 27000000u - at);
    CHECK_EQ(rl_dc_vblanks(t.m), 2);
    CHECK_EQ(t.stops, 0);
    dct_free(&t);
}
