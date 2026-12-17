#include "core.h"
#include "runner.h"
#include "smsmain.h"

#include <relift/sms/run.h>
#include <relift/z80/abi.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int after, read_back;
static uint16_t reg, ram_address;
static uint8_t enable;
static const char *concurrent_save;
static const char *profile_dir;

static void write_image(const char *path, size_t len, uint8_t value)
{
    uint8_t image[0x8000];
    CHECK(len <= sizeof image);
    memset(image, value, len);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f) {
        CHECK_EQ(fwrite(image, 1, len, f), len);
        CHECK_EQ(fclose(f), 0);
    }
}

static uint64_t battery_guest(rl_ctx *c, uint8_t *mem)
{
    rl_sms_write(c, mem, reg, 1, enable);
    read_back = (int)rl_sms_read(c, mem, ram_address, 1);
    if (after >= 0)
        rl_sms_write(c, mem, ram_address, 1, (uint8_t)after);
    if (concurrent_save)
        write_image(concurrent_save, 0x2000, 0xAB);
    return rl_pend_exit_process(c, 23);
}

static void play_battery(sms_system system, sms_mapper mapper, const char *dir, int initial, int update)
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
    rom[0x7FFF] = system == SMS_SYSTEM_GG ? 0x6C : 0x4C;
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

    char setting[PATH_MAX + 16];
    snprintf(setting, sizeof setting, "save.dir=%s", dir);
    char *argv[] = {"sms", "--headless", "--no-audio", "--relift-set", setting};
    pid_t child = fork();
    CHECK(child >= 0);
    if (child < 0)
        return;
    if (!child) {
        after = update;
        read_back = -1;
        if (profile_dir && setenv("XDG_DATA_HOME", profile_dir, 1) != 0)
            _exit(2);
        int rc = rl_sms_main(&p, profile_dir ? 3 : sizeof argv / sizeof *argv, argv);
        _exit(rc == 23 && (initial < 0 || read_back == initial) ? 0 : 1);
    }
    int status = 0;
    CHECK_EQ(waitpid(child, &status, 0), child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void relaunch_battery(sms_system system, sms_mapper mapper, size_t len, size_t offset)
{
    char dir[PATH_MAX], path[PATH_MAX + 64];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-battery.XXXXXX"));
    snprintf(path, sizeof path, "%s/%s-1234.sav", dir, system == SMS_SYSTEM_GG ? "gg" : "sms");
    play_battery(system, mapper, dir, -1, 0x5A);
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
    play_battery(system, mapper, dir, 0x5A, -1);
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
    char dir[PATH_MAX], path[PATH_MAX + 64];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-battery.XXXXXX"));
    snprintf(path, sizeof path, "%s/%s-1234.sav", dir, system == SMS_SYSTEM_GG ? "gg" : "sms");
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
    play_battery(system, mapper, dir, -1, 0x5A);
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

static void check_image(const char *path, size_t len, size_t offset, int updated, int original)
{
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f)
        return;
    bool matches = true;
    for (size_t i = 0; i < len; i++)
        if (fgetc(f) != (i == offset ? updated : original)) {
            matches = false;
            break;
        }
    CHECK(matches && fgetc(f) == EOF && !ferror(f));
    CHECK_EQ(fclose(f), 0);
}

TEST(gg_and_sms_with_the_same_product_code_have_separate_saves)
{
    char dir[PATH_MAX], sms_path[PATH_MAX + 64], gg_path[PATH_MAX + 64];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-battery.XXXXXX"));
    snprintf(sms_path, sizeof sms_path, "%s/sms-1234.sav", dir);
    snprintf(gg_path, sizeof gg_path, "%s/gg-1234.sav", dir);
    // Use the same mapper and image size, not just the same product code.
    play_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, dir, -1, 0x57);
    play_battery(SMS_SYSTEM_MS, SMS_MAPPER_CODEMASTERS, dir, -1, 0x45);
    play_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, dir, 0x57, -1);
    play_battery(SMS_SYSTEM_MS, SMS_MAPPER_CODEMASTERS, dir, 0x45, -1);
    CHECK_EQ(remove(sms_path), 0);
    CHECK_EQ(remove(gg_path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(gg_migrates_a_matching_legacy_save_on_first_write_only)
{
    char dir[PATH_MAX], legacy[PATH_MAX + 64], gg[PATH_MAX + 64];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-battery.XXXXXX"));
    snprintf(legacy, sizeof legacy, "%s/sms-1234.sav", dir);
    snprintf(gg, sizeof gg, "%s/gg-1234.sav", dir);
    write_image(legacy, 0x2000, 0x69);
    play_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, dir, 0x69, -1);
    CHECK(access(gg, F_OK) != 0);
    play_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, dir, 0x69, 0x5A);
    check_image(legacy, 0x2000, 0, 0x69, 0x69);
    check_image(gg, 0x2000, 0x123, 0x5A, 0x69);
    // Subsequent boots use gg- even if the legacy path has changed.
    write_image(legacy, 0x2000, 0x81);
    play_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, dir, 0x5A, -1);
    check_image(legacy, 0x2000, 0, 0x81, 0x81);
    CHECK_EQ(remove(legacy), 0);
    CHECK_EQ(remove(gg), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(gg_migration_does_not_replace_an_image_created_during_play)
{
    char dir[PATH_MAX], legacy[PATH_MAX + 64], gg[PATH_MAX + 64];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-battery.XXXXXX"));
    snprintf(legacy, sizeof legacy, "%s/sms-1234.sav", dir);
    snprintf(gg, sizeof gg, "%s/gg-1234.sav", dir);
    write_image(legacy, 0x2000, 0x69);
    concurrent_save = gg;
    play_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, dir, 0x69, 0x5A);
    concurrent_save = NULL;
    check_image(legacy, 0x2000, 0, 0x69, 0x69);
    check_image(gg, 0x2000, 0, 0xAB, 0xAB);
    CHECK_EQ(remove(legacy), 0);
    CHECK_EQ(remove(gg), 0);
    CHECK_EQ(rmdir(dir), 0);
}

