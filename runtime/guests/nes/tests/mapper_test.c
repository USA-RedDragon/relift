/**
 * @file mapper_test.c
 * @brief The cartridge boards beyond NROM on the machine's bus: bank switching, fixed banks,
 * mirroring and the PRG RAM of each, with the expected values from the NESdev wiki's board
 * pages. The exact comparison with ares is check/oracle/ares/mapper-compare.py.
 */
#include "machine.h"
#include "runner.h"

#include <stdlib.h>

static rl_nes_machine m;
static uint8_t *prg;
static uint8_t *chr;

static uint8_t rd(uint16_t a) { return rl_nes_machine_read(&m, a); }
static void wr(uint16_t a, uint8_t v) { rl_nes_machine_write(&m, a, v); }

static uint8_t *banked(size_t size, unsigned bank_shift)
{
    uint8_t *p = malloc(size);
    for (size_t i = 0; i < size; i++)
        p[i] = (uint8_t)((i >> bank_shift) + 1);
    return p;
}

static rl_nes_cart *make(unsigned mapper, unsigned submapper, size_t prg_size, size_t chr_size, size_t chr_ram,
                         size_t prg_ram, rl_nes_cart_mirroring mirror, unsigned prg_shift, unsigned chr_shift)
{
    free(prg);
    free(chr);
    prg = banked(prg_size, prg_shift);
    chr = chr_size ? banked(chr_size, chr_shift) : NULL;
    rl_nes_cart_desc d = {.mapper = mapper, .submapper = submapper, .prg_rom = prg, .prg_rom_size = prg_size,
                          .chr_rom = chr, .chr_rom_size = chr_size, .prg_ram_size = prg_ram, .chr_ram_size = chr_ram,
                          .mirroring = mirror};
    rl_nes_cart *c = rl_nes_cart_create(&d);
    rl_nes_machine_init(&m, RL_NES_NTSC);
    rl_nes_machine_set_cart(&m, c);
    return c;
}

TEST(uxrom_switches_the_low_16_kib_and_fixes_the_last)
{
    rl_nes_cart *c = make(2, 0, 128 * 1024, 0, 8192, 0, RL_NES_CART_MIRROR_VERTICAL, 14, 10);
    CHECK_EQ(rd(0x8000), 1);
    CHECK_EQ(rd(0xc000), 8);
    wr(0x8000, 3);
    CHECK_EQ(rd(0x8000), 4);
    CHECK_EQ(rd(0xbfff), 4);
    CHECK_EQ(rd(0xc000), 8);
    CHECK_EQ(rd(0xffff), 8);
    wr(0xffff, 6);
    CHECK_EQ(rd(0x9234), 7);
    rl_nes_cart_free(c);
}

TEST(uxrom_has_no_bus_conflict_in_ares)
{
    rl_nes_cart *c = make(2, 0, 64 * 1024, 0, 8192, 0, RL_NES_CART_MIRROR_HORIZONTAL, 14, 10);
    wr(0x8000, 2);
    CHECK_EQ(rd(0x8000), 3);
    rl_nes_cart_free(c);
}

TEST(unroma_mapper_180_fixes_the_first_bank_and_switches_the_high_half)
{
    rl_nes_cart *c = make(180, 0, 64 * 1024, 0, 8192, 0, RL_NES_CART_MIRROR_HORIZONTAL, 14, 10);
    CHECK_EQ(rd(0x8000), 1);
    CHECK_EQ(rd(0xc000), 1);
    wr(0x8000, 2);
    CHECK_EQ(rd(0x8000), 1);
    CHECK_EQ(rd(0xc000), 3);
    rl_nes_cart_free(c);
}

TEST(un1rom_mapper_94_takes_the_bank_from_bits_2_to_5)
{
    rl_nes_cart *c = make(94, 0, 128 * 1024, 0, 8192, 0, RL_NES_CART_MIRROR_HORIZONTAL, 14, 10);
    wr(0x8000, 3 << 2);
    CHECK_EQ(rd(0x8000), 4);
    wr(0x8000, 1);
    CHECK_EQ(rd(0x8000), 1);
    rl_nes_cart_free(c);
}

TEST(uxrom_chr_ram_and_fixed_mirroring)
{
    rl_nes_cart *c = make(2, 0, 32 * 1024, 0, 8192, 0, RL_NES_CART_MIRROR_VERTICAL, 14, 10);
    CHECK(c->ops->nametable(c, 0) == 0 && c->ops->nametable(c, 1) == 1 && c->ops->nametable(c, 2) == 0);
    c->ops->write_chr(c, 0x123, 0x5a);
    CHECK_EQ(c->ops->read_chr(c, 0x123), 0x5a);
    rl_nes_cart_free(c);
}

