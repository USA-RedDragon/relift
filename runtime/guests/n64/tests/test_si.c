/**
 * @file test_si.c
 * @brief The Nintendo 64 serial interface and the PIF's joybus: SI DMA and
 * its timing, the status bits and the interrupt, the command block parse
 * (skips, resets, padding, the end code), the standard controller's
 * answers and the cycles a block takes.
 */
#include "runner.h"

#include "n64.h"
#include "n64_int.h"

#include <relift/datacheck.h>
#include <relift/settings.h>
#include <stdlib.h>
#include <string.h>

enum {
    SI_DRAM = 0x04800000u,
    SI_PIF_RD = 0x04800004u,
    SI_PIF_WR = 0x04800010u,
    SI_STATUS = 0x04800018u,
    PIF_RAM = 0x1FC007C0u,
    BLOCK = 0x1000,
    REPLY = 0x2000,
};

typedef struct mach {
    rl_sched *s;
    rl_sched_cpu *k;
    rl_n64 *m;
    uint8_t rom[0x2000];
} mach;

static void mach_new(mach *t)
{
    memset(t->rom, 0, sizeof t->rom);
    t->s = rl_sched_create(NULL);
    t->k = rl_sched_add_cpu(t->s, 1);
    t->m = rl_n64_create(t->rom, sizeof t->rom);
    rl_n64_attach(t->m, t->s, t->k);
    rl_n64_mi_lower(t->m, RL_N64_IRQ_ALL);
    rl_n64_write(t->m, 0x0430000Cu, 4, 0x8u);
}

static void mach_free(mach *t)
{
    rl_n64_destroy(t->m);
    rl_sched_destroy(t->s);
}

static void advance(mach *t, uint64_t n)
{
    rl_sched_stall(t->k, n);
    rl_sched_run(t->k);
}

/** @brief Sends the 64-byte block through an SI DMA to the PIF and waits for it. */
static void send_block(mach *t, const uint8_t *block)
{
    rl_n64_rdram_put(t->m, BLOCK, block, 64);
    rl_n64_write(t->m, SI_DRAM, 4, BLOCK);
    rl_n64_write(t->m, SI_PIF_WR, 4, PIF_RAM);
    advance(t, 4065u * 3u / 2u);
    rl_n64_write(t->m, SI_STATUS, 4, 0);
}

/** @brief Reads the PIF back through an SI DMA into REPLY and waits for it; returns the cycles waited. */
static uint64_t read_block(mach *t, uint8_t *out)
{
    rl_n64_write(t->m, SI_DRAM, 4, REPLY);
    rl_n64_write(t->m, SI_PIF_RD, 4, PIF_RAM);
    uint64_t waited = 0;
    while (rl_n64_irq_pending(t->m) == 0 && waited < 1000000) {
        advance(t, 1);
        waited++;
    }
    rl_n64_write(t->m, SI_STATUS, 4, 0);
    rl_n64_rdram_get(t->m, REPLY, out, 64);
    return waited;
}

static void block_new(uint8_t *b)
{
    memset(b, 0xFF, 64);
}

static uint8_t transfer_crc(const uint8_t *data, unsigned len)
{
    uint8_t crc = 0;
    for (unsigned i = 0; i < len; ++i) {
        crc ^= data[i];
        for (unsigned b = 0; b < 8; ++b)
            crc = (uint8_t)((crc << 1) ^ ((crc & 0x80u) ? 0x85u : 0u));
    }
    return crc;
}

static void transfer_exchange(mach *t, const uint8_t *tx, unsigned nt, uint8_t *rx, unsigned nr)
{
    uint8_t b[64];
    block_new(b);
    b[0] = (uint8_t)nt;
    b[1] = (uint8_t)nr;
    memcpy(b + 2, tx, nt);
    b[2 + nt + nr] = 0xFE;
    b[63] = 1;
    send_block(t, b);
    CHECK(read_block(t, b) < 1000000);
    CHECK_EQ(b[1], nr);
    memcpy(rx, b + 2 + nt, nr);
}

static void transfer_write(mach *t, uint16_t encoded, uint8_t value, bool ramp)
{
    uint8_t tx[35] = {3, (uint8_t)(encoded >> 8), (uint8_t)encoded}, rx = 0;
    for (unsigned i = 0; i < 32; ++i)
        tx[i + 3] = (uint8_t)(value + (ramp ? i : 0));
    transfer_exchange(t, tx, sizeof tx, &rx, 1);
    CHECK_EQ(rx, transfer_crc(tx + 3, 32));
}

static void transfer_read(mach *t, uint16_t encoded, uint8_t rx[33])
{
    const uint8_t tx[] = {2, (uint8_t)(encoded >> 8), (uint8_t)encoded};
    transfer_exchange(t, tx, sizeof tx, rx, 33);
    CHECK_EQ(rx[32], transfer_crc(rx, 32));
}

