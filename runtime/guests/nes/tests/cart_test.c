/**
 * @file cart_test.c
 * @brief The cartridge registry and the NROM board: PRG mapping and the
 * 16 KiB mirror of NROM-128, PRG RAM, CHR ROM and CHR RAM, horizontal,
 * vertical and four-screen nametables seen through the picture unit, and the
 * battery. Expected values follow the NESdev wiki's NROM page.
 */
#include "machine.h"
#include "runner.h"

static rl_nes_machine m;
static uint8_t prg[32768];
static uint8_t chr[8192];

static void fill(void)
{
    for (unsigned i = 0; i < sizeof prg; i++)
        prg[i] = (uint8_t)(i * 7 + (i >> 8));
    for (unsigned i = 0; i < sizeof chr; i++)
        chr[i] = (uint8_t)(i * 3 + (i >> 9) + 1);
}

static rl_nes_cart *make(size_t prg_size, size_t chr_rom, size_t prg_ram, size_t chr_ram, rl_nes_cart_mirroring mirror,
                         bool battery)
{
    fill();
    rl_nes_cart_desc d = {.mapper = 0, .prg_rom = prg, .prg_rom_size = prg_size, .chr_rom = chr_rom ? chr : NULL,
                          .chr_rom_size = chr_rom, .prg_ram_size = prg_ram, .chr_ram_size = chr_ram,
                          .mirroring = mirror, .battery = battery};
    rl_nes_cart *c = rl_nes_cart_create(&d);
    rl_nes_machine_init(&m, RL_NES_NTSC);
    rl_nes_machine_set_cart(&m, c);
    return c;
}

static uint8_t rd(uint16_t a) { return rl_nes_machine_read(&m, a); }
static void wr(uint16_t a, uint8_t v) { rl_nes_machine_write(&m, a, v); }

static void settle(void)
{
    for (unsigned i = 0; i < 8; i++)
        rl_nes_machine_step(&m);
}

static void ppu_addr(uint16_t a)
{
    rd(0x2002);
    wr(0x2006, (uint8_t)(a >> 8));
    settle();
    settle();
    wr(0x2006, (uint8_t)a);
    settle();
}

static uint8_t ppu_read(uint16_t a)
{
    ppu_addr(a);
    rd(0x2007);
    settle();
    uint8_t v = rd(0x2007);
    settle();
    return v;
}

static void ppu_write(uint16_t a, uint8_t v)
{
    ppu_addr(a);
    wr(0x2007, v);
    settle();
}

TEST(only_mapper_0_is_registered_so_far)
{
    CHECK(rl_nes_cart_supported(0));
    CHECK(!rl_nes_cart_supported(1));
    rl_nes_cart_desc d = {.mapper = 4, .prg_rom = prg, .prg_rom_size = 16384};
    CHECK(rl_nes_cart_create(&d) == NULL);
    d.mapper = 0;
    d.prg_rom_size = 0;
    CHECK(rl_nes_cart_create(&d) == NULL);
}

TEST(nrom_256_maps_32_kib_at_0x8000)
{
    rl_nes_cart *c = make(32768, 8192, 0, 0, RL_NES_CART_MIRROR_HORIZONTAL, false);
    CHECK_EQ(rd(0x8000), prg[0]);
    CHECK_EQ(rd(0xbfff), prg[0x3fff]);
    CHECK_EQ(rd(0xc000), prg[0x4000]);
    CHECK_EQ(rd(0xffff), prg[0x7fff]);
    rl_nes_cart_free(c);
}

TEST(nrom_128_mirrors_its_16_kib_at_0xc000)
{
    rl_nes_cart *c = make(16384, 8192, 0, 0, RL_NES_CART_MIRROR_HORIZONTAL, false);
    CHECK_EQ(rd(0x8000), prg[0]);
    CHECK_EQ(rd(0xc000), prg[0]);
    CHECK_EQ(rd(0xfffc), prg[0x3ffc]);
    CHECK_EQ(rd(0xbffc), prg[0x3ffc]);
    rl_nes_cart_free(c);
}

TEST(prg_rom_ignores_writes)
{
    rl_nes_cart *c = make(16384, 8192, 0, 0, RL_NES_CART_MIRROR_HORIZONTAL, false);
    uint8_t before = rd(0x8000);
    wr(0x8000, (uint8_t)~before);
    CHECK_EQ(rd(0x8000), before);
    rl_nes_cart_free(c);
}

TEST(without_prg_ram_0x6000_is_open_bus)
{
    rl_nes_cart *c = make(16384, 8192, 0, 0, RL_NES_CART_MIRROR_HORIZONTAL, false);
    wr(0x6000, 0x12);
    wr(0x0000, 0x34);
    CHECK_EQ(rd(0x0000), 0x34);
    CHECK_EQ(rd(0x6000), 0x34);
    CHECK_EQ(rd(0x7fff), 0x34);
    rl_nes_cart_free(c);
}

