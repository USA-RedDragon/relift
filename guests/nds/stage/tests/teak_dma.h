#include <stdio.h>

#define RAM 0x02004100u

static void dma_width(ndst *t, unsigned burst, unsigned n, bool write, uint32_t addr, unsigned width, uint16_t control)
{
    CHECK(t);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x82);
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, DSP + 8, 2, 3);
    w9(t, DSP + 4, 2, 0);
    w9(t, DSP, 2, control);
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
    if (addr == 0x04000211) {
        w9(t, DSP + 8, 2, 0);
        w9(t, DSP + 8, 2, 1);
    }
    tx_reg(t, 0x81be, 3);
    tx_reg(t, 0x8184, 8);
    bool incr = burst > 1 || control == 0x4000;
    tx_reg(t, 0x80e2, width | (burst >> 1) | incr);
    tx_reg(t, 0x80e4, (write ? 0x100 : 0) | (incr ? 0x200 : 0));
    tx_reg(t, 0x80e6, 8);
    tx_reg(t, 0x81c0, write ? 0x20 : addr & 0xffff);
    tx_reg(t, 0x81c2, write ? 0 : addr >> 16);
    tx_reg(t, 0x81c4, write ? addr & 0xffff : 0x20);
    tx_reg(t, 0x81c6, write ? addr >> 16 : 0);
    tx_reg(t, 0x81c8, n);
    tx_reg(t, 0x81ce, write ? 1 : 2);
    tx_reg(t, 0x81d0, write ? 2 : 1);
    tx_reg(t, 0x81da, (write ? 0x70 : 7) | (control == 0x4000 ? 0x200 : 0));
    ndst_both(t, 512);
    CHECK_EQ(r9(t, DSP + 12, 2) & 258, 256);
    CHECK(!rl_nds_stop_reason(t->m));
    CHECK_EQ(t->m->dd.dsp.cpu.icu.request & 0x8000, 0);
    w9(t, DSP + 8, 2, 0);
    ndst_both(t, 1024);
    (void)r9(t, DSP + 12, 2);
}

static void dma_external(ndst *t, unsigned burst, unsigned n, bool write, uint32_t addr)
{
    dma_width(t, burst, n, write, addr, 0x10, 0x40c4);
}

static void dma_setup(ndst *t, unsigned burst, unsigned n, bool write)
{
    dma_external(t, burst, n, write, RAM);
}

static void mapped_port(uint32_t addr, bool write)
{
    ndst *t = boot();
    CHECK(t);
    for (unsigned i = 6; i <= 8; ++i) rl_nds_dsi_set_mbk(t->m, i, RL_NDS_ARM9, 0);
    w9(t, 0x04000247, 1, 0);
    w9(t, 0x04000240, 1, 0x81);
    w9(t, addr, 2, 0x1234);
    CHECK_EQ(r9(t, addr, 2), 0x1234);
    dma_external(t, 1, 1, write, addr);
    CHECK(!rl_nds_stop_reason(t->m));
    CHECK_EQ(t->m->nwram[0x80010], 8);
    CHECK_EQ(r9(t, addr, 2), write ? 0x9750 : 0x1234);
    CHECK_EQ(nds_ld(t->m->nwram + 0x80040, 2), write ? 0x9750 : 0x1234);
}

TEST(teak_ahbm_shared_read) { mapped_port(0x03000000, false); }
TEST(teak_ahbm_shared_write) { mapped_port(0x03000000, true); }
TEST(teak_ahbm_palette_read) { mapped_port(0x05000000, false); }
TEST(teak_ahbm_palette_write) { mapped_port(0x05000000, true); }
TEST(teak_ahbm_vram_read) { mapped_port(0x06000000, false); }
TEST(teak_ahbm_vram_write) { mapped_port(0x06000000, true); }

