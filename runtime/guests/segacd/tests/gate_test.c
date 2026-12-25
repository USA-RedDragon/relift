/**
 * @file gate_test.c
 * @brief The Sega CD gate array: register masks, the Word RAM handshake in
 * both modes, PRG-RAM banking and write protect, the communication flags and
 * words, sub interrupt masking and priority, the timer period, the stopwatch,
 * the font expander, the 1M dot and cell mappings, and the forwarded ranges.
 */
#include "gate.h"
#include "runner.h"

#include <string.h>

typedef struct {
    unsigned ipl;
    unsigned ipl_calls;
    unsigned main_irq2;
    unsigned sub_resets;
    unsigned peripheral_resets;
    uint32_t cdc_addr;
    unsigned cdc_reads;
    unsigned cdc_writes;
    uint32_t cdd_addr;
    unsigned cdd_writes;
    uint32_t asic_addr;
    unsigned asic_writes;
    uint32_t pcm_addr;
    uint8_t pcm_value;
} events;

static segacd_gate dev;
static events ev;

static void on_ipl(void *u, unsigned level)
{
    events *e = u;
    e->ipl = level;
    e->ipl_calls++;
}

static void on_irq2(void *u)
{
    ((events *)u)->main_irq2++;
}

static void on_sub_reset(void *u)
{
    ((events *)u)->sub_resets++;
}

static void on_peripheral_reset(void *u)
{
    ((events *)u)->peripheral_resets++;
}

static uint16_t on_cdc_read(void *u, uint32_t a, bool up, bool lo, uint16_t d)
{
    events *e = u;
    (void)up;
    (void)lo;
    (void)d;
    e->cdc_addr = a;
    e->cdc_reads++;
    return 0xC0DE;
}

static void on_cdc_write(void *u, uint32_t a, bool up, bool lo, uint16_t d)
{
    events *e = u;
    (void)up;
    (void)lo;
    (void)d;
    e->cdc_addr = a;
    e->cdc_writes++;
}

static uint16_t on_cdd_read(void *u, uint32_t a, bool up, bool lo, uint16_t d)
{
    (void)up;
    (void)lo;
    (void)d;
    ((events *)u)->cdd_addr = a;
    return 0xCDD0;
}

static void on_cdd_write(void *u, uint32_t a, bool up, bool lo, uint16_t d)
{
    events *e = u;
    (void)up;
    (void)lo;
    (void)d;
    e->cdd_addr = a;
    e->cdd_writes++;
}

static uint16_t on_asic_read(void *u, uint32_t a, bool up, bool lo, uint16_t d)
{
    (void)up;
    (void)lo;
    (void)d;
    ((events *)u)->asic_addr = a;
    return 0xA51C;
}

static void on_asic_write(void *u, uint32_t a, bool up, bool lo, uint16_t d)
{
    events *e = u;
    (void)up;
    (void)lo;
    (void)d;
    e->asic_addr = a;
    e->asic_writes++;
}

static uint16_t on_pcm_read(void *u, uint32_t a, uint16_t d)
{
    (void)d;
    ((events *)u)->pcm_addr = a;
    return 0x77;
}

static void on_pcm_write(void *u, uint32_t a, uint8_t v)
{
    events *e = u;
    e->pcm_addr = a;
    e->pcm_value = v;
}

static void setup(bool forward)
{
    memset(&ev, 0, sizeof ev);
    segacd_gate_ops ops = {
        .user = &ev,
        .set_sub_ipl = on_ipl,
        .main_irq2 = on_irq2,
        .sub_reset = on_sub_reset,
        .peripheral_reset = on_peripheral_reset,
    };
    if (forward) {
        ops.cdc_read = on_cdc_read;
        ops.cdc_write = on_cdc_write;
        ops.cdd_read = on_cdd_read;
        ops.cdd_write = on_cdd_write;
        ops.asic_read = on_asic_read;
        ops.asic_write = on_asic_write;
        ops.pcm_read = on_pcm_read;
        ops.pcm_write = on_pcm_write;
    }
    segacd_gate_init(&dev, &ops);
    segacd_gate_power(&dev, false);
}

