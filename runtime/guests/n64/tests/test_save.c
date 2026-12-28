/**
 * @file test_save.c
 * @brief The Nintendo 64 cartridge's save memory: SRAM and Flash behind the
 * PI (CPU accesses and DMA), the Flash chip's command sequences and timing,
 * EEPROM on joybus channel 4, and the save files.
 */
#include "runner.h"

#include "n64.h"
#include "n64_int.h"

#include <relift/settings.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/** @brief Whether the n guest bytes of RDRAM at a equal b. */
static bool ram_eq(rl_n64 *m, uint32_t a, const uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        uint8_t v;
        rl_n64_rdram_get(m, a + i, &v, 1);
        if (v != b[i])
            return false;
    }
    return true;
}

/** @brief Sets the n guest bytes of RDRAM at a to v. */
static void ram_set(rl_n64 *m, uint32_t a, uint8_t v, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        rl_n64_rdram_put(m, a + i, &v, 1);
}

enum {
    SI_DRAM = 0x04800000u,
    SI_PIF_RD = 0x04800004u,
    SI_PIF_WR = 0x04800010u,
    SI_STATUS = 0x04800018u,
    PI_DRAM = 0x04600000u,
    PI_CART = 0x04600004u,
    PI_RD_LEN = 0x04600008u,
    PI_WR_LEN = 0x0460000Cu,
    PI_STATUS = 0x04600010u,
    PI_BSD2_PGS = 0x0460002Cu,
    PIF_RAM = 0x1FC007C0u,
    SRAM = 0x08000000u,
    FLASH_CMD = 0x08010000u,
    MS = 93750,
};

typedef struct mach {
    rl_sched *s;
    rl_sched_cpu *k;
    rl_n64 *m;
    uint8_t rom[0x2000];
} mach;

