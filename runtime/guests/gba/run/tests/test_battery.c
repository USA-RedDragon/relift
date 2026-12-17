#include "gbamain.h"
#include "cpu.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <unistd.h>

static bool write_guest;

static uint64_t boot_and_exit(rl_ctx *c, uint8_t *mem)
{
    if (write_guest)
        rl_gba_cpu_write(c, mem, 0x0E000000u, 1, 0x42);
    return rl_pend_exit_process(c, 23);
}

static void play(const char *path, bool write)
{
    static const rl_fn_entry fn[] = {{0x08000000u, 4, 0, boot_and_exit}};
    static const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .name = "battery-test",
                                 .fn_count = 1, .fns = fn};
    const rl_unit *units[] = {&unit};
    uint8_t rom[0x400] = {0};
    memcpy(rom + 0x200, "SRAM_V113", 9);
    rl_gba_program p = {.rom = rom, .rom_len = sizeof rom, .units = units, .unit_count = 1, .save = path};
    write_guest = write;
    char *args[] = {"gba", "--headless", NULL};
    CHECK_EQ(rl_gba_main(&p, 2, args), 23);
}

TEST(clean_gba_exit_does_not_create_a_battery_image)
{
    char dir[PATH_MAX], save[PATH_MAX + 64];
    CHECK(t_mkdtemp(dir, sizeof dir, "gba-battery.XXXXXX"));
    snprintf(save, sizeof save, "%s/cart.sav", dir);
    play(save, false);
    CHECK(access(save, F_OK) != 0);
    remove(save);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(dirty_gba_exit_creates_a_battery_image)
{
    char dir[PATH_MAX], save[PATH_MAX + 64];
    CHECK(t_mkdtemp(dir, sizeof dir, "gba-battery.XXXXXX"));
    snprintf(save, sizeof save, "%s/cart.sav", dir);
    play(save, true);
    FILE *f = fopen(save, "rb");
    CHECK(f);
    if (f) {
        CHECK_EQ(fgetc(f), 0x42);
        fclose(f);
    }
    remove(save);
    CHECK_EQ(rmdir(dir), 0);
}

static void rejected_battery_is_kept(bool write)
{
    char dir[PATH_MAX], save[PATH_MAX + 64];
    CHECK(t_mkdtemp(dir, sizeof dir, "gba-battery.XXXXXX"));
    snprintf(save, sizeof save, "%s/cart.sav", dir);
    FILE *f = fopen(save, "wb");
    CHECK(f);
    if (!f)
        return;
    CHECK_EQ(fputc('X', f), 'X');
    CHECK_EQ(fclose(f), 0);
    play(save, write);
    f = fopen(save, "rb");
    CHECK(f);
    if (f) {
        CHECK_EQ(fgetc(f), 'X');
        CHECK_EQ(fgetc(f), EOF);
        fclose(f);
    }
    remove(save);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(rejected_gba_battery_image_is_kept_through_a_session_without_writes)
{
    rejected_battery_is_kept(false);
}

TEST(rejected_gba_battery_image_is_not_replaced_even_after_a_guest_write)
{
    rejected_battery_is_kept(true);
}
#endif