static void mw(uint32_t a, uint16_t d)
{
    segacd_gate_main_io_write(&dev, a, true, true, d);
}

static uint16_t mr(uint32_t a)
{
    return segacd_gate_main_io_read(&dev, a, 0);
}

static void sw(uint32_t a, uint16_t d)
{
    segacd_gate_sub_write(&dev, a, true, true, d);
}

static uint16_t sr(uint32_t a)
{
    return segacd_gate_sub_read(&dev, a, true, true, 0xBEEF);
}

static void sub_mode(unsigned select, unsigned mode, unsigned priority)
{
    sw(0xFF8002, (uint16_t)(select | (mode << 2) | (priority << 3)));
}

TEST(power_leaves_the_sub_cpu_held_and_registers_clear)
{
    setup(false);
    CHECK(segacd_gate_sub_halted(&dev));
    CHECK_EQ(mr(0xA12000), 0);
    CHECK_EQ(mr(0xA12002), 0x0001);
    CHECK_EQ(mr(0xA12006), 0xFFFF);
    CHECK_EQ(sr(0xFF8000), 0x0001);
    CHECK_EQ(sr(0xFF8030), 0);
    CHECK_EQ(sr(0xFF8032), 0);
    CHECK_EQ(ev.sub_resets, 1);
}

TEST(sub_reset_and_bus_request_follow_the_run_and_request_bits)
{
    setup(false);
    mw(0xA12000, 0x0003);
    CHECK_EQ(mr(0xA12000) & 3, 3);
    CHECK(segacd_gate_sub_halted(&dev));
    mw(0xA12000, 0x0001);
    CHECK_EQ(mr(0xA12000) & 3, 1);
    CHECK(!segacd_gate_sub_halted(&dev));
    unsigned before = ev.sub_resets;
    mw(0xA12000, 0x0000);
    CHECK_EQ(ev.sub_resets, before + 1);
    CHECK_EQ(mr(0xA12000) & 3, 2);
    CHECK(segacd_gate_sub_halted(&dev));
    mw(0xA12000, 0x0000);
    CHECK_EQ(ev.sub_resets, before + 1);
}

TEST(the_main_register_block_mirrors_and_masks)
{
    setup(false);
    mw(0xA12006, 0x1234);
    CHECK_EQ(mr(0xA12046), 0x1234);
    CHECK_EQ(mr(0xA120C6), 0x1234);
    mw(0xA12000, 0xFFFF);
    CHECK_EQ(mr(0xA12000), 0x0003);
    CHECK_EQ(mr(0xA12008), 0);
    CHECK_EQ(mr(0xA1200A), 0);
    mw(0xA12002, 0xFFFF);
    CHECK_EQ(mr(0xA12002) & 0xFF00, 0xFF00);
    CHECK_EQ(mr(0xA12002) & 0x00C0, 0x00C0);
    CHECK_EQ(mr(0xA12002) & 0x0038, 0);
}

TEST(the_vector_keeps_across_a_console_reset_only)
{
    setup(false);
    mw(0xA12006, 0xBEEF);
    segacd_gate_power(&dev, true);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x72, 0), 0xBEEF);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x70, 0), 0xFFFF);
    segacd_gate_power(&dev, false);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x72, 0), 0xFFFF);
}

TEST(the_boot_rom_reads_big_endian_and_open_bus_beyond_it)
{
    static const uint8_t rom[8] = {0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0};
    setup(false);
    segacd_gate_set_bios(&dev, rom, sizeof rom);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x000000, 0), 0x1234);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x000006, 0), 0xDEF0);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x000008, 0x4242), 0x4242);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x040000, 0x4242), 0x1234);
}