TEST(n64_transfer_pak_maps_mbc1_rom_and_ram_through_si_dma)
{
    uint8_t gb[0x4000] = {0};
    char path[512];
    snprintf(path, sizeof path, "%s/n64-tpak-mbc1.gb", t_tmpdir());
    FILE *file = fopen(path, "wb");
    CHECK(file);
    gb[0x147] = 0x03;
    gb[0x148] = 0x01;
    gb[0x149] = 0x03;
    for (unsigned bank = 0; bank < 4; ++bank) {
        gb[0] = (uint8_t)(0x10 + bank);
        CHECK_EQ(fwrite(gb, 1, sizeof gb, file), sizeof gb);
        memset(gb, 0, sizeof gb);
    }
    CHECK_EQ(fclose(file), 0);
    mach t;
    mach_new(&t);
    rl_n64_pad_use_ports(t.m, true);
    CHECK_EQ(rl_settings_set("n64.p1.transfer_rom", path), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("n64.p1.pak", "transfer"), RL_SETTING_OK);
    rl_n64_pad_refresh(t.m);
    uint8_t out[33];
    const uint8_t info[] = {0};
    transfer_exchange(&t, info, 1, out, 3);
    CHECK_EQ(out[2] & 1u, 1u);
    transfer_write(&t, 0x8001, 0x84, false);
    transfer_write(&t, 0xB010, 1, false);
    transfer_read(&t, 0xB010, out);
    CHECK_EQ(out[0] & 0xC1, 0x81);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_read(&t, 0xC01B, out);
    CHECK_EQ(out[0], 0x11u);
    transfer_write(&t, 0xA00C, 0, false);
    transfer_write(&t, 0xE016, 2, false);
    transfer_write(&t, 0xC01B, 0x0A, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_read(&t, 0xC01B, out);
    CHECK_EQ(out[0], 0x12u);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_write(&t, 0xE016, 0x50, true);
    transfer_read(&t, 0xE016, out);
    for (unsigned i = 0; i < 32; ++i)
        CHECK_EQ(out[i], 0x50u + i);
    CHECK_EQ(rl_settings_set("n64.p1.pak", "none"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("n64.p1.transfer_rom", ""), RL_SETTING_OK);
    mach_free(&t);
    CHECK_EQ(remove(path), 0);
}

static void transfer_mapper_fixture(mach *t, char path[512], uint8_t type, unsigned rom_code, uint8_t ram_code,
                                    bool multicart)
{
    unsigned banks = 2u << rom_code;
    uint8_t gb[0x4000] = {0};
    snprintf(path, 512, "%s/n64-tpak-%02x.gb", t_tmpdir(), (unsigned)type);
    FILE *file = fopen(path, "wb");
    CHECK(file);
    gb[0x147] = type;
    gb[0x148] = (uint8_t)rom_code;
    gb[0x149] = ram_code;
    for (unsigned bank = 0; bank < banks; ++bank) {
        gb[0] = (uint8_t)bank;
        gb[1] = (uint8_t)(bank >> 8);
        gb[0x2000] = (uint8_t)(0x80u | bank);
        if (multicart && !(bank & 15u)) {
            for (unsigned i = 0; i < 48; ++i)
                gb[0x104u + i] = (uint8_t)(0x33u + i);
        }
        CHECK_EQ(fwrite(gb, 1, sizeof gb, file), sizeof gb);
        if (!bank || multicart)
            memset(gb, 0, sizeof gb);
    }
    CHECK_EQ(fclose(file), 0);
    mach_new(t);
    rl_n64_pad_use_ports(t->m, true);
    CHECK_EQ(rl_settings_set("n64.p1.transfer_rom", path), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("n64.p1.pak", "transfer"), RL_SETTING_OK);
    rl_n64_pad_refresh(t->m);
    uint8_t out[3];
    const uint8_t info[] = {0};
    transfer_exchange(t, info, 1, out, 3);
    CHECK_EQ(out[2] & 1u, 1u);
    transfer_write(t, 0x8001, 0x84, false);
    transfer_write(t, 0xB010, 1, false);
}

static void transfer_mapper_new(mach *t, char path[512], uint8_t type, unsigned rom_code, uint8_t ram_code)
{
    transfer_mapper_fixture(t, path, type, rom_code, ram_code, false);
}

static void transfer_mapper_free(mach *t, const char *path)
{
    CHECK_EQ(rl_settings_set("n64.p1.pak", "none"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("n64.p1.transfer_rom", ""), RL_SETTING_OK);
    mach_free(t);
    CHECK_EQ(remove(path), 0);
}

TEST(n64_transfer_pak_distinguishes_mbc1_multicart_rom_wiring)
{
    static const uint8_t expected[2][3] = {{0x23, 0x30, 0x21}, {0x13, 0x10, 0x11}};
    static const uint8_t bank_register[] = {3, 0x10, 0};
    for (unsigned multicart = 0; multicart < 2; ++multicart) {
        mach t;
        char path[512];
        uint8_t out[33];
        transfer_mapper_fixture(&t, path, 1, 5, 0, multicart != 0);
        transfer_write(&t, 0xA00C, 1, false);
        transfer_write(&t, 0xC01B, 1, false);
        for (unsigned i = 0; i < sizeof bank_register; ++i) {
            transfer_write(&t, 0xA00C, 0, false);
            transfer_write(&t, 0xE016, bank_register[i], false);
            transfer_read(&t, 0xC01B, out);
            CHECK_EQ(out[0], 0);
            transfer_write(&t, 0xA00C, 1, false);
            transfer_read(&t, 0xC01B, out);
            CHECK_EQ(out[0], expected[multicart][i]);
        }
        transfer_write(&t, 0xE016, 1, false);
        transfer_write(&t, 0xA00C, 0, false);
        transfer_read(&t, 0xC01B, out);
        CHECK_EQ(out[0], multicart ? 0x10 : 0x20);
        transfer_mapper_free(&t, path);
    }
}

TEST(n64_transfer_pak_mbc2_uses_a8_and_mirrors_nibble_ram)
{
    mach t;
    char path[512];
    transfer_mapper_new(&t, path, 0x06, 1, 0);
    uint8_t out[33];
    transfer_write(&t, 0xA00C, 0, false);
    transfer_write(&t, 0xC10D, 3, false);
    transfer_write(&t, 0xC01B, 0x0A, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_read(&t, 0xC01B, out);
    CHECK_EQ(out[0], 3);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_write(&t, 0xE016, 0x40, true);
    transfer_read(&t, 0xE20F, out);
    for (unsigned i = 0; i < 32; ++i)
        CHECK_EQ(out[i], 0xF0u | (i & 15u));
    transfer_write(&t, 0xA00C, 0, false);
    transfer_write(&t, 0xC01B, 0, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_read(&t, 0xE20F, out);
    CHECK_EQ(out[0], 0xFF);
    transfer_mapper_free(&t, path);
}

TEST(n64_transfer_pak_mbc3_selects_ram_and_latches_a_halted_clock)
{
    mach t;
    char path[512];
    transfer_mapper_new(&t, path, 0x10, 1, 3);
    uint8_t out[33];
    transfer_write(&t, 0xA00C, 0, false);
    transfer_write(&t, 0xE016, 3, false);
    transfer_write(&t, 0xC01B, 0xA, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_read(&t, 0xC01B, out);
    CHECK_EQ(out[0], 3);
    transfer_write(&t, 0xC01B, 0x0C, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_write(&t, 0xE016, 0x40, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_write(&t, 0xC01B, 8, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_write(&t, 0xE016, 32, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_write(&t, 0xE016, 0, false);
    transfer_write(&t, 0xE016, 1, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_read(&t, 0xE016, out);
    CHECK_EQ(out[0], 32);
    CHECK_EQ(out[31], 32);
    transfer_write(&t, 0xE016, 45, false);
    transfer_read(&t, 0xE016, out);
    CHECK_EQ(out[0], 32);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_write(&t, 0xC01B, 3, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_write(&t, 0xE016, 0x41, true);
    transfer_read(&t, 0xE016, out);
    CHECK_EQ(out[31], 0x60);
    transfer_mapper_free(&t, path);
}

#if defined(RL_N64_GB_CART)
TEST(n64_transfer_pak_mbc6_loads_shared_cartridge_flash)
{
    mach t;
    char rom[512], root[512], flash[768], save[512], digest[65];
    uint8_t out[33];
    transfer_mapper_new(&t, rom, 0x20, 2, 3);
    mach_free(&t);
    CHECK_EQ(rl_data_sha256_file(rom, digest), 0);
    CHECK(rl_settings_user_dir(root, sizeof root, "relift"));
    int n = snprintf(flash, sizeof flash, "%s/cartridges/gb/%s/mbc6.flash", root, digest);
    CHECK(n > 0 && (size_t)n < sizeof flash);
    enum { FLASH_SIZE = 0x100101 };
    uint8_t *bytes = malloc(FLASH_SIZE);
    CHECK(bytes);
    memset(bytes, 0xFF, FLASH_SIZE);
    bytes[0x2037] = 0x6C;
    bytes[FLASH_SIZE - 1] = 0;
    bool seeded = rl_n64_write_file(flash, bytes, FLASH_SIZE);
    free(bytes);
    CHECK(seeded);

    mach_new(&t);
    rl_n64_pad_use_ports(t.m, true);
    n = snprintf(save, sizeof save, "%s/n64-tpak-flash-legacy", t_tmpdir());
    CHECK(n > 0 && (size_t)n < sizeof save);
    CHECK(rl_n64_save_load(t.m, save) >= 0);
    const uint8_t info[] = {0};
    transfer_exchange(&t, info, 1, out, 3);
    CHECK_EQ(out[2] & 1u, 1u);
    transfer_write(&t, 0x8000, 0x84, false);
    transfer_write(&t, 0xB000, 1, false);
    transfer_write(&t, 0xA000, 0, false);
    transfer_write(&t, 0xCC00, 1, false);
    transfer_write(&t, 0xE000, 1, false);
    transfer_write(&t, 0xA000, 1, false);
    transfer_read(&t, 0xC020, out);
    CHECK_EQ(out[0x17], 0);
    transfer_write(&t, 0xA000, 0, false);
    transfer_write(&t, 0xE800, 8, false);
    transfer_write(&t, 0xA000, 1, false);
    transfer_read(&t, 0xC020, out);
    transfer_mapper_free(&t, rom);
    CHECK_EQ(remove(flash), 0);
    CHECK_EQ(out[0x16], 0xFF);
    CHECK_EQ(out[0x17], 0x6C);
}

static void program_mbc6(mach *t)
{
    uint8_t out[33];
    transfer_write(t, 0xCC00, 1, false);
    transfer_write(t, 0xD000, 1, false);
    transfer_write(t, 0xE000, 1, false);
    transfer_write(t, 0xE800, 8, false);
    transfer_write(t, 0xF000, 2, false);
    transfer_write(t, 0xF800, 8, false);
    transfer_write(t, 0xA000, 1, false);
    static const struct { unsigned addr; uint8_t value; } cycle[] = {
        {0xF555, 0xAA}, {0xCAAA, 0x55}, {0xF555, 0xA0}, {0xC037, 0x6C}, {0xC037, 0}, {0xC000, 0xF0},
    };
    for (size_t i = 0; i < sizeof cycle / sizeof *cycle; ++i)
        rl_n64_pak_write(t->m, 0, cycle[i].addr, &cycle[i].value, 1);
    transfer_read(t, 0xC020, out);
    CHECK_EQ(out[0x16], 0xFF);
    CHECK_EQ(out[0x17], 0x6C);
}

TEST(n64_transfer_pak_mbc6_non_owner_does_not_retry)
{
    mach owner, reader;
    char rom[512], save[512];
    int n = snprintf(save, sizeof save, "%s/n64-tpak-reader", t_tmpdir());
    CHECK(n > 0 && (size_t)n < sizeof save);
    transfer_mapper_new(&owner, rom, 0x20, 2, 3);
    transfer_mapper_new(&reader, rom, 0x20, 2, 3);
    program_mbc6(&reader);
    CHECK_EQ(rl_n64_save_write(reader.m, save), 0);
    CHECK(!rl_n64_save_dirty(reader.m));
    CHECK_EQ(rl_n64_save_poll(reader.m, save, 0), 0);
    mach_free(&reader);
    transfer_mapper_free(&owner, rom);
}

TEST(n64_transfer_pak_mbc6_flash_dirty_is_independent_of_battery)
{
    mach t;
    char rom[512], root[512], flash[768], save[512], legacy[768], digest[65];
    transfer_mapper_new(&t, rom, 0x20, 2, 3);
    CHECK_EQ(rl_data_sha256_file(rom, digest), 0);
    CHECK(rl_settings_user_dir(root, sizeof root, "relift"));
    int n = snprintf(flash, sizeof flash, "%s/cartridges/gb/%s/mbc6.flash", root, digest);
    CHECK(n > 0 && (size_t)n < sizeof flash);
    n = snprintf(save, sizeof save, "%s/n64-tpak-flash-only", t_tmpdir());
    CHECK(n > 0 && (size_t)n < sizeof save);
    n = snprintf(legacy, sizeof legacy, "%s.p1.%s.tpk", save, digest);
    CHECK(n > 0 && (size_t)n < sizeof legacy);
    program_mbc6(&t);
    CHECK(rl_n64_save_dirty(t.m));
    CHECK(rl_n64_save_write(t.m, save) >= 0);
    CHECK(!rl_n64_save_dirty(t.m));
    FILE *file = fopen(flash, "rb");
    CHECK(file);
    CHECK_EQ(fseek(file, 0x2037, SEEK_SET), 0);
    CHECK_EQ(fgetc(file), 0x6C);
    CHECK_EQ(fclose(file), 0);
    CHECK(!rl_file_save_open(legacy));
    transfer_mapper_free(&t, rom);
    CHECK_EQ(remove(flash), 0);
}

TEST(n64_transfer_pak_mbc6_selects_independent_rom_and_ram_windows)
{
    mach t;
    char path[512];
    uint8_t out[33];
    transfer_mapper_new(&t, path, 0x20, 2, 3);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_read(&t, 0xC01B, out);
    CHECK_EQ(out[0], 1);
    transfer_read(&t, 0xE016, out);
    CHECK_EQ(out[0], 0x81);
    transfer_write(&t, 0xA00C, 0, false);
    transfer_write(&t, 0xE016, 5, false);
    transfer_write(&t, 0xF00A, 6, false);
    transfer_write(&t, 0xC01B, 0x0A, false);
    transfer_write(&t, 0xC41C, 2, false);
    transfer_write(&t, 0xC815, 5, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_read(&t, 0xC01B, out);
    CHECK_EQ(out[0], 0x82);
    transfer_read(&t, 0xE016, out);
    CHECK_EQ(out[0], 3);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_write(&t, 0xE016, 0x57, false);
    transfer_write(&t, 0xF00A, 0xA4, false);
    transfer_read(&t, 0xE016, out);
    CHECK_EQ(out[0], 0x57);
    transfer_read(&t, 0xF00A, out);
    CHECK_EQ(out[0], 0xA4);
    transfer_mapper_free(&t, path);
}

TEST(n64_transfer_pak_huc1_switches_rom_and_sram_banks)
{
    mach t;
    char path[512];
    uint8_t out[33];
    transfer_mapper_new(&t, path, 0xFF, 2, 3);
    transfer_write(&t, 0xA00C, 0, false);
    transfer_write(&t, 0xE016, 3, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_read(&t, 0xC01B, out);
    CHECK_EQ(out[0], 3);
    transfer_write(&t, 0xC01B, 2, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_write(&t, 0xE016, 0x59, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_write(&t, 0xC01B, 1, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_write(&t, 0xE016, 0x37, false);
    transfer_read(&t, 0xE016, out);
    CHECK_EQ(out[0], 0x37);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_write(&t, 0xC01B, 2, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_read(&t, 0xE016, out);
    CHECK_EQ(out[0], 0x59);
    transfer_mapper_free(&t, path);
}
#endif

TEST(n64_transfer_pak_mbc5_preserves_nine_rom_bank_bits)
{
    mach t;
    char path[512];
    transfer_mapper_new(&t, path, 0x1B, 8, 4);
    uint8_t out[33];
    transfer_write(&t, 0xA00C, 0, false);
    transfer_write(&t, 0xE016, 0, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_read(&t, 0xC01B, out);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 0);
    transfer_write(&t, 0xA00C, 0, false);
    transfer_write(&t, 0xF00A, 1, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_read(&t, 0xC01B, out);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 1);
    transfer_write(&t, 0xA00C, 0, false);
    transfer_write(&t, 0xC01B, 0x0A, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_write(&t, 0xC01B, 9, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_write(&t, 0xE016, 0x71, true);
    transfer_read(&t, 0xE016, out);
    CHECK_EQ(out[31], 0x90);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_write(&t, 0xC01B, 1, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_read(&t, 0xE016, out);
    CHECK_EQ(out[31], 0);
    transfer_mapper_free(&t, path);
}

TEST(n64_transfer_pak_battery_ram_and_clock_survive_reopen)
{
    mach t;
    char path[512], save[512];
    snprintf(save, sizeof save, "%s/n64-tpak-battery", t_tmpdir());
    transfer_mapper_new(&t, path, 0x10, 1, 3);
    transfer_write(&t, 0xA00C, 0, false);
    transfer_write(&t, 0xC01B, 0x0A, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_write(&t, 0xE016, 0x40, true);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_write(&t, 0xC01B, 0x0C, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_write(&t, 0xE016, 0x40, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_write(&t, 0xC01B, 8, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_write(&t, 0xE016, 39, false);
    CHECK(rl_n64_save_dirty(t.m));
    CHECK_EQ(rl_n64_save_write(t.m, save), 1);
    CHECK(!rl_n64_save_dirty(t.m));
    mach_free(&t);

    mach_new(&t);
    rl_n64_pad_use_ports(t.m, true);
    CHECK_EQ(rl_n64_save_load(t.m, save), 1);
    uint8_t out[33];
    const uint8_t info[] = {0};
    transfer_exchange(&t, info, 1, out, 3);
    transfer_write(&t, 0x8001, 0x84, false);
    transfer_write(&t, 0xB010, 1, false);
    transfer_write(&t, 0xA00C, 0, false);
    transfer_write(&t, 0xC01B, 0x0A, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_read(&t, 0xE016, out);
    for (unsigned i = 0; i < 32; ++i)
        CHECK_EQ(out[i], 0x40u + i);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_write(&t, 0xC01B, 8, false);
    transfer_write(&t, 0xE016, 0, false);
    transfer_write(&t, 0xE016, 1, false);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_read(&t, 0xE016, out);
    CHECK_EQ(out[0], 39);
    transfer_mapper_free(&t, path);
}

TEST(n64_transfer_pak_reports_and_consumes_cartridge_reset_status)
{
    mach t;
    char path[512];
    transfer_mapper_new(&t, path, 0x05, 1, 0);
    uint8_t out[33];
    const uint8_t enabled[] = {0x81, 0x8D, 0x89, 0x89};
    for (unsigned i = 0; i < sizeof enabled; ++i) {
        transfer_read(&t, 0xB010, out);
        for (unsigned j = 0; j < 32; ++j)
            CHECK_EQ(out[j], enabled[i]);
    }
    transfer_write(&t, 0xB010, 0, false);
    const uint8_t disabled[] = {0x88, 0x84, 0x80, 0x80};
    for (unsigned i = 0; i < sizeof disabled; ++i) {
        transfer_read(&t, 0xB010, out);
        for (unsigned j = 0; j < 32; ++j)
            CHECK_EQ(out[j], disabled[i]);
    }
    transfer_write(&t, 0x8001, 0xFE, false);
    transfer_read(&t, 0xB010, out);
    CHECK_EQ(out[0], 0);
    transfer_write(&t, 0x8001, 0x84, false);
    transfer_read(&t, 0xB010, out);
    CHECK_EQ(out[0], 0x80);
    transfer_mapper_free(&t, path);
}

TEST(n64_transfer_pak_power_on_starts_at_bank_zero)
{
    mach t;
    char path[512];
    transfer_mapper_new(&t, path, 0x05, 1, 0);
    uint8_t out[33];
    transfer_read(&t, 0xA00C, out);
    for (unsigned i = 0; i < 32; ++i)
        CHECK_EQ(out[i], 0);
    transfer_write(&t, 0xA00C, 2, false);
    transfer_read(&t, 0xA00C, out);
    CHECK_EQ(out[0], 2);
    transfer_write(&t, 0x8001, 0xFE, false);
    transfer_write(&t, 0x8001, 0x84, false);
    transfer_read(&t, 0xA00C, out);
    CHECK_EQ(out[0], 0);
    transfer_mapper_free(&t, path);
}

TEST(n64_transfer_pak_ignores_low_address_check_bits_on_reads_and_writes)
{
    mach t;
    char path[512];
    transfer_mapper_new(&t, path, 0x05, 1, 0);
    uint8_t valid[33], invalid[33];
    transfer_write(&t, 0xA00D, 2, false);
    transfer_read(&t, 0xA00C, valid);
    transfer_read(&t, 0xA00D, invalid);
    CHECK_EQ(valid[0], 2);
    CHECK_EQ(invalid[0], 2);
    CHECK(!memcmp(valid, invalid, sizeof valid));
    transfer_mapper_free(&t, path);
}

TEST(n64_si_dma_to_the_pif_takes_its_time_then_raises_the_interrupt)
{
    mach t;
    mach_new(&t);
    uint8_t block[64];
    block_new(block);
    block[0] = 0xFE;
    block[63] = 0;
    rl_n64_rdram_put(t.m, BLOCK, block, 64);
    rl_n64_write(t.m, SI_DRAM, 4, BLOCK);
    rl_n64_write(t.m, SI_PIF_WR, 4, PIF_RAM);
    CHECK_EQ(rl_n64_read(t.m, SI_STATUS, 4), 0x0411u);
    CHECK_EQ(rl_n64_read(t.m, SI_PIF_WR, 4), PIF_RAM);
    advance(&t, 4065u * 3u / 2u - 1u);
    CHECK_EQ(rl_n64_irq_pending(t.m), 0);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM, 4), 0u);
    advance(&t, 1);
    CHECK_EQ(rl_n64_irq_pending(t.m), RL_N64_IRQ_SI);
    CHECK_EQ(rl_n64_read(t.m, SI_STATUS, 4), 0x1000u);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM, 4), 0xFEFFFFFFu);
    rl_n64_write(t.m, SI_STATUS, 4, 0);
    CHECK_EQ(rl_n64_irq_pending(t.m), 0);
    CHECK_EQ(rl_n64_read(t.m, SI_STATUS, 4), 0u);
    mach_free(&t);
}

TEST(n64_si_dma_from_the_pif_lasts_as_long_as_the_block_on_the_wire)
{
    mach t;
    mach_new(&t);
    rl_n64_set_pad(t.m, 0, 0, 0, 0);
    uint8_t block[64];
    block_new(block);
    block[0] = 0x01;
    block[1] = 0x03;
    block[2] = 0x00;
    block[6] = 0xFE;
    block[63] = 1;
    send_block(&t, block);
    uint64_t cycles = (13600u + 22000u + 1420u) * 3u / 2u;
    rl_n64_write(t.m, SI_DRAM, 4, REPLY);
    rl_n64_write(t.m, SI_PIF_RD, 4, PIF_RAM);
    CHECK_EQ(rl_n64_read(t.m, SI_STATUS, 4), 0x0141u);
    advance(&t, cycles - 1u);
    CHECK_EQ(rl_n64_irq_pending(t.m), 0);
    advance(&t, 1);
    CHECK_EQ(rl_n64_irq_pending(t.m), RL_N64_IRQ_SI);
    CHECK_EQ(rl_n64_rdram(t.m)[(REPLY + 3) ^ 3], 0x05);
    mach_free(&t);
}

TEST(n64_pif_turnaround_flag_delays_each_executed_channel)
{
    mach t;
    mach_new(&t);
    rl_n64_set_pad(t.m, 0, 0, 0, 0);
    rl_n64_set_pad(t.m, 1, 0, 0, 0);
    uint64_t extra[2];
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t b[64], out[64];
        block_new(b);
        b[0] = 1;
        b[1] = 3;
        b[2] = 0;
        b[6] = i ? 1 : 0x81;
        b[7] = 3;
        b[8] = 0;
        b[12] = 0xFE;
        b[63] = 1;
        send_block(&t, b);
        uint64_t normal = read_block(&t, out);
        CHECK_EQ(out[3], 5u);
        b[63] = 5;
        send_block(&t, b);
        uint64_t delayed = read_block(&t, out);
        CHECK_EQ(out[3], 5u);
        CHECK_EQ(out[63], 4u);
        CHECK_EQ(read_block(&t, out), delayed);
        CHECK_EQ(out[63], 4u);
        CHECK(delayed > normal);
        extra[i] = delayed - normal;
    }
    CHECK(extra[0] > 47000u && extra[0] < 49000u);
    CHECK_EQ(extra[1], 2u * extra[0]);
    mach_free(&t);
}

TEST(n64_controller_status_and_state_commands)
{
    mach t;
    mach_new(&t);
    rl_n64_set_pad(t.m, 0, 0, 0, 0);
    rl_n64_set_pad(t.m, 1, RL_N64_PAD_A | RL_N64_PAD_START | RL_N64_PAD_C_LEFT, 20, -30);
    uint8_t b[64], out[64];
    block_new(b);
    b[0] = 0x01;
    b[1] = 0x03;
    b[2] = 0x00;
    b[6] = 0x01;
    b[7] = 0x04;
    b[8] = 0x01;
    b[13] = 0xFE;
    b[63] = 1;
    send_block(&t, b);
    read_block(&t, out);
    CHECK_EQ(out[0], 0x01);
    CHECK_EQ(out[1], 0x03);
    CHECK_EQ(out[3], 0x05);
    CHECK_EQ(out[4], 0x00);
    CHECK_EQ(out[5], 0x02);
    CHECK_EQ(out[6], 0x01);
    CHECK_EQ(out[7], 0x04);
    CHECK_EQ(out[9], 0x90);
    CHECK_EQ(out[10], 0x02);
    CHECK_EQ(out[11], 20);
    CHECK_EQ(out[12], 0xE2);
    CHECK_EQ(out[13], 0xFE);
    CHECK_EQ(out[63], 0x00);
    mach_free(&t);
}

TEST(n64_an_empty_port_flags_its_command_and_a_long_reply_flags_over)
{
    mach t;
    mach_new(&t);
    rl_n64_set_pad(t.m, 0, 0, 0, 0);
    uint8_t b[64], out[64];
    block_new(b);
    b[0] = 0x01;
    b[1] = 0x05;
    b[2] = 0x01;
    b[8] = 0x01;
    b[9] = 0x03;
    b[10] = 0x00;
    b[14] = 0xFE;
    b[63] = 1;
    send_block(&t, b);
    read_block(&t, out);
    CHECK_EQ(out[1], 0x45);
    CHECK_EQ(out[9], 0x83);
    mach_free(&t);
}

TEST(n64_the_block_parse_honors_padding_skips_resets_and_the_end_code)
{
    mach t;
    mach_new(&t);
    rl_n64_set_pad(t.m, 0, RL_N64_PAD_B, 0, 0);
    rl_n64_set_pad(t.m, 1, RL_N64_PAD_Z, 0, 0);
    rl_n64_set_pad(t.m, 2, RL_N64_PAD_L, 0, 0);
    uint8_t b[64], out[64];
    block_new(b);
    b[0] = 0xFF;
    b[1] = 0x00;
    b[2] = 0xFD;
    b[3] = 0x01;
    b[4] = 0x04;
    b[5] = 0x01;
    b[10] = 0xFE;
    b[11] = 0x01;
    b[12] = 0x04;
    b[13] = 0x01;
    b[63] = 1;
    send_block(&t, b);
    read_block(&t, out);
    CHECK_EQ(out[0], 0xFF);
    CHECK_EQ(out[1], 0x00);
    CHECK_EQ(out[2], 0xFD);
    CHECK_EQ(out[4], 0x04);
    CHECK_EQ(out[6], 0x00);
    CHECK_EQ(out[7], 0x20);
    CHECK_EQ(out[10], 0xFE);
    CHECK_EQ(out[11], 0x01);
    CHECK_EQ(out[12], 0x04);
    CHECK_EQ(out[13], 0x01);
    CHECK_EQ(out[14], 0xFF);
    mach_free(&t);
}

TEST(n64_a_block_is_parsed_only_when_it_carries_the_flag)
{
    mach t;
    mach_new(&t);
    rl_n64_set_pad(t.m, 0, RL_N64_PAD_START, 0, 0);
    uint8_t b[64], out[64];
    block_new(b);
    b[0] = 0x01;
    b[1] = 0x04;
    b[2] = 0x01;
    b[7] = 0xFE;
    b[63] = 1;
    send_block(&t, b);
    read_block(&t, out);
    CHECK_EQ(out[63], 0x00);
    CHECK_EQ(out[3], 0x10);
    rl_n64_set_pad(t.m, 0, RL_N64_PAD_B, 0, 0);
    block_new(b);
    b[0] = 0x01;
    b[1] = 0x04;
    b[2] = 0x01;
    b[7] = 0xFE;
    b[63] = 0;
    send_block(&t, b);
    read_block(&t, out);
    CHECK_EQ(out[3], 0x40);
    block_new(b);
    b[2] = 0x01;
    b[3] = 0x04;
    b[4] = 0x01;
    b[9] = 0xFE;
    b[63] = 0;
    send_block(&t, b);
    read_block(&t, out);
    CHECK_EQ(out[5], 0xFF);
    b[63] = 1;
    send_block(&t, b);
    read_block(&t, out);
    CHECK_EQ(out[5], 0x40);
    mach_free(&t);
}

TEST(n64_pif_ram_by_the_cpu_and_the_write_window_of_the_bus)
{
    mach t;
    mach_new(&t);
    rl_n64_write(t.m, PIF_RAM + 4, 4, 0x11223344u);
    CHECK_EQ(rl_n64_read(t.m, SI_STATUS, 4), 0x09B3u);
    rl_n64_write(t.m, PIF_RAM + 8, 4, 0xAABBCCDDu);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 12, 4), 0x11223344u);
    CHECK_EQ(rl_n64_read(t.m, SI_STATUS, 4) & 2u, 0u);
    advance(&t, 2150u * 3u / 2u);
    CHECK_EQ(rl_n64_irq_pending(t.m), 0);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 8, 4), 0u);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 6, 2), 0x3344u);
    CHECK_EQ(rl_n64_read(t.m, 0x1FC00000u, 4), 0u);
    rl_n64_write(t.m, PIF_RAM + 8, 4, 0xAABBCCDDu);
    advance(&t, 2150u * 3u / 2u - 1u);
    CHECK_EQ(rl_n64_irq_pending(t.m), 0);
    advance(&t, 1);
    CHECK_EQ(rl_n64_irq_pending(t.m), RL_N64_IRQ_SI);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 8, 4), 0xAABBCCDDu);
    mach_free(&t);
}

TEST(n64_pif_rom_and_ram_mirror_across_the_si_address_window)
{
    mach t;
    mach_new(&t);
    rl_n64_write(t.m, 0x1FCFFFC4u, 4, 0x1234ABCDu);
    advance(&t, 4000);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 4u, 4), 0x1234ABCDu);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 0x804u, 4), 0x1234ABCDu);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 8u, 4), 0u);
    rl_n64_write(t.m, 0x1FC00800u, 4, 0xFFFFFFFFu);
    advance(&t, 4000);
    CHECK_EQ(rl_n64_read(t.m, 0x1FC00800u, 4), 0u);
    CHECK_EQ(rl_n64_read(t.m, 0x1FC00000u, 4), 0u);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 4u, 4), 0x1234ABCDu);
    rl_n64_write(t.m, 0x1FD007C4u, 4, 0xDA2BEA7Du);
    advance(&t, 4000);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 4u, 4), 0x1234ABCDu);
    CHECK_EQ(rl_n64_read(t.m, 0x1FD007C4u, 4), 0x07C407C4u);
    mach_free(&t);
}

TEST(n64_si_short_write_uses_the_latched_pif_address_not_rdram)
{
    mach t;
    mach_new(&t);
    rl_n64_write(t.m, SI_DRAM, 4, BLOCK);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 12, 4), 0u);
    rl_n64_write(t.m, SI_PIF_RD + 4, 4, 0xA4C3F986u);
    CHECK_EQ(rl_n64_read(t.m, SI_STATUS, 4) & 1u, 1u);
    advance(&t, 10000);
    CHECK_EQ(rl_n64_read(t.m, SI_STATUS, 4) & 1u, 0u);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 12, 4), 0xA4C3F986u);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 16, 4), 0u);
    CHECK_EQ(rl_n64_read(t.m, BLOCK, 4), 0u);
    CHECK_EQ(rl_n64_read(t.m, SI_DRAM, 4), BLOCK);
    mach_free(&t);
}