typedef enum legacy_state { LEGACY_ABSENT, LEGACY_UNREADABLE, LEGACY_INCOMPATIBLE } legacy_state;

static void check_gg_race_without_usable_legacy(legacy_state state)
{
    char dir[PATH_MAX], legacy[PATH_MAX + 64], gg[PATH_MAX + 64];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-battery.XXXXXX"));
    snprintf(legacy, sizeof legacy, "%s/sms-1234.sav", dir);
    snprintf(gg, sizeof gg, "%s/gg-1234.sav", dir);
    if (state == LEGACY_UNREADABLE) {
        /* Unlike mode 000, a symlink loop is unreadable even as root. */
        CHECK_EQ(symlink("sms-1234.sav", legacy), 0);
        CHECK(access(legacy, R_OK) == -1 && errno == ELOOP);
    } else if (state == LEGACY_INCOMPATIBLE) {
        write_image(legacy, 0x8000, 0x69);
    }
    concurrent_save = gg;
    play_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, dir, 0, 0x5A);
    concurrent_save = NULL;
    check_image(gg, 0x2000, 0, 0xAB, 0xAB);
    if (state == LEGACY_ABSENT) {
        CHECK(access(legacy, F_OK) == -1 && errno == ENOENT);
    } else {
        if (state == LEGACY_UNREADABLE) {
            char target[sizeof "sms-1234.sav"];
            ssize_t n = readlink(legacy, target, sizeof target);
            CHECK(n == sizeof "sms-1234.sav" - 1 && !memcmp(target, "sms-1234.sav", (size_t)n));
        } else {
            check_image(legacy, 0x8000, 0, 0x69, 0x69);
        }
        CHECK_EQ(remove(legacy), 0);
    }
    CHECK_EQ(remove(gg), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(gg_preserves_a_save_created_during_play_when_legacy_is_absent)
{
    check_gg_race_without_usable_legacy(LEGACY_ABSENT);
}

TEST(gg_preserves_a_save_created_during_play_when_legacy_is_unreadable)
{
    check_gg_race_without_usable_legacy(LEGACY_UNREADABLE);
}

TEST(gg_preserves_a_save_created_during_play_when_legacy_is_incompatible)
{
    check_gg_race_without_usable_legacy(LEGACY_INCOMPATIBLE);
}

TEST(gg_never_mounts_a_legacy_save_of_the_wrong_mapper_size)
{
    char dir[PATH_MAX], legacy[PATH_MAX + 64], gg[PATH_MAX + 64];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-battery.XXXXXX"));
    snprintf(legacy, sizeof legacy, "%s/sms-1234.sav", dir);
    snprintf(gg, sizeof gg, "%s/gg-1234.sav", dir);
    write_image(legacy, 0x8000, 0x69);
    play_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, dir, 0, 0x5A);
    check_image(legacy, 0x8000, 0, 0x69, 0x69);
    check_image(gg, 0x2000, 0x123, 0x5A, 0);
    CHECK_EQ(remove(legacy), 0);
    CHECK_EQ(remove(gg), 0);
    CHECK_EQ(rmdir(dir), 0);
}