TEST(uxrom_prg_ram_at_0x6000)
{
    rl_nes_cart *c = make(2, 0, 32 * 1024, 0, 8192, 8192, RL_NES_CART_MIRROR_VERTICAL, 14, 10);
    wr(0x6000, 0x42);
    CHECK_EQ(rd(0x6000), 0x42);
    rl_nes_cart_free(c);
}

TEST(cnrom_switches_8_kib_of_chr_with_a_bus_conflict)
{
    rl_nes_cart *c = make(3, 0, 32 * 1024, 32 * 1024, 0, 0, RL_NES_CART_MIRROR_VERTICAL, 31, 13);
    CHECK_EQ(c->ops->read_chr(c, 0x10), 1);
    prg[0x10] = 0xff;
    wr(0x8010, 2);
    CHECK_EQ(c->ops->read_chr(c, 0x10), 3);
    prg[0x10] = 0x01;
    wr(0x8010, 3);
    CHECK_EQ(c->ops->read_chr(c, 0x1fff), 2);
    prg[0x10] = 0x00;
    wr(0x8010, 3);
    CHECK_EQ(c->ops->read_chr(c, 0x10), 1);
    rl_nes_cart_free(c);
}

TEST(cnrom_prg_is_fixed_and_16_kib_mirrors)
{
    rl_nes_cart *c = make(3, 0, 16 * 1024, 8 * 1024, 0, 0, RL_NES_CART_MIRROR_HORIZONTAL, 31, 13);
    CHECK_EQ(rd(0x8000), prg[0]);
    CHECK_EQ(rd(0xc005), prg[5]);
    rl_nes_cart_free(c);
}

TEST(cnrom_security_diode_shows_chr_only_after_the_key)
{
    rl_nes_cart *c = make(185, 0, 32 * 1024, 8 * 1024, 0, 0, RL_NES_CART_MIRROR_HORIZONTAL, 31, 13);
    CHECK_EQ(c->ops->read_chr(c, 0x20), 0xff);
    prg[0x30] = 0xff;
    wr(0x8030, 0x11);
    CHECK_EQ(c->ops->read_chr(c, 0x20), chr[0x20]);
    wr(0x8030, 0x12);
    CHECK_EQ(c->ops->read_chr(c, 0x20), 0xff);
    rl_nes_cart_free(c);
}

TEST(cnrom_nametables_follow_the_header)
{
    rl_nes_cart *c = make(3, 0, 32 * 1024, 8 * 1024, 0, 0, RL_NES_CART_MIRROR_HORIZONTAL, 31, 13);
    CHECK(c->ops->nametable(c, 1) == 0 && c->ops->nametable(c, 2) == 1);
    rl_nes_cart_free(c);
}

TEST(axrom_switches_32_kib_and_powers_on_with_the_last_bank)
{
    rl_nes_cart *c = make(7, 0, 128 * 1024, 0, 8192, 0, RL_NES_CART_MIRROR_HORIZONTAL, 15, 10);
    CHECK_EQ(rd(0x8000), 4);
    CHECK_EQ(rd(0xffff), 4);
    wr(0x8000, 1);
    CHECK_EQ(rd(0x8000), 2);
    CHECK_EQ(rd(0xbfff), 2);
    wr(0xc000, 2);
    CHECK_EQ(rd(0x8000), 3);
    rl_nes_cart_free(c);
}

TEST(axrom_bit_4_picks_the_single_screen_page)
{
    rl_nes_cart *c = make(7, 0, 64 * 1024, 0, 8192, 0, RL_NES_CART_MIRROR_VERTICAL, 15, 10);
    wr(0x8000, 0x00);
    CHECK(c->ops->nametable(c, 0) == 0 && c->ops->nametable(c, 3) == 0);
    wr(0x8000, 0x10);
    CHECK(c->ops->nametable(c, 0) == 1 && c->ops->nametable(c, 2) == 1);
    rl_nes_cart_free(c);
}

TEST(axrom_has_no_prg_ram_and_ignores_the_range_below_0x8000)
{
    rl_nes_cart *c = make(7, 0, 64 * 1024, 0, 8192, 0, RL_NES_CART_MIRROR_VERTICAL, 15, 10);
    wr(0x6000, 0x33);
    wr(0x7fff, 0x01);
    CHECK_EQ(rd(0x8000), 2);
    CHECK(rd(0x6000) != 0x33);
    rl_nes_cart_free(c);
}