TEST(n64_si_short_read_replaces_the_shared_data_latch)
{
    mach t;
    mach_new(&t);
    rl_n64_write(t.m, PIF_RAM + 8, 4, 0x917F4823u);
    advance(&t, 10000);
    rl_n64_write(t.m, SI_STATUS, 4, 0);
    rl_n64_write(t.m, SI_DRAM, 4, REPLY);
    CHECK_EQ(rl_n64_read(t.m, PIF_RAM + 8, 4), 0x917F4823u);
    rl_n64_write(t.m, SI_PIF_WR + 4, 4, 0x1FC007CCu);
    CHECK_EQ(rl_n64_read(t.m, SI_STATUS, 4) & 1u, 1u);
    advance(&t, 10000);
    CHECK_EQ(rl_n64_read(t.m, SI_STATUS, 4) & 1u, 0u);
    CHECK_EQ(rl_n64_read(t.m, SI_PIF_WR + 4, 4), 0x917F4823u);
    CHECK_EQ(rl_n64_read(t.m, SI_PIF_RD + 4, 4), 0x917F4823u);
    CHECK_EQ(rl_n64_read(t.m, REPLY, 4), 0u);
    CHECK_EQ(rl_n64_read(t.m, SI_DRAM, 4), REPLY);
    mach_free(&t);
}

