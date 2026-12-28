#define RAM 0x02004100u

static void dma_setup(ndst *t, unsigned burst, unsigned n, bool write)
{
    CHECK(t);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x82);
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, DSP + 8, 2, 3);
    w9(t, DSP + 4, 2, 0);
    w9(t, DSP, 2, 0x40c0);
    w9(t, DSP + 4, 2, 0x20);
    for (unsigned i = 0; i < 9; ++i) {
        w9(t, RAM + 2 * i, 2, write ? 0xaaaa : 0x9750 + i);
        w9(t, DSP, 2, write ? 0x9750 + i : 0xaaaa);
    }
    ndst_both(t, 128);
    w9(t, DSP + 8, 2, 0x5003);
    w9(t, DSP + 4, 2, 0);
    const uint16_t code[] = {0x0400, 0x6d00, 0x0481, 0x7dde, 0x6d8c, 0x0400, 0x7d08, 0, 0x57f0};
    for (unsigned i = 0; i < 9; ++i) w9(t, DSP, 2, code[i]);
    ndst_both(t, 256);
    tx_reg(t, 0x81be, 3);
    tx_reg(t, 0x8184, 8);
    tx_reg(t, 0x80e2, 0x10 | (burst >> 1) | (burst > 1));
    tx_reg(t, 0x80e4, (write ? 0x100 : 0) | (burst > 1 ? 0x200 : 0));
    tx_reg(t, 0x80e6, 8);
    tx_reg(t, 0x81c0, write ? 0x20 : RAM & 0xffff);
    tx_reg(t, 0x81c2, write ? 0 : RAM >> 16);
    tx_reg(t, 0x81c4, write ? RAM & 0xffff : 0x20);
    tx_reg(t, 0x81c6, write ? RAM >> 16 : 0);
    tx_reg(t, 0x81c8, n);
    tx_reg(t, 0x81ce, write ? 1 : 2);
    tx_reg(t, 0x81d0, write ? 2 : 1);
    tx_reg(t, 0x81da, write ? 0x70 : 7);
    ndst_both(t, 512);
    CHECK_EQ(r9(t, DSP + 12, 2) & 258, 256);
    CHECK(!rl_nds_stop_reason(t->m));
    CHECK_EQ(t->m->dd.dsp.cpu.icu.request & 0x8000, 0);
    w9(t, DSP + 8, 2, 0);
    ndst_both(t, 1024);
    (void)r9(t, DSP + 12, 2);
}

static void verify_dma(ndst *t, unsigned n, bool write)
{
    for (unsigned i = 0; i < 9; ++i) {
        unsigned expected = i < n ? 0x9750 + i : 0xaaaa;
        const uint8_t *dst = write ? t->m->main + 0x4100 : t->m->nwram + 0x80040;
        CHECK_EQ(dst[2 * i], expected & 255);
        CHECK_EQ(dst[2 * i + 1], expected >> 8);
    }
}

static void full_dma(unsigned burst, bool write)
{
    ndst *t = boot();
    dma_setup(t, burst, burst, write);
    CHECK(!rl_nds_stop_reason(t->m));
    verify_dma(t, burst, write);
    CHECK_EQ(t->m->nwram[0x80010], 8);
    CHECK_EQ(rl_teak_data_read(&t->m->dd.dsp.cpu, 0x8184) & 8, 0);
    CHECK_EQ(t->m->dd.dsp.cpu.icu.request & 0x8000, 0x8000);
    CHECK_EQ(rl_teak_data_read(&t->m->dd.dsp.cpu, 0x80e0), 0);
}

TEST(teak_dma_read_one) { full_dma(1, false); }
TEST(teak_dma_read_four) { full_dma(4, false); }
TEST(teak_dma_read_eight) { full_dma(8, false); }
TEST(teak_dma_write_one) { full_dma(1, true); }
TEST(teak_dma_write_four) { full_dma(4, true); }
TEST(teak_dma_write_eight) { full_dma(8, true); }

TEST(teak_dma_partial_write)
{
    ndst *t = boot();
    dma_setup(t, 4, 5, true);
    CHECK(rl_nds_stop_reason(t->m));
    CHECK(strstr(rl_nds_stop_reason(t->m), "teak.dma.partial-burst"));
    verify_dma(t, 0, true);
    CHECK_EQ(t->m->dd.dsp.cpu.icu.request & 0x8000, 0);
    CHECK_EQ(t->m->dd.dsp.cpu.dma.ports[0].used, 0);
}

static void tail(bool jump)
{
    ndst *t = boot();
    dma_setup(t, 8, 4, false);
    CHECK(!rl_nds_stop_reason(t->m));
    verify_dma(t, 4, false);
    rl_teak_cpu *cpu = &t->m->dd.dsp.cpu;
    CHECK_EQ(cpu->icu.request & 0x8000, 0x8000);
    CHECK_EQ(rl_teak_data_read(cpu, 0x80e0), 4);
    for (unsigned i = 4; i < 8; ++i) w9(t, RAM + 2 * i, 2, 0xdead);
    w9(t, DSP + 8, 2, 0x1000);
    const uint16_t writes[][2] = {{0x8202, 0x8000}, {0x81c0, jump ? 0x410a : 0x4108}, {0x81c4, 0x24}, {0x81de, 0x40c0}};
    for (unsigned i = 0; i < 4; ++i) {
        w9(t, DSP + 4, 2, writes[i][0]);
        w9(t, DSP, 2, writes[i][1]);
    }
    ndst_both(t, 1536);
    (void)r9(t, DSP + 12, 2);
    if (jump) {
        CHECK(rl_nds_stop_reason(t->m));
        CHECK(strstr(rl_nds_stop_reason(t->m), "teak.dma.prefetch-discontinuity"));
    } else CHECK(!rl_nds_stop_reason(t->m));
    verify_dma(t, jump ? 4 : 8, false);
    CHECK_EQ(cpu->icu.request & 0x8000, jump ? 0 : 0x8000);
    CHECK_EQ(cpu->dma.ports[0].used, jump ? 4 : 0);
}

TEST(teak_dma_contiguous_tail) { tail(false); }
TEST(teak_dma_discontinuous_tail) { tail(true); }