static void mach_new(mach *t)
{
    memset(t->rom, 0x55, sizeof t->rom);
    t->s = rl_sched_create(NULL);
    t->k = rl_sched_add_cpu(t->s, 1);
    t->m = rl_n64_create(t->rom, sizeof t->rom);
    rl_n64_attach(t->m, t->s, t->k);
    rl_n64_mi_lower(t->m, RL_N64_IRQ_ALL);
    rl_n64_write(t->m, PI_BSD2_PGS, 4, 7);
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

/** @brief A PI DMA of len bytes between RDRAM at dram and the cartridge bus at cart, then the time it takes. */
static void pi_dma(mach *t, bool to_cart, uint32_t dram, uint32_t cart, uint32_t len)
{
    rl_n64_write(t->m, PI_DRAM, 4, dram);
    rl_n64_write(t->m, PI_CART, 4, cart);
    rl_n64_write(t->m, to_cart ? PI_RD_LEN : PI_WR_LEN, 4, len - 1u);
    advance(t, 2 * MS);
    rl_n64_write(t->m, PI_STATUS, 4, 2);
}

static void flash_cmd(mach *t, uint32_t word)
{
    rl_n64_write(t->m, FLASH_CMD, 4, word);
    advance(t, 1000);
}

/** @brief Runs one joybus block of channel 4 (channels 0 to 3 skipped) and returns the reply bytes of the block. */
static void eeprom_block(mach *t, const uint8_t *cmd, unsigned n, uint8_t *reply)
{
    uint8_t b[64];
    memset(b, 0xFF, sizeof b);
    b[0] = b[1] = b[2] = b[3] = 0;
    memcpy(b + 4, cmd, n);
    b[4 + n] = 0xFE;
    b[63] = 1;
    rl_n64_rdram_put(t->m, 0x1000, b, 64);
    rl_n64_write(t->m, SI_DRAM, 4, 0x1000);
    rl_n64_write(t->m, SI_PIF_WR, 4, PIF_RAM);
    advance(t, 7000);
    rl_n64_write(t->m, SI_STATUS, 4, 0);
    rl_n64_write(t->m, SI_DRAM, 4, 0x2000);
    rl_n64_write(t->m, SI_PIF_RD, 4, PIF_RAM);
    advance(t, 100000);
    rl_n64_write(t->m, SI_STATUS, 4, 0);
    rl_n64_rdram_get(t->m, 0x2000 + 4, reply, n);
}

TEST(n64_cartridge_joybus_rtc_reports_independent_health_bits)
{
    mach t;
    mach_new(&t);
    CHECK_EQ(rl_settings_set("n64.cart.rtc", "true"), RL_SETTING_OK);
    const uint8_t info[6] = {1, 3, 6};
    const uint8_t read[13] = {2, 9, 7, 3};
    uint8_t control[13] = {10, 1, 8, 0, 3};
    uint8_t reply[13];
    for (unsigned stopped = 0; stopped < 2; ++stopped) {
        control[5] = (uint8_t)(stopped * 4u);
        eeprom_block(&t, control, sizeof control, reply);
        for (unsigned faults = 0; faults < 4; ++faults) {
            t.m->cart.rtc.battery_failed = (faults & 1u) != 0;
            t.m->cart.rtc.crystal_failed = (faults & 2u) != 0;
            unsigned expected = stopped * 0x80u | faults;
            eeprom_block(&t, info, sizeof info, reply);
            CHECK_EQ(reply[1], 3u);
            CHECK_EQ(reply[3], 0u);
            CHECK_EQ(reply[4], 0x10u);
            CHECK_EQ(reply[5], expected);
            eeprom_block(&t, read, sizeof read, reply);
            CHECK_EQ(reply[1], 9u);
            CHECK_EQ(reply[12], expected);
            eeprom_block(&t, control, sizeof control, reply);
            CHECK_EQ(reply[1], 1u);
            CHECK_EQ(reply[12], expected);
        }
    }
    CHECK_EQ(rl_settings_set("n64.cart.rtc", "false"), RL_SETTING_OK);
    mach_free(&t);
}

TEST(n64_cartridge_joybus_rtc_reads_aliases_and_the_empty_block)
{
    mach t;
    mach_new(&t);
    CHECK_EQ(rl_settings_set("n64.cart.rtc", "true"), RL_SETTING_OK);
    uint8_t read[13] = {2, 9, 7, 0xFC}, reply[13];
    static const uint8_t boot_control[8] = {3};
    eeprom_block(&t, read, sizeof read, reply);
    CHECK_EQ(reply[1], 9u);
    CHECK(!memcmp(reply + 4, boot_control, sizeof boot_control));
    CHECK_EQ(reply[12], 0u);
    read[3] = 0xFF;
    static const uint8_t empty[8] = {0};
    eeprom_block(&t, read, sizeof read, reply);
    CHECK_EQ(reply[1], 9u);
    CHECK(!memcmp(reply + 4, empty, sizeof empty));
    CHECK_EQ(reply[12], 0u);
    CHECK_EQ(rl_settings_set("n64.cart.rtc", "false"), RL_SETTING_OK);
    mach_free(&t);
}

TEST(n64_cartridge_joybus_rtc_writes_aliased_control_and_masks_readback)
{
    mach t;
    mach_new(&t);
    CHECK_EQ(rl_settings_set("n64.cart.rtc", "true"), RL_SETTING_OK);
    uint8_t write[13] = {10, 1, 8, 0x80, 0xFF, 0xFB, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    uint8_t read[13] = {2, 9, 7, 0}, reply[13];
    eeprom_block(&t, write, sizeof write, reply);
    CHECK_EQ(reply[1], 1u);
    CHECK_EQ(reply[12], 0x80u);
    static const uint8_t masked[8] = {3, 0x82, 0, 0, 0x7F, 0x3F, 0, 0};
    eeprom_block(&t, read, sizeof read, reply);
    CHECK(!memcmp(reply + 4, masked, sizeof masked));
    CHECK_EQ(reply[12], 0x80u);
    CHECK_EQ(rl_settings_set("n64.cart.rtc", "false"), RL_SETTING_OK);
    mach_free(&t);
}

TEST(n64_cartridge_joybus_rtc_write_protects_each_writable_block)
{
    mach t;
    mach_new(&t);
    CHECK_EQ(rl_settings_set("n64.cart.rtc", "true"), RL_SETTING_OK);
    static const uint8_t original[2][8] = {
        {0xF1, 0x82, 0x73, 0x64, 0x55, 0x46, 0x37, 0x28},
        {0x12, 0x34, 0x86, 0x29, 4, 2, 0x24, 1},
    };
    static const uint8_t replacement[2][8] = {
        {0xA8, 0x57, 0x96, 0x25, 0x84, 0x43, 0x62, 0x31},
        {0x31, 0x23, 0x87, 0x29, 4, 2, 0x24, 1},
    };
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t control[13] = {10, 1, 8, 0, 0, 4};
        uint8_t write[13] = {10, 1, 8, (uint8_t)(i + 1u)};
        uint8_t read[13] = {2, 9, 7, write[3]}, reply[13];
        eeprom_block(&t, control, sizeof control, reply);
        memcpy(write + 4, original[i], 8);
        eeprom_block(&t, write, sizeof write, reply);
        CHECK_EQ(reply[1], 1u);
        CHECK_EQ(reply[12], 0x80u);
        control[4] = (uint8_t)(1u << i);
        eeprom_block(&t, control, sizeof control, reply);
        memcpy(write + 4, replacement[i], 8);
        eeprom_block(&t, write, sizeof write, reply);
        CHECK_EQ(reply[1], 1u);
        CHECK_EQ(reply[12], 0x80u);
        eeprom_block(&t, read, sizeof read, reply);
        CHECK(!memcmp(reply + 4, original[i], 8));
        control[4] ^= 3u;
        eeprom_block(&t, control, sizeof control, reply);
        eeprom_block(&t, write, sizeof write, reply);
        eeprom_block(&t, read, sizeof read, reply);
        CHECK(!memcmp(reply + 4, replacement[i], 8));
    }
    CHECK_EQ(rl_settings_set("n64.cart.rtc", "false"), RL_SETTING_OK);
    mach_free(&t);
}

TEST(n64_cartridge_joybus_clock_can_be_stopped_set_and_resumed)
{
    mach t;
    mach_new(&t);
    uint8_t status[6] = {1, 3, 6}, reply[15];
    eeprom_block(&t, status, sizeof status, reply);
    CHECK_EQ(reply[1], 0x83u);
    CHECK_EQ(rl_settings_set("n64.cart.rtc", "true"), RL_SETTING_OK);
    eeprom_block(&t, status, sizeof status, reply);
    CHECK_EQ(reply[1], 3u);
    CHECK_EQ(reply[3], 0u);
    CHECK_EQ(reply[4], 0x10u);
    CHECK_EQ(reply[5], 0u);

    uint8_t stop[13] = {10, 1, 8, 0, 0, 4};
    eeprom_block(&t, stop, sizeof stop, reply);
    advance(&t, 21 * MS);
    eeprom_block(&t, status, sizeof status, reply);
    CHECK_EQ(reply[5], 0x80u);
    const uint8_t stamp[8] = {0x59, 0x59, 0xA3, 0x29, 4, 2, 0x24, 1};
    uint8_t set[13] = {10, 1, 8, 2};
    memcpy(set + 4, stamp, sizeof stamp);
    eeprom_block(&t, set, sizeof set, reply);
    advance(&t, RL_N64_HZ);
    uint8_t read[13] = {2, 9, 7, 2};
    eeprom_block(&t, read, sizeof read, reply);
    CHECK(!memcmp(reply + 4, stamp, sizeof stamp));
    uint8_t run[13] = {10, 1, 8, 0, 3, 0};
    eeprom_block(&t, run, sizeof run, reply);
    advance(&t, RL_N64_HZ + 21 * MS);
    eeprom_block(&t, read, sizeof read, reply);
    const uint8_t rollover[8] = {0, 0, 0x80, 1, 5, 3, 0x24, 1};
    CHECK(!memcmp(reply + 4, rollover, sizeof rollover));
    CHECK_EQ(reply[12], 0u);
    CHECK_EQ(rl_settings_set("n64.cart.rtc", "false"), RL_SETTING_OK);
    mach_free(&t);
}

TEST(n64_sram_answers_at_domain_2_and_mirrors_every_32_kib)
{
    mach t;
    mach_new(&t);
    CHECK_EQ(rl_n64_read(t.m, SRAM, 4), 0u);
    rl_n64_write(t.m, SRAM + 0x10, 4, 0x01020304u);
    CHECK_EQ(rl_n64_read(t.m, PI_STATUS, 4), 2u);
    rl_n64_write(t.m, SRAM + 0x14, 4, 0xDEADBEEFu);
    advance(&t, 200);
    CHECK_EQ(rl_n64_read(t.m, PI_STATUS, 4), 0u);
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0x14, 4), 0u);
    rl_n64_write(t.m, SRAM + 0x14, 4, 0xDEADBEEFu);
    advance(&t, 200);
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0x10, 4), 0x01020304u);
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0x14, 4), 0xDEADBEEFu);
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0x8010, 4), 0x01020304u);
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0x16, 2), 0xBEEFu);
    CHECK(rl_n64_save_dirty(t.m));
    mach_free(&t);
}