TEST(prg_ram_window_needs_the_bus_and_is_banked)
{
    setup(false);
    segacd_gate_main_write(&dev, 0x020010, true, true, 0x1111);
    CHECK_EQ(dev.prg[8], 0);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x020010, 0x9999), 0x9999);
    mw(0xA12000, 0x0003);
    segacd_gate_main_write(&dev, 0x020010, true, true, 0x1111);
    CHECK_EQ(dev.prg[8], 0x1111);
    mw(0xA12002, 0x0040);
    CHECK_EQ(mr(0xA12002) & 0xC0, 0x40);
    segacd_gate_main_write(&dev, 0x020010, true, true, 0x2222);
    CHECK_EQ(dev.prg[0x10008], 0x2222);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x020010, 0), 0x2222);
    mw(0xA12002, 0x00C0);
    segacd_gate_main_write(&dev, 0x03FFFE, true, false, 0x7700);
    CHECK_EQ(dev.prg[(3u << 16) | 0xFFFF], 0x7700);
    CHECK_EQ(sr(0x07FFFE), 0x7700);
    mw(0xA12002, 0x0000);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x020010, 0), 0x1111);
}

TEST(prg_ram_byte_lanes_merge)
{
    setup(false);
    mw(0xA12000, 0x0003);
    segacd_gate_main_write(&dev, 0x020000, true, true, 0xAABB);
    segacd_gate_main_write(&dev, 0x020000, false, true, 0x00CC);
    CHECK_EQ(sr(0x000000), 0xAACC);
    segacd_gate_sub_write(&dev, 0x000000, true, false, 0x1100);
    CHECK_EQ(sr(0x000000), 0x11CC);
}

TEST(the_expansion_window_mirrors_above_256_kib)
{
    setup(false);
    segacd_gate_main_write(&dev, 0x200000, true, true, 0x1234);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x240000, 0), 0x1234);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x3C0000, 0), 0x1234);
}

TEST(prg_write_protect_blocks_the_low_sub_addresses)
{
    setup(false);
    mw(0xA12002, 0x0400);
    CHECK_EQ(sr(0xFF8002) >> 8, 4);
    sw(0x0007FE, 0xAAAA);
    sw(0x000800, 0xBBBB);
    CHECK_EQ(sr(0x0007FE), 0);
    CHECK_EQ(sr(0x000800), 0xBBBB);
    mw(0xA12002, 0x0000);
    sw(0x0007FE, 0xAAAA);
    CHECK_EQ(sr(0x0007FE), 0xAAAA);
}

TEST(two_megabit_ownership_handshake)
{
    setup(false);
    CHECK_EQ(mr(0xA12002) & 7, 1);
    CHECK_EQ(sr(0xFF8002) & 7, 1);
    CHECK(!segacd_gate_sub_write(&dev, 0x080000, true, true, 0x1111));
    CHECK_EQ(sr(0x080000), 0xBEEF);
    segacd_gate_main_write(&dev, 0x200000, true, true, 0x5555);
    CHECK_EQ(dev.word[0], 0x5555);

    mw(0xA12002, 0x0002);
    CHECK_EQ(mr(0xA12002) & 7, 2);
    CHECK_EQ(sr(0xFF8002) & 7, 2);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x200000, 0x9999), 0x9999);
    segacd_gate_main_write(&dev, 0x200002, true, true, 0x7777);
    CHECK_EQ(dev.word[1], 0);
    CHECK_EQ(sr(0x080000), 0x5555);
    CHECK(segacd_gate_sub_write(&dev, 0x080002, true, true, 0x6666));
    CHECK_EQ(dev.word[1], 0x6666);

    sw(0xFF8002, 0x0001);
    CHECK_EQ(mr(0xA12002) & 7, 1);
    CHECK_EQ(sr(0xFF8002) & 7, 1);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x200002, 0), 0x6666);
    CHECK(!segacd_gate_sub_write(&dev, 0x080000, true, true, 0x1111));
}