static void mmc1(uint16_t a, uint8_t v)
{
    for (unsigned i = 0; i < 5; i++) {
        wr(a, (uint8_t)(v >> i & 1));
        wr(0x0000, 0);
        wr(0x0000, 0);
    }
}

TEST(mmc1_powers_on_with_the_last_bank_fixed_high)
{
    rl_nes_cart *c = make(1, 0, 128 * 1024, 0, 8192, 8192, RL_NES_CART_MIRROR_HORIZONTAL, 14, 12);
    CHECK_EQ(rd(0x8000), 1);
    CHECK_EQ(rd(0xc000), 8);
    rl_nes_cart_free(c);
}

TEST(mmc1_prg_modes)
{
    rl_nes_cart *c = make(1, 0, 128 * 1024, 0, 8192, 8192, RL_NES_CART_MIRROR_HORIZONTAL, 14, 12);
    mmc1(0x8000, 0x0c);
    mmc1(0xe000, 3);
    CHECK_EQ(rd(0x8000), 4);
    CHECK_EQ(rd(0xc000), 8);
    mmc1(0x8000, 0x08);
    CHECK_EQ(rd(0x8000), 1);
    CHECK_EQ(rd(0xc000), 4);
    mmc1(0x8000, 0x00);
    mmc1(0xe000, 5);
    CHECK_EQ(rd(0x8000), 5);
    CHECK_EQ(rd(0xc000), 6);
    rl_nes_cart_free(c);
}

TEST(mmc1_reset_bit_restores_mode_3_and_clears_the_shift)
{
    rl_nes_cart *c = make(1, 0, 128 * 1024, 0, 8192, 0, RL_NES_CART_MIRROR_HORIZONTAL, 14, 12);
    mmc1(0x8000, 0x00);
    wr(0x8000, 1);
    wr(0x0000, 0);
    wr(0x0000, 0);
    wr(0x8000, 0x80);
    wr(0x0000, 0);
    wr(0x0000, 0);
    CHECK_EQ(rd(0xc000), 8);
    mmc1(0xe000, 2);
    CHECK_EQ(rd(0x8000), 3);
    rl_nes_cart_free(c);
}

TEST(mmc1_ignores_a_write_on_the_cycle_after_a_write)
{
    rl_nes_cart *c = make(1, 0, 128 * 1024, 0, 8192, 0, RL_NES_CART_MIRROR_HORIZONTAL, 14, 12);
    mmc1(0x8000, 0x0c);
    for (unsigned i = 0; i < 4; i++) {
        wr(0xe000, 1);
        wr(0x0000, 0);
        wr(0x0000, 0);
    }
    wr(0xe000, 1);
    wr(0xe000, 0);
    wr(0x0000, 0);
    wr(0x0000, 0);
    CHECK_EQ(rd(0x8000), 8);
    wr(0xe000, 0);
    wr(0xe000, 1);
    wr(0x0000, 0);
    wr(0x0000, 0);
    CHECK_EQ(rd(0x8000), 8);
    rl_nes_cart_free(c);
}

TEST(mmc1_mirroring_modes)
{
    rl_nes_cart *c = make(1, 0, 32 * 1024, 0, 8192, 0, RL_NES_CART_MIRROR_HORIZONTAL, 14, 12);
    mmc1(0x8000, 0x0c);
    CHECK(c->ops->nametable(c, 3) == 0 && c->ops->nametable(c, 0) == 0);
    mmc1(0x8000, 0x0d);
    CHECK(c->ops->nametable(c, 0) == 1 && c->ops->nametable(c, 2) == 1);
    mmc1(0x8000, 0x0e);
    CHECK(c->ops->nametable(c, 0) == 0 && c->ops->nametable(c, 1) == 1 && c->ops->nametable(c, 2) == 0);
    mmc1(0x8000, 0x0f);
    CHECK(c->ops->nametable(c, 1) == 0 && c->ops->nametable(c, 2) == 1);
    rl_nes_cart_free(c);
}

TEST(mmc1_chr_4k_and_8k_modes)
{
    rl_nes_cart *c = make(1, 0, 32 * 1024, 64 * 1024, 0, 0, RL_NES_CART_MIRROR_HORIZONTAL, 14, 12);
    mmc1(0x8000, 0x1c);
    mmc1(0xa000, 3);
    mmc1(0xc000, 6);
    CHECK_EQ(c->ops->read_chr(c, 0x0000), 4);
    CHECK_EQ(c->ops->read_chr(c, 0x1000), 7);
    mmc1(0x8000, 0x0c);
    mmc1(0xa000, 3);
    CHECK_EQ(c->ops->read_chr(c, 0x0000), 3);
    CHECK_EQ(c->ops->read_chr(c, 0x1000), 4);
    rl_nes_cart_free(c);
}