TEST(n64_a_read_of_nothing_in_domain_2_or_past_the_rom_gives_the_address)
{
    mach t;
    mach_new(&t);
    CHECK_EQ(rl_n64_read(t.m, 0x05000100u, 4), 0x01000100u);
    CHECK_EQ(rl_n64_read(t.m, 0x10002000u, 4), 0x20002000u);
    CHECK_EQ(rl_n64_read(t.m, 0x10000000u, 4), 0x55555555u);
    mach_free(&t);
}

TEST(n64_sram_by_dma_in_both_directions)
{
    mach t;
    mach_new(&t);
    for (unsigned i = 0; i < 64; i++)
        rl_n64_rdram(t.m)[(0x3000 + i) ^ 3] = (uint8_t)(i * 3 + 1);
    pi_dma(&t, true, 0x3000, SRAM + 0x100, 64);
    ram_set(t.m, 0x4000, 0, 64);
    pi_dma(&t, false, 0x4000, SRAM + 0x100, 64);
    {
        uint8_t x_[64];
        rl_n64_rdram_get(t.m, 0x3000, x_, 64);
        CHECK(ram_eq(t.m, 0x4000, x_, 64));
    }
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0x100, 4), 0x0104070Au);
    mach_free(&t);
}

TEST(n64_the_first_write_to_the_flash_command_register_makes_the_chip_answer)
{
    mach t;
    mach_new(&t);
    rl_n64_write(t.m, SRAM + 0x20, 4, 0x11111111u);
    advance(&t, 200);
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0x20, 4), 0x11111111u);
    flash_cmd(&t, 0xE1000000u);
    CHECK_EQ(rl_n64_read(t.m, SRAM, 4), 0x11118001u);
    pi_dma(&t, false, 0x5000, SRAM, 8);
    const uint8_t id[8] = {0x11, 0x11, 0x80, 0x01, 0x00, 0xC2, 0x00, 0x1D};
    CHECK(ram_eq(t.m, 0x5000, id, 8));
    flash_cmd(&t, 0xF0000000u);
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0x20, 4), 0xFFFFFFFFu);
    mach_free(&t);
}