TEST(two_megabit_request_clears_when_the_sub_flips_select)
{
    setup(false);
    mw(0xA12002, 0x0000);
    CHECK(dev.word_switch_request);
    CHECK_EQ(mr(0xA12002) & 2, 0);
    sw(0xFF8002, 0x0001);
    CHECK(!dev.word_switch_request);
}

TEST(one_megabit_mode_reports_select_and_swap_request)
{
    setup(false);
    sub_mode(0, 1, 0);
    CHECK_EQ(mr(0xA12002) & 7, 4);
    CHECK_EQ(sr(0xFF8002) & 7, 4);
    mw(0xA12002, 0x0000);
    CHECK_EQ(mr(0xA12002) & 7, 6);
    CHECK_EQ(sr(0xFF8002) & 7, 6);
    sub_mode(1, 1, 0);
    CHECK_EQ(mr(0xA12002) & 7, 5);
    CHECK_EQ(sr(0xFF8002) & 7, 5);
    sub_mode(0, 1, 2);
    CHECK_EQ(sr(0xFF8002) & 0x1F, 0x14);
}

TEST(one_megabit_main_view_addresses_the_selected_bank)
{
    setup(false);
    sub_mode(0, 1, 0);
    segacd_gate_main_write(&dev, 0x200000, true, true, 0x1111);
    segacd_gate_main_write(&dev, 0x200006, true, true, 0x2222);
    CHECK_EQ(dev.word[0], 0x1111);
    CHECK_EQ(dev.word[6], 0x2222);
    sub_mode(1, 1, 0);
    segacd_gate_main_write(&dev, 0x200000, true, true, 0x3333);
    CHECK_EQ(dev.word[1], 0x3333);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x200000, 0), 0x3333);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x200006, 0), 0);
}

TEST(one_megabit_sub_dot_view_swaps_nibble_order_and_opposite_bank)
{
    setup(false);
    sub_mode(0, 1, 0);
    dev.word[1] = 0xABCD;
    CHECK_EQ(sr(0x080000), 0x0A0B);
    CHECK_EQ(sr(0x080002), 0x0C0D);
    sub_mode(1, 1, 0);
    dev.word[0] = 0x1234;
    CHECK_EQ(sr(0x080000), 0x0102);
    CHECK_EQ(sr(0x080002), 0x0304);
    dev.word[3] = 0x4321;
    sub_mode(0, 1, 0);
    CHECK_EQ(sr(0x080004), 0x0403);
}

TEST(one_megabit_dot_writes_follow_the_priority_mode)
{
    setup(false);
    sub_mode(0, 1, 0);
    sw(0x080000, 0x0F05);
    CHECK_EQ(dev.word[1], 0xF500);
    sw(0x080002, 0x0102);
    CHECK_EQ(dev.word[1], 0xF512);

    sub_mode(0, 1, 1);
    sw(0x080000, 0x0A0B);
    CHECK_EQ(dev.word[1], 0xF512);
    dev.word[1] = 0x0000;
    sw(0x080000, 0x0A00);
    CHECK_EQ(dev.word[1], 0xA000);
    sw(0x080000, 0x0C0D);
    CHECK_EQ(dev.word[1], 0xAD00);

    sub_mode(0, 1, 2);
    sw(0x080000, 0x0000);
    CHECK_EQ(dev.word[1], 0xAD00);
    sw(0x080000, 0x0300);
    CHECK_EQ(dev.word[1], 0x3D00);

    sub_mode(0, 1, 3);
    sw(0x080000, 0x0F0F);
    CHECK_EQ(dev.word[1], 0x3D00);
}

TEST(one_megabit_dot_writes_honor_the_byte_lanes)
{
    setup(false);
    sub_mode(0, 1, 0);
    segacd_gate_sub_write(&dev, 0x080000, false, true, 0x0007);
    CHECK_EQ(dev.word[1], 0x0700);
    segacd_gate_sub_write(&dev, 0x080000, true, false, 0x0900);
    CHECK_EQ(dev.word[1], 0x9700);
}

