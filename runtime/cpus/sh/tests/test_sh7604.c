/**
 * @file test_sh7604.c
 * @brief The SH7604 on-chip modules against the hardware manual: register
 * access rules, INTC priority and vector selection, FRT compare match and
 * overflow timing in clocks, the WDT interval timer and watchdog reset,
 * DIVU results with overflow and the busy time, DMAC transfers in each mode
 * with the end interrupt, cache purges and the address and data arrays,
 * and interrupt acceptance and SLEEP wake through the SH layer. One φ clock
 * is one scheduler tick here.
 */
#include "runner.h"
#include "sh.h"
#include "sh7604/sh7604.h"

#include <stdlib.h>

#define R(o) (RL_SH7604_REGS + (o))

static uint8_t bus_ram[0x10000];
static uint32_t log_addr[64];
static uint32_t log_n;
static uint32_t dack_in;
static uint32_t dack_out[16];
static uint32_t dack_n;
static uint32_t resets;
static uint32_t errors;

static uint32_t bus_rd(void *o, uint32_t a, uint32_t size)
{
    (void)o;
    uint32_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v = v << 8 | bus_ram[(a + i) & 0xFFFFu];
    return v;
}

static void bus_wr(void *o, uint32_t a, uint32_t size, uint32_t v)
{
    (void)o;
    if (log_n < 64)
        log_addr[log_n++] = a;
    for (uint32_t i = 0; i < size; i++)
        bus_ram[(a + i) & 0xFFFFu] = (uint8_t)(v >> (8u * (size - 1u - i)));
}

static uint32_t t_dack_read(void *o, uint32_t ch, uint32_t size)
{
    (void)o;
    (void)ch;
    (void)size;
    return dack_in++;
}

static void t_dack_write(void *o, uint32_t ch, uint32_t size, uint32_t v)
{
    (void)o;
    (void)ch;
    (void)size;
    if (dack_n < 16)
        dack_out[dack_n++] = v;
}

static uint32_t t_irl_vector(void *o, uint32_t level)
{
    (void)o;
    return 0x50u + level;
}

static void t_reset(void *o, bool manual)
{
    (void)o;
    resets += manual ? 0x100u : 1u;
}

static void t_dma_error(void *o, uint32_t ch)
{
    (void)o;
    errors += 1u + ch;
}

static rl_sched *g_s;

static rl_sh7604 *chip(void)
{
    static rl_sh7604 sh;
    if (g_s)
        rl_sched_destroy(g_s);
    g_s = rl_sched_create(NULL);
    memset(&sh, 0, sizeof sh);
    memset(bus_ram, 0, sizeof bus_ram);
    log_n = dack_in = dack_n = resets = errors = 0;
    sh.ratio = 1;
    sh.bus = (rl_sh7604_bus){.read = bus_rd,
                             .write = bus_wr,
                             .dack_read = t_dack_read,
                             .dack_write = t_dack_write,
                             .irl_vector = t_irl_vector,
                             .reset = t_reset,
                             .dma_error = t_dma_error};
    if (rl_sh7604_init(&sh, g_s) != 0)
        return NULL;
    return &sh;
}

static uint64_t rd(rl_sh7604 *sh, uint32_t o, uint32_t size, uint64_t now) { return rl_sh7604_read(sh, R(o), size, now); }
static void wr(rl_sh7604 *sh, uint32_t o, uint32_t size, uint32_t v, uint64_t now) { rl_sh7604_write(sh, R(o), size, v, now); }

TEST(sh7604_power_on_values_are_the_manuals)
{
    rl_sh7604 *sh = chip();
    CHECK(sh != NULL);
    CHECK_EQ(rd(sh, 0xE0, 2, 0), 0x8000);
    CHECK_EQ(rd(sh, 0x10, 1, 0), 0x01);
    CHECK_EQ(rd(sh, 0x14, 1, 0), 0xFF);
    CHECK_EQ(rd(sh, 0x17, 1, 0), 0xE0);
    CHECK_EQ(rd(sh, 0x80, 1, 0), 0x18);
    CHECK_EQ(rd(sh, 0x83, 1, 0), 0x1F);
    CHECK_EQ(rd(sh, 0x91, 1, 0), 0x60);
    CHECK_EQ(rd(sh, 0x1E0, 4, 0), 0x03F0);
    CHECK_EQ(rd(sh, 0x1E2, 2, 0), 0x03F0);
    CHECK_EQ(rd(sh, 0x1E4, 4, 0), 0x00FC);
    CHECK_EQ(rd(sh, 0x1E8, 4, 0), 0xAAFF);
    CHECK_EQ(rd(sh, 0x1B0, 4, 0), 0);
    CHECK_EQ(rl_sh7604_level(sh), 0);
    sh->slave = true;
    CHECK_EQ(rd(sh, 0x1E0, 4, 0), 0x83F0);
}