TEST(n64_the_cpu_can_write_a_command_block_word_by_word)
{
    mach t;
    mach_new(&t);
    rl_n64_set_pad(t.m, 0, RL_N64_PAD_UP, 0, 0);
    uint8_t out[64];
    rl_n64_write(t.m, PIF_RAM + 0, 4, 0x01040100u);
    advance(&t, 4000);
    rl_n64_write(t.m, PIF_RAM + 4, 4, 0xFFFFFFFEu);
    advance(&t, 4000);
    rl_n64_write(t.m, PIF_RAM + 60, 4, 0x00000001u);
    advance(&t, 4000);
    rl_n64_write(t.m, SI_STATUS, 4, 0);
    read_block(&t, out);
    CHECK_EQ(out[3], 0x08);
    mach_free(&t);
}

TEST(n64_controller_pak_commands_answer_as_an_empty_slot)
{
    mach t;
    mach_new(&t);
    rl_n64_set_pad(t.m, 0, 0, 0, 0);
    uint8_t b[64], out[64];
    block_new(b);
    b[0] = 0x03;
    b[1] = 0x21;
    b[2] = 0x02;
    b[3] = 0x80;
    b[4] = 0x01;
    b[38] = 0xFE;
    b[63] = 1;
    send_block(&t, b);
    read_block(&t, out);
    for (unsigned i = 5; i < 37; i++)
        CHECK_EQ(out[i], 0x00);
    CHECK_EQ(out[37], 0xFF);

    block_new(b);
    b[0] = 0x23;
    b[1] = 0x01;
    b[2] = 0x03;
    b[3] = 0x80;
    b[4] = 0x01;
    for (unsigned i = 0; i < 32; i++)
        b[5 + i] = (uint8_t)i;
    b[38] = 0xFE;
    b[63] = 1;
    send_block(&t, b);
    read_block(&t, out);
    CHECK_EQ(out[37], 0x33 ^ 0xFF);
    mach_free(&t);
}