TEST(one_megabit_cell_image_is_a_plain_word_view)
{
    setup(false);
    CHECK_EQ(sr(0x0C0004), 0xBEEF);
    sw(0x0C0004, 0x1234);
    CHECK_EQ(dev.word[4], 0);
    sub_mode(0, 1, 0);
    sw(0x0C0004, 0x1234);
    CHECK_EQ(dev.word[5], 0x1234);
    CHECK_EQ(sr(0x0C0004), 0x1234);
    sub_mode(1, 1, 0);
    sw(0x0C0004, 0x4321);
    CHECK_EQ(dev.word[4], 0x4321);
    CHECK_EQ(sr(0x0C0004), 0x4321);
}

TEST(one_megabit_main_cell_windows_remap_addresses)
{
    setup(false);
    sub_mode(0, 1, 0);
    segacd_gate_main_write(&dev, 0x220404, true, true, 0x5678);
    CHECK_EQ(dev.word[0x104], 0x5678);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x220404, 0), 0x5678);
    segacd_gate_main_write(&dev, 0x230A04, true, true, 0x1357);
    CHECK_EQ(dev.word[0x10114], 0x1357);
    segacd_gate_main_write(&dev, 0x238204, true, true, 0x2468);
    CHECK_EQ(dev.word[0x18108], 0x2468);
    segacd_gate_main_write(&dev, 0x23C204, true, true, 0x2469);
    CHECK_EQ(dev.word[0x1C110], 0x2469);
}

TEST(vdp_dma_reads_lag_one_access)
{
    setup(false);
    dev.word[0] = 0x1111;
    dev.word[1] = 0x2222;
    dev.word[2] = 0x3333;
    dev.vdp_dma_active = true;
    CHECK_EQ(segacd_gate_main_read(&dev, 0x200000, 0), 0);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x200002, 0), 0x1111);
    CHECK_EQ(segacd_gate_main_read(&dev, 0x200004, 0), 0x2222);
    dev.vdp_dma_active = false;
    CHECK_EQ(segacd_gate_main_read(&dev, 0x200004, 0), 0x3333);
}

TEST(backup_ram_sits_on_odd_bytes_and_mirrors)
{
    setup(false);
    sw(0xFE0001, 0x005A);
    sw(0xFE0003, 0x00A5);
    CHECK_EQ(dev.backup[0], 0x5A);
    CHECK_EQ(dev.backup[1], 0xA5);
    CHECK_EQ(sr(0xFE0001), 0x5A);
    CHECK_EQ(sr(0xFE4001), 0x5A);
    segacd_gate_sub_write(&dev, 0xFE0005, true, false, 0xFF00);
    CHECK_EQ(dev.backup[2], 0);
    CHECK_EQ(segacd_gate_sub_read(&dev, 0xFE0005, true, false, 0x1234), 0x1234);
}

TEST(communication_flags_and_words_cross_the_two_sides)
{
    setup(false);
    segacd_gate_main_io_write(&dev, 0xA1200E, true, false, 0x4200);
    CHECK_EQ(sr(0xFF800E), 0x4200);
    segacd_gate_main_io_write(&dev, 0xA1200E, false, true, 0x0077);
    CHECK_EQ(sr(0xFF800E), 0x4200);
    sw(0xFF800E, 0x0099);
    CHECK_EQ(mr(0xA1200E), 0x4299);
    sw(0xFF800E, 0x4511);
    CHECK_EQ(sr(0xFF800E), 0x4211);

    for (unsigned i = 0; i < 8; i++) {
        mw(0xA12010 + 2 * i, (uint16_t)(0x1000 + i));
        sw(0xFF8020 + 2 * i, (uint16_t)(0x2000 + i));
    }
    for (unsigned i = 0; i < 8; i++) {
        CHECK_EQ(sr(0xFF8010 + 2 * i), 0x1000 + i);
        CHECK_EQ(mr(0xA12020 + 2 * i), 0x2000 + i);
    }
    sw(0xFF8010, 0xFFFF);
    mw(0xA12020, 0xFFFF);
    CHECK_EQ(sr(0xFF8010), 0x1000);
    CHECK_EQ(mr(0xA12020), 0x2000);
    segacd_gate_main_io_write(&dev, 0xA12012, false, true, 0x00EE);
    CHECK_EQ(sr(0xFF8012), 0x10EE);
}