TEST(sh7604_register_access_rules)
{
    rl_sh7604 *sh = chip();
    wr(sh, 0xE2, 2, 0xFFFF, 0);
    CHECK_EQ(rd(sh, 0xE2, 2, 0), 0xFFF0);
    CHECK_EQ(rd(sh, 0xE2, 1, 0), 0xFF);
    CHECK_EQ(rd(sh, 0xE3, 1, 0), 0xF0);
    wr(sh, 0xE3, 1, 0x00, 0);
    CHECK_EQ(rd(sh, 0xE2, 2, 0), 0xFF00);
    wr(sh, 0x62, 2, 0xFFFF, 0);
    CHECK_EQ(rd(sh, 0x62, 2, 0), 0x7F7F);
    wr(sh, 0x68, 2, 0xFFFF, 0);
    CHECK_EQ(rd(sh, 0x68, 2, 0), 0x7F00);
    wr(sh, 0xE0, 2, 0x7FFF, 0);
    CHECK_EQ(rd(sh, 0xE0, 2, 0), 0x8101);
    wr(sh, 0x1E4, 4, 0x00001234, 0);
    CHECK_EQ(rd(sh, 0x1E4, 4, 0), 0x00FC);
    wr(sh, 0x1E6, 2, 0x1234, 0);
    CHECK_EQ(rd(sh, 0x1E4, 4, 0), 0x00FC);
    wr(sh, 0x1E4, 4, 0xA55A1234, 0);
    CHECK_EQ(rd(sh, 0x1E4, 4, 0), 0x1234);
    wr(sh, 0x180, 4, 0x06001000, 0);
    CHECK_EQ(rd(sh, 0x180, 4, 0), 0x06001000);
    wr(sh, 0x188, 4, 0xFF000010, 0);
    CHECK_EQ(rd(sh, 0x188, 4, 0), 0x10);
    wr(sh, 0x18C, 2, 0x1234, 0);
    CHECK_EQ(rd(sh, 0x18C, 4, 0), 0);
    wr(sh, 0x18C, 4, 0xFFFF0006, 0);
    CHECK_EQ(rd(sh, 0x18C, 4, 0), 0x0004);
    wr(sh, 0x100, 2, 0x55, 0);
    wr(sh, 0x100, 4, 0x77, 0);
    CHECK_EQ(rd(sh, 0x100, 4, 0), 0x77);
    wr(sh, 0x10A, 2, 0x0003, 0);
    CHECK_EQ(rd(sh, 0x108, 4, 0), 3);
    wr(sh, 0x80, 1, 0x3F, 0);
    CHECK_EQ(rd(sh, 0x80, 1, 0), 0x18);
    wr(sh, 0x80, 4, 0xA53F, 0);
    CHECK_EQ(rd(sh, 0x80, 1, 0), 0x18);
    wr(sh, 0x80, 2, 0x5A42, 0);
    CHECK_EQ(rd(sh, 0x81, 1, 0), 0x42);
    wr(sh, 0x82, 2, 0x5A60, 0);
    CHECK_EQ(rd(sh, 0x83, 1, 0), 0x7F);
    wr(sh, 0x92, 1, 0xFF, 0);
    CHECK_EQ(rd(sh, 0x92, 1, 0), 0xCF);
    wr(sh, 0x02, 1, 0x30, 0);
    CHECK_EQ(rd(sh, 0x02, 1, 0), 0x30);
}

TEST(sh7604_frt_16_bit_registers_go_through_temp)
{
    rl_sh7604 *sh = chip();
    wr(sh, 0x12, 1, 0xAA, 0);
    CHECK_EQ(rd(sh, 0x12, 1, 0), 0x00);
    wr(sh, 0x12, 1, 0xAA, 0);
    wr(sh, 0x13, 1, 0x55, 0);
    CHECK_EQ(rd(sh, 0x12, 1, 0), 0xAA);
    CHECK_EQ(rd(sh, 0x13, 1, 0), 0x55);
    wr(sh, 0x14, 1, 0x12, 0);
    wr(sh, 0x15, 1, 0x34, 0);
    wr(sh, 0x17, 1, 0x10, 0);
    wr(sh, 0x14, 1, 0x56, 0);
    wr(sh, 0x15, 1, 0x78, 0);
    CHECK_EQ(rd(sh, 0x14, 1, 0) << 8 | rd(sh, 0x15, 1, 0), 0x5678);
    wr(sh, 0x17, 1, 0x00, 0);
    CHECK_EQ(rd(sh, 0x14, 1, 0) << 8 | rd(sh, 0x15, 1, 0), 0x1234);
    CHECK_EQ(sh->ocra, 0x1234);
    CHECK_EQ(sh->ocrb, 0x5678);
    CHECK_EQ(rd(sh, 0x12, 2, 0), 0xAA55);
}

