/**
 * @file mem_test.c
 * @brief The address decode: P0 to P3 to physical, area 3's mirrors, area
 * 0's flash and wave RAM, the 64- and 32-bit video RAM paths and their
 * interleave, the store queues, operand cache RAM, access sizes, the cable
 * on PDTRA, and the named stops of unmapped, misaligned and unimplemented
 * accesses. Expected values follow the SH7750 manual sections 3, 4 and 13.
 */
#include "runner.h"
#include "dc_test.h"

TEST(dc_p0_p1_p2_p3_reach_the_same_ram_byte)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    rl_dc_write32(t.m, 0x8C000100u, 0x11223344u);
    CHECK_EQ(rl_dc_read32(t.m, 0x0C000100u), 0x11223344u);
    CHECK_EQ(rl_dc_read32(t.m, 0xAC000100u), 0x11223344u);
    CHECK_EQ(rl_dc_read32(t.m, 0xCC000100u), 0x11223344u);
    CHECK_EQ(rl_dc_ram(t.m)[0x100], 0x44u);
    CHECK_EQ(rl_dc_read8(t.m, 0x8C000103u), 0x11u);
    CHECK_EQ(rl_dc_read16(t.m, 0x8C000102u), 0x1122u);
    CHECK_EQ(t.stops, 0);
    dct_free(&t);
}

TEST(dc_area3_repeats_every_16_mib)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    rl_dc_write32(t.m, 0x8C000040u, 0xCAFEF00Du);
    CHECK_EQ(rl_dc_read32(t.m, 0x8D000040u), 0xCAFEF00Du);
    CHECK_EQ(rl_dc_read32(t.m, 0x8E000040u), 0xCAFEF00Du);
    CHECK_EQ(rl_dc_read32(t.m, 0x8F000040u), 0xCAFEF00Du);
    rl_dc_write64(t.m, 0x8F000080u, 0x0102030405060708ull);
    CHECK_EQ(rl_dc_read64(t.m, 0x8C000080u), 0x0102030405060708ull);
    CHECK_EQ(rl_dc_read32(t.m, 0x8C000084u), 0x01020304u);
    dct_free(&t);
}

TEST(dc_area0_flash_wave_ram_and_its_mirror)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    rl_dc_flash(t.m)[0x1A000] = 0x5Au;
    CHECK_EQ(rl_dc_read8(t.m, 0xA021A000u), 0x5Au);
    rl_dc_write32(t.m, 0xA0800010u, 0xDEADBEEFu);
    CHECK_EQ(rl_dc_read32(t.m, 0xA0A00010u), 0xDEADBEEFu);
    CHECK_EQ(rl_dc_read32(t.m, 0xA2800010u), 0xDEADBEEFu);
    CHECK_EQ(rl_dc_wave(t.m)[0x13], 0xDEu);
    CHECK_EQ(t.stops, 0);
    rl_dc_write8(t.m, 0xA0200000u, 0xAA);
    CHECK(dct_stopped(&t, "dreamcast-unimplemented"));
    dct_free(&t);
}

TEST(dc_absent_boot_rom_stops_named)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    CHECK_EQ(rl_dc_read16(t.m, 0xA0000000u), 0);
    CHECK(dct_stopped(&t, "dreamcast-bios"));
    dct_free(&t);
}

TEST(dc_vram_64bit_path_and_its_mirrors)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    rl_dc_write32(t.m, 0xA4000020u, 0x12345678u);
    CHECK_EQ(rl_dc_vram(t.m)[0x20], 0x78u);
    CHECK_EQ(rl_dc_read32(t.m, 0xA4800020u), 0x12345678u);
    CHECK_EQ(rl_dc_read32(t.m, 0xA6000020u), 0x12345678u);
    dct_free(&t);
}

TEST(dc_vram_32bit_path_interleaves_the_banks)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    CHECK_EQ(rl_dc_vram32_offset(0x000000u), 0x000000u);
    CHECK_EQ(rl_dc_vram32_offset(0x000004u), 0x000008u);
    CHECK_EQ(rl_dc_vram32_offset(0x400000u), 0x000004u);
    CHECK_EQ(rl_dc_vram32_offset(0x400006u), 0x00000Eu);
    rl_dc_write32(t.m, 0xA5000000u, 0xAAAAAAAAu);
    rl_dc_write32(t.m, 0xA5400000u, 0xBBBBBBBBu);
    CHECK_EQ(rl_dc_read64(t.m, 0xA4000000u), 0xBBBBBBBBAAAAAAAAull);
    rl_dc_write64(t.m, 0xA4000008u, 0x2222222211111111ull);
    CHECK_EQ(rl_dc_read32(t.m, 0xA5000004u), 0x11111111u);
    CHECK_EQ(rl_dc_read32(t.m, 0xA5400004u), 0x22222222u);
    rl_dc_write16(t.m, 0xA5000006u, 0xBEEFu);
    CHECK_EQ(rl_dc_read16(t.m, 0xA400000Au), 0xBEEFu);
    dct_free(&t);
}