TEST(sub_irq_mask_register_exposes_levels_one_to_six)
{
    setup(false);
    sw(0xFF8032, 0xFFFF);
    CHECK_EQ(sr(0xFF8032), 0x007E);
    segacd_gate_sub_write(&dev, 0xFF8032, true, false, 0x0000);
    CHECK_EQ(sr(0xFF8032), 0x007E);
    sw(0xFF8032, 0x0000);
    CHECK_EQ(sr(0xFF8032), 0);
}

TEST(a_masked_sub_irq_never_becomes_pending)
{
    setup(false);
    unsigned calls = ev.ipl_calls;
    mw(0xA12000, 0x0100);
    CHECK_EQ(mr(0xA12000) & 0x8100, 0);
    CHECK_EQ(ev.ipl, 0);
    CHECK_EQ(ev.ipl_calls, calls);
    sw(0xFF8032, 0x0004);
    CHECK_EQ(mr(0xA12000) & 0x8100, 0x8000);
    mw(0xA12000, 0x0100);
    CHECK_EQ(mr(0xA12000) & 0x8100, 0x8100);
    CHECK_EQ(ev.ipl, 2);
}

TEST(sub_irq_reports_the_highest_pending_level_and_lowers_in_order)
{
    setup(false);
    sw(0xFF8032, 0x007E);
    CHECK(segacd_gate_raise_sub_irq(&dev, 3));
    CHECK_EQ(ev.ipl, 3);
    CHECK(segacd_gate_raise_sub_irq(&dev, 5));
    CHECK_EQ(ev.ipl, 5);
    CHECK(!segacd_gate_raise_sub_irq(&dev, 5));
    CHECK(segacd_gate_raise_sub_irq(&dev, 1));
    CHECK_EQ(ev.ipl, 5);
    unsigned calls = ev.ipl_calls;
    CHECK(segacd_gate_lower_sub_irq(&dev, 1));
    CHECK_EQ(ev.ipl_calls, calls);
    CHECK(segacd_gate_lower_sub_irq(&dev, 5));
    CHECK_EQ(ev.ipl, 3);
    CHECK(!segacd_gate_lower_sub_irq(&dev, 5));
    CHECK(segacd_gate_lower_sub_irq(&dev, 3));
    CHECK_EQ(ev.ipl, 0);
    CHECK(!segacd_gate_raise_sub_irq(&dev, 0));
    CHECK(!segacd_gate_raise_sub_irq(&dev, 7));
    CHECK(!segacd_gate_lower_sub_irq(&dev, 7));
}

TEST(main_irq2_goes_through_the_callback)
{
    setup(false);
    segacd_gate_raise_main_irq2(&dev);
    segacd_gate_raise_main_irq2(&dev);
    CHECK_EQ(ev.main_irq2, 2);
}

TEST(timer_interrupt_period_is_the_programmed_value_plus_one)
{
    setup(false);
    sw(0xFF8032, 0x0008);
    sw(0xFF8030, 0x0003);
    CHECK_EQ(sr(0xFF8030), 3);
    for (unsigned i = 0; i < 3; i++)
        segacd_gate_clock(&dev);
    CHECK_EQ(ev.ipl, 0);
    segacd_gate_clock(&dev);
    CHECK_EQ(ev.ipl, 3);
    segacd_gate_lower_sub_irq(&dev, 3);
    for (unsigned i = 0; i < 3; i++)
        segacd_gate_clock(&dev);
    CHECK_EQ(ev.ipl, 0);
    segacd_gate_clock(&dev);
    CHECK_EQ(ev.ipl, 3);
}