TEST(sh7604_intc_picks_the_highest_level_then_the_default_order)
{
    rl_sh7604 *sh = chip();
    wr(sh, 0xE2, 2, 0x5500, 0);
    wr(sh, 0x10C, 4, 0x41, 0);
    wr(sh, 0x1A0, 4, 0x42, 0);
    wr(sh, 0x1A8, 4, 0x43, 0);
    sh->dvcr = 3;
    sh->dma[0].chcr = 0x6;
    sh->dma[1].chcr = 0x6;
    CHECK_EQ(rl_sh7604_pending(sh), 7u);
    CHECK_EQ(rl_sh7604_level(sh), 5);
    CHECK_EQ(rl_sh7604_ack(sh, 5), 0x41);
    sh->dvcr = 2;
    CHECK_EQ(rl_sh7604_ack(sh, 5), 0x42);
    sh->dma[0].chcr = 0;
    CHECK_EQ(rl_sh7604_ack(sh, 5), 0x43);
    wr(sh, 0x60, 2, 0x0900, 0);
    wr(sh, 0x66, 2, 0x2122, 0);
    wr(sh, 0x68, 2, 0x2300, 0);
    sh->tier = 0x8F;
    sh->ftcsr = 0x82;
    CHECK_EQ(rl_sh7604_level(sh), 9);
    CHECK_EQ(rl_sh7604_ack(sh, 9), 0x21);
    sh->ftcsr = 0x0A;
    CHECK_EQ(rl_sh7604_ack(sh, 9), 0x22);
    sh->ftcsr = 0x02;
    CHECK_EQ(rl_sh7604_ack(sh, 9), 0x23);
    rl_sh7604_irl(sh, 12, 0);
    CHECK_EQ(rl_sh7604_level(sh), 12);
    CHECK_EQ(rl_sh7604_ack(sh, 12), 70);
    wr(sh, 0xE0, 2, 0x0001, 0);
    CHECK_EQ(rl_sh7604_ack(sh, 12), 0x5C);
    rl_sh7604_irl(sh, 0, 0);
    CHECK_EQ(rl_sh7604_level(sh), 9);
    CHECK_EQ(rl_sh7604_ack(sh, 16), RL_SH_VEC_NMI);
}

TEST(sh7604_nmi_edge_follows_nmie_and_sets_nmif)
{
    rl_sh7604 *sh = chip();
    CHECK(!rl_sh7604_nmi(sh, true, 0));
    CHECK(rl_sh7604_nmi(sh, false, 0));
    CHECK_EQ(rd(sh, 0xE0, 2, 0) & 0x8000u, 0);
    wr(sh, 0x1B0, 4, 0, 0);
    CHECK_EQ(rd(sh, 0x1B0, 4, 0), 2);
    wr(sh, 0x1B0, 4, 0, 0);
    CHECK_EQ(rd(sh, 0x1B0, 4, 0), 0);
    wr(sh, 0xE0, 2, 0x0100, 0);
    CHECK(rl_sh7604_nmi(sh, true, 0));
    CHECK(!rl_sh7604_nmi(sh, false, 0));
}