TEST(dc_store_queue_flush_writes_32_bytes_to_qacr_area)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    rl_dc_write32(t.m, RL_DC_QACR1, 0x0Cu);
    for (uint32_t i = 0; i < 8; i++)
        rl_dc_write32(t.m, 0xE0001020u + 4u * i, 0x100u + i);
    rl_dc_sq_flush(t.m, 0xE0001020u);
    for (uint32_t i = 0; i < 8; i++)
        CHECK_EQ(rl_dc_read32(t.m, 0x8C001020u + 4u * i), 0x100u + i);
    CHECK_EQ(t.stops, 0);
    (void)rl_dc_read32(t.m, 0xE0000000u);
    CHECK(dct_stopped(&t, "dreamcast-unmapped"));
    dct_free(&t);
}

TEST(dc_operand_cache_ram_only_with_ccr_ora)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    (void)rl_dc_read32(t.m, 0x7C000000u);
    CHECK(dct_stopped(&t, "dreamcast-unmapped"));
    rl_dc_write32(t.m, RL_DC_CCR, 0x21u);
    rl_dc_write32(t.m, 0x7C001004u, 0x0BADF00Du);
    CHECK_EQ(rl_dc_read32(t.m, 0x7DFFF004u), 0x0BADF00Du);
    CHECK_EQ(rl_dc_read32(t.m, 0x7C000004u), 0);
    CHECK_EQ(t.stops, 0);
    dct_free(&t);
}

TEST(dc_unmapped_and_misaligned_accesses_stop_named)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    (void)rl_dc_read32(t.m, 0xA8000000u);
    CHECK(strstr(t.msg, "physical 0x08000000") != NULL);
    CHECK(dct_stopped(&t, "dreamcast-unmapped"));
    (void)rl_dc_read32(t.m, 0x8C000002u);
    CHECK(dct_stopped(&t, "dreamcast-address-error"));
    (void)rl_dc_read32(t.m, 0xB0000000u);
    CHECK(dct_stopped(&t, "dreamcast-unmapped"));
    rl_dc_write32(t.m, 0xB0000000u, 1);
    CHECK(dct_stopped(&t, "dreamcast-unimplemented"));
    (void)rl_dc_read32(t.m, 0xFF000040u);
    CHECK(dct_stopped(&t, "dreamcast-unmapped"));
    (void)rl_dc_read32(t.m, RL_DC_IPRA);
    CHECK(dct_stopped(&t, "dreamcast-bad-size"));
    rl_dc_write32(t.m, RL_DC_MMUCR, 1);
    (void)rl_dc_read32(t.m, 0x0C000000u);
    CHECK(dct_stopped(&t, "dreamcast-unimplemented"));
    CHECK_EQ(rl_dc_read32(t.m, 0x8C000000u), 0);
    CHECK_EQ(t.stops, 0);
    dct_free(&t);
}

TEST(dc_ta_fifo_goes_to_the_sink)
{
    dct t;
    dct_new(&t, RL_DC_CABLE_VGA);
    rl_dc_write32(t.m, 0xB0000000u, 1);
    CHECK(dct_stopped(&t, "dreamcast-unimplemented"));
    rl_dc_write32(t.m, 0xB1000010u, 0x77665544u);
    CHECK_EQ(rl_dc_read32(t.m, 0xA4000010u), 0x77665544u);
    CHECK_EQ(t.stops, 0);
    dct_free(&t);
}

TEST(dc_pdtra_reports_the_cable_on_input_pins)
{
    rl_dc_cable cables[] = { RL_DC_CABLE_VGA, RL_DC_CABLE_RGB, RL_DC_CABLE_COMPOSITE };
    for (uint32_t i = 0; i < 3; i++) {
        dct t;
        dct_new(&t, cables[i]);
        CHECK_EQ(rl_dc_read16(t.m, RL_DC_PDTRA) >> 8 & 3u, (uint32_t)cables[i]);
        rl_dc_write32(t.m, RL_DC_PCTRA, 0x00050000u);
        rl_dc_write16(t.m, RL_DC_PDTRA, 0x0300u);
        CHECK_EQ(rl_dc_read16(t.m, RL_DC_PDTRA) & 0x0300u, 0x0300u);
        CHECK_EQ(t.stops, 0);
        dct_free(&t);
    }
}