static void vram_burst(bool write, unsigned off, bool overlap, bool denied)
{
    ndst *t = boot();
    CHECK(t);
    uint32_t a = 0x06800000 + off, b = 0x06820000 + off, addr = 0x06000000 + off;
    w9(t, 0x04000240, 2, 0x8080);
    w9(t, a, 4, 0x10203040);
    w9(t, b, 4, 0x01020304);
    w9(t, a + 4, 4, 0x08900450);
    w9(t, b + 4, 4, 0x50064003);
    w9(t, 0x04000240, 2, overlap ? 0x8181 : 0x8081);
    uint32_t lo = overlap ? 0x11223344 : 0x10203040;
    uint32_t hi = overlap ? 0x58964453 : 0x08900450;
    CHECK_EQ(r9(t, addr, 4), lo);
    CHECK_EQ(r9(t, addr + 4, 4), hi);
    dma_external(t, 4, 4, write, addr);
    const char *why = rl_nds_stop_reason(t->m);
    fprintf(stderr, "VRAM %08x %s expected=%s actual=%s\n", addr, write ? "write" : "read",
            denied ? "teak.dma.vram-boundary" : "none", why ? why : "none");
    if (denied) {
        CHECK(why && strstr(why, "teak.dma.vram-boundary"));
        CHECK_EQ(t->m->dd.dsp.cpu.icu.request & 0x8000, 0);
    } else {
        CHECK(!why);
        CHECK_EQ(t->m->nwram[0x80010], 8);
    }
    CHECK_EQ(nds_ld(t->m->nwram + 0x80040, 4), write ? 0x97519750 : denied ? 0xaaaaaaaa : lo);
    CHECK_EQ(nds_ld(t->m->nwram + 0x80044, 4), write ? 0x97539752 : denied ? 0xaaaaaaaa : hi);
    w9(t, 0x04000240, 2, 0x8080);
    bool store = write && !denied;
    CHECK_EQ(r9(t, a, 4), store ? 0x97519750 : 0x10203040);
    CHECK_EQ(r9(t, b, 4), store && overlap ? 0x97519750 : 0x01020304);
    CHECK_EQ(r9(t, a + 4, 4), store ? 0x97539752 : 0x08900450);
    CHECK_EQ(r9(t, b + 4, 4), store && overlap ? 0x97539752 : 0x50064003);
}

TEST(teak_ahbm_overlap_read) { vram_burst(false, 0, true, false); }
TEST(teak_ahbm_overlap_write) { vram_burst(true, 0, true, false); }
TEST(teak_ahbm_overlap_fit_read) { vram_burst(false, 0x3f8, true, false); }
TEST(teak_ahbm_overlap_fit_write) { vram_burst(true, 0x3f8, true, false); }
TEST(teak_ahbm_overlap_cross_read) { vram_burst(false, 0x3fc, true, true); }
TEST(teak_ahbm_overlap_cross_write) { vram_burst(true, 0x3fc, true, true); }
TEST(teak_ahbm_single_cross_read) { vram_burst(false, 0x3fc, false, false); }
TEST(teak_ahbm_single_cross_write) { vram_burst(true, 0x3fc, false, false); }

TEST(teak_ahbm_oam_read) { mapped_port(0x07000000, false); }
TEST(teak_ahbm_oam_write) { mapped_port(0x07000000, true); }
TEST(teak_ahbm_ie_read) { mapped_port(0x04000210, false); }
TEST(teak_ahbm_ie_write) { mapped_port(0x04000210, true); }

static void read_only_port(uint32_t addr, unsigned expected)
{
    ndst *t = boot();
    dma_external(t, 1, 1, false, addr);
    CHECK(!rl_nds_stop_reason(t->m));
    CHECK_EQ(t->m->nwram[0x80010], 8);
    CHECK_EQ(nds_ld(t->m->nwram + 0x80040, 2), expected);
}

TEST(teak_ahbm_slot_rom) { read_only_port(0x08000000, 0xffff); }
TEST(teak_ahbm_slot_ram) { read_only_port(0x0a000000, 0xffff); }
TEST(teak_ahbm_upper_bios) { read_only_port(0xffff8000, 0); }

static void reject_port(uint32_t addr)
{
    ndst *t = boot();
    dma_external(t, 1, 1, false, addr);
    CHECK(rl_nds_stop_reason(t->m));
    CHECK(strstr(rl_nds_stop_reason(t->m), "teak.dma.external"));
    CHECK_EQ(nds_ld(t->m->nwram + 0x80040, 2), 0xaaaa);
}

TEST(teak_ahbm_no_recursive_host_port) { reject_port(DSP); }
TEST(teak_ahbm_no_bios_substitution) { reject_port(0xffff0000); }

static void denied_burst(uint32_t addr, bool write, unsigned width, const char *why)
{
    ndst *t = boot();
    CHECK(t);
    for (unsigned i = 6; i <= 8; ++i) rl_nds_dsi_set_mbk(t->m, i, RL_NDS_ARM9, 0);
    w9(t, 0x04000247, 1, 0);
    w9(t, 0x04000210, 4, 0x123456);
    w9(t, 0x02fffffc, 4, 0xabcdef12);
    w9(t, 0x03000000, 4, 0x12345678);
    CHECK_EQ(r9(t, 0x04000210, 4), 0x123456);
    CHECK_EQ(r9(t, 0x02fffffc, 4), 0xabcdef12);
    CHECK_EQ(r9(t, 0x03000000, 4), 0x12345678);
    dma_width(t, 4, 4, write, addr, width, 0x40c4);
    CHECK_EQ(r9(t, 0x04000210, 4), 0x123456);
    CHECK_EQ(r9(t, 0x02fffffc, 4), 0xabcdef12);
    CHECK_EQ(r9(t, 0x03000000, 4), 0x12345678);
    CHECK_EQ(nds_ld(t->m->nwram + 0x80040, 2), write ? 0x9750 : 0xaaaa);
    CHECK(rl_nds_stop_reason(t->m));
    CHECK(strstr(rl_nds_stop_reason(t->m), why));
    CHECK_EQ(t->m->dd.dsp.cpu.icu.request & 0x8000, 0);
}