TEST(sh7604_frt_compare_match_a_in_clocks_with_clear)
{
    rl_sh7604 *sh = chip();
    wr(sh, 0x60, 2, 0x0A00, 0);
    wr(sh, 0x66, 2, 0x0033, 0);
    wr(sh, 0x14, 1, 0x00, 0);
    wr(sh, 0x15, 1, 10, 0);
    wr(sh, 0x11, 1, 0x01, 0);
    wr(sh, 0x10, 1, 0x08, 0);
    wr(sh, 0x16, 1, 0x00, 0);
    CHECK(rl_event_queued(&sh->frt_ev));
    CHECK_EQ(sh->frt_ev.when, 88);
    rl_sh7604_catch_up(sh, 87);
    CHECK_EQ(sh->frc, 10);
    CHECK_EQ(sh->ftcsr & 0x08u, 0);
    CHECK_EQ(rl_sh7604_level(sh), 0);
    rl_sh7604_catch_up(sh, 88);
    CHECK_EQ(sh->frc, 0);
    CHECK_EQ(sh->ftcsr & 0x08u, 0x08);
    CHECK_EQ(rl_sh7604_level(sh), 10);
    CHECK_EQ(rl_sh7604_ack(sh, 10), 0x33);
    CHECK(!rl_event_queued(&sh->frt_ev));
    CHECK_EQ(rd(sh, 0x11, 1, 100), 0x09);
    wr(sh, 0x11, 1, 0x01, 100);
    CHECK_EQ(rl_sh7604_level(sh), 0);
    CHECK_EQ(sh->frt_ev.when, 176);
    rl_sh7604_catch_up(sh, 88 + 11 * 8 * 3);
    CHECK_EQ(sh->frc, 0);
    CHECK_EQ(sh->ftcsr & 0x08u, 0x08);
}

TEST(sh7604_frt_overflow_in_clocks_at_each_divider)
{
    static const uint32_t div[3] = {8, 32, 128};
    for (uint32_t cks = 0; cks < 3; cks++) {
        rl_sh7604 *sh = chip();
        wr(sh, 0x60, 2, 0x0300, 0);
        wr(sh, 0x12, 1, 0xFF, 0);
        wr(sh, 0x13, 1, 0xFE, 0);
        wr(sh, 0x10, 1, 0x02, 0);
        wr(sh, 0x16, 1, cks, 0);
        CHECK_EQ(sh->frt_ev.when, 2 * div[cks]);
        rl_sh7604_catch_up(sh, 2 * div[cks] - 1);
        CHECK_EQ(sh->ftcsr & 0x02u, 0);
        CHECK_EQ(sh->frc, 0xFFFF);
        rl_sh7604_catch_up(sh, 2 * div[cks]);
        CHECK_EQ(sh->ftcsr & 0x02u, 0x02);
        CHECK_EQ(sh->frc, 0);
        CHECK_EQ(rl_sh7604_level(sh), 3);
    }
}

TEST(sh7604_frt_input_capture_takes_the_counter)
{
    rl_sh7604 *sh = chip();
    wr(sh, 0x16, 1, 0x80, 0);
    rl_sh7604_fti(sh, true, 80);
    CHECK_EQ(sh->ficr, 10);
    CHECK_EQ(rd(sh, 0x11, 1, 80) & 0x80u, 0x80);
    CHECK_EQ(rd(sh, 0x18, 1, 80), 0);
    CHECK_EQ(rd(sh, 0x19, 1, 80), 10);
    rl_sh7604_fti(sh, false, 160);
    CHECK_EQ(sh->ficr, 10);
}

TEST(sh7604_wdt_interval_timer_interrupts_every_256_counts)
{
    rl_sh7604 *sh = chip();
    wr(sh, 0xE2, 2, 0x0070, 0);
    wr(sh, 0xE4, 2, 0x4400, 0);
    wr(sh, 0x80, 2, 0xA521, 0);
    CHECK_EQ(rd(sh, 0x80, 1, 0), 0x39);
    CHECK_EQ(sh->wdt_ev.when, 256 * 64);
    rl_sh7604_catch_up(sh, 256 * 64 - 1);
    CHECK_EQ(rd(sh, 0x81, 1, 256 * 64 - 1), 255);
    CHECK_EQ(rl_sh7604_level(sh), 0);
    rl_sh7604_catch_up(sh, 256 * 64);
    CHECK_EQ(rl_sh7604_level(sh), 7);
    CHECK_EQ(rl_sh7604_ack(sh, 7), 0x44);
    CHECK_EQ(rd(sh, 0x80, 1, 256 * 64) & 0x80u, 0x80);
    wr(sh, 0x80, 2, 0xA521, 256 * 64 + 64 * 3);
    CHECK_EQ(rl_sh7604_level(sh), 0);
    CHECK_EQ(rd(sh, 0x81, 1, 256 * 64 + 64 * 3), 3);
    wr(sh, 0x80, 2, 0x5A00, 20000);
    CHECK_EQ(rd(sh, 0x81, 1, 20031), 0);
    CHECK_EQ(rd(sh, 0x81, 1, 20032), 1);
    wr(sh, 0x80, 2, 0xA501, 20100);
    CHECK_EQ(rd(sh, 0x81, 1, 30000), 0);
}