TEST(timer_is_idle_at_zero_and_reloads_on_write)
{
    setup(false);
    sw(0xFF8032, 0x0008);
    for (unsigned i = 0; i < 600; i++)
        segacd_gate_clock(&dev);
    CHECK_EQ(ev.ipl, 0);
    sw(0xFF8030, 0x0001);
    segacd_gate_clock(&dev);
    sw(0xFF8030, 0x0001);
    segacd_gate_clock(&dev);
    CHECK_EQ(ev.ipl, 0);
    segacd_gate_clock(&dev);
    CHECK_EQ(ev.ipl, 3);
}

TEST(timer_with_the_level_masked_counts_without_interrupting)
{
    setup(false);
    sw(0xFF8030, 0x0001);
    for (unsigned i = 0; i < 8; i++)
        segacd_gate_clock(&dev);
    CHECK_EQ(ev.ipl, 0);
    CHECK_EQ(ev.ipl_calls, 0);
}

TEST(stopwatch_counts_twelve_bits_and_clears_from_either_side)
{
    setup(false);
    for (unsigned i = 0; i < 5; i++)
        segacd_gate_clock(&dev);
    CHECK_EQ(mr(0xA1200C), 5);
    CHECK_EQ(sr(0xFF800C), 5);
    sw(0xFF800C, 0x1234);
    CHECK_EQ(sr(0xFF800C), 0);
    for (unsigned i = 0; i < 0x1002; i++)
        segacd_gate_clock(&dev);
    CHECK_EQ(sr(0xFF800C), 2);
    segacd_gate_clear_stopwatch(&dev);
    CHECK_EQ(mr(0xA1200C), 0);
}

TEST(led_and_peripheral_reset_bits)
{
    setup(false);
    sw(0xFF8000, 0x0301);
    CHECK_EQ(sr(0xFF8000), 0x0301);
    CHECK_EQ(ev.peripheral_resets, 0);
    sw(0xFF8000, 0x0100);
    CHECK_EQ(sr(0xFF8000), 0x0101);
    CHECK_EQ(ev.peripheral_resets, 1);
    segacd_gate_sub_write(&dev, 0xFF8000, true, false, 0x0000);
    CHECK_EQ(ev.peripheral_resets, 1);
    CHECK_EQ(sr(0xFF8000), 0x0001);
}

TEST(font_expander_maps_data_bits_to_colour_nibbles)
{
    setup(false);
    sw(0xFF804C, 0x0021);
    CHECK_EQ(sr(0xFF804C), 0x0021);
    sw(0xFF804E, 0x8001);
    CHECK_EQ(sr(0xFF804E), 0x8001);
    CHECK_EQ(sr(0xFF8050), 0x2111);
    CHECK_EQ(sr(0xFF8052), 0x1111);
    CHECK_EQ(sr(0xFF8054), 0x1111);
    CHECK_EQ(sr(0xFF8056), 0x1112);
    sw(0xFF8050, 0xFFFF);
    CHECK_EQ(sr(0xFF8050), 0x2111);
    sw(0xFF804E, 0x0F00);
    CHECK_EQ(sr(0xFF8052), 0x2222);
    CHECK_EQ(sr(0xFF8050), 0x1111);
    sw(0xFF804C, 0x00F0);
    CHECK_EQ(sr(0xFF8052), 0xFFFF);
    CHECK_EQ(sr(0xFF8054), 0x0000);
    segacd_gate_sub_write(&dev, 0xFF804E, false, true, 0x00FF);
    CHECK_EQ(sr(0xFF804E), 0x0FFF);
}