TEST(teak_ahbm_late_denial) { denied_burst(0x04000210, true, 0x10, "teak.dma.external"); }
TEST(teak_ahbm_split_denial) { denied_burst(0x04000211, true, 0x20, "teak.dma.external"); }
TEST(teak_ahbm_region_write) { denied_burst(0x02fffffc, true, 0x10, "teak.dma.region"); }
TEST(teak_ahbm_region_read) { denied_burst(0x02fffffc, false, 0x10, "teak.dma.region"); }
TEST(teak_ahbm_wrap_write) { denied_burst(0xfffffffc, true, 0x10, "teak.dma.overflow"); }
TEST(teak_ahbm_wrap_read) { denied_burst(0xfffffffc, false, 0x10, "teak.dma.overflow"); }

static void vram_views(unsigned burst, bool write)
{
    ndst *t = boot();
    CHECK(t);
    w9(t, 0x04000240, 1, 0x99);
    w9(t, 0x04000242, 1, 0x84);
    w9(t, 0x061ffffc, 4, 0x12345678);
    w9(t, 0x06200000, 4, 0x23456789);
    CHECK_EQ(r9(t, 0x061ffffc, 4), 0x12345678);
    CHECK_EQ(r9(t, 0x06200000, 4), 0x23456789);
    dma_external(t, burst, 4, write, 0x061ffffc);
    if (burst == 1) {
        CHECK(!rl_nds_stop_reason(t->m));
        CHECK_EQ(r9(t, 0x061ffffc, 4), 0x97519750);
        CHECK_EQ(r9(t, 0x06200000, 4), 0x97539752);
        return;
    }
    CHECK_EQ(r9(t, 0x061ffffc, 4), 0x12345678);
    CHECK_EQ(r9(t, 0x06200000, 4), 0x23456789);
    CHECK_EQ(nds_ld(t->m->nwram + 0x80040, 2), write ? 0x9750 : 0xaaaa);
    CHECK(rl_nds_stop_reason(t->m));
    CHECK(strstr(rl_nds_stop_reason(t->m), "teak.dma.region"));
}

TEST(teak_ahbm_view_write) { vram_views(4, true); }
TEST(teak_ahbm_view_read) { vram_views(4, false); }
TEST(teak_ahbm_view_separate_bursts) { vram_views(1, true); }

TEST(teak_ahbm_slot_rom_span)
{
    ndst *t = boot();
    dma_external(t, 4, 4, false, 0x08fffffc);
    CHECK(!rl_nds_stop_reason(t->m));
    CHECK_EQ(nds_ld(t->m->nwram + 0x80040, 4), 0xffffffff);
    CHECK_EQ(nds_ld(t->m->nwram + 0x80044, 4), 0xffffffff);
    CHECK_EQ(nds_ld(t->m->nwram + 0x80048, 2), 0xaaaa);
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

static void dimension_irq(uint16_t mask)
{
    ndst *t = boot();
    dma_width(t, 1, 2, false, RAM, 0x10, 0x40c0 | mask);
    CHECK(!rl_nds_stop_reason(t->m));
    verify_dma(t, 2, false);
    CHECK_EQ(t->m->nwram[0x80010], 8);
    CHECK_EQ(t->m->dd.dsp.cpu.icu.request & 0x8000, mask ? 0x8000 : 0);
}

TEST(teak_dma_irq_none) { dimension_irq(0); }
TEST(teak_dma_irq_size0) { dimension_irq(1); }
TEST(teak_dma_irq_size1) { dimension_irq(2); }
TEST(teak_dma_irq_size2) { dimension_irq(4); }

TEST(teak_dma_libteak_start)
{
    ndst *t = boot();
    dma_width(t, 1, 2, false, RAM, 0x10, 0x4000);
    CHECK(!rl_nds_stop_reason(t->m));
    verify_dma(t, 2, false);
    CHECK_EQ(t->m->nwram[0x80010], 8);
    CHECK_EQ(t->m->dd.dsp.cpu.icu.request & 0x8000, 0);
}

TEST(teak_dma_zero_and_one_length)
{
    for (unsigned n = 0; n <= 1; ++n) {
        ndst *t = boot();
        dma_width(t, 1, n, false, RAM, 0x10, 0x4000);
        CHECK(!rl_nds_stop_reason(t->m));
        CHECK_EQ(t->m->nwram[0x80010], 8);
        CHECK_EQ(nds_ld(t->m->nwram + 0x80040, 4), 0xaaaa9750);
        CHECK_EQ(t->m->dd.dsp.cpu.icu.request & 0x8000, 0);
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
    const uint16_t writes[][2] = {{0x8202, 0x8000}, {0x81c0, jump ? 0x410a : 0x4108}, {0x81c4, 0x24}, {0x81de, 0x40c4}};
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