TEST(sh7604_wdt_watchdog_overflow_resets_through_the_bus)
{
    rl_sh7604 *sh = chip();
    wr(sh, 0x82, 2, 0x5A40, 0);
    wr(sh, 0x80, 2, 0xA560, 0);
    rl_sh7604_catch_up(sh, 511);
    CHECK_EQ(resets, 0);
    rl_sh7604_catch_up(sh, 512);
    CHECK_EQ(resets, 1);
    CHECK_EQ(rd(sh, 0x83, 1, 512), 0xDF);
    CHECK_EQ(rd(sh, 0x80, 1, 512), 0x18);
    wr(sh, 0x82, 2, 0xA500, 600);
    CHECK_EQ(rd(sh, 0x83, 1, 600), 0x5F);
}

TEST(sh7604_divu_32_and_64_bit_results_and_the_busy_time)
{
    rl_sh7604 *sh = chip();
    wr(sh, 0x100, 4, 7, 0);
    wr(sh, 0x104, 4, (uint32_t)-100, 10);
    CHECK(sh->busy);
    CHECK_EQ(rd(sh, 0x114, 4, 49), (uint32_t)-14);
    CHECK_EQ(sh->div_stall_ticks, 0);
    CHECK_EQ(rd(sh, 0x110, 4, 49), (uint32_t)-2);
    CHECK_EQ(rd(sh, 0x104, 4, 49), (uint32_t)-14);
    wr(sh, 0x100, 4, 3, 100);
    wr(sh, 0x110, 4, 1, 100);
    wr(sh, 0x114, 4, 0, 100);
    CHECK_EQ(rd(sh, 0x114, 4, 101), 0x55555555u);
    CHECK_EQ(sh->div_stall_ticks, 38);
    CHECK_EQ(rd(sh, 0x110, 4, 101), 1);
    CHECK_EQ(rd(sh, 0x108, 4, 200) & 1u, 0);
}

TEST(sh7604_divu_overflow_sets_ovf_and_saturates_without_the_interrupt)
{
    rl_sh7604 *sh = chip();
    wr(sh, 0x100, 4, 0, 0);
    wr(sh, 0x104, 4, 1234, 0);
    CHECK_EQ(sh->done, 6);
    CHECK_EQ(rd(sh, 0x114, 4, 6), 0x7FFFFFFFu);
    CHECK_EQ(rd(sh, 0x108, 4, 6), 1);
    CHECK_EQ(rl_sh7604_level(sh), 0);
    wr(sh, 0x100, 4, 2, 10);
    wr(sh, 0x110, 4, (uint32_t)-4, 10);
    wr(sh, 0x114, 4, 0, 10);
    CHECK_EQ(rd(sh, 0x114, 4, 16), 0x80000000u);
    wr(sh, 0x108, 4, 2, 20);
    wr(sh, 0xE2, 2, 0xC000, 20);
    wr(sh, 0x10C, 4, 0x60, 20);
    wr(sh, 0x100, 4, (uint32_t)-1, 20);
    wr(sh, 0x110, 4, 0x80000000u, 20);
    wr(sh, 0x114, 4, 0, 20);
    CHECK_EQ(rl_sh7604_level(sh), 0);
    CHECK_EQ(rd(sh, 0x114, 4, 26), 0);
    CHECK_EQ(rd(sh, 0x108, 4, 26), 3);
    CHECK_EQ(rl_sh7604_level(sh), 12);
    CHECK_EQ(rl_sh7604_ack(sh, 12), 0x60);
}

static void dma_setup(rl_sh7604 *sh, uint32_t ch, uint32_t sar, uint32_t dar, uint32_t tcr)
{
    uint32_t b = 0x180u + 0x10u * ch;
    wr(sh, b, 4, sar, 0);
    wr(sh, b + 4u, 4, dar, 0);
    wr(sh, b + 8u, 4, tcr, 0);
}