TEST(prg_ram_of_8_kib_reads_back_and_starts_as_0xff)
{
    rl_nes_cart *c = make(16384, 8192, 8192, 0, RL_NES_CART_MIRROR_HORIZONTAL, false);
    CHECK_EQ(rd(0x6000), 0xff);
    wr(0x6000, 0x12);
    wr(0x7fff, 0x34);
    CHECK_EQ(rd(0x6000), 0x12);
    CHECK_EQ(rd(0x7fff), 0x34);
    rl_nes_cart_free(c);
}

TEST(prg_ram_of_2_kib_mirrors_through_the_window)
{
    rl_nes_cart *c = make(16384, 8192, 2048, 0, RL_NES_CART_MIRROR_HORIZONTAL, false);
    wr(0x6005, 0x77);
    CHECK_EQ(rd(0x6805), 0x77);
    CHECK_EQ(rd(0x7805), 0x77);
    rl_nes_cart_free(c);
}

TEST(save_ram_is_the_prg_ram_only_with_a_battery)
{
    size_t n = 99;
    rl_nes_cart *c = make(16384, 8192, 8192, 0, RL_NES_CART_MIRROR_HORIZONTAL, false);
    CHECK(rl_nes_cart_save_ram(c, &n) == NULL);
    CHECK_EQ(n, 0u);
    rl_nes_cart_free(c);
    c = make(16384, 8192, 8192, 0, RL_NES_CART_MIRROR_HORIZONTAL, true);
    wr(0x6010, 0xee);
    uint8_t *ram = rl_nes_cart_save_ram(c, &n);
    CHECK(ram != NULL);
    CHECK_EQ(n, 8192u);
    CHECK_EQ(ram[0x10], 0xee);
    rl_nes_cart_free(c);
}

TEST(chr_rom_reads_through_the_ppu_and_ignores_writes)
{
    rl_nes_cart *c = make(16384, 8192, 0, 0, RL_NES_CART_MIRROR_HORIZONTAL, false);
    CHECK_EQ(ppu_read(0x0000), chr[0]);
    CHECK_EQ(ppu_read(0x1234), chr[0x1234]);
    CHECK_EQ(ppu_read(0x1fff), chr[0x1fff]);
    ppu_write(0x0000, (uint8_t)~chr[0]);
    CHECK_EQ(ppu_read(0x0000), chr[0]);
    rl_nes_cart_free(c);
}

TEST(chr_ram_is_writable_through_the_ppu)
{
    rl_nes_cart *c = make(16384, 0, 0, 8192, RL_NES_CART_MIRROR_VERTICAL, false);
    CHECK_EQ(ppu_read(0x0100), 0xff);
    ppu_write(0x0100, 0x5a);
    ppu_write(0x1ffe, 0xa5);
    CHECK_EQ(ppu_read(0x0100), 0x5a);
    CHECK_EQ(ppu_read(0x1ffe), 0xa5);
    rl_nes_cart_free(c);
}

TEST(horizontal_mirroring_pairs_0x2000_with_0x2400)
{
    rl_nes_cart *c = make(16384, 8192, 0, 0, RL_NES_CART_MIRROR_HORIZONTAL, false);
    ppu_write(0x2000, 0x11);
    ppu_write(0x2800, 0x22);
    CHECK_EQ(ppu_read(0x2400), 0x11);
    CHECK_EQ(ppu_read(0x2c00), 0x22);
    CHECK_EQ(ppu_read(0x2000), 0x11);
    CHECK_EQ(ppu_read(0x2800), 0x22);
    rl_nes_cart_free(c);
}

TEST(vertical_mirroring_pairs_0x2000_with_0x2800)
{
    rl_nes_cart *c = make(16384, 8192, 0, 0, RL_NES_CART_MIRROR_VERTICAL, false);
    ppu_write(0x2000, 0x11);
    ppu_write(0x2400, 0x22);
    CHECK_EQ(ppu_read(0x2800), 0x11);
    CHECK_EQ(ppu_read(0x2c00), 0x22);
    CHECK_EQ(ppu_read(0x2000), 0x11);
    CHECK_EQ(ppu_read(0x2400), 0x22);
    rl_nes_cart_free(c);
}

TEST(four_screen_gives_four_independent_nametables)
{
    rl_nes_cart *c = make(16384, 8192, 0, 0, RL_NES_CART_MIRROR_FOUR_SCREEN, false);
    ppu_write(0x2000, 1);
    ppu_write(0x2400, 2);
    ppu_write(0x2800, 3);
    ppu_write(0x2c00, 4);
    CHECK_EQ(ppu_read(0x2000), 1);
    CHECK_EQ(ppu_read(0x2400), 2);
    CHECK_EQ(ppu_read(0x2800), 3);
    CHECK_EQ(ppu_read(0x2c00), 4);
    rl_nes_cart_free(c);
}

TEST(a_cartridge_survives_a_machine_power_cycle)
{
    rl_nes_cart *c = make(16384, 8192, 8192, 0, RL_NES_CART_MIRROR_HORIZONTAL, true);
    wr(0x6000, 0x42);
    rl_nes_machine_reset(&m);
    CHECK_EQ(rd(0x6000), 0x42);
    CHECK_EQ(rd(0x8000), prg[0]);
    rl_nes_cart_free(c);
}