TEST(n64_flash_erase_program_and_status_take_their_time)
{
    mach t;
    mach_new(&t);
    flash_cmd(&t, 0xD2000000u);
    flash_cmd(&t, 0xD2000000u);
    CHECK_EQ(rl_n64_read(t.m, SRAM, 4) & 0xFFFFu, 0x008Cu);

    flash_cmd(&t, 0x4B000000u | (3u << 7));
    flash_cmd(&t, 0x78000000u);
    CHECK_EQ(rl_n64_read(t.m, SRAM, 4) & 0xFFFFu, 0x000Eu);
    CHECK_EQ(rl_n64_read(t.m, SRAM, 4) & 0xFFFFu, 0x000Eu);
    advance(&t, 84 * MS);
    CHECK_EQ(rl_n64_read(t.m, SRAM, 4) & 0x80u, 0u);
    advance(&t, 2 * MS);
    CHECK_EQ(rl_n64_read(t.m, SRAM, 4) & 0xFFFFu, 0x008Cu);

    for (unsigned i = 0; i < 128; i++)
        rl_n64_rdram(t.m)[(0x3000 + i) ^ 3] = (uint8_t)(0xF0 | (i & 15));
    flash_cmd(&t, 0xF0000000u);
    flash_cmd(&t, 0xB4000000u);
    pi_dma(&t, true, 0x3000, SRAM, 128);
    flash_cmd(&t, 0xA5000000u | (3u * 128u));
    CHECK_EQ(rl_n64_read(t.m, SRAM, 4) & 0xFFFFu, 0x000Du);
    advance(&t, 4 * MS);
    CHECK_EQ(rl_n64_read(t.m, SRAM, 4) & 0xFFFFu, 0x008Cu);
    flash_cmd(&t, 0xF0000000u);
    ram_set(t.m, 0x4000, 0, 256);
    pi_dma(&t, false, 0x4000, SRAM + 0xC000, 128);
    {
        uint8_t x_[128];
        rl_n64_rdram_get(t.m, 0x3000, x_, 128);
        CHECK(ram_eq(t.m, 0x4000, x_, 128));
    }
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0xC000 + 128, 4), 0xFFFFFFFFu);

    ram_set(t.m, 0x3000, 0x3C, 128);
    flash_cmd(&t, 0xB4000000u);
    pi_dma(&t, true, 0x3000, SRAM, 128);
    flash_cmd(&t, 0xA5000000u | (3u * 128u));
    advance(&t, 4 * MS);
    flash_cmd(&t, 0xF0000000u);
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0xC000, 4), 0x30303030u);
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0xC004, 4), 0x34343434u);
    mach_free(&t);
}

TEST(n64_flash_commands_are_ignored_while_the_chip_is_busy_and_a_chip_erase_clears_all)
{
    mach t;
    mach_new(&t);
    flash_cmd(&t, 0x3C000000u);
    flash_cmd(&t, 0x78000000u);
    flash_cmd(&t, 0xF0000000u);
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0x100, 4) & 0xFFFFu, 0x000Eu);
    advance(&t, 86 * MS);
    flash_cmd(&t, 0xF0000000u);
    CHECK_EQ(rl_n64_read(t.m, SRAM + 0x100, 4), 0xFFFFFFFFu);
    mach_free(&t);
}