TEST(sh7604_dmac_auto_request_dual_address_with_the_end_interrupt)
{
    rl_sh7604 *sh = chip();
    for (uint32_t i = 0; i < 16; i++)
        bus_ram[0x100 + i] = (uint8_t)(i + 1);
    wr(sh, 0xE2, 2, 0x0600, 0);
    wr(sh, 0x1A0, 4, 0x48, 0);
    dma_setup(sh, 0, 0x100, 0x200, 4);
    wr(sh, 0x1B0, 4, 1, 0);
    wr(sh, 0x18C, 4, 0x5A05, 10);
    CHECK_EQ(sh->dma_ev.when, 18);
    rl_sh7604_catch_up(sh, 17);
    CHECK_EQ(rd(sh, 0x188, 4, 17), 1);
    CHECK_EQ(rl_sh7604_level(sh), 0);
    rl_sh7604_catch_up(sh, 18);
    CHECK_EQ(rd(sh, 0x188, 4, 18), 0);
    CHECK_EQ(memcmp(bus_ram + 0x200, bus_ram + 0x100, 16), 0);
    CHECK_EQ(rd(sh, 0x180, 4, 18), 0x110);
    CHECK_EQ(rd(sh, 0x184, 4, 18), 0x210);
    CHECK_EQ(rd(sh, 0x18C, 4, 18), 0x5A07);
    CHECK_EQ(rl_sh7604_level(sh), 6);
    CHECK_EQ(rl_sh7604_ack(sh, 6), 0x48);
    wr(sh, 0x18C, 4, 0x5A04, 20);
    CHECK_EQ(rl_sh7604_level(sh), 0);
}

TEST(sh7604_dmac_address_modes_and_sizes)
{
    rl_sh7604 *sh = chip();
    for (uint32_t i = 0; i < 64; i++)
        bus_ram[0x100 + i] = (uint8_t)(0x80 + i);
    dma_setup(sh, 0, 0x103, 0x300, 4);
    wr(sh, 0x1B0, 4, 1, 0);
    wr(sh, 0x18C, 4, 0x2201, 0);
    rl_sh7604_catch_up(sh, 100);
    CHECK_EQ(bus_ram[0x300], 0x80);
    CHECK_EQ(log_n, 4);
    CHECK_EQ(rd(sh, 0x180, 4, 100), 0xFF);
    CHECK_EQ(rd(sh, 0x184, 4, 100), 0x300);
    log_n = 0;
    dma_setup(sh, 0, 0x100, 0x400, 8);
    wr(sh, 0x18C, 4, 0, 100);
    wr(sh, 0x18C, 4, 0, 100);
    rd(sh, 0x18C, 4, 100);
    wr(sh, 0x18C, 4, 0x5E01, 100);
    CHECK_EQ(sh->dma_ev.when, 116);
    rl_sh7604_catch_up(sh, 108);
    CHECK_EQ(log_n, 4);
    rl_sh7604_catch_up(sh, 116);
    CHECK_EQ(log_n, 8);
    CHECK_EQ(memcmp(bus_ram + 0x400, bus_ram + 0x100, 32), 0);
    CHECK_EQ(rd(sh, 0x180, 4, 116), 0x120);
    CHECK_EQ(rd(sh, 0x184, 4, 116), 0x420);
    log_n = 0;
    dma_setup(sh, 1, 0x100, 0x500, 2);
    wr(sh, 0x19C, 4, 0x8601, 200);
    rl_sh7604_catch_up(sh, 300);
    CHECK_EQ(log_n, 2);
    CHECK_EQ(log_addr[0], 0x500);
    CHECK_EQ(log_addr[1], 0x4FE);
}

TEST(sh7604_dmac_single_address_reaches_the_dack_device)
{
    rl_sh7604 *sh = chip();
    bus_ram[0x100] = 0x11;
    bus_ram[0x101] = 0x22;
    dma_setup(sh, 0, 0x100, 0x600, 2);
    wr(sh, 0x1B0, 4, 1, 0);
    wr(sh, 0x18C, 4, 0x1209, 0);
    CHECK_EQ(sh->dma_ev.when, 2);
    rl_sh7604_catch_up(sh, 2);
    CHECK_EQ(dack_n, 2);
    CHECK_EQ(dack_out[0], 0x11);
    CHECK_EQ(dack_out[1], 0x22);
    dack_in = 0x40;
    dma_setup(sh, 1, 0, 0x600, 3);
    wr(sh, 0x19C, 4, 0x4309, 10);
    rl_sh7604_catch_up(sh, 20);
    CHECK_EQ(bus_ram[0x600], 0x40);
    CHECK_EQ(bus_ram[0x601], 0x41);
    CHECK_EQ(bus_ram[0x602], 0x42);
}