TEST(n64_the_pad_cancels_opposite_directions_and_reads_the_reset_combination)
{
    mach t;
    mach_new(&t);
    rl_n64_set_pad(t.m, 0, RL_N64_PAD_UP | RL_N64_PAD_DOWN | RL_N64_PAD_LEFT, 5, 6);
    uint8_t b[64], out[64];
    block_new(b);
    b[0] = 0x01;
    b[1] = 0x04;
    b[2] = 0x01;
    b[7] = 0xFE;
    b[63] = 1;
    send_block(&t, b);
    read_block(&t, out);
    CHECK_EQ(out[3], 0x02);
    CHECK_EQ(out[4], 0x00);
    CHECK_EQ(out[5], 5);
    CHECK_EQ(out[6], 6);
    rl_n64_set_pad(t.m, 0, RL_N64_PAD_L | RL_N64_PAD_R | RL_N64_PAD_START | RL_N64_PAD_A, 40, 40);
    read_block(&t, out);
    CHECK_EQ(out[3], 0x80);
    CHECK_EQ(out[4], 0x80 | 0x20 | 0x10);
    CHECK_EQ(out[5], 0);
    CHECK_EQ(out[6], 0);
    mach_free(&t);
}

/** @brief Sends 15 challenge bytes with the challenge flag and reads the block back; the flag must be cleared. */
static void ask(mach *t, const uint8_t *question, uint8_t *answer)
{
    uint8_t block[64], out[64];
    block_new(block);
    memcpy(block + 0x30, question, 15);
    block[0x3F] = 0x02;
    send_block(t, block);
    read_block(t, out);
    CHECK_EQ(out[0x3F], 0);
    for (unsigned i = 0; i < 0x30; i++)
        CHECK_EQ(out[i], 0xFF);
    memcpy(answer, out + 0x30, 15);
}

