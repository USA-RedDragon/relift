#include "runner.h"
#include "md_main.h"
#include "run/segacdmain.h"

#include <dirent.h>

static const uint8_t bios[SEGACD_BIOS_BYTES] = {
    [0] = 0x00, 0xff, 0xff, 0x00, 0x00, 0x00, 0x01, 0x00,
    [0xf8] = 0x70, 0x2a, 0x72, 0x42, 0x74, 0x3c, 0x76, 0x51,
    [0x100] = 0x4e, 0xf9, 0x00, 0x01, 0xff, 0xf8, 0x12, 0x34,
    [0x108] = 0xab, 0xcd, 0x55, 0xaa, 0xfe, 0x01, 0x0f, 0x87,
    [0x1fff8] = 0x4e, 0x71, 0x70, 0xa5, 0x4e, 0x75, 0xde, 0xad,
};

static uint32_t read_be32(rl_ctx *c, uint8_t *mem, uint32_t addr)
{
    uint32_t v = (uint32_t)md_main_read(c, mem, addr, 4);
    return (v & 0xff) << 24 | (v & 0xff00) << 8 | (v >> 8 & 0xff00) | v >> 24;
}

static RL_LIFTED(reset)
{
    c->isp = read_be32(c, mem, 0);
    RL_JUMP(read_be32(c, mem, 4), RL_M68K_ENTRY);
}

static RL_LIFTED(jump_from_rom)
{
    RL_JUMP(read_be32(c, mem, 0x102), 0x100);
}

TEST(segacd_mode2_main_jump_miss_reports_boot_rom_words)
{
    T_WRITABLE_EXE_DIR();
    static const rl_fn_entry fns[] = {{0x100, 6, 0, jump_from_rom}, {RL_M68K_ENTRY, 1, 0, reset}};
    static const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx),
        .fn_count = 2, .fns = fns, .name = "authored-boot-rom"};
    static const rl_unit *const units[] = {&unit};
    static const segacd_toc toc = {.count = 1, .track = {{.type = SEGACD_TRACK_DATA}}, .lead_out = 1};
    static const uint8_t sector[SEGACD_DISC_STRIDE];
    const segacd_program program = {.bios = bios, .main_units = units, .main_count = 1, .toc = &toc,
        .disc_asset = "authored-blank-disc.bin", .title = "Authored Boot ROM", .id = "segacd-boot-report-test"};
    char exe[PATH_MAX], disc[PATH_MAX + 32];
    CHECK(rl_exe_dir(exe, sizeof exe));
    int n = snprintf(disc, sizeof disc, "%s/%s", exe, program.disc_asset);
    CHECK(n > 0 && (size_t)n < sizeof disc);
    FILE *f = fopen(disc, "wb");
    CHECK(f);
    size_t size = fwrite(sector, 1, sizeof sector, f);
    CHECK_EQ(fclose(f), 0);
    CHECK_EQ(size, sizeof sector);

    T_SCOPED_DIR(reports);
    CHECK(t_scoped_dir_make(&reports, "segacd-reports.XXXXXX"));
    rl_report_set_dir(reports.path);
    char *args[] = {"fixture", "--headless", "--no-save", "--frames", "1"};
    int rc = segacd_main(&program, sizeof args / sizeof args[0], args);
    rl_report_set_dir("");
    CHECK(rc != 0);

    char text[8192] = {0};
    DIR *dir = opendir(reports.path);
    CHECK(dir);
    unsigned count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (strncmp(entry->d_name, "relift-stop-", 12))
            continue;
        char path[PATH_MAX + 256];
        n = snprintf(path, sizeof path, "%s/%s", reports.path, entry->d_name);
        if (n <= 0 || (size_t)n >= sizeof path)
            continue;
        f = fopen(path, "rb");
        if (!f)
            continue;
        text[fread(text, 1, sizeof text - 1, f)] = 0;
        fclose(f);
        count++;
    }
    closedir(dir);
    CHECK_EQ(count, 1);
    CHECK(strstr(text, "\nkind: missed code\nsummary: no function at guest 0x1fff8\n"));
    CHECK(strstr(text, "\nguest layer: segacd\n"));
    CHECK(strstr(text, "\ncpu id: 0\n"));
    CHECK(strstr(text, "\ntransfer: jump\ntarget: 0x1fff8\n"));
    CHECK(strstr(text, "\nsite: 0x100\n"));
    const char *target = strstr(text, "\ntarget words");
    const char *site = strstr(text, "\nsite words");
    CHECK(target && site);
    target++;
    site++;
    t_note("%.*s; %.*s", (int)strcspn(target, "\n"), target, (int)strcspn(site, "\n"), site);
    CHECK(!strncmp(target, "target words 0x1fff8: 4e71 70a5 4e75 dead\n",
                   sizeof "target words 0x1fff8: 4e71 70a5 4e75 dead\n" - 1));
    CHECK(!strncmp(site, "site words 0xf8: 702a 7242 743c 7651 4ef9 0001 fff8 1234 abcd 55aa fe01 0f87\n",
                   sizeof "site words 0xf8: 702a 7242 743c 7651 4ef9 0001 fff8 1234 abcd 55aa fe01 0f87\n" - 1));
}