TEST(sh7604_dmac_external_requests_by_level_and_by_edge)
{
    rl_sh7604 *sh = chip();
    dma_setup(sh, 0, 0x100, 0x700, 8);
    wr(sh, 0x1B0, 4, 1, 0);
    wr(sh, 0x18C, 4, 0x5001, 0);
    rl_sh7604_catch_up(sh, 100);
    CHECK_EQ(log_n, 0);
    rl_sh7604_dreq(sh, 0, false, 100);
    rl_sh7604_catch_up(sh, 106);
    CHECK_EQ(log_n, 3);
    rl_sh7604_dreq(sh, 0, true, 106);
    rl_sh7604_catch_up(sh, 200);
    CHECK_EQ(log_n, 3);
    log_n = 0;
    dma_setup(sh, 1, 0x100, 0x800, 8);
    wr(sh, 0x19C, 4, 0x5061, 200);
    rl_sh7604_dreq(sh, 1, true, 210);
    rl_sh7604_catch_up(sh, 300);
    CHECK_EQ(log_n, 1);
    rl_sh7604_dreq(sh, 1, false, 300);
    rl_sh7604_dreq(sh, 1, true, 301);
    rl_sh7604_dreq(sh, 1, false, 302);
    rl_sh7604_dreq(sh, 1, true, 303);
    rl_sh7604_catch_up(sh, 400);
    CHECK_EQ(log_n, 3);
    CHECK_EQ(rd(sh, 0x198, 4, 400), 5);
}

TEST(sh7604_dmac_round_robin_alternates_and_fixed_prefers_channel_0)
{
    rl_sh7604 *sh = chip();
    dma_setup(sh, 0, 0x100, 0x1000, 2);
    dma_setup(sh, 1, 0x100, 0x2000, 2);
    wr(sh, 0x18C, 4, 0x5201, 0);
    wr(sh, 0x19C, 4, 0x5201, 0);
    wr(sh, 0x1B0, 4, 9, 0);
    rl_sh7604_catch_up(sh, 100);
    CHECK_EQ(log_n, 4);
    CHECK_EQ(log_addr[0], 0x2000);
    CHECK_EQ(log_addr[1], 0x1000);
    CHECK_EQ(log_addr[2], 0x2001);
    CHECK_EQ(log_addr[3], 0x1001);
    rl_sh7604 *f = chip();
    dma_setup(f, 0, 0x100, 0x1000, 2);
    dma_setup(f, 1, 0x100, 0x2000, 2);
    wr(f, 0x18C, 4, 0x5201, 0);
    wr(f, 0x19C, 4, 0x5201, 0);
    wr(f, 0x1B0, 4, 1, 0);
    rl_sh7604_catch_up(f, 100);
    CHECK_EQ(log_addr[0], 0x1000);
    CHECK_EQ(log_addr[1], 0x1001);
    CHECK_EQ(log_addr[2], 0x2000);
}

TEST(sh7604_dmac_misaligned_address_sets_ae_and_stops)
{
    rl_sh7604 *sh = chip();
    dma_setup(sh, 0, 0x101, 0x200, 4);
    wr(sh, 0x1B0, 4, 1, 0);
    wr(sh, 0x18C, 4, 0x5601, 0);
    rl_sh7604_catch_up(sh, 100);
    CHECK_EQ(log_n, 0);
    CHECK_EQ(errors, 1);
    CHECK_EQ(rd(sh, 0x1B0, 4, 100), 5);
    CHECK_EQ(rd(sh, 0x18C, 4, 100) & 2u, 0);
}

TEST(sh7604_cache_address_array_purges_and_data_array)
{
    rl_sh7604 *sh = chip();
    uint64_t aa = RL_SH7604_ADDRESS_ARRAY;
    wr(sh, 0x92, 1, 0x40, 0);
    rl_sh7604_write(sh, aa | 0x06001C30u | 4u, 4, 0, 0);
    CHECK_EQ(rl_sh7604_read(sh, aa | 0x30u, 4, 0), 0x06001C04u);
    wr(sh, 0x92, 1, 0x80, 0);
    CHECK_EQ(rl_sh7604_read(sh, aa | 0x30u, 4, 0), 0);
    rl_sh7604_write(sh, aa | 0x06002C30u | 4u, 4, 0, 0);
    rl_sh7604_write(sh, RL_SH7604_PURGE | 0x06001C38u, 4, 0, 0);
    wr(sh, 0x92, 1, 0x40, 0);
    CHECK_EQ(rl_sh7604_read(sh, aa | 0x30u, 4, 0), 0x06001C00u);
    wr(sh, 0x92, 1, 0x80, 0);
    CHECK_EQ(rl_sh7604_read(sh, aa | 0x30u, 4, 0), 0x06002C04u);
    wr(sh, 0x92, 1, 0x90, 0);
    CHECK_EQ(rd(sh, 0x92, 1, 0), 0x80);
    CHECK_EQ(rl_sh7604_read(sh, aa | 0x30u, 4, 0), 0x06002C00u);
    rl_sh7604_write(sh, RL_SH7604_DATA_ARRAY | 0x7FCu, 4, 0xDEADBEEFu, 0);
    CHECK_EQ(rl_sh7604_read(sh, RL_SH7604_DATA_ARRAY | 0x7FEu, 2, 0), 0xBEEF);
    CHECK_EQ(rl_sh7604_read(sh, RL_SH7604_DATA_ARRAY | 0x7FCu, 1, 0), 0xDE);
    CHECK_EQ(rl_sh7604_read(sh, RL_SH7604_DATA_ARRAY | 0x10007FCu, 4, 0), 0xDEADBEEFu);
    rl_sh7604_write(sh, RL_SH7604_DATA_ARRAY | 0x7FFu, 1, 0x11, 0);
    CHECK_EQ(rl_sh7604_read(sh, RL_SH7604_DATA_ARRAY | 0x7FCu, 4, 0), 0xDEADBE11u);
}

