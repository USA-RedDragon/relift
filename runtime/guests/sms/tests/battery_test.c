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
#if defined(__linux__)
#include <dirent.h>
#include <sys/resource.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

static bool run_script_guest;

static uint64_t args_guest(rl_ctx *c, uint8_t *mem)
{
    if (run_script_guest) {
        uint8_t buttons = rl_sms_in(c, 0xdc);
        rl_sms_out(c, 0xbf, 0x04);
        rl_sms_out(c, 0xbf, 0x80);
        rl_sms_out(c, 0xbf, 0x10);
        rl_sms_out(c, 0xbf, 0xc0);
        rl_sms_out(c, 0xbe, (uint8_t)~buttons);
        c->time.budget -= 1000;
        return rl_sms_sync(c, mem, 0, 0);
    }
    (void)mem;
    return rl_pend_exit_process(c, 23);
}

#if defined(__linux__)
static bool limit_input_memory;

static int count_fds(void)
{
    DIR *dir = opendir("/proc/self/fd");
    if (!dir)
        return -1;
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)))
        if (entry->d_name[0] != '.')
            count++;
    closedir(dir);
    return count;
}
#endif

static void check_args(char **args, int argc, int expected, const char *diagnostic)
{
    static const rl_fn_entry irq[] = {
        {RL_Z80_ENTRY + 0, 1, 0, args_guest}, {RL_Z80_ENTRY + 1, 1, 0, args_guest},
        {RL_Z80_ENTRY + 2, 1, 0, args_guest}, {RL_Z80_ENTRY + 3, 1, 0, args_guest},
    };
    static const rl_fn_entry entry[] = {{0, 1, 0, args_guest}};
    static const rl_unit irqs = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .name = "sms-args-irq",
                                 .fn_count = 4, .fns = irq};
    static const rl_unit code = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .name = "sms-args",
                                 .fn_count = 1, .fns = entry};
    static const rl_sms_rom_unit units[] = {{.unit = &code}};
    static const uint8_t rom[0x8000] = {0};
    rl_sms_program p = {.rom = rom, .rom_len = sizeof rom, .system = SMS_SYSTEM_MS, .mapper = SMS_MAPPER_SEGA,
                        .entries = &irqs, .roms = units, .rom_count = 1};
    int fd[2];
    CHECK_EQ(pipe(fd), 0);
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        close(fd[0]);
        dup2(fd[1], STDERR_FILENO);
        close(fd[1]);
#if defined(__linux__)
        int before = count_fds();
        if (limit_input_memory) {
            FILE *statm = fopen("/proc/self/statm", "r");
            unsigned long pages = 0;
            if (!statm || fscanf(statm, "%lu", &pages) != 1 || fclose(statm))
                _exit(98);
            struct rlimit limit = {.rlim_cur = (rlim_t)pages * (rlim_t)sysconf(_SC_PAGESIZE) + 2 * 1024 * 1024,
                                   .rlim_max = RLIM_INFINITY};
            if (setrlimit(RLIMIT_AS, &limit))
                _exit(98);
        }
        int rc = rl_sms_main(&p, argc, args);
        int after = count_fds();
        if (before < 0 || after != before)
            _exit(99);
        _exit(rc);
#else
        _exit(rl_sms_main(&p, argc, args));
#endif
    }
    close(fd[1]);
    char message[1024] = {0};
    size_t used = 0;
    ssize_t n;
    while (used < sizeof message - 1 && (n = read(fd[0], message + used, sizeof message - 1 - used)) > 0)
        used += (size_t)n;
    close(fd[0]);
    int status = 0;
    CHECK_EQ(waitpid(child, &status, 0), child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == expected);
    if (diagnostic)
        CHECK(strstr(message, diagnostic) != NULL);
}

TEST(invalid_numeric_options_preserve_log_files_and_close_descriptors)
{
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-args.XXXXXX"));
    snprintf(path, sizeof path, "%s/log", dir);
    const char *logs[] = {"--state-log", "--ram-log", "--insn-log"};
    const char *numbers[] = {"--frames", "--png-every", "--raw-from", "--raw-to", "--insn-count"};
    for (size_t i = 0; i < sizeof logs / sizeof *logs; i++)
        for (size_t j = 0; j < sizeof numbers / sizeof *numbers; j++) {
            FILE *f = fopen(path, "w");
            CHECK(f != NULL);
            if (!f)
                return;
            CHECK(fputs("preserve", f) >= 0);
            CHECK_EQ(fclose(f), 0);
            char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", (char *)logs[i], path,
                            (char *)numbers[j], "invalid"};
            check_args(argv, 8, 2, "18446744073709551615");
            char contents[16] = {0};
            f = fopen(path, "r");
            CHECK(f != NULL);
            if (!f)
                return;
            CHECK_EQ(fread(contents, 1, sizeof contents, f), 8);
            CHECK(strcmp(contents, "preserve") == 0);
            CHECK_EQ(fclose(f), 0);
        }
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(valid_options_open_each_log_and_close_descriptors)
{
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-logs.XXXXXX"));
    snprintf(path, sizeof path, "%s/log", dir);
    const char *logs[] = {"--frame-log", "--state-log", "--ram-log", "--insn-log"};
    for (size_t i = 0; i < sizeof logs / sizeof *logs; i++) {
        char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", (char *)logs[i], path,
                        "--insn-count", "1"};
        check_args(argv, 8, 23, NULL);
        CHECK_EQ(access(path, F_OK), 0);
        CHECK_EQ(remove(path), 0);
    }
    CHECK_EQ(rmdir(dir), 0);
}

