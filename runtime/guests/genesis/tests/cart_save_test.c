#include "runner.h"
#include "bus.h"

#include <relift/filesave.h>
#include <stdio.h>
#include <stdlib.h>

static md_bus bus;
static uint8_t payload[4];

static void power(void)
{
    md_cart cart = {.sram = payload, .sram_size = sizeof payload, .sram_start = 0x200001,
                    .sram_end = 0x200007, .sram_lanes = MD_SRAM_ODD};
    md_bus_reset(&bus, &cart, false);
}

TEST(md_cartridge_saves_only_changed_guest_bytes_and_reopens_them)
{
    const char *dir = getenv("TMPDIR");
    char path[4096];
    CHECK(dir && *dir);
    CHECK(rl_file_save_path_in(path, sizeof path, dir, "genesis-battery-roundtrip.sav"));
    for (size_t i = 0; i < sizeof payload; i++)
        payload[i] = 0;
    power();
    CHECK_EQ(md_cart_save_attach(&bus, path), 0);
    CHECK_EQ(md_cart_save_flush(&bus), 0);
    CHECK(fopen(path, "rb") == NULL);
    md_bus_write8(&bus, 0, 0x200001, 0x5b);
    md_bus_write8(&bus, 0, 0x200007, 0xa1);
    CHECK_EQ(md_cart_save_flush(&bus), 0);
    for (size_t i = 0; i < sizeof payload; i++)
        payload[i] = 0xcc;
    power();
    CHECK_EQ(md_cart_save_attach(&bus, path), 0);
    CHECK_EQ(md_bus_read8(&bus, 0, 0x200001), 0x5b);
    CHECK_EQ(md_bus_read8(&bus, 0, 0x200003), 0);
    CHECK_EQ(md_bus_read8(&bus, 0, 0x200007), 0xa1);
    CHECK_EQ(remove(path), 0);
    md_bus_write8(&bus, 0, 0x200001, 0x5b);
    md_bus_write8(&bus, 0, 0xA130F1, 0x03);
    md_bus_write8(&bus, 0, 0x200007, 0xff);
    CHECK_EQ(md_cart_save_flush(&bus), 0);
    CHECK(fopen(path, "rb") == NULL);
}

TEST(md_cartridge_save_rejects_truncated_files_without_replacing_them)
{
    const char *dir = getenv("TMPDIR");
    char path[4096];
    CHECK(dir && *dir);
    CHECK(rl_file_save_path_in(path, sizeof path, dir, "genesis-battery-malformed.sav"));
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fputc(0x6e, f), 0x6e);
    CHECK_EQ(fclose(f), 0);
    power();
    payload[0] = 0x21;
    CHECK_EQ(md_cart_save_attach(&bus, path), -1);
    CHECK_EQ(md_bus_read8(&bus, 0, 0x200001), 0x21);
    md_bus_write8(&bus, 0, 0x200001, 0x65);
    CHECK_EQ(md_cart_save_flush(&bus), 0);
    f = fopen(path, "rb");
    CHECK(f != NULL);
    CHECK_EQ(fgetc(f), 0x6e);
    CHECK_EQ(fgetc(f), EOF);
    CHECK_EQ(fclose(f), 0);
    CHECK_EQ(remove(path), 0);
}

static void save_record(uint64_t now, uint32_t slot, uint8_t value)
{
    md_bus_write8(&bus, now, slot, value);
    md_bus_write8(&bus, now, slot + 2u, (uint8_t)(0xffu ^ value));
}

static int read_record(uint64_t now, uint32_t slot)
{
    uint8_t value = md_bus_read8(&bus, now, slot);
    uint8_t check = md_bus_read8(&bus, now, slot + 2u);
    return (value ^ check) == 0xffu ? value : -1;
}

TEST(md_cartridge_save_supplies_the_older_record_after_an_interrupted_guest_update)
{
    static const uint32_t first = 0x200001u, primary = 0x200003u, backup = 0x200009u, last = 0x20000fu;
    const char *dir = getenv("TMPDIR");
    char path[4096];
    uint8_t storage[8] = {0x81, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x18};
    const md_cart cart = {.sram = storage, .sram_size = sizeof storage, .sram_start = first,
        .sram_end = last, .sram_lanes = MD_SRAM_ODD};
    CHECK(dir && *dir);
    CHECK(rl_file_save_path_in(path, sizeof path, dir, "genesis-battery-interrupted.sav"));
    md_bus_reset(&bus, &cart, false);
    CHECK_EQ(md_cart_save_attach(&bus, path), 0);
    md_bus_write8(&bus, 0, 0xa130f1, 1);
    save_record(7, primary, 0x39);
    save_record(14, backup, 0x24);
    md_bus_write8(&bus, 21, 0xa130f1, 3);
    CHECK_EQ(read_record(28, primary), 0x39);
    CHECK_EQ(md_cart_save_flush(&bus), 0);

    md_bus_write8(&bus, 35, 0xa130f1, 1);
    md_bus_write8(&bus, 42, primary, 0x6e);
    CHECK_EQ(md_cart_save_flush(&bus), 0);
    for (size_t i = 0; i < sizeof storage; i++)
        storage[i] = 0;
    md_bus_reset(&bus, &cart, false);
    CHECK_EQ(md_cart_save_attach(&bus, path), 0);
    CHECK_EQ(read_record(0, primary), -1);
    CHECK_EQ(read_record(7, backup), 0x24);
    CHECK_EQ(md_bus_read8(&bus, 14, first), 0x81);
    CHECK_EQ(md_bus_read8(&bus, 21, last), 0x18);
    CHECK_EQ(remove(path), 0);
}