TEST(mmc1_prg_ram_disable_bit_hides_the_ram)
{
    rl_nes_cart *c = make(1, 0, 32 * 1024, 0, 8192, 8192, RL_NES_CART_MIRROR_HORIZONTAL, 14, 12);
    wr(0x6000, 0x21);
    CHECK_EQ(rd(0x6000), 0x21);
    mmc1(0xe000, 0x10);
    CHECK_EQ(rd(0x6000), 0x00);
    wr(0x6000, 0x55);
    mmc1(0xe000, 0x00);
    CHECK_EQ(rd(0x6000), 0x21);
    rl_nes_cart_free(c);
}

TEST(mmc1_sxrom_banks_512_kib_prg_and_32_kib_ram_by_chr_bits)
{
    rl_nes_cart *c = make(1, 0, 512 * 1024, 0, 8192, 32 * 1024, RL_NES_CART_MIRROR_HORIZONTAL, 14, 12);
    mmc1(0x8000, 0x0c);
    mmc1(0xa000, 0x10);
    CHECK_EQ(rd(0x8000), 17);
    CHECK_EQ(rd(0xc000), 32);
    mmc1(0xa000, 0x04);
    wr(0x6000, 0x77);
    mmc1(0xa000, 0x08);
    wr(0x6000, 0x88);
    mmc1(0xa000, 0x04);
    CHECK_EQ(rd(0x6000), 0x77);
    mmc1(0xa000, 0x08);
    CHECK_EQ(rd(0x6000), 0x88);
    rl_nes_cart_free(c);
}

static void mmc3(uint16_t reg, uint8_t v)
{
    wr(reg, v);
    wr(0x0000, 0);
}

static void mmc3_bank(uint8_t select, uint8_t v)
{
    mmc3(0x8000, select);
    mmc3(0x8001, v);
}

TEST(mmc3_prg_banks_and_modes)
{
    rl_nes_cart *c = make(4, 0, 128 * 1024, 64 * 1024, 0, 8192, RL_NES_CART_MIRROR_VERTICAL, 13, 10);
    mmc3_bank(6, 3);
    mmc3_bank(7, 5);
    CHECK_EQ(rd(0x8000), 4);
    CHECK_EQ(rd(0xa000), 6);
    CHECK_EQ(rd(0xc000), 15);
    CHECK_EQ(rd(0xe000), 16);
    mmc3(0x8000, 0x46);
    CHECK_EQ(rd(0x8000), 15);
    CHECK_EQ(rd(0xc000), 4);
    CHECK_EQ(rd(0xe000), 16);
    rl_nes_cart_free(c);
}

TEST(mmc3_chr_banks_and_inversion)
{
    rl_nes_cart *c = make(4, 0, 32 * 1024, 64 * 1024, 0, 0, RL_NES_CART_MIRROR_VERTICAL, 13, 10);
    mmc3_bank(0, 5);
    mmc3_bank(1, 8);
    mmc3_bank(2, 20);
    mmc3_bank(3, 21);
    mmc3_bank(4, 22);
    mmc3_bank(5, 23);
    CHECK_EQ(c->ops->read_chr(c, 0x0000), 5);
    CHECK_EQ(c->ops->read_chr(c, 0x0400), 6);
    CHECK_EQ(c->ops->read_chr(c, 0x0800), 9);
    CHECK_EQ(c->ops->read_chr(c, 0x1000), 21);
    CHECK_EQ(c->ops->read_chr(c, 0x1c00), 24);
    mmc3(0x8000, 0x80);
    CHECK_EQ(c->ops->read_chr(c, 0x0000), 21);
    CHECK_EQ(c->ops->read_chr(c, 0x1000), 5);
    CHECK_EQ(c->ops->read_chr(c, 0x1c00), 10);
    rl_nes_cart_free(c);
}