TEST(log_open_failure_closes_earlier_logs)
{
    char dir[PATH_MAX], path[PATH_MAX + 32], missing[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-logs.XXXXXX"));
    snprintf(path, sizeof path, "%s/log", dir);
    snprintf(missing, sizeof missing, "%s/missing/log", dir);
    char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", "--state-log", path, "--ram-log", missing};
    check_args(argv, 8, 2, "cannot write");
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(insn_count_rejects_invalid_and_out_of_range_values)
{
    const char *bad[] = {"", "abc", "12x", "-1", "18446744073709551616"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", "--insn-count", (char *)bad[i]};
        check_args(argv, 6, 2, "invalid --insn-count (expected 0..18446744073709551615)");
    }
}

TEST(insn_count_accepts_unsigned_boundaries)
{
    const char *good[] = {"0", "1", "18446744073709551615"};
    for (size_t i = 0; i < sizeof good / sizeof *good; i++) {
        char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", "--insn-count", (char *)good[i]};
        check_args(argv, 6, 23, NULL);
    }
}

TEST(frames_rejects_invalid_and_out_of_range_values)
{
    const char *bad[] = {"", "abc", "12x", "-1", "18446744073709551616"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", "--frames", (char *)bad[i]};
        check_args(argv, 6, 2, "18446744073709551615");
    }
}

TEST(frame_options_reject_invalid_and_out_of_range_values)
{
    const char *options[] = {"--png-every", "--raw-from", "--raw-to"};
    const char *bad[] = {"", "abc", "12x", "-1", "18446744073709551616"};
    for (size_t i = 0; i < sizeof options / sizeof *options; i++)
        for (size_t j = 0; j < sizeof bad / sizeof *bad; j++) {
            char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", (char *)options[i], (char *)bad[j]};
            check_args(argv, 6, 2, "18446744073709551615");
        }
}

TEST(frame_options_accept_unsigned_boundaries)
{
    const char *options[] = {"--png-every", "--raw-from", "--raw-to"};
    const char *good[] = {"0", "1", "18446744073709551615"};
    for (size_t i = 0; i < sizeof options / sizeof *options; i++)
        for (size_t j = 0; j < sizeof good / sizeof *good; j++) {
            char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", (char *)options[i], (char *)good[j]};
            check_args(argv, 6, 23, NULL);
        }
}

TEST(frames_accepts_unsigned_boundaries)
{
    const char *good[] = {"0", "1", "18446744073709551615"};
    for (size_t i = 0; i < sizeof good / sizeof *good; i++) {
        char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", "--frames", (char *)good[i]};
        check_args(argv, 6, 23, NULL);
    }
}

#if defined(__linux__)
TEST(input_script_max_frame_uses_memory_proportional_to_events)
{
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-sparse.XXXXXX"));
    snprintf(path, sizeof path, "%s/input", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f)
        return;
    CHECK(fputs("0 01\n10000000 02\n10000001 03\n18446744073709551615 04\n", f) >= 0);
    CHECK_EQ(fclose(f), 0);
    char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", "--input", path};
    limit_input_memory = true;
    check_args(argv, 6, 23, NULL);
    limit_input_memory = false;
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}
#endif

TEST(input_script_accepts_a_long_valid_line)
{
    char dir[PATH_MAX], path[PATH_MAX + 32], log[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-long.XXXXXX"));
    snprintf(path, sizeof path, "%s/input", dir);
    snprintf(log, sizeof log, "%s/frames", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f)
        return;
    CHECK(fputc('#', f) != EOF);
    for (int i = 0; i < 1024; i++)
        CHECK(fputc('x', f) != EOF);
    CHECK(fputs("\n \t\n  # comment\n+0", f) >= 0);
    for (int i = 0; i < 1024; i++)
        CHECK(fputc(' ', f) != EOF);
    CHECK(fputs("+0x01 # inline comment", f) >= 0);
    CHECK_EQ(fclose(f), 0);
    char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", "--input", path,
                    "--frames", "2", "--frame-log", log};
    run_script_guest = true;
    check_args(argv, 10, 0, NULL);
    run_script_guest = false;
    f = fopen(log, "r");
    CHECK(f != NULL);
    if (f) {
        char actual[128] = {0};
        CHECK(fread(actual, 1, sizeof actual - 1, f) > 0);
        CHECK(strstr(actual, "1\t42b19957\t256\t192\n") != NULL);
        CHECK_EQ(fclose(f), 0);
    }
    CHECK_EQ(remove(log), 0);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(input_script_reports_malformed_line_number)
{
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-invalid.XXXXXX"));
    snprintf(path, sizeof path, "%s/input", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f)
        return;
    CHECK(fputs("# comment\n\n3 nope\n", f) >= 0);
    CHECK_EQ(fclose(f), 0);
    char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", "--input", path};
    check_args(argv, 6, 2, ":3:");
    f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) {
        CHECK(fputs("# comment\n\n18446744073709551616 01\n", f) >= 0);
        CHECK_EQ(fclose(f), 0);
        check_args(argv, 6, 2, ":3:");
    }
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(input_script_rejects_trailing_data_and_embedded_nul)
{
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-invalid-tail.XXXXXX"));
    snprintf(path, sizeof path, "%s/input", dir);
    const char *bad[] = {"1 01 extra\n", "1 0x\n", "1 01\0junk\n", "1 ++1\n", "1 100000000\n"};
    const size_t sizes[] = {11, 5, 10, 6, 12};
    char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", "--input", path};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        FILE *f = fopen(path, "wb");
        CHECK(f != NULL);
        if (!f)
            return;
        CHECK_EQ(fwrite(bad[i], 1, sizes[i], f), sizes[i]);
        CHECK_EQ(fclose(f), 0);
        check_args(argv, 6, 2, ":1:");
    }
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

#if defined(__linux__)
TEST(input_script_read_error_is_reported)
{
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-read-error.XXXXXX"));
    char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", "--input", dir};
    check_args(argv, 6, 2, "input read error");
    CHECK_EQ(rmdir(dir), 0);
}
#endif

TEST(input_script_playback_preserves_out_of_order_and_duplicate_frames)
{
    char dir[PATH_MAX], path[PATH_MAX + 32], log[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-playback.XXXXXX"));
    snprintf(path, sizeof path, "%s/input", dir);
    snprintf(log, sizeof log, "%s/frames", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f)
        return;
    CHECK(fputs("0 01\n3 10\n8 00\n12 20\n5 04\n5 08\n18 00\n", f) >= 0);
    CHECK_EQ(fclose(f), 0);
    char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", "--input", path,
                    "--frames", "25", "--frame-log", log};
    run_script_guest = true;
    check_args(argv, 10, 0, NULL);
    run_script_guest = false;
    f = fopen(log, "r");
    CHECK(f != NULL);
    if (f) {
        static const char expected[] =
            "0\tdfd6f825\t256\t192\n1\t42b19957\t256\t192\n2\t42b19957\t256\t192\n"
            "3\t6e6feeb1\t256\t192\n4\t6e6feeb1\t256\t192\n5\te19c68de\t256\t192\n"
            "6\t6e6feeb1\t256\t192\n7\t6e6feeb1\t256\t192\n8\t9b32eafb\t256\t192\n"
            "9\t9b32eafb\t256\t192\n10\t9b32eafb\t256\t192\n11\t9b32eafb\t256\t192\n"
            "12\taaf9e42e\t256\t192\n13\taaf9e42e\t256\t192\n14\taaf9e42e\t256\t192\n"
            "15\taaf9e42e\t256\t192\n16\taaf9e42e\t256\t192\n17\taaf9e42e\t256\t192\n"
            "18\t9b32eafb\t256\t192\n19\t9b32eafb\t256\t192\n20\t9b32eafb\t256\t192\n"
            "21\t9b32eafb\t256\t192\n22\t9b32eafb\t256\t192\n23\t9b32eafb\t256\t192\n"
            "24\t9b32eafb\t256\t192\n";
        char actual[sizeof expected] = {0};
        CHECK_EQ(fread(actual, 1, sizeof actual, f), sizeof expected - 1);
        CHECK(strcmp(actual, expected) == 0);
        CHECK_EQ(fclose(f), 0);
    }
    CHECK_EQ(remove(log), 0);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(input_script_frame_over_limit_is_rejected)
{
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-input.XXXXXX"));
    snprintf(path, sizeof path, "%s/input", dir);
    const char *lines[] = {"0 01\n18446744073709551616 01\n"};
    char *argv[] = {"sms", "--headless", "--no-audio", "--no-save", "--input", path};
    for (size_t i = 0; i < sizeof lines / sizeof *lines; i++) {
        FILE *f = fopen(path, "w");
        CHECK(f != NULL);
        if (!f)
            return;
        CHECK(fputs(lines[i], f) >= 0);
        CHECK_EQ(fclose(f), 0);
        check_args(argv, 6, 2, "18446744073709551615");
    }
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f)
        return;
    CHECK(fputs("10000000 01\n", f) >= 0);
    CHECK_EQ(fclose(f), 0);
    check_args(argv, 6, 23, NULL);
    const char *options[] = {"--frames", "--png-every", "--raw-from", "--raw-to"};
    for (size_t i = 0; i < sizeof options / sizeof *options; i++) {
        char *invalid[] = {"sms", "--headless", "--no-audio", "--no-save", "--input", path,
                           (char *)options[i], "invalid"};
        check_args(invalid, 8, 2, "18446744073709551615");
    }
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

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