/** @brief The answers and the digest come from mupen64plus-core's independent n64_cic_nus_6105.c run on the same inputs. */
TEST(n64_the_6105_boot_chip_answers_a_challenge)
{
    static const uint8_t expected[4][15] = {
        {0xBF, 0x9F, 0x9F, 0x9F, 0x9F, 0x9F, 0x9F, 0x9F, 0x9F, 0x9F, 0x9F, 0x9F, 0x9F, 0x9F, 0x9F},
        {0x69, 0x49, 0xA3, 0x25, 0x0F, 0x49, 0xA3, 0x25, 0x0F, 0x49, 0xA3, 0x25, 0x0F, 0x49, 0xA3},
        {0xBF, 0xEB, 0xF3, 0x6D, 0x75, 0xE5, 0x35, 0x8F, 0x1F, 0x6B, 0x73, 0xE3, 0x33, 0x8D, 0x95},
        {0x45, 0xD3, 0x92, 0x60, 0xA3, 0xCA, 0x7E, 0xFF, 0x16, 0x0C, 0x2B, 0x0E, 0x1A, 0x7D, 0x1C},
    };
    mach t;
    mach_new(&t);
    rl_n64_set_cic(t.m, 6105);
    uint8_t question[15], answer[15];
    for (unsigned n = 0; n < 4; n++) {
        for (unsigned i = 0; i < 15; i++)
            question[i] = (uint8_t)(n == 0 ? 0 : n == 1 ? 0xFF : n == 2 ? 17 * i : 37 * i + 91);
        ask(&t, question, answer);
        for (unsigned i = 0; i < 15; i++)
            CHECK_EQ(answer[i], expected[n][i]);
    }
    uint32_t x = 1, digest = 2166136261u;
    for (unsigned n = 0; n < 4096; n++) {
        for (unsigned i = 0; i < 30; i++) {
            x = x * 1664525u + 1013904223u;
            question[i / 2] = (uint8_t)(i % 2 ? question[i / 2] | x >> 28 : x >> 28 << 4);
        }
        ask(&t, question, answer);
        for (unsigned i = 0; i < 30; i++)
            digest = (digest ^ (answer[i / 2] >> (i % 2 ? 0 : 4) & 15u)) * 16777619u;
    }
    CHECK_EQ(digest, 0x99CDCF77u);
    mach_free(&t);
}