TEST(mmc3_mirroring_and_prg_ram_protect)
{
    rl_nes_cart *c = make(4, 0, 32 * 1024, 8 * 1024, 0, 8192, RL_NES_CART_MIRROR_VERTICAL, 13, 10);
    mmc3(0xa000, 0);
    CHECK(c->ops->nametable(c, 1) == 1 && c->ops->nametable(c, 2) == 0);
    mmc3(0xa000, 1);
    CHECK(c->ops->nametable(c, 1) == 0 && c->ops->nametable(c, 2) == 1);
    wr(0x6000, 0x31);
    CHECK_EQ(rd(0x6000), 0x31);
    mmc3(0xa001, 0xc0);
    wr(0x6000, 0x99);
    CHECK_EQ(rd(0x6000), 0x31);
    mmc3(0xa001, 0x40);
    CHECK(rd(0x6000) != 0x31);
    rl_nes_cart_free(c);
}

static void a12_rise(rl_nes_cart *c, uint64_t gap)
{
    for (uint64_t i = 0; i < gap; i++)
        rl_nes_machine_step(&m);
    c->ops->address_bus(c, 0x0000);
    for (unsigned i = 0; i < 12; i++)
        rl_nes_machine_step(&m);
    c->ops->address_bus(c, 0x1000);
}

TEST(mmc3_counts_filtered_a12_rises_and_raises_irq_at_zero)
{
    rl_nes_cart *c = make(4, 0, 32 * 1024, 8 * 1024, 0, 0, RL_NES_CART_MIRROR_VERTICAL, 13, 10);
    mmc3(0xc000, 2);
    mmc3(0xc001, 0);
    mmc3(0xe001, 0);
    a12_rise(c, 0);
    c->ops->run_to(c, m.cycle + 2);
    CHECK(!c->ops->irq(c));
    a12_rise(c, 0);
    c->ops->run_to(c, m.cycle + 2);
    CHECK(!c->ops->irq(c));
    a12_rise(c, 0);
    c->ops->run_to(c, m.cycle + 2);
    CHECK(c->ops->irq(c));
    mmc3(0xe000, 0);
    c->ops->run_to(c, m.cycle + 2);
    CHECK(!c->ops->irq(c));
    rl_nes_cart_free(c);
}

TEST(mmc3_a12_filter_ignores_rises_within_six_cycles)
{
    rl_nes_cart *c = make(4, 0, 32 * 1024, 8 * 1024, 0, 0, RL_NES_CART_MIRROR_VERTICAL, 13, 10);
    mmc3(0xc000, 0);
    mmc3(0xc001, 0);
    mmc3(0xe001, 0);
    c->ops->address_bus(c, 0x1000);
    c->ops->address_bus(c, 0x0000);
    c->ops->address_bus(c, 0x1000);
    c->ops->run_to(c, m.cycle + 2);
    CHECK(c->ops->irq(c));
    mmc3(0xe000, 0);
    mmc3(0xe001, 0);
    c->ops->address_bus(c, 0x0000);
    c->ops->address_bus(c, 0x1000);
    c->ops->run_to(c, m.cycle + 2);
    CHECK(!c->ops->irq(c));
    rl_nes_cart_free(c);
}

TEST(mmc6_has_two_512_byte_ram_halves_gated_by_a001)
{
    rl_nes_cart *c = make(4, 1, 32 * 1024, 8 * 1024, 0, 1024, RL_NES_CART_MIRROR_VERTICAL, 13, 10);
    wr(0x7000, 0x11);
    wr(0x0000, 0x66);
    CHECK_EQ(rd(0x7000), 0x66);
    mmc3(0x8000, 0x20);
    mmc3(0xa001, 0xf0);
    wr(0x7000, 0x11);
    wr(0x7200, 0x22);
    CHECK_EQ(rd(0x7000), 0x11);
    CHECK_EQ(rd(0x7200), 0x22);
    CHECK_EQ(rd(0x7400), 0x11);
    mmc3(0xa001, 0xa0);
    wr(0x7000, 0x33);
    CHECK_EQ(rd(0x7000), 0x11);
    mmc3(0xa001, 0x80);
    CHECK_EQ(rd(0x7000), 0x00);
    CHECK_EQ(rd(0x7200), 0x22);
    rl_nes_cart_free(c);
}

TEST(mmc3_rejects_mmc6_without_its_1_kib_ram_and_the_acclaim_variant)
{
    make(4, 0, 32 * 1024, 8 * 1024, 0, 0, RL_NES_CART_MIRROR_VERTICAL, 13, 10);
    rl_nes_cart_desc d = {.mapper = 4, .submapper = 1, .prg_rom = prg, .prg_rom_size = 32768, .chr_rom = chr,
                          .chr_rom_size = 8192, .prg_ram_size = 8192};
    CHECK(rl_nes_cart_create(&d) == NULL);
    d.submapper = 3;
    d.prg_ram_size = 0;
    CHECK(rl_nes_cart_create(&d) == NULL);
}