TEST(n64_eeprom_status_read_and_write_over_joybus_channel_4)
{
    mach t;
    mach_new(&t);
    uint8_t status[] = {0x01, 0x03, 0x00, 0xFF, 0xFF, 0xFF};
    uint8_t r[16];
    eeprom_block(&t, status, sizeof status, r);
    CHECK_EQ(r[3], 0x00);
    CHECK_EQ(r[4], 0xC0);
    CHECK_EQ(r[5], 0x00);

    uint8_t write[] = {0x0A, 0x01, 0x05, 0x02, 1, 2, 3, 4, 5, 6, 7, 8, 0xFF};
    eeprom_block(&t, write, sizeof write, r);
    CHECK_EQ(r[1], 0x01);
    CHECK_EQ(r[12], 0x00);
    CHECK(rl_n64_save_dirty(t.m));
    eeprom_block(&t, status, sizeof status, r);
    CHECK_EQ(r[5], 0x80);
    uint8_t read[] = {0x02, 0x08, 0x04, 0x02, 0, 0, 0, 0, 0, 0, 0, 0};
    eeprom_block(&t, read, sizeof read, r);
    CHECK_EQ(r[4], 0xFF);
    advance(&t, 6 * MS);
    eeprom_block(&t, read, sizeof read, r);
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(r[4 + i], i + 1);
    eeprom_block(&t, status, sizeof status, r);
    CHECK_EQ(r[5], 0x00);
    mach_free(&t);
}

static void path_of(char *out, size_t n, const char *name)
{
    snprintf(out, n, "%s/relift-n64-save-%ld-%s", t_tmpdir(), (long)getpid(), name);
}

static void remove_saves(const char *base)
{
    static const char *const ext[] = {".eep", ".sra", ".fla", ".eep.tmp", ".sra.tmp", ".fla.tmp"};
    char p[600];
    for (unsigned i = 0; i < sizeof ext / sizeof ext[0]; i++) {
        snprintf(p, sizeof p, "%s%s", base, ext[i]);
        remove(p);
    }
}

static size_t file_size(const char *base, const char *ext)
{
    char p[600];
    snprintf(p, sizeof p, "%s%s", base, ext);
    FILE *f = fopen(p, "rb");
    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    size_t n = (size_t)ftell(f);
    fclose(f);
    return n;
}

TEST(n64_explicit_4k_eeprom_starts_without_an_existing_save)
{
    rl_n64_declare_settings(NULL);
    CHECK_EQ(rl_settings_set("n64.cart.eeprom", "4k"), RL_SETTING_OK);
    char base[512];
    path_of(base, sizeof base, "4k");
    mach t;
    mach_new(&t);
    uint8_t status[] = {1, 3, 0, 0, 0, 0}, reply[16];
    eeprom_block(&t, status, sizeof status, reply);
    CHECK_EQ(reply[4], 0x80u);
    uint8_t write[] = {10, 1, 5, 63, 0xAB, 2, 3, 4, 5, 6, 7, 0xCD, 0};
    eeprom_block(&t, write, sizeof write, reply);
    CHECK_EQ(reply[12], 0u);
    advance(&t, 6 * MS);
    CHECK_EQ(rl_n64_save_write(t.m, base), 1);
    CHECK_EQ(file_size(base, ".eep"), 512u);
    mach_free(&t);
    mach_new(&t);
    CHECK_EQ(rl_n64_save_load(t.m, base), 1);
    uint8_t read[] = {2, 8, 4, 63, 0, 0, 0, 0, 0, 0, 0, 0};
    eeprom_block(&t, read, sizeof read, reply);
    CHECK(!memcmp(reply + 4, write + 4, 8));
    mach_free(&t);
    CHECK_EQ(rl_settings_set("n64.cart.eeprom", "16k"), RL_SETTING_OK);
    mach_new(&t);
    CHECK_EQ(rl_n64_save_load(t.m, base), 1);
    eeprom_block(&t, status, sizeof status, reply);
    CHECK_EQ(reply[4], 0x80u);
    mach_free(&t);
    remove_saves(base);
    CHECK_EQ(rl_settings_set("n64.cart.eeprom", "auto"), RL_SETTING_OK);
}

TEST(n64_banked_sram_keeps_three_separate_pi_windows_and_persists)
{
    rl_n64_declare_settings(NULL);
    CHECK_EQ(rl_settings_set("n64.cart.sram", "768k"), RL_SETTING_OK);
    mach t;
    mach_new(&t);
    static const uint32_t banks[] = {0x08000000u, 0x08040000u, 0x08080000u};
    for (unsigned i = 0; i < 3; ++i) {
        ram_set(t.m, 0x3000u, (uint8_t)(0x4Eu + i), 8);
        pi_dma(&t, true, 0x3000u, banks[i], 8);
    }
    ram_set(t.m, 0x3000u, 0xD8u, 8);
    pi_dma(&t, true, 0x3000u, 0x080C0000u, 8);
    for (unsigned i = 0; i < 3; ++i) {
        pi_dma(&t, false, 0x4000u + 8u * i, banks[i], 8);
        uint8_t block[8];
        rl_n64_rdram_get(t.m, 0x4000u + 8u * i, block, sizeof block);
        for (unsigned j = 0; j < sizeof block; ++j)
            CHECK_EQ(block[j], 0x4Eu + i);
    }
    char base[512];
    path_of(base, sizeof base, "sram-banked");
    CHECK_EQ(rl_n64_save_write(t.m, base), 1);
    CHECK_EQ(file_size(base, ".sra"), 0x18000u);
    mach_free(&t);
    CHECK_EQ(rl_settings_set("n64.cart.sram", "auto"), RL_SETTING_OK);
    mach_new(&t);
    CHECK_EQ(rl_n64_save_load(t.m, base), 1);
    for (unsigned i = 0; i < 3; ++i)
        CHECK_EQ(rl_n64_read(t.m, banks[i], 4), (0x4Eu + i) * 0x01010101u);
    mach_free(&t);
    remove_saves(base);
}