TEST(sub_register_block_mirrors_every_512_bytes)
{
    setup(false);
    sw(0xFF8030, 0x0044);
    CHECK_EQ(sr(0xFF8230), 0x0044);
    CHECK_EQ(sr(0xFFFE30), 0x0044);
}

TEST(forwarded_ranges_reach_their_callbacks)
{
    setup(true);
    CHECK_EQ(mr(0xA12004), 0xC0DE);
    CHECK_EQ(ev.cdc_addr, 0xA12004);
    CHECK_EQ(sr(0xFF8004), 0xC0DE);
    CHECK_EQ(sr(0xFF800A), 0xC0DE);
    CHECK_EQ(ev.cdc_addr, 0xFF800A);
    sw(0xFF8006, 0x0001);
    CHECK_EQ(ev.cdc_writes, 1);
    CHECK_EQ(ev.cdc_addr, 0xFF8006);

    CHECK_EQ(sr(0xFF8036), 0xCDD0);
    CHECK_EQ(sr(0xFF804A), 0xCDD0);
    CHECK_EQ(ev.cdd_addr, 0xFF804A);
    CHECK_EQ(sr(0xFF8068), 0xCDD0);
    CHECK_EQ(sr(0xFF8100), 0xCDD0);
    CHECK_EQ(ev.cdd_addr, 0xFF8100);
    CHECK_EQ(sr(0xFF81FE), 0xCDD0);
    sw(0xFF8042, 0x0005);
    CHECK_EQ(ev.cdd_writes, 1);
    CHECK_EQ(ev.cdd_addr, 0xFF8042);

    CHECK_EQ(sr(0xFF8058), 0xA51C);
    CHECK_EQ(sr(0xFF8066), 0xA51C);
    CHECK_EQ(ev.asic_addr, 0xFF8066);
    sw(0xFF8058, 0x0001);
    sw(0xFF8066, 0x0001);
    CHECK_EQ(ev.asic_writes, 2);
    CHECK_EQ(ev.asic_addr, 0xFF8066);

    CHECK_EQ(sr(0xFF0000), 0x77);
    CHECK_EQ(sr(0xFF3FFE), 0x77);
    CHECK_EQ(ev.pcm_addr, 0xFF3FFE >> 1);
    sw(0xFF2001, 0x00A9);
    CHECK_EQ(ev.pcm_addr, 0xFF2000 >> 1);
    CHECK_EQ(ev.pcm_value, 0xA9);
    ev.pcm_value = 0;
    segacd_gate_sub_write(&dev, 0xFF2001, true, false, 0xFF00);
    CHECK_EQ(ev.pcm_value, 0);
    CHECK_EQ(segacd_gate_sub_read(&dev, 0xFF0000, true, false, 0x1234), 0x1234);
}

TEST(unforwarded_ranges_are_open_bus_and_writes_drop)
{
    setup(false);
    CHECK_EQ(mr(0xA12004), 0);
    CHECK_EQ(sr(0xFF8004), 0xBEEF);
    CHECK_EQ(sr(0xFF8036), 0xBEEF);
    CHECK_EQ(sr(0xFF8058), 0xBEEF);
    CHECK_EQ(sr(0xFF0000), 0xBEEF);
    sw(0xFF8006, 1);
    sw(0xFF8042, 1);
    sw(0xFF8058, 1);
    sw(0xFF0001, 1);
    CHECK_EQ(sr(0xFF8030), 0);
}

TEST(sub_prg_ram_reads_back_and_the_top_of_the_map_decodes)
{
    setup(false);
    sw(0x07FFFE, 0xCAFE);
    CHECK_EQ(sr(0x07FFFE), 0xCAFE);
    CHECK_EQ(dev.prg[SEGACD_PRG_WORDS - 1], 0xCAFE);
    CHECK_EQ(sr(0x0E0000), 0xBEEF);
    CHECK_EQ(sr(0x100000), 0xBEEF);
}