TEST(sh7604_maps_its_regions_on_the_scheduler)
{
    rl_sh7604 *sh = chip();
    CHECK_EQ(rl_sh7604_map(sh, g_s, 0), 0);
    rl_sched_cpu *k = rl_sched_add_cpu(g_s, 1);
    CHECK(k != NULL);
    rl_sched_write(k, R(0x92), 1, 0x01);
    CHECK_EQ(sh->ccr, 0x01);
    rl_sched_write(k, RL_SH7604_DATA_ARRAY | 4u, 4, 0x12345678u);
    CHECK_EQ(rl_sched_read(k, RL_SH7604_DATA_ARRAY | 4u, 4), 0x12345678u);
    CHECK_EQ(rl_sched_read(k, R(0xE0), 2), 0x8000);
}

static const rl_guest_desc test_guest = {
    .name = "sh7604-test",
    .page_size = 0x1000,
    .address_bits = 34,
    .tick_hz = 28636360,
};

TEST(sh7604_interrupt_acceptance_against_the_mask_and_sleep_wake)
{
    rl_sh7604 *sh = chip();
    CHECK(rl_core_init(&test_guest, rl_sh_cpu()) == 0);
    rl_units_reset();
    struct rl_thread *t = rl_thread_alloc();
    rl_sched_cpu *k = rl_sched_add_cpu(g_s, 1);
    CHECK(t != NULL && k != NULL);
    static rl_sh_ints ints;
    rl_sh7604_bind(sh, t->ctx, &ints, 3);
    CHECK_EQ(rl_sh_attach(k, t, &ints), 0);
    rl_ctx *c = t->ctx;
    rl_sched_run(k);
    wr(sh, 0x60, 2, 0x0800, 0);
    wr(sh, 0x68, 2, 0x5500, 0);
    wr(sh, 0x12, 1, 0xFF, 0);
    wr(sh, 0x13, 1, 0x00, 0);
    wr(sh, 0x10, 1, 0x02, 0);
    wr(sh, 0x16, 1, 0x00, 0);
    c->imask = 8;
    rl_sh7604_catch_up(sh, 256 * 8);
    CHECK_EQ(rl_sh7604_level(sh), 8);
    CHECK_EQ(c->irq_level, 8);
    CHECK_EQ(rl_sh_deliverable(c), 0);
    CHECK(!(rl_sched_pending(k) & (1ull << 3)));
    c->imask = 7;
    CHECK_EQ(rl_sh_deliverable(c), 8);
    CHECK_EQ(ints.ack(ints.opaque, 8), 0x55);
    wr(sh, 0x11, 1, 0, 256 * 8);
    rd(sh, 0x11, 1, 256 * 8);
    wr(sh, 0x11, 1, 0, 256 * 8);
    CHECK_EQ(c->irq_level, 0);
    uint64_t before = rl_sched_cycles(k);
    rl_sh_sleep(c, NULL);
    CHECK_EQ(c->pstate, 0);
    CHECK_EQ(c->irq_level, 8);
    CHECK_EQ(rl_sched_cycles(k), 256 * 8 + 65536 * 8);
    CHECK(rl_sched_cycles(k) > before);
    CHECK(rl_sched_pending(k) & (1ull << 3));
    rl_sched_destroy(g_s);
    g_s = NULL;
    rl_thread_free(t);
}