TEST(n64_flashram_silicon_reply_selects_macronix_or_matsushita)
{
    static const struct {
        const char *choice;
        uint8_t manufacturer, device;
        bool repeat_device;
    } profiles[] = {{"mx29l1101", 0xC2, 0x1D, false},   {"mx29l1100", 0xC2, 0x1E, false},
                    {"mn63f81mpn", 0x32, 0xF1, true}, {"mx29l0000", 0xC2, 0x00, false},
                    {"mx29l0001", 0xC2, 0x01, false}, {"mx29l1101_b", 0xC2, 0x84, false},
                    {"mx29l1101_c", 0xC2, 0x8E, false}};
    rl_n64_declare_settings(NULL);
    for (unsigned i = 0; i < sizeof profiles / sizeof profiles[0]; ++i) {
        CHECK_EQ(rl_settings_set("n64.cart.flash_id", profiles[i].choice), RL_SETTING_OK);
        mach t;
        mach_new(&t);
        flash_cmd(&t, 0xE1000000u);
        pi_dma(&t, false, 0x1000u, SRAM, 16);
        uint8_t reply[16];
        rl_n64_rdram_get(t.m, 0x1000u, reply, sizeof reply);
        const uint8_t first[] = {0x11, 0x11, 0x80, 1, 0, profiles[i].manufacturer, 0, profiles[i].device};
        CHECK(!memcmp(reply, first, sizeof first));
        if (profiles[i].repeat_device) {
            for (unsigned j = 8; j < sizeof reply; j += 2) {
                CHECK_EQ(reply[j], 0u);
                CHECK_EQ(reply[j + 1], profiles[i].device);
            }
        } else {
            CHECK(!memcmp(reply + 8, first, sizeof first));
        }
        pi_dma(&t, false, 0x1010u, SRAM + 0x20u, 8);
        rl_n64_rdram_get(t.m, 0x1010u, reply, 8);
        CHECK(!memcmp(reply, first, sizeof first));
        mach_free(&t);
    }
    CHECK_EQ(rl_settings_set("n64.cart.flash_id", "mx29l1101"), RL_SETTING_OK);
}

TEST(n64_matsushita_flashram_latches_open_bus_in_id_mode)
{
    static const uint32_t offsets[] = {0x10024u, 0x20024u, 0x34u, 0x34u, 0x40024u};
    static const uint8_t mx[] = {0x11, 0x11, 0x80, 1, 0, 0xC2, 0, 0x1E, 0x11, 0x11, 0x80, 1, 0, 0xC2, 0, 0x1E};
    static const uint8_t mn[] = {0x11, 0x11, 0x80, 1, 0, 0x32, 0, 0xF1, 0, 0xF1, 0, 0xF1, 0, 0xF1, 0, 0xF1};
    rl_n64_declare_settings(NULL);
    for (unsigned profile = 0; profile < 2; ++profile) {
        bool matsushita = profile != 0;
        CHECK_EQ(rl_settings_set("n64.cart.flash_id", matsushita ? "mn63f81mpn" : "mx29l1100"), RL_SETTING_OK);
        mach t;
        mach_new(&t);
        rl_n64_write(t.m, PI_BSD2_PGS, 4, 15);
        for (unsigned i = 0; i < sizeof offsets / sizeof offsets[0]; ++i) {
            if (i == 0 || i == 3)
                flash_cmd(&t, 0xE1000000u);
            ram_set(t.m, 0x0FF8u, 0xA5, 32);
            pi_dma(&t, false, 0x1000u, SRAM + offsets[i], 16);
            uint8_t bytes[32];
            rl_n64_rdram_get(t.m, 0x0FF8u, bytes, sizeof bytes);
            for (unsigned j = 0; j < 8; ++j) {
                CHECK_EQ(bytes[j], 0xA5u);
                CHECK_EQ(bytes[j + 24], 0xA5u);
            }
            if (matsushita && (i == 1 || i == 2)) {
                for (unsigned j = 8; j < 24; j += 2) {
                    CHECK_EQ(bytes[j], 0u);
                    CHECK_EQ(bytes[j + 1], offsets[i] & 0xFFu);
                }
            } else {
                CHECK(!memcmp(bytes + 8, matsushita ? mn : mx, 16));
            }
        }
        mach_free(&t);
    }
    CHECK_EQ(rl_settings_set("n64.cart.flash_id", "mx29l1101"), RL_SETTING_OK);
}

