#include "core.h"
#include "runner.h"
#include "smsmain.h"

#include <relift/sms/run.h>
#include <relift/z80/abi.h>

#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>

static bool writing;
static unsigned read_back;
static uint16_t reg, ram_address;
static uint8_t enable;

static uint64_t battery_guest(rl_ctx *c, uint8_t *mem)
{
    rl_sms_write(c, mem, reg, 1, enable);
    if (writing)
        rl_sms_write(c, mem, ram_address, 1, 0x5A);
    else
        read_back = (unsigned)rl_sms_read(c, mem, ram_address, 1);
    return rl_pend_exit_process(c, 23);
}

static void play_battery(sms_system system, sms_mapper mapper, const char *dir, bool write)
{
    static const rl_fn_entry irq[] = {
        {RL_Z80_ENTRY + 0, 1, 0, battery_guest}, {RL_Z80_ENTRY + 1, 1, 0, battery_guest},
        {RL_Z80_ENTRY + 2, 1, 0, battery_guest}, {RL_Z80_ENTRY + 3, 1, 0, battery_guest},
    };
    static const rl_fn_entry entry[] = {{0, 1, 0, battery_guest}};
    static const rl_unit irqs = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .name = "sms-battery-irq",
                                 .fn_count = 4, .fns = irq};
    static const rl_unit code = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .name = "sms-battery-code",
                                 .fn_count = 1, .fns = entry};
    static const rl_sms_rom_unit units[] = {{.unit = &code}};
    uint8_t rom[0x8000] = {0};
    memcpy(rom + 0x7FF0, "TMR SEGA", 8);
    rom[0x7FFC] = 0x34;
    rom[0x7FFD] = 0x12;
    rl_sms_program p = {.rom = rom, .rom_len = sizeof rom, .system = system, .mapper = mapper,
                        .entries = &irqs, .roms = units, .rom_count = 1};
    if (mapper == SMS_MAPPER_SEGA) {
        reg = 0xFFFC;
        enable = 0x0C; /* Select the second 16 KiB RAM bank. */
        ram_address = 0x8123;
    } else {
        reg = 0x4000;
        enable = 0x80;
        ram_address = 0xA123;
    }

    char setting[256];
    snprintf(setting, sizeof setting, "save.dir=%s", dir);
    char *argv[] = {"sms", "--headless", "--no-audio", "--relift-set", setting};
    pid_t child = fork();
    CHECK(child >= 0);
    if (child < 0)
        return;
    if (!child) {
        writing = write;
        read_back = 0;
        int rc = rl_sms_main(&p, sizeof argv / sizeof *argv, argv);
        _exit(rc == 23 && (write || read_back == 0x5A) ? 0 : 1);
    }
    int status = 0;
    CHECK_EQ(waitpid(child, &status, 0), child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void relaunch_battery(sms_system system, sms_mapper mapper, size_t len, size_t offset)
{
    char dir[] = "sms-battery.XXXXXX", path[256];
    CHECK(mkdtemp(dir));
    snprintf(path, sizeof path, "%s/sms-1234.sav", dir);
    play_battery(system, mapper, dir, true);
    FILE *f = fopen(path, "rb");
    if (!f) {
        rmdir(dir);
        CHECK(f != NULL);
        return;
    }
    CHECK_EQ(fseek(f, 0, SEEK_END), 0);
    CHECK_EQ(ftell(f), len);
    CHECK_EQ(fseek(f, (long)offset, SEEK_SET), 0);
    CHECK_EQ(fgetc(f), 0x5A);
    fclose(f);
    /* The reader is a separate child of the untouched test process, not a warmed runtime. */
    play_battery(system, mapper, dir, false);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(master_system_sega_battery_is_32k_and_survives_relaunch)
{
    relaunch_battery(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000, 0x4123);
}

TEST(game_gear_codemasters_battery_is_8k_and_survives_relaunch)
{
    relaunch_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, 0x2000, 0x123);
}

static void keep_malformed_battery(sms_system system, sms_mapper mapper, size_t image_len)
{
    char dir[] = "sms-battery.XXXXXX", path[256];
    CHECK(mkdtemp(dir));
    snprintf(path, sizeof path, "%s/sms-1234.sav", dir);
    uint8_t expected[0x8000 + 1], got[sizeof expected];
    for (size_t i = 0; i < image_len; i++)
        expected[i] = (uint8_t)(i & 0xff);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f)
        return;
    CHECK_EQ(fwrite(expected, 1, image_len, f), image_len);
    CHECK_EQ(fclose(f), 0);
    /* The guest writes SRAM, so a rejected mount must disarm a later flush. */
    play_battery(system, mapper, dir, true);
    f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f) {
        size_t n = fread(got, 1, sizeof got, f);
        CHECK_EQ(n, image_len);
        CHECK(n == image_len && memcmp(expected, got, n) == 0);
        CHECK_EQ(fgetc(f), EOF);
        CHECK_EQ(fclose(f), 0);
    }
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(sms_and_gg_keep_a_battery_image_that_is_one_byte_short)
{
    keep_malformed_battery(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000 - 1);
    keep_malformed_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, 0x2000 - 1);
}

TEST(sms_and_gg_keep_a_battery_image_that_is_one_byte_too_long)
{
    keep_malformed_battery(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000 + 1);
    keep_malformed_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, 0x2000 + 1);
}
#endif
