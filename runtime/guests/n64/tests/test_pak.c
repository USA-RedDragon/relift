#include "runner.h"

#include "n64_int.h"

#include <relift/pad_audio.h>
#include <relift/settings.h>

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void write_fixture(const char *path, const uint8_t *bytes, size_t size)
{
    FILE *f = fopen(path, "wb");
    CHECK(f);
    CHECK_EQ(fwrite(bytes, 1, size, f), size);
    CHECK_EQ(fclose(f), 0);
}

static void check_fixture(const char *path, const uint8_t *bytes, size_t size)
{
    uint8_t actual[512];
    CHECK(size <= sizeof actual);
    FILE *f = fopen(path, "rb");
    CHECK(f);
    CHECK_EQ(fread(actual, 1, size, f), size);
    CHECK(!memcmp(actual, bytes, size));
    CHECK_EQ(fgetc(f), EOF);
    CHECK(!ferror(f));
    CHECK_EQ(fclose(f), 0);
}

static void battery_pair(rl_n64 **machine, const char *base, char path[600], char saves[2][600])
{
    static const uint8_t rom[0x2000];
    static const uint8_t gb[0x8000] = {[0x147] = 6};
    const char *sha = "826508fa56f46a677d73cd6f955d0e4305f975233a7f6ce298b952ee99a053f2";
    snprintf(path, 600, "%s.gb", base);
    write_fixture(path, gb, sizeof gb);
    for (unsigned i = 0; i < 2; ++i)
        snprintf(saves[i], 600, "%s.p%u.%s.tpk", base, i + 1, sha);
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    CHECK_EQ(rl_settings_set("n64.p1.transfer_rom", path), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("n64.p2.transfer_rom", path), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("n64.p1.pak", "transfer"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("n64.p2.pak", "transfer"), RL_SETTING_OK);
    rl_n64_pad_refresh(m);
    for (unsigned i = 0; i < 2; ++i) {
        rl_n64_pak_write(m, i, 0x8000, (const uint8_t[]){0x84}, 1);
        rl_n64_pak_write(m, i, 0xB000, (const uint8_t[]){1}, 1);
        rl_n64_pak_write(m, i, 0xA000, (const uint8_t[]){0}, 1);
        rl_n64_pak_write(m, i, 0xC000, (const uint8_t[]){0x0A}, 1);
        rl_n64_pak_write(m, i, 0xA000, (const uint8_t[]){2}, 1);
    }
    *machine = m;
}

static void battery_pair_free(rl_n64 *m, const char *path)
{
    CHECK_EQ(rl_settings_set("n64.p1.pak", "none"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("n64.p2.pak", "none"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("n64.p1.transfer_rom", ""), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("n64.p2.transfer_rom", ""), RL_SETTING_OK);
    rl_n64_destroy(m);
    CHECK_EQ(remove(path), 0);
}

TEST(n64_transfer_pak_bad_load_preserves_both_ports_saves)
{
    char base[512], path[600], saves[2][600];
    snprintf(base, sizeof base, "%s/n64-tpak-bad-load-%d", t_tmpdir(), (int)getpid());
    rl_n64 *m = NULL;
    battery_pair(&m, base, path, saves);
    CHECK(m);
    const uint8_t truncated[] = {0x23, 0x45, 0x67};
    uint8_t valid[512];
    memset(valid, 5, sizeof valid);
    write_fixture(saves[0], truncated, sizeof truncated);
    write_fixture(saves[1], valid, sizeof valid);

    CHECK_EQ(rl_n64_save_load(m, base), -1);
    uint8_t ram = 0;
    rl_n64_pak_read(m, 1, 0xE000, &ram, 1);
    CHECK_EQ(ram, 0xF5);
    rl_n64_pak_write(m, 0, 0xE000, (const uint8_t[]){7}, 1);
    rl_n64_pak_read(m, 0, 0xE000, &ram, 1);
    CHECK_EQ(ram, 0xF7);
    rl_n64_pak_write(m, 1, 0xE000, (const uint8_t[]){9}, 1);
    valid[0] = 9;
    int written = rl_n64_save_write(m, base);
    check_fixture(saves[0], truncated, sizeof truncated);
    check_fixture(saves[1], valid, sizeof valid);
    CHECK_EQ(written, 1);
    CHECK(!rl_n64_save_dirty(m));
    CHECK_EQ(remove(saves[0]), 0);
    CHECK_EQ(remove(saves[1]), 0);
    battery_pair_free(m, path);
}

TEST(n64_transfer_pak_bad_write_keeps_later_ports_saving)
{
    char base[512], path[600], saves[2][600];
    snprintf(base, sizeof base, "%s/n64-tpak-bad-write-%d", t_tmpdir(), (int)getpid());
    rl_n64 *m = NULL;
    battery_pair(&m, base, path, saves);
    CHECK(m);
    CHECK_EQ(rl_n64_save_load(m, base), 0);
    CHECK_EQ(mkdir(saves[0], 0700), 0);
    rl_n64_pak_write(m, 0, 0xE000, (const uint8_t[]){7}, 1);
    rl_n64_pak_write(m, 1, 0xE000, (const uint8_t[]){9}, 1);
    CHECK_EQ(rl_n64_save_write(m, base), -1);
    uint8_t valid[512] = {9};
    check_fixture(saves[1], valid, sizeof valid);
    CHECK_EQ(rmdir(saves[0]), 0);
    CHECK_EQ(rl_n64_save_write(m, base), 1);
    valid[0] = 7;
    check_fixture(saves[0], valid, sizeof valid);
    CHECK_EQ(remove(saves[0]), 0);
    CHECK_EQ(remove(saves[1]), 0);
    battery_pair_free(m, path);
}

static uint8_t pak_info(rl_n64 *m)
{
    uint8_t command[1] = {0}, out[3] = {0};
    return rl_n64_pad_comm(m, 0, 1, 3, command, out) == 1u && out[0] == 5u ? out[2] : 0xFFu;
}

static void pak_read(rl_n64 *m, uint16_t address, uint8_t out[33])
{
    const uint8_t command[3] = {2, (uint8_t)(address >> 8), (uint8_t)address};
    CHECK_EQ(rl_n64_pad_comm(m, 0, 3, 33, command, out), 1u);
}

static void pak_write(rl_n64 *m, uint16_t address, uint8_t data)
{
    uint8_t command[35] = {3, (uint8_t)(address >> 8), (uint8_t)address}, crc = 0;
    memset(command + 3, data, 32);
    CHECK_EQ(rl_n64_pad_comm(m, 0, 35, 1, command, &crc), 1u);
}

static int configure_pad(rl_n64 *m, const char *type)
{
    rl_n64_pad_use_ports(m, true);
    int status = rl_settings_set("n64.p1.pak", type);
    rl_n64_pad_refresh(m);
    return status;
}

TEST(n64_rumble_pak_probe_and_motor_reach_host_haptics)
{
    uint8_t rom[0x2000] = {0};
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    CHECK_EQ(configure_pad(m, "rumble"), RL_SETTING_OK);
    CHECK_EQ(pak_info(m), 3);
    CHECK_EQ(pak_info(m), 1);
    uint8_t out[33];
    pak_read(m, 0x8001u, out);
    CHECK_EQ(out[0], 0u);
    pak_write(m, 0x8001u, 0x80);
    pak_read(m, 0x8001u, out);
    CHECK_EQ(out[0], 0x80u);
    CHECK_EQ(out[31], 0x80u);
    pak_write(m, 0xC01Bu, 1);
    CHECK(rl_pad_haptics_get(0, 0).low_amp > 0.0f);
    pak_read(m, 0xC01Bu, out);
    CHECK_EQ(out[0] & 1u, 1u);
    pak_write(m, 0xC01Bu, 0);
    CHECK(rl_pad_haptics_get(0, 0).low_amp == 0.0f);
    pak_write(m, 0xC01Bu, 1);
    rl_n64_pad_remove(m, 0);
    CHECK(rl_pad_haptics_get(0, 0).low_amp == 0.0f);
    CHECK_EQ(rl_settings_set("n64.p1.pak", "none"), RL_SETTING_OK);
    rl_n64_destroy(m);
}

TEST(n64_bio_sensor_reads_a_deterministic_pulse_on_joybus)
{
    uint8_t rom[0x2000] = {0};
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    rl_sched *s = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK_EQ(rl_n64_attach(m, s, k), 0);
    CHECK_EQ(configure_pad(m, "bio"), RL_SETTING_OK);
    CHECK_EQ(pak_info(m), 3);
    CHECK_EQ(pak_info(m), 1);
    uint8_t out[33];
    pak_read(m, 0x8001u, out);
    CHECK_EQ(out[0], 0x81u);
    CHECK_EQ(out[31], 0x81u);
    pak_read(m, 0xC01Bu, out);
    CHECK_EQ(out[0], 0u);
    rl_sched_stall(k, RL_N64_HZ / 5u);
    rl_sched_run(k);
    pak_write(m, 0xC01Bu, 0xFF);
    pak_read(m, 0xC01Bu, out);
    CHECK_EQ(out[0], 3u);
    rl_sched_stall(k, RL_N64_HZ - RL_N64_HZ / 5u);
    rl_sched_run(k);
    pak_read(m, 0xC01Bu, out);
    CHECK_EQ(out[0], 0u);
    CHECK_EQ(rl_settings_set("n64.p1.pak", "none"), RL_SETTING_OK);
    rl_n64_destroy(m);
    rl_sched_destroy(s);
}

TEST(n64_controller_pak_formats_the_filesystem_and_is_saved_per_game)
{
    uint8_t rom[0x2000] = {0};
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    CHECK_EQ(configure_pad(m, "controller"), RL_SETTING_OK);
    CHECK_EQ(pak_info(m), 3);
    uint8_t out[33], backup[33];
    pak_read(m, 0x0035u, out);
    pak_read(m, 0x006Au, backup);
    CHECK(!memcmp(out, backup, 32));
    CHECK_EQ(out[25], 1u);
    CHECK_EQ(out[26], 1u);
    uint32_t sum = 0;
    for (unsigned i = 0; i < 28; i += 2)
        sum += (uint32_t)out[i] << 8 | out[i + 1];
    CHECK_EQ((uint16_t)((uint32_t)out[28] << 8 | out[29]), (uint16_t)sum);
    CHECK_EQ((uint16_t)((uint32_t)out[30] << 8 | out[31]), (uint16_t)(0xFFF2u - sum));
    pak_read(m, 0x0116u, out);
    pak_read(m, 0x0219u, backup);
    CHECK(!memcmp(out, backup, 32));
    CHECK_EQ(out[1], 0x71u);
    CHECK_EQ(out[9], 0u);
    CHECK_EQ(out[11], 3u);
    pak_write(m, 0x0511u, 0x79);
    CHECK(rl_n64_save_dirty(m));
    char base_a[512], base_b[512], file[540];
    snprintf(base_a, sizeof base_a, "%s/n64pak-a-%d", t_tmpdir(), (int)getpid());
    snprintf(base_b, sizeof base_b, "%s/n64pak-b-%d", t_tmpdir(), (int)getpid());
    CHECK_EQ(rl_n64_save_write(m, base_a), 1);
    snprintf(file, sizeof file, "%s.p1.mpk", base_a);
    FILE *f = fopen(file, "rb");
    CHECK(f);
    CHECK_EQ(fseek(f, 0, SEEK_END), 0);
    CHECK_EQ(ftell(f), 0x8000l);
    fclose(f);
    rl_n64_destroy(m);
    m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    CHECK_EQ(configure_pad(m, "controller"), RL_SETTING_OK);
    CHECK_EQ(pak_info(m), 3);
    CHECK_EQ(rl_n64_save_load(m, base_b), 0);
    pak_read(m, 0x0511u, out);
    CHECK_EQ(out[0], 0u);
    CHECK_EQ(rl_n64_save_load(m, base_a), 1);
    pak_read(m, 0x0511u, out);
    for (unsigned i = 0; i < 32; ++i)
        CHECK_EQ(out[i], 0x79u);
    CHECK_EQ(remove(file), 0);
    CHECK_EQ(rl_settings_set("n64.p1.pak", "none"), RL_SETTING_OK);
    rl_n64_destroy(m);
}
TEST(n64_startup_settings_accept_accessories_and_clock_before_machine_creation)
{
    static char *argv[] = {"relift-n64-startup-test", "--relift-settings=relift-n64-test-no-settings.toml",
                           "--relift-set=n64.p1.pak=rumble", "--relift-set=n64.p4.pak=controller",
                           "--relift-set=n64.cart.rtc=true"};
    rl_settings_reset();
    rl_n64_declare_settings(NULL);
    CHECK_EQ(rl_settings_args(sizeof argv / sizeof argv[0], argv), 3);
    const uint8_t rom[0x2000] = {0};
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    rl_n64_pad_refresh(m);
    CHECK_EQ(rl_n64_pak_status(m, 0) & 1u, 1u);
    CHECK_EQ(rl_n64_pak_status(m, 3) & 1u, 1u);
    const uint8_t clock[1] = {6};
    uint8_t reply[3] = {0};
    CHECK_EQ(rl_n64_cart_joybus(m, 1, 3, clock, reply), 1u);
    CHECK_EQ(reply[1], 0x10u);
    rl_n64_destroy(m);
    rl_settings_reset();
}

TEST(n64_transfer_pak_requires_cart_enable_and_reads_user_supplied_rom_banks)
{
    uint8_t gb[0x8000] = {0}, rom[0x2000] = {0};
    for (unsigned i = 0; i < 32; ++i) {
        gb[i] = (uint8_t)(0x20 + i);
        gb[0x4000 + i] = (uint8_t)(0x60 + i);
    }
    char path[512];
    snprintf(path, sizeof path, "%s/n64-transfer-%d.gb", t_tmpdir(), (int)getpid());
    FILE *f = fopen(path, "wb");
    CHECK(f);
    CHECK_EQ(fwrite(gb, 1, sizeof gb, f), sizeof gb);
    CHECK_EQ(fclose(f), 0);
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    CHECK_EQ(rl_settings_set("n64.p1.transfer_rom", path), RL_SETTING_OK);
    CHECK_EQ(configure_pad(m, "transfer"), RL_SETTING_OK);
    CHECK_EQ(pak_info(m), 3);
    uint8_t out[33];
    pak_write(m, 0x8001u, 0x84);
    pak_read(m, 0x8001u, out);
    CHECK_EQ(out[0], 0x84);
    pak_write(m, 0xA00Cu, 0);
    pak_read(m, 0xC01Bu, out);
    CHECK_EQ(out[0], 0);
    pak_write(m, 0xB010u, 1);
    pak_read(m, 0xB010u, out);
    CHECK_EQ(out[0] & 0xC1u, 0x81);
    pak_read(m, 0xC01Bu, out);
    CHECK(!memcmp(out, gb, 32));
    pak_write(m, 0xA00Cu, 1);
    pak_read(m, 0xC01Bu, out);
    CHECK(!memcmp(out, gb + 0x4000, 32));
    pak_write(m, 0xA00Cu, 2);
    pak_read(m, 0xC01Bu, out);
    CHECK_EQ(out[0], 0xFF);
    pak_write(m, 0x8001u, 0xFE);
    pak_read(m, 0x8001u, out);
    CHECK_EQ(out[0], 0);
    rl_n64_destroy(m);
    f = fopen(path, "ab");
    CHECK(f);
    CHECK_EQ(fputc(0, f), 0);
    CHECK_EQ(fclose(f), 0);
    m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    CHECK_EQ(configure_pad(m, "transfer"), RL_SETTING_OK);
    CHECK_EQ(pak_info(m), 3);
    pak_write(m, 0x8001u, 0x84);
    pak_read(m, 0xB010u, out);
    CHECK_EQ(out[0] & 0xC1u, 0xC0);
    CHECK_EQ(rl_settings_set("n64.p1.pak", "none"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("n64.p1.transfer_rom", ""), RL_SETTING_OK);
    rl_n64_destroy(m);
    CHECK_EQ(remove(path), 0);
}