TEST(n64_another_boot_chip_leaves_the_challenge_as_it_was)
{
    static const uint32_t chips[] = {0, 6101, 6102, 6103, 6106, 7102, 8303};
    mach t;
    mach_new(&t);
    uint8_t question[15], answer[15];
    for (unsigned i = 0; i < 15; i++)
        question[i] = (uint8_t)(37 * i + 91);
    for (unsigned n = 0; n < sizeof chips / sizeof chips[0]; n++) {
        rl_n64_set_cic(t.m, chips[n]);
        ask(&t, question, answer);
        for (unsigned i = 0; i < 15; i++)
            CHECK_EQ(answer[i], question[i]);
    }
    mach_free(&t);
}

TEST(n64_the_first_controller_follows_the_port_table_when_asked)
{
    mach t;
    mach_new(&t);
    rl_ports_reset();
    rl_ports_script_reset();
    CHECK(rl_ports_declare(rl_n64_ports, rl_n64_ports_count));
    rl_ports_bind_defaults();
    CHECK(rl_ports_set_script("0+100:p1.a,0+100:p1.c_up,0+100:p1.stick_x=1,0+100:p1.stick_y=-0.5"));
    rl_ports_script_frame(1);
    rl_n64_pad_use_ports(t.m, true);
    uint8_t b[64], out[64];
    block_new(b);
    b[0] = 0x01;
    b[1] = 0x04;
    b[2] = 0x01;
    b[7] = 0xFE;
    b[63] = 1;
    send_block(&t, b);
    read_block(&t, out);
    CHECK_EQ(out[3], 0x80);
    CHECK_EQ(out[4], 0x08);
    CHECK_EQ(out[5], 85);
    CHECK_EQ(out[6], 0xD9);
    rl_n64_pad_use_ports(t.m, false);
    read_block(&t, out);
    CHECK_EQ(out[1], 0x84);
    rl_ports_script_reset();
    rl_ports_reset();
    mach_free(&t);
}