TEST(n64_save_path_preserves_root_precedence_and_stem)
{
    static const struct {
        const char *rom, *base;
    } cases[] = {{"game.z64", "./game"}, {"/roms/Game.v1.z64", "/roms/Game.v1"}, {"/game", "/game"},
                 {"roms\\.hidden", "roms/.hidden"}, {"roms\\.hidden.n64", "roms/.hidden"}};
    char out[512];
    rl_settings_declare_runtime();
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        size_t n = strlen(cases[i].base);
        CHECK(rl_n64_save_path(out, n + 1, cases[i].rom));
        CHECK(strcmp(out, cases[i].base) == 0);
        CHECK(!rl_n64_save_path(out, n, cases[i].rom));
    }
    CHECK(!rl_n64_save_path(out, sizeof out, NULL));
    CHECK(!rl_n64_save_path(out, sizeof out, ""));
    CHECK(!rl_n64_save_path(out, sizeof out, "/roms/"));

    rl_settings_set_app("relift-save-test");
    char user[4096], want[sizeof user + sizeof "/save/game"];
    CHECK(rl_settings_user_dir(user, sizeof user, "relift-save-test"));
    snprintf(want, sizeof want, "%s/save/game", user);
    CHECK(rl_n64_save_path(out, sizeof out, "/roms/game.z64"));
    CHECK(strcmp(out, want) == 0);
    CHECK_EQ(rl_settings_set("save.dir", "/chosen\\\\"), RL_SETTING_OK);
    CHECK(rl_n64_save_path(out, sizeof out, "/roms/game.z64"));
    CHECK(strcmp(out, "/chosen/game") == 0);
    rl_settings_reset();
}

TEST(n64_cartridge_clock_save_restores_a_stopped_calendar)
{
    char base[512], file[520];
    path_of(base, sizeof base, "rtc");
    snprintf(file, sizeof file, "%s.rtc", base);
    mach t;
    mach_new(&t);
    CHECK_EQ(rl_settings_set("n64.cart.rtc", "true"), RL_SETTING_OK);
    uint8_t stop[13] = {10, 1, 8, 0, 0, 4}, reply[13];
    eeprom_block(&t, stop, sizeof stop, reply);
    CHECK_EQ(reply[12], 0x80u);
    uint8_t set[13] = {10, 1, 8, 2, 0x45, 0x30, 0x92, 0x17, 5, 5, 0x24, 1};
    eeprom_block(&t, set, sizeof set, reply);
    CHECK_EQ(reply[12], 0x80u);
    CHECK(rl_n64_save_dirty(t.m));
    CHECK_EQ(rl_n64_save_write(t.m, base), 1);
    CHECK(!rl_n64_save_dirty(t.m));
    mach_free(&t);

    mach_new(&t);
    CHECK_EQ(rl_n64_save_load(t.m, base), 1);
    uint8_t read[13] = {2, 9, 7, 2};
    advance(&t, RL_N64_HZ);
    eeprom_block(&t, read, sizeof read, reply);
    CHECK(!memcmp(reply + 4, set + 4, 8));
    CHECK_EQ(reply[12], 0x80u);
    uint8_t run[13] = {10, 1, 8, 0, 3, 0};
    eeprom_block(&t, run, sizeof run, reply);
    CHECK_EQ(rl_n64_save_write(t.m, base), 1);
    mach_free(&t);

    FILE *f = fopen(file, "r+b");
    CHECK(f);
    uint8_t wall[8];
    CHECK_EQ(fseek(f, 16, SEEK_SET), 0);
    CHECK_EQ(fread(wall, 1, sizeof wall, f), sizeof wall);
    uint64_t ago = 0;
    for (unsigned i = 0; i < sizeof wall; ++i)
        ago = ago << 8 | wall[i];
    ago -= 120;
    for (unsigned i = 0; i < sizeof wall; ++i)
        wall[i] = (uint8_t)(ago >> (56 - i * 8));
    CHECK_EQ(fseek(f, 16, SEEK_SET), 0);
    CHECK_EQ(fwrite(wall, 1, sizeof wall, f), sizeof wall);
    CHECK_EQ(fclose(f), 0);

    mach_new(&t);
    CHECK_EQ(rl_n64_save_load(t.m, base), 1);
    eeprom_block(&t, read, sizeof read, reply);
    CHECK_EQ(reply[6], 0x92u);
    CHECK(reply[5] >= 0x32u);
    CHECK_EQ(reply[12], 0u);
    CHECK_EQ(rl_settings_set("n64.cart.rtc", "false"), RL_SETTING_OK);
    CHECK_EQ(remove(file), 0);
    mach_free(&t);
}