#if defined(__linux__) && !defined(__ANDROID__)
TEST(gg_keeps_the_legacy_per_game_save_directory)
{
    char dir[PATH_MAX], app[PATH_MAX + 64], games[PATH_MAX + 64], game[PATH_MAX + 64], settings[PATH_MAX + 64];
    char saves[PATH_MAX + 64], legacy[PATH_MAX + 64], gg[PATH_MAX + 64];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-battery.XXXXXX"));
    snprintf(app, sizeof app, "%s/relift", dir);
    snprintf(games, sizeof games, "%s/relift/games", dir);
    snprintf(game, sizeof game, "%s/relift/games/sms-1234", dir);
    snprintf(settings, sizeof settings, "%s/relift/games/sms-1234/settings.json", dir);
    snprintf(saves, sizeof saves, "%s/custom", dir);
    snprintf(legacy, sizeof legacy, "%s/custom/sms-1234.sav", dir);
    snprintf(gg, sizeof gg, "%s/custom/gg-1234.sav", dir);
    CHECK_EQ(mkdir(app, 0700), 0);
    CHECK_EQ(mkdir(games, 0700), 0);
    CHECK_EQ(mkdir(game, 0700), 0);
    CHECK_EQ(mkdir(saves, 0700), 0);
    FILE *f = fopen(settings, "wb");
    CHECK(f != NULL);
    if (!f)
        return;
    CHECK(fprintf(f, "{\"save.dir\":\"%s\"}", saves) > 0);
    CHECK_EQ(fclose(f), 0);
    write_image(legacy, 0x2000, 0x69);
    profile_dir = dir;
    play_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, dir, 0x69, 0x5A);
    profile_dir = NULL;
    check_image(legacy, 0x2000, 0, 0x69, 0x69);
    check_image(gg, 0x2000, 0x123, 0x5A, 0x69);
    CHECK_EQ(remove(legacy), 0);
    CHECK_EQ(remove(gg), 0);
    CHECK_EQ(remove(settings), 0);
    CHECK_EQ(rmdir(saves), 0);
    CHECK_EQ(rmdir(game), 0);
    CHECK_EQ(rmdir(games), 0);
    CHECK_EQ(rmdir(app), 0);
    CHECK_EQ(rmdir(dir), 0);
}
#endif

TEST(gg_rejected_destination_does_not_fall_back_to_legacy)
{
    char dir[PATH_MAX], legacy[PATH_MAX + 64], gg[PATH_MAX + 64];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-battery.XXXXXX"));
    snprintf(legacy, sizeof legacy, "%s/sms-1234.sav", dir);
    snprintf(gg, sizeof gg, "%s/gg-1234.sav", dir);
    write_image(legacy, 0x2000, 0x69);
    write_image(gg, 17, 0xAB);
    play_battery(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, dir, 0, 0x5A);
    check_image(legacy, 0x2000, 0, 0x69, 0x69);
    check_image(gg, 17, 0, 0xAB, 0xAB);
    CHECK_EQ(remove(legacy), 0);
    CHECK_EQ(remove(gg), 0);
    CHECK_EQ(rmdir(dir), 0);
}
#endif
