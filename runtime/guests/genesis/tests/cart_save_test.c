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