TEST(n64_the_save_files_hold_only_what_the_game_changed_and_load_back)
{
    char base[512];
    path_of(base, sizeof base, "a");
    remove_saves(base);
    mach t;
    mach_new(&t);
    CHECK_EQ(rl_n64_save_load(t.m, base), 0);
    CHECK_EQ(rl_n64_save_write(t.m, base), 0);
    rl_n64_write(t.m, SRAM + 4, 4, 0x0A0B0C0Du);
    advance(&t, 200);
    CHECK_EQ(rl_n64_save_poll(t.m, base, 1000000), 0);
    advance(&t, 1000000);
    CHECK_EQ(rl_n64_save_poll(t.m, base, 1000000), 1);
    CHECK(!rl_n64_save_dirty(t.m));
    CHECK_EQ(file_size(base, ".sra"), 0x8000u);
    CHECK_EQ(file_size(base, ".eep"), 0u);
    CHECK_EQ(file_size(base, ".fla"), 0u);
    mach_free(&t);

    mach u;
    mach_new(&u);
    CHECK_EQ(rl_n64_save_load(u.m, base), 1);
    CHECK_EQ(rl_n64_read(u.m, SRAM + 4, 4), 0x0A0B0C0Du);
    CHECK(!rl_n64_save_dirty(u.m));
    mach_free(&u);
    remove_saves(base);
}

TEST(n64_truncated_cartridge_save_stays_unchanged_after_guest_writes)
{
    char base[512], file[520];
    path_of(base, sizeof base, "truncated");
    snprintf(file, sizeof file, "%s.sra", base);
    const uint8_t truncated[] = {0x23, 0x45, 0x67};
    FILE *f = fopen(file, "wb");
    CHECK(f);
    CHECK_EQ(fwrite(truncated, 1, sizeof truncated, f), sizeof truncated);
    CHECK_EQ(fclose(f), 0);

    mach t;
    mach_new(&t);
    CHECK_EQ(rl_n64_save_load(t.m, base), -1);
    rl_n64_write(t.m, SRAM + 4, 4, 0x0A0B0C0Du);
    CHECK_EQ(rl_n64_read(t.m, SRAM + 4, 4), 0x0A0B0C0Du);
    int polled = rl_n64_save_poll(t.m, base, 0);
    int written = rl_n64_save_write(t.m, base);
    f = fopen(file, "rb");
    CHECK(f);
    uint8_t actual[sizeof truncated];
    CHECK_EQ(fread(actual, 1, sizeof actual, f), sizeof actual);
    CHECK(!memcmp(actual, truncated, sizeof actual));
    CHECK_EQ(fgetc(f), EOF);
    CHECK(!ferror(f));
    CHECK_EQ(fclose(f), 0);
    CHECK_EQ(polled, 0);
    CHECK_EQ(written, 0);
    CHECK(!rl_n64_save_dirty(t.m));
    CHECK_EQ(remove(file), 0);
    mach_free(&t);
}

TEST(n64_a_flash_file_makes_the_chip_answer_from_the_start_and_a_small_eeprom_file_reports_4_kbit)
{
    char base[512];
    path_of(base, sizeof base, "b");
    remove_saves(base);
    static uint8_t fl[0x20000];
    memset(fl, 0xA5, sizeof fl);
    char p[600];
    snprintf(p, sizeof p, "%s.fla", base);
    FILE *f = fopen(p, "wb");
    CHECK(f != NULL);
    fwrite(fl, 1, sizeof fl, f);
    fclose(f);
    snprintf(p, sizeof p, "%s.eep", base);
    f = fopen(p, "wb");
    CHECK(f != NULL);
    memset(fl, 0x5A, 512);
    fwrite(fl, 1, 512, f);
    fclose(f);

    mach t;
    mach_new(&t);
    CHECK_EQ(rl_n64_save_load(t.m, base), 2);
    CHECK_EQ(rl_n64_read(t.m, SRAM, 4), 0xA5A5A5A5u);
    uint8_t status[] = {0x01, 0x03, 0x00, 0xFF, 0xFF, 0xFF};
    uint8_t r[16];
    eeprom_block(&t, status, sizeof status, r);
    CHECK_EQ(r[4], 0x80);
    mach_free(&t);
    remove_saves(base);

    snprintf(p, sizeof p, "%s.sra", base);
    f = fopen(p, "wb");
    CHECK(f != NULL);
    fwrite(fl, 1, 100, f);
    fclose(f);
    mach u;
    mach_new(&u);
    CHECK_EQ(rl_n64_save_load(u.m, base), -1);
    mach_free(&u);
    remove_saves(base);
}
