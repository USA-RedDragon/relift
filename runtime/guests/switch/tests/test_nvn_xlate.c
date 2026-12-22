/**
 * @file test_nvn_xlate.c
 * @brief Shader tables made on the device (nvn_xlate.c). Without the translator linked the runtime keeps the build's
 * tables. With it (make XLATE_LIB=..., run by scripts/ci/tests-gpu-xlate.sh with RELIFT_XLATE_KAT set to a shader
 * folder of programs/ and device.json, and RELIFT_XLATE_KAT_RUST to the tables relift-gpu-table made from them), the
 * first start makes the tables, byte for byte the Rust ones, a second start keeps them, a device.json that differs
 * only in what the translator does not read keeps them and one that differs in what it reads makes them again, and a translator of another stamp is left alone. A table read before the tables were made (it found
 * none) does not hide them.
 */
#include "nvn/nvn_module.h"
#include "nvn/nvn_pipe.h"
#include "nvn/nvn_priv.h"
#include "tc.h"

#include <relift/settings.h>

#include <dirent.h>
#include <errno.h>
#include <ftw.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/file.h>
#include <sys/inotify.h>
#endif
#include <time.h>
#include <unistd.h>

#ifdef RL_NVN_XLATE
#include "rlx.h"
#include <relift/datacheck.h>
#include <relift/settings.h>
#endif

static int rm_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static bool make_scratch(char dir[PATH_MAX])
{
    const char *base = getenv("TMPDIR");
    snprintf(dir, PATH_MAX, "%s/relift-xlate-XXXXXX", base && *base ? base : "/tmp");
    return mkdtemp(dir) != NULL;
}

void t_legacy_pipeline_cache(const char *legacy)
{
    char path[PATH_MAX];
    setenv("RELIFT_PIPELINE_CACHE", legacy, 1);
    static const uint8_t uuid[16];
    nvn_pipe_cache_uuid_for_test(uuid);
    nvn_pipe_init();
    nvn_pipe_save();
    CHECK(nvn_pipe_cache_bytes() > 0);
    snprintf(path, sizeof path, "%s/00000000000000000000000000000000/used", legacy);
    CHECK(!unlink(path));
    unsetenv("RELIFT_PIPELINE_CACHE");
    nvn_pipe_init();
    CHECK(nvn_pipe_cache_bytes() > 0);
    CHECK(access(path, F_OK) != 0);
}

#ifndef RL_NVN_XLATE
TEST(nvn_without_the_translator_the_build_tables_stay)
{
    char dir[PATH_MAX];
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    unsetenv("RELIFT_NVN_TABLES");
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(nvn_xlate_table_dir() == NULL);
    CHECK(!strcmp(nvn_shader_table_dir(), dir));
    unsetenv("RELIFT_NVN_SHADERS");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}
#endif

TEST(nvn_old_kernel_record_takes_the_missing_shader_path)
{
    char dir[PATH_MAX], path[PATH_MAX + 100], key[65], why[512];
    CHECK(make_scratch(dir));
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    setenv("RELIFT_NVN_TABLES", dir, 1);
    snprintf(path, sizeof path, "%s/table.rlspi", dir);
    uint8_t legacy[68] = "RLSPI006";
    legacy[8] = 1;
    legacy[12] = 0x11;
    legacy[48] = 1;
    legacy[52] = NVN_IFACE_KERNEL_NAME;
    uint32_t hash = nvn_kernel_name_hash("synthetic_kernel");
    for (unsigned i = 0; i < 4; ++i)
        legacy[56 + i] = (uint8_t)(hash >> (8 * i));
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(legacy, 1, sizeof legacy, f) == sizeof legacy && fclose(f) == 0);
    nvn_shader_tables_reopen();
    nvn_xlate_added_reset();
    CHECK(!nvn_shader_find_kernel("synthetic_kernel", key));
#ifdef RL_NVN_XLATE
    char expected[65];
    rl_nvn_set_table_stamp(rlx_stamp());
    snprintf(path, sizeof path, "%s/table.stamp", dir);
    f = fopen(path, "wb");
    CHECK(f && fprintf(f, "%s\n", rlx_stamp()) > 0 && fclose(f) == 0);
    snprintf(path, sizeof path, "%s/device.json", dir);
    f = fopen(path, "wb");
    CHECK(f && fputs("{\"capabilities\":{\"device\":{\"extensions\":{},\"features\":{},\"properties\":{}}}}", f) >= 0 && fclose(f) == 0);
    nvn_shader_set_device("{\"capabilities\":{\"device\":{\"extensions\":{},\"features\":{},\"properties\":{}}}}");
    uint64_t words[] = { 0x794d, 0x000fc00003800000, 0xfffffff000007947, 0x000000000383ffff };
    uint8_t code[sizeof words];
    for (size_t i = 0; i < sizeof code; ++i)
        code[i] = (uint8_t)(words[i / 8] >> (8 * (i % 8)));
    rl_data_sha256(code, sizeof code, expected);
    snprintf(path, sizeof path, "%s/programs", dir);
    CHECK_EQ(mkdir(path, 0700), 0);
    snprintf(path, sizeof path, "%s/programs/%s.bin", dir, expected);
    f = fopen(path, "wb");
    CHECK(f && fwrite(code, 1, sizeof code, f) == sizeof code && fclose(f) == 0);
    snprintf(path, sizeof path, "%s/kernels.json", dir);
    f = fopen(path, "wb");
    CHECK(f && fprintf(f, "[{\"name\":\"synthetic_kernel\",\"shared\":0,\"program\":\"%s\"}]", expected) > 0 && fclose(f) == 0);
    CHECK(nvn_shader_resolve_kernel("synthetic_kernel", key, why, sizeof why));
    CHECK_EQ(strcmp(key, expected), 0);
    size_t n = 0;
    uint32_t *spv = nvn_shader_spirv(key, &n);
    CHECK(spv && n > 5 && spv[0] == 0x07230203);
    free(spv);
    uint32_t translated, refused;
    uint64_t longest;
    nvn_xlate_added_stats(&translated, &refused, &longest);
    CHECK_EQ(translated, 1);
    CHECK_EQ(refused, 0);
    nvn_xlate_added_reset();
    CHECK(nvn_shader_resolve_kernel("synthetic_kernel", key, why, sizeof why));
    CHECK_EQ(strcmp(key, expected), 0);
    nvn_xlate_added_stats(&translated, &refused, &longest);
    CHECK_EQ(translated, 0);
    snprintf(path, sizeof path, "%s/table.stamp", dir);
    f = fopen(path, "wb");
    CHECK(f && fputs("0000000000000000\n", f) >= 0 && fclose(f) == 0);
    nvn_shader_tables_reopen();
    CHECK(!nvn_shader_resolve_kernel("synthetic_kernel", key, why, sizeof why));
    CHECK(strstr(why, "shader table stamp mismatch"));
#else
    CHECK(!nvn_shader_resolve_kernel("synthetic_kernel", key, why, sizeof why));
    CHECK(!strcmp(why, "no exact kernel entry and no shader translator linked"));
#endif
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_registered_keys_map_back_to_their_warmup_table_indices)
{
    char dir[PATH_MAX], path[PATH_MAX + 32], key[65];
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    snprintf(path, sizeof path, "%s/table.rlspv", dir);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    /* Two sorted keys, two empty payloads. */
    uint8_t data[12 + 2 * 40] = "RLSPV001";
    data[8] = 2;
    data[12 + 32] = data[12 + 40 + 32] = sizeof data;
    data[12 + 40] = 0xab;
    CHECK_EQ(fwrite(data, 1, sizeof data, f), sizeof data);
    fclose(f);
    nvn_shader_tables_reopen();
    CHECK_EQ(nvn_shader_count(), 2u);
    uint32_t index = 0;
    CHECK(nvn_shader_key_at(1, key));
    CHECK(nvn_shader_index(key, &index));
    CHECK_EQ(index, 1u);
    key[0] = 'f';
    CHECK(!nvn_shader_index(key, &index));
    unsetenv("RELIFT_NVN_TABLES");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}


TEST(nvn_warms_the_first_frame_first_and_credits_its_registered_key)
{
    char dir[PATH_MAX], path[PATH_MAX + 32], key[65];
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    snprintf(path, sizeof path, "%s/table.rlspv", dir);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    uint8_t data[12 + 2 * 48 + 8] = "RLSPV002";
    data[8] = 2;
    data[12 + 32] = sizeof data - 4;
    data[12 + 48 + 32] = sizeof data - 8;
    data[12 + 40] = 4;
    data[12 + 48 + 40] = 4;
    data[12 + 48] = 0xab;
    CHECK_EQ(fwrite(data, 1, sizeof data, f), sizeof data);
    fclose(f);
    nvn_shader_tables_reopen();
    CHECK_EQ(nvn_shader_count(), 2u);
    CHECK_EQ(nvn_shader_prefix(), 0u);
    f = fopen(path, "ab");
    CHECK(f != NULL);
    CHECK_EQ(fwrite("RLPREF01\1\0\0\0", 1, 12, f), 12u);
    fclose(f);
    nvn_shader_tables_reopen();
    CHECK_EQ(nvn_shader_count(), 2u);
    CHECK_EQ(nvn_shader_prefix(), 1u);
    uint32_t index = 9;
    CHECK(nvn_shader_key_at(0, key));
    CHECK(!strncmp(key, "ab", 2));
    CHECK(nvn_shader_index(key, &index));
    CHECK_EQ(index, 0u);
    unsetenv("RELIFT_NVN_TABLES");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_a_program_the_translator_refused_stops_naming_why)
{
    char dir[PATH_MAX], path[PATH_MAX + 32], why[800] = "";
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    setenv("RELIFT_NVN_TABLES", dir, 1);
    setenv("RELIFT_NVN_TABLE_STAMP", "allow", 1);
    snprintf(path, sizeof path, "%s/failed.txt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    char key[65];
    memset(key, 'a', 64);
    key[64] = 0;
    fprintf(f, "%s\tF2F on a host without shaderInt64\n", key);
    fclose(f);
    CHECK(nvn_shader_refusal(key, why, sizeof why));
    CHECK(!strcmp(why, "F2F on a host without shaderInt64"));
    key[0] = 'b';
    CHECK(!nvn_shader_refusal(key, why, sizeof why));
    key[0] = 'a';
    why[0] = 0;
    CHECK(nvn_module_get(key, (int)NVN_STAGE_COMPUTE, why, sizeof why) == NULL);
    CHECK(strstr(why, "the translator refused program") && strstr(why, "shaderInt64"));
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    unsetenv("RELIFT_NVN_TABLES");
    unsetenv("RELIFT_NVN_SHADERS");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

#ifdef RL_NVN_XLATE

static void count_ambiguous_table(void *user, const char *tag, const char *msg)
{
    if (!strcmp(tag, "nvn") && strstr(msg, "no program-pack identity"))
        ++*(unsigned *)user;
}

TEST(nvn_known_pack_never_reuses_or_replaces_an_untagged_flat_table)
{
    char dir[PATH_MAX], path[PATH_MAX + 64], flat[PATH_MAX + 16];
    CHECK(make_scratch(dir));
    snprintf(flat, sizeof flat, "%s/tables", dir);
    CHECK(!mkdir(flat, 0755));
    const char *device = "{\"devices\":[{}]}";
    unsigned char old[60] = "RLSPV002";
    old[8] = 1;
    old[44] = sizeof old;
    static const char iface[12] = "RLSPI006", pack[16] = "RLSPP004";
    snprintf(path, sizeof path, "%s/table.rlspv", flat);
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(old, 1, sizeof old, f) == sizeof old && !fclose(f));
    snprintf(path, sizeof path, "%s/table.rlspi", flat);
    f = fopen(path, "wb");
    CHECK(f && fwrite(iface, 1, sizeof iface, f) == sizeof iface && !fclose(f));
    snprintf(path, sizeof path, "%s/table.stamp", flat);
    f = fopen(path, "wb");
    CHECK(f && fprintf(f, "%s\n", rlx_stamp()) > 0 && !fclose(f));
    snprintf(path, sizeof path, "%s/table.device", flat);
    f = fopen(path, "wb");
    CHECK(f && fputs(device, f) >= 0 && !fclose(f));
    snprintf(path, sizeof path, "%s/programs.rlsp", dir);
    f = fopen(path, "wb");
    CHECK(f && fwrite(pack, 1, sizeof pack, f) == sizeof pack && !fclose(f));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    unsetenv("RELIFT_NVN_TABLES");
    unsetenv("RELIFT_NVN_XLATE");
    rl_nvn_set_table_stamp(rlx_stamp());
    nvn_shader_set_device(device);
    unsigned messages = 0;
    rl_log_tee(count_ambiguous_table, &messages);
    for (int i = 0; i < 2; ++i) {
        nvn_xlate_start();
        nvn_xlate_wait();
        CHECK(nvn_xlate_table_dir() && strcmp(nvn_xlate_table_dir(), flat));
        CHECK_EQ(nvn_shader_count(), 0);
    }
    rl_log_tee(NULL, NULL);
    snprintf(path, sizeof path, "%s/table.rlspv", flat);
    f = fopen(path, "rb");
    unsigned char saved[sizeof old];
    CHECK(f && fread(saved, 1, sizeof saved, f) == sizeof saved && !fclose(f));
    CHECK(!memcmp(saved, old, sizeof saved));
    CHECK_EQ(messages, 1);
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

#if defined(__linux__)
static bool generation_in_use(const char *dir, const char *device)
{
    const char *name = strrchr(dir, '/');
    uint8_t key[32];
    if (!name || rlx_device_key((const uint8_t *)device, strlen(device), key))
        return false;
    char path[PATH_MAX + 80], hex[65];
    for (size_t i = 0; i < sizeof key; i++)
        snprintf(hex + 2 * i, 3, "%02x", key[i]);
    snprintf(path, sizeof path, "%.*s/.locks/%s%s", (int)(name - dir), dir, hex, name);
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;
    bool busy = flock(fileno(file), LOCK_EX | LOCK_NB) != 0;
    fclose(file);
    return busy;
}
#endif

TEST(nvn_restart_with_supplied_tables_or_no_source_forgets_the_selected_generation)
{
    char dir[PATH_MAX], path[PATH_MAX + 64], base[PATH_MAX + 16];
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    unsetenv("RELIFT_NVN_TABLES");
    unsetenv("RELIFT_NVN_XLATE");
    rl_nvn_set_table_stamp(rlx_stamp());
    const char *device = "{\"devices\":[{}]}";
    nvn_shader_set_device(device);
    static const char pack[16] = "RLSPP004", iface[12] = "RLSPI006";
    snprintf(path, sizeof path, "%s/programs.rlsp", dir);
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(pack, 1, sizeof pack, f) == sizeof pack && !fclose(f));
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(nvn_xlate_table_dir() && nvn_shader_count() == 0);
#if defined(__linux__)
    char first[PATH_MAX];
    snprintf(first, sizeof first, "%s", nvn_xlate_table_dir());
    CHECK(generation_in_use(first, device));
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(generation_in_use(first, device));
    CHECK_EQ(nvn_shader_count(), 0);
#endif
    CHECK(!unlink(path));
    snprintf(base, sizeof base, "%s/shipped", dir);
    CHECK(!mkdir(base, 0755));
    setenv("RELIFT_NVN_TABLES", base, 1);
    snprintf(path, sizeof path, "%s/table.rlspv", base);
    unsigned char old[60] = "RLSPV002";
    old[8] = 1;
    old[44] = sizeof old;
    f = fopen(path, "wb");
    CHECK(f && fwrite(old, 1, sizeof old, f) == sizeof old && !fclose(f));
    snprintf(path, sizeof path, "%s/table.rlspi", base);
    f = fopen(path, "wb");
    CHECK(f && fwrite(iface, 1, sizeof iface, f) == sizeof iface && !fclose(f));
    snprintf(path, sizeof path, "%s/table.stamp", base);
    f = fopen(path, "wb");
    CHECK(f && fprintf(f, "%s\n", rlx_stamp()) > 0 && !fclose(f));
    snprintf(path, sizeof path, "%s/table.device", base);
    f = fopen(path, "wb");
    CHECK(f && fputs(device, f) >= 0 && !fclose(f));
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(!nvn_xlate_table_dir() && !strcmp(nvn_shader_table_dir(), base));
#if defined(__linux__)
    CHECK(!generation_in_use(first, device));
#endif
    CHECK_EQ(nvn_shader_count(), 1);
    unsetenv("RELIFT_NVN_TABLES");
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(!nvn_xlate_table_dir());
    CHECK_EQ(nvn_shader_count(), 0);
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_a_damaged_publication_is_not_handed_to_the_first_reader)
{
    char dir[PATH_MAX], path[PATH_MAX + 128], why[256] = "";
    CHECK(make_scratch(dir));
    char generation[PATH_MAX + 96];
    snprintf(generation, sizeof generation, "%s/%s-%064d", dir, rlx_stamp(), 1);
    const char *device = "{\"devices\":[{}]}";
    rlx *x = rlx_new(NULL, (const uint8_t *)device, strlen(device), why, sizeof why);
    CHECK(x);
    CHECK_EQ(rlx_write_tables(x, generation, true, 1, NULL, NULL, NULL, why, sizeof why), 0);
    snprintf(path, sizeof path, "%s/table.rlspi", generation);
    CHECK(!unlink(path));
    CHECK(!rlx_lease_acquire(x, generation));
    CHECK_EQ(rlx_write_tables(x, generation, true, 1, NULL, NULL, NULL, why, sizeof why), 0);
    rlx_lease *reader = rlx_lease_acquire(x, generation);
    CHECK(reader && !access(path, R_OK));
    rlx_lease_release(reader);
    rlx_free(x);
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_two_builds_of_one_title_keep_separate_shader_tables)
{
    char dir[PATH_MAX], path[PATH_MAX + 64], first[PATH_MAX] = "";
    CHECK(make_scratch(dir));
    rl_settings_set_game("same-title");
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    unsetenv("RELIFT_NVN_TABLES");
    unsetenv("RELIFT_NVN_XLATE");
    rl_nvn_set_table_stamp(rlx_stamp());
    nvn_shader_set_device("{\"devices\":[{}]}");
    for (int i = 0; i < 3; i++) {
        unsigned char pack[26] = "RLSPP004";
        pack[12] = pack[16] = pack[21] = 1;
        pack[20] = 'x';
        pack[25] = (unsigned char)(i % 2);
        snprintf(path, sizeof path, "%s/programs.rlsp", dir);
        FILE *file = fopen(path, "wb");
        CHECK(file && fwrite(pack, 1, sizeof pack, file) == sizeof pack && !fclose(file));
        nvn_xlate_start();
        nvn_xlate_wait();
        const char *hit = nvn_xlate_table_dir();
        CHECK(hit);
        if (!i)
            snprintf(first, sizeof first, "%s", hit);
        else
            CHECK((strcmp(first, hit) != 0) == (i == 1));
    }
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_translation_uses_live_probes_despite_readonly_stale_device_json)
{
    char dir[PATH_MAX], path[PATH_MAX + 64];
    CHECK(make_scratch(dir));
    snprintf(path, sizeof path, "%s/tables", dir);
    CHECK(!mkdir(path, 0755));
    snprintf(path, sizeof path, "%s/programs.rlsp", dir);
    FILE *f = fopen(path, "wb");
    static const char pack[16] = "RLSPP004";
    CHECK(f && fwrite(pack, 1, sizeof pack, f) == sizeof pack && !fclose(f));
    snprintf(path, sizeof path, "%s/device.json", dir);
    f = fopen(path, "wb");
    CHECK(f && fputs("stale", f) >= 0 && !fclose(f));
    CHECK(!chmod(path, 0444) && !chmod(dir, 0555));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    unsetenv("RELIFT_NVN_TABLES");
    unsetenv("RELIFT_NVN_XLATE");
    rl_nvn_set_table_stamp(rlx_stamp());
    bool ready = nvn_vk_ready();
    nvn_xlate_wait();
    CHECK(!chmod(dir, 0755));
    if (ready) {
        char text[65536] = { 0 };
        f = fopen(path, "rb");
        CHECK(f && fread(text, 1, sizeof text, f) == 5 && !fclose(f) && !strcmp(text, "stale"));
        CHECK(nvn_xlate_table_dir());
        snprintf(path, sizeof path, "%s/table.device", nvn_xlate_table_dir());
        f = fopen(path, "rb");
        CHECK(f && fread(text, 1, sizeof text - 1, f) > 5 && !fclose(f));
        CHECK(strstr(text, "ReliftDeviceProbes") && strstr(text, "relift runtime, "));
    } else {
        CHECK(!getenv("RELIFT_VK_DEVICE"));
    }
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

static void probe_fixture(const char *dir)
{
    char path[PATH_MAX + 64], text[65536];
    snprintf(path, sizeof path, "%s/device.json", dir);
    FILE *file = fopen(path, "rb");
    CHECK(file);
    size_t n = fread(text, 1, sizeof text - 1, file);
    CHECK(n && feof(file) && !fclose(file));
    text[n] = 0;
    nvn_shader_set_device(text);
}

/** @brief Whether files a and b hold the same bytes. */
static bool same(const char *a, const char *b)
{
    FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb");
    bool ok = fa && fb;
    while (ok) {
        int ca = fgetc(fa), cb = fgetc(fb);
        if (ca != cb)
            ok = false;
        if (ca == EOF || cb == EOF)
            break;
    }
    if (fa)
        fclose(fa);
    if (fb)
        fclose(fb);
    return ok;
}

static bool copy(const char *from, const char *to)
{
    FILE *a = fopen(from, "rb"), *b = fopen(to, "wb");
    bool ok = a && b;
    char buf[65536];
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof buf, a)) > 0)
        ok = fwrite(buf, 1, n, b) == n;
    if (a)
        fclose(a);
    if (b)
        fclose(b);
    return ok;
}

/** @brief Appends a mark to path, which a translation that writes the file again removes. */
static void mark(const char *path)
{
    FILE *f = fopen(path, "ab");
    if (f) {
        fputs("mark\n", f);
        fclose(f);
    }
}

/** @brief Whether path still ends with the mark. */
static bool marked(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    char buf[8] = "";
    bool ok = fseek(f, -5, SEEK_END) == 0 && fread(buf, 1, 5, f) == 5 && !memcmp(buf, "mark\n", 5);
    fclose(f);
    return ok;
}

/** @brief Replaces the first occurrence of from in the file at path by to; false when the file has none. */
static bool replace_in(const char *path, const char *from, const char *to)
{
    size_t n = 0;
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    size_t lt = strlen(to);
    char *b = malloc((size_t)len + lt + 1);
    if (b)
        n = fread(b, 1, (size_t)len, f);
    fclose(f);
    if (!b || n != (size_t)len) {
        free(b);
        return false;
    }
    b[n] = 0;
    char *at = strstr(b, from);
    bool ok = at != NULL;
    if (ok) {
        char *tail = strdup(at + strlen(from));
        ok = tail != NULL;
        if (ok) {
            memcpy(at, to, lt);
            memcpy(at + lt, tail, strlen(tail) + 1);
            f = fopen(path, "wb");
            ok = f && fwrite(b, 1, strlen(b), f) == strlen(b);
            if (f)
                fclose(f);
        }
        free(tail);
    }
    free(b);
    return ok;
}

TEST(nvn_the_device_makes_its_tables_and_keeps_them_until_the_device_changes)
{
    const char *kat = getenv("RELIFT_XLATE_KAT"), *rust = getenv("RELIFT_XLATE_KAT_RUST");
    if (!T_PREREQUISITE("RELIFT_XLATE_KAT and RELIFT_XLATE_KAT_RUST are set", kat && rust))
        return;
    char dir[PATH_MAX], path[PATH_MAX + 64], from[PATH_MAX + 64], table[PATH_MAX + 64];
    CHECK(make_scratch(dir));
    snprintf(path, sizeof path, "%s/programs", dir);
    snprintf(from, sizeof from, "%s/programs", kat);
    CHECK(symlink(from, path) == 0);
    snprintf(from, sizeof from, "%s/device.json", kat);
    snprintf(path, sizeof path, "%s/device.json", dir);
    CHECK(copy(from, path));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    unsetenv("RELIFT_NVN_TABLES");
    unsetenv("RELIFT_NVN_XLATE");
    rl_nvn_set_table_stamp(rlx_stamp());
    CHECK(nvn_shader_count() == 0);

    probe_fixture(dir);
    nvn_xlate_start();
    nvn_xlate_wait();
    snprintf(path, sizeof path, "%s/tables/", dir);
    CHECK(nvn_xlate_table_dir() && !strncmp(nvn_xlate_table_dir(), path, strlen(path)));
    char generation[1100];
    snprintf(generation, sizeof generation, "%s", nvn_xlate_table_dir());
    CHECK(!strcmp(nvn_shader_table_dir(), generation));
    static const char *const files[] = { "table.rlspv", "table.rlspi", "table.stamp", "failed.txt" };
    for (int i = 0; i < 4; i++) {
        snprintf(table, sizeof table, "%s/%s", generation, files[i]);
        snprintf(from, sizeof from, "%s/%s", rust, files[i]);
        CHECK(same(table, from));
    }
    snprintf(table, sizeof table, "%s/table.device", generation);
    snprintf(from, sizeof from, "%s/device.json", dir);
    CHECK(same(table, from));
    char why[512] = "";
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    CHECK(nvn_shader_count() > 0);

#if defined(__linux__)
    int watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    CHECK(watch >= 0);
    for (int i = 0; i < 2; i++) {
        snprintf(table, sizeof table, "%s/%s", generation, files[i]);
        CHECK(inotify_add_watch(watch, table, IN_CLOSE_WRITE) >= 0);
        CHECK(!chmod(table, 0444));
    }
#endif
    snprintf(table, sizeof table, "%s/.test-reuse", generation);
    mark(table);
    probe_fixture(dir);
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(marked(table));
#if defined(__linux__)
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    CHECK(nvn_shader_count() > 0);
    char key[65];
    CHECK(nvn_shader_key_at(0, key));
    (void)nvn_shader_iface(key, NULL, 0);
    FILE *maps = fopen("/proc/self/maps", "r");
    CHECK(maps);
    char resolved[PATH_MAX];
    CHECK(realpath(generation, resolved));
    bool mapped = false;
    char line[PATH_MAX + 256];
    while (fgets(line, sizeof line, maps)) {
        if (strstr(line, resolved) && strstr(line, "/table.rlspv")) {
            CHECK(strstr(line, " r--p "));
            mapped = true;
        }
    }
    fclose(maps);
    CHECK(mapped);
    struct inotify_event event;
    CHECK(read(watch, &event, sizeof event) < 0 && errno == EAGAIN);
    close(watch);
#endif

    /* What the translator does not read (white space, the sample locations and counts) keeps the tables. */
    FILE *f = fopen(from, "ab");
    CHECK(f != NULL);
    fputs(" ", f);
    fclose(f);
    CHECK(replace_in(from, "\"maxComputeSharedMemorySize\": ",
                     "\"standardSampleLocations\": true, \"framebufferColorSampleCounts\": 31, "
                     "\"maxComputeSharedMemorySize\": "));
    probe_fixture(dir);
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(!strcmp(nvn_shader_table_dir(), generation));
    snprintf(path, sizeof path, "%s/table.device", generation);
    CHECK(!same(path, from));
    CHECK(marked(table));

    /* What it reads makes them again, for the device the run describes. */
    CHECK(replace_in(from, "\"maxComputeSharedMemorySize\": 49152", "\"maxComputeSharedMemorySize\": 16384") ||
          replace_in(from, "\"maxComputeSharedMemorySize\": 32768", "\"maxComputeSharedMemorySize\": 16384") ||
          replace_in(from, "\"maxComputeSharedMemorySize\": 65536", "\"maxComputeSharedMemorySize\": 16384"));
    probe_fixture(dir);
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(strcmp(nvn_shader_table_dir(), generation));
    CHECK(marked(table));
    snprintf(path, sizeof path, "%s/table.device", nvn_shader_table_dir());
    snprintf(table, sizeof table, "%s/.test-reuse", nvn_shader_table_dir());
    CHECK(same(path, from));
    CHECK(!marked(table));

    rl_nvn_set_table_stamp("0000000000000000");
    remove(path);
    mark(table);
    probe_fixture(dir);
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(marked(table));
    CHECK(fopen(path, "rb") == NULL);

    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_SHADERS");
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

/** @brief The bytes of path (malloc'd, *n long), or NULL. */
static uint8_t *bytes_of(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = len > 0 ? malloc((size_t)len) : NULL;
    if (b && fread(b, 1, (size_t)len, f) != (size_t)len) {
        free(b);
        b = NULL;
    }
    fclose(f);
    *n = b ? (size_t)len : 0;
    return b;
}

/** @brief A module lookup without a Vulkan device: a module of the table's program (a dummy), or why not, as nvn_module_get says. */
static nvn_module *standin_get(const char key[65], int stage, char *why, size_t why_n)
{
    static nvn_module dummy;
    (void)stage;
    size_t n;
    uint32_t *w = nvn_shader_spirv(key, &n);
    if (w) {
        free(w);
        return &dummy;
    }
    if (nvn_shader_added_has(key))
        snprintf(why, why_n, "the translator refused program %s", key);
    else
        snprintf(why, why_n, "program %s is not in the build's shader table", key);
    return NULL;
}

/**
 * @brief How many interface records the Rust table (relift-gpu-table) holds for key, or -1 when it has no such entry.
 * The program the test picks depends on the directory order of the machine, and a program may have no records.
 */
static int64_t rust_iface_count(const char *kat, const char *key)
{
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/rust/table.rlspi", kat);
    size_t n;
    uint8_t *t = bytes_of(path, &n);
    int64_t found = -1;
    if (t && n >= 12 && !memcmp(t, "RLSPI006", 8)) {
        uint32_t count = (uint32_t)t[8] | (uint32_t)t[9] << 8 | (uint32_t)t[10] << 16 | (uint32_t)t[11] << 24;
        for (uint32_t i = 0; i < count && 12 + 40 * (size_t)(i + 1) <= n; i++) {
            const uint8_t *e = t + 12 + 40 * (size_t)i;
            char hex[65];
            for (int k = 0; k < 32; k++)
                snprintf(hex + 2 * k, 3, "%02x", e[k]);
            if (!memcmp(hex, key, 64)) {
                found = (int64_t)((uint32_t)e[36] | (uint32_t)e[37] << 8 | (uint32_t)e[38] << 16 | (uint32_t)e[39] << 24);
                break;
            }
        }
    }
    free(t);
    return found;
}

/**
 * @brief A program the table lacks is translated on the device when a draw needs it: the module is the one the
 * translator gives that program in a table of the whole set (byte for byte), it is kept in <shader folder>/added and
 * programs/ so a second start finds it without translating, and a program the translator refuses still stops,
 * naming the refusal.
 */
TEST(nvn_a_program_missing_from_the_table_is_translated_at_run_time_and_kept)
{
    const char *kat = getenv("RELIFT_XLATE_KAT");
    if (!T_PREREQUISITE("RELIFT_XLATE_KAT is set", kat != NULL))
        return;
    char dir[PATH_MAX], path[PATH_MAX + 128], from[PATH_MAX + 128];
    CHECK(make_scratch(dir));
    /* the one modules of the whole set; the missing program is the first of them that is in the set */
    snprintf(from, sizeof from, "%s/one", kat);
    DIR *d = opendir(from);
    CHECK(d != NULL);
    char key[65] = "";
    struct dirent *e;
    const char *want_key = getenv("RELIFT_XLATE_KAT_KEY");
    while ((e = readdir(d)) && !key[0]) {
        if (want_key && *want_key && strncmp(e->d_name, want_key, 64))
            continue;
        if (strlen(e->d_name) != 68 || strcmp(e->d_name + 64, ".spv"))
            continue;
        snprintf(path, sizeof path, "%s/programs/%.64s.bin", kat, e->d_name);
        if (access(path, R_OK) == 0) {
            memcpy(key, e->d_name, 64);
            key[64] = 0;
        }
    }
    closedir(d);
    CHECK(key[0]);
    /* the shader folder: every program but key, and the device */
    snprintf(path, sizeof path, "%s/programs", dir);
    CHECK(mkdir(path, 0755) == 0);
    snprintf(from, sizeof from, "%s/programs", kat);
    d = opendir(from);
    CHECK(d != NULL);
    uint32_t linked = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || !strncmp(e->d_name, key, 64))
            continue;
        char a[PATH_MAX + 300], b[PATH_MAX + 300];
        snprintf(a, sizeof a, "%s/programs/%s", kat, e->d_name);
        snprintf(b, sizeof b, "%s/programs/%s", dir, e->d_name);
        CHECK(symlink(a, b) == 0);
        linked++;
    }
    closedir(d);
    CHECK(linked > 0);
    snprintf(from, sizeof from, "%s/device.json", kat);
    snprintf(path, sizeof path, "%s/device.json", dir);
    CHECK(copy(from, path));
    /* the scan's files of the set (beside its programs folder), as the whole set's table had them */
    static const char *const sections[] = { "meshes.json", "kernels.json", "xfb.json", "arch.txt" };
    for (int i = 0; i < 4; i++) {
        snprintf(from, sizeof from, "%s/programs/../%s", kat, sections[i]);
        snprintf(path, sizeof path, "%s/%s", dir, sections[i]);
        if (access(from, R_OK) == 0)
            CHECK(copy(from, path));
    }
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    unsetenv("RELIFT_NVN_TABLES");
    unsetenv("RELIFT_NVN_XLATE");
    rl_nvn_set_table_stamp(rlx_stamp());
    nvn_xlate_added_reset();
    probe_fixture(dir);
    nvn_xlate_start();
    nvn_xlate_wait();
    char why[800] = "";
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    size_t n = 0;
    CHECK(nvn_shader_spirv(key, &n) == NULL);
    CHECK(nvn_module_get(key, -1, why, sizeof why) == NULL);
    CHECK(strstr(why, "is not in the build's shader table") != NULL);

    /* the run kept its bytes at nvnProgramSetShaders */
    snprintf(from, sizeof from, "%s/programs/%s.bin", kat, key);
    size_t pn;
    uint8_t *prog = bytes_of(from, &pn);
    CHECK(prog != NULL);
    nvn_shader_pending_note(key, prog, pn);
    free(prog);
    setenv("RELIFT_NVN_XLATE", "off", 1);
    struct timespec before, queued, done;
    clock_gettime(CLOCK_MONOTONIC, &before);
    nvn_shader_note_control(NULL, key, 0);
    clock_gettime(CLOCK_MONOTONIC, &queued);
    uint32_t *first = nvn_shader_spirv(key, &n);
    clock_gettime(CLOCK_MONOTONIC, &done);
    unsetenv("RELIFT_NVN_XLATE");
    t_note("forced miss %s: registration %.3f ms, first lookup %.3f ms\n", key,
           (queued.tv_sec - before.tv_sec) * 1e3 + (queued.tv_nsec - before.tv_nsec) / 1e6,
           (done.tv_sec - queued.tv_sec) * 1e3 + (done.tv_nsec - queued.tv_nsec) / 1e6);
    CHECK(first && n);
    free(first);
    CHECK(nvn_xlate_missing(key, why, sizeof why));
    uint32_t translated, refused;
    uint64_t longest;
    nvn_xlate_added_stats(&translated, &refused, &longest);
    CHECK(translated == 1 && refused == 0 && longest > 0);
    uint32_t *w = nvn_shader_spirv(key, &n);
    CHECK(w != NULL);
    snprintf(from, sizeof from, "%s/one/%s.spv", kat, key);
    size_t wn;
    uint8_t *want = bytes_of(from, &wn);
    CHECK(want && wn == 4 * n && !memcmp(want, w, wn));
    free(w);
    CHECK(rust_iface_count(kat, key) >= 0);
    CHECK_EQ((int64_t)nvn_shader_iface(key, NULL, 0), rust_iface_count(kat, key));
    snprintf(path, sizeof path, "%s/added/%s/table.rlspv", dir, key);
    CHECK(access(path, R_OK) == 0);
    snprintf(path, sizeof path, "%s/programs/%s.bin", dir, key);
    CHECK(access(path, R_OK) == 0);

    /* a second start reads it from the added tables, translating nothing */
    nvn_xlate_added_reset();
    CHECK(nvn_shader_spirv(key, &n) != NULL);
    w = nvn_shader_spirv(key, &n);
    CHECK(w && wn == 4 * n && !memcmp(want, w, wn));
    free(w);
    free(want);
    nvn_xlate_added_stats(&translated, &refused, &longest);
    CHECK(translated == 0);

    /* added tables of another translator are left alone */
    snprintf(path, sizeof path, "%s/added/%s/table.stamp", dir, key);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fputs("0000000000000000\n", f);
    fclose(f);
    nvn_xlate_added_reset();
    CHECK(nvn_shader_spirv(key, &n) == NULL);

    /* A native-math miss must never reuse the exact table, even across launches. */
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("gpu.math", "native") == RL_SETTING_OK);
    nvn_shader_tables_repick();
    nvn_xlate_added_reset();
    CHECK(nvn_shader_math_native());
    /* Registration alone schedules a native-math miss, even without a control section. Two registrations
     * before a draw need one translation. Draining the translator at reset must preserve its result. */
    nvn_shader_note_control(NULL, key, 0);
    nvn_shader_note_control(NULL, key, 0);
    nvn_xlate_added_reset();
    CHECK(nvn_shader_added_has(key));
    snprintf(path, sizeof path, "%s/added-native/%s/table-native.stamp", dir, key);
    f = fopen(path, "r");
    CHECK(f != NULL);
    char stamp[96], expected[96];
    CHECK(fgets(stamp, sizeof stamp, f) != NULL);
    fclose(f);
    snprintf(expected, sizeof expected, "%s-native\n", rlx_stamp());
    CHECK(!strcmp(stamp, expected));
    nvn_xlate_added_reset();
    w = nvn_shader_spirv(key, &n);
    CHECK(w && n);
    free(w);
    CHECK(rl_settings_set("gpu.math", "exact") == RL_SETTING_OK);
    nvn_shader_tables_repick();
    nvn_xlate_added_reset();
    CHECK(nvn_shader_spirv(key, &n) == NULL);

    /* a program the translator refuses still stops, naming why */
    uint8_t junk[64];
    memset(junk, 0xff, sizeof junk);
    char bad[65];
    rl_data_sha256(junk, sizeof junk, bad);
    nvn_shader_pending_note(bad, junk, sizeof junk);
    CHECK(nvn_xlate_missing(bad, why, sizeof why));
    nvn_xlate_added_stats(&translated, &refused, &longest);
    CHECK(refused == 1);
    CHECK(nvn_module_get(bad, -1, why, sizeof why) == NULL);
    CHECK(strstr(why, "the translator refused program") != NULL);

    /* the warm-up's list holds a program the table lacks (its bytes kept by an earlier run): translated, kept, none refused */
    snprintf(path, sizeof path, "%s/added/%s", dir, key);
    nftw(path, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
    nvn_xlate_added_reset();
    CHECK(nvn_shader_spirv(key, &n) == NULL);
    CHECK(nvn_warm_lookup(standin_get, key, -1, why, sizeof why) != NULL);
    CHECK(nvn_shader_spirv(key, &n) != NULL);
    nvn_xlate_added_stats(&translated, &refused, &longest);
    CHECK(translated == 1 && refused == 0);
    snprintf(path, sizeof path, "%s/added/%s/table.rlspv", dir, key);
    CHECK(access(path, R_OK) == 0);
    /* and the warm-up names a refusal as a draw does */
    CHECK(nvn_warm_lookup(standin_get, bad, -1, why, sizeof why) == NULL);
    CHECK(strstr(why, "the translator refused program") != NULL);

    /* without the bytes it cannot translate, and says so */
    char none[65];
    memset(none, 'c', 64);
    none[64] = 0;
    CHECK(!nvn_xlate_missing(none, why, sizeof why));
    CHECK(strstr(why, "bytes") != NULL);

    /* a program an earlier launch recorded whose bytes this run has not seen yet (the game has not set it) is not a
     * refusal: the warm-up leaves it to the draw that first needs it and goes on (it used to name it and stop) */
    if (T_NEED_NVN_READY()) {
        nvn_pipe_rec *rec = calloc(1, sizeof *rec);
        CHECK(rec != NULL);
        rec->kind = NVN_REC_PROGRAM;
        memcpy(rec->keys[5], none, 65);
        rec->k.topology = NVN_STAGE_COMPUTE;
        nvn_pipe_recorded_take(rec, 1);
        CHECK(nvn_warm_check_recorded(0, why, sizeof why));
        nvn_pipe_recorded_take(NULL, 0);
    }

    nvn_xlate_added_reset();
    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_SHADERS");
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_warmup_does_not_defer_unreadable_or_mismatched_program_bytes)
{
    if (!T_NEED_NVN_READY())
        return;
    char dir[PATH_MAX], file[PATH_MAX + 100], why[200], key[65];
    CHECK(make_scratch(dir));
    CHECK(setenv("RELIFT_NVN_SHADERS", dir, 1) == 0);
    rl_nvn_set_table_stamp(rlx_stamp());
    snprintf(file, sizeof file, "%s/programs", dir);
    CHECK(mkdir(file, 0700) == 0);
    memset(key, 'd', 64);
    key[64] = 0;
    snprintf(file, sizeof file, "%s/programs/%s.bin", dir, key);
    FILE *f = fopen(file, "wb");
    CHECK(f && fputc(0xff, f) != EOF && fclose(f) == 0);
    CHECK(!nvn_xlate_missing(key, why, sizeof why));
    CHECK(strstr(why, "SHA-256 mismatch") != NULL);
    CHECK(unlink(file) == 0);
    CHECK(mkdir(file, 0700) == 0);
    CHECK(!nvn_xlate_missing(key, why, sizeof why));
    CHECK(strstr(why, "cannot read program bytes") != NULL);
    nvn_xlate_added_reset();
    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_SHADERS");
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_recorded_warmup_defers_absent_bytes_without_hiding_a_hard_failure)
{
    if (!T_NEED_NVN_READY())
        return;
    char dir[PATH_MAX], why[200], path[PATH_MAX + 32];
    CHECK(make_scratch(dir));
    CHECK(setenv("RELIFT_NVN_SHADERS", dir, 1) == 0);
    snprintf(path, sizeof path, "%s/table.stamp", dir);
    FILE *stamp = fopen(path, "wb");
    CHECK(stamp && fprintf(stamp, "%s\n", rlx_stamp()) > 0 && fclose(stamp) == 0);
    rl_nvn_set_table_stamp(rlx_stamp());
    char none[65], bad[65];
    memset(none, 'c', 64);
    none[64] = 0;
    uint8_t junk[64];
    memset(junk, 0xff, sizeof junk);
    rl_data_sha256(junk, sizeof junk, bad);
    nvn_shader_pending_note(bad, junk, sizeof junk);
    const uint32_t kinds[] = { NVN_REC_PROGRAM, NVN_REC_COMPUTE, NVN_REC_GRAPHICS };
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        bool graphics = kinds[i] == NVN_REC_GRAPHICS;
        for (unsigned stage = graphics ? 0 : 5; stage < (graphics ? 5u : 6u); ++stage) {
            for (unsigned refused = 0; refused < 2; refused++) {
                nvn_pipe_rec *item = calloc(1, sizeof *item);
                CHECK(item != NULL);
                item->kind = kinds[i];
                memcpy(item->keys[stage], refused ? bad : none, 65);
                item->k.topology = NVN_STAGE_COMPUTE;
                nvn_pipe_recorded_take(item, 1);
                CHECK(nvn_warm_check_recorded(0, why, sizeof why) == !refused);
                if (refused)
                    CHECK(strstr(why, "the translator refused program") != NULL);
                nvn_pipe_recorded_take(NULL, 0);
            }
        }
    }
    nvn_pipe_rec *rec = calloc(1, sizeof *rec);
    CHECK(rec != NULL);
    rec->kind = NVN_REC_GRAPHICS;
    memcpy(rec->keys[0], none, 65);
    memcpy(rec->keys[1], bad, 65);
    nvn_pipe_recorded_take(rec, 1);
    char failed_key[65] = "";
    CHECK(!nvn_warm_check_recorded_key(0, why, sizeof why, failed_key));
    CHECK(strstr(why, "the translator refused program") != NULL);
    CHECK(strcmp(failed_key, bad) == 0);
    nvn_pipe_recorded_take(NULL, 0);
    nvn_xlate_added_reset();
    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_SHADERS");
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

/**
 * @brief On an NVN1 (Switch) driver a program the table lacks is a Maxwell program (SPH version 3, then bundles):
 * the run-time translation reads it as one, in a shader folder that had no programs and no arch.txt (as Pokémon
 * Scarlet's walk found program 2c6511cf, refused at its SPH word as an SM86 'opcode 0x461'), and marks the folder.
 */
TEST(nvn1_a_missing_maxwell_program_is_translated_as_maxwell_at_run_time)
{
    const char *kat = getenv("RELIFT_XLATE_KAT");
    if (!T_PREREQUISITE("RELIFT_XLATE_KAT is set", kat != NULL))
        return;
    static const struct rl_nvn_driver nvn1 = { .generation = 1, .api_major = 55, .api_minor = 15, .sdk = "16.2.0" };
    char dir[PATH_MAX], path[PATH_MAX + 128], from[PATH_MAX + 128], why[800] = "";
    CHECK(make_scratch(dir));
    snprintf(from, sizeof from, "%s/device.json", kat);
    snprintf(path, sizeof path, "%s/device.json", dir);
    CHECK(copy(from, path));
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    unsetenv("RELIFT_NVN_TABLES");
    unsetenv("RELIFT_NVN_XLATE");
    rl_nvn_set_table_stamp(rlx_stamp());
    nvn_xlate_added_reset();
    probe_fixture(dir);
    rl_nvn_set_driver(&nvn1);
    /* a carved Maxwell fragment program: SPH (kind 2, version 3, stage 5), then one bundle of three EXITs */
    uint8_t prog[0x50 + 32];
    memset(prog, 0, sizeof prog);
    uint32_t sph = 2u | 3u << 5 | 5u << 10;
    memcpy(prog, &sph, 4);
    for (int i = 0; i < 3; i++) {
        uint64_t exit_pt = 0xe30000000007000full;
        memcpy(prog + 0x50 + 8 + 8 * i, &exit_pt, 8);
    }
    char key[65];
    rl_data_sha256(prog, sizeof prog, key);
    nvn_shader_pending_note(key, prog, sizeof prog);
    CHECK(nvn_xlate_missing(key, why, sizeof why));
    uint32_t translated, refused;
    uint64_t longest;
    nvn_xlate_added_stats(&translated, &refused, &longest);
    CHECK(translated == 1 && refused == 0);
    CHECK(!nvn_shader_refusal(key, why, sizeof why));
    size_t n = 0;
    uint32_t *w = nvn_shader_spirv(key, &n);
    CHECK(w != NULL && n > 5 && w[0] == 0x07230203u);
    free(w);
    snprintf(path, sizeof path, "%s/arch.txt", dir);
    size_t an;
    uint8_t *arch = bytes_of(path, &an);
    CHECK(arch && an == 4 && !memcmp(arch, "sm53", 4));
    free(arch);
    snprintf(path, sizeof path, "%s/added/%s/table.stamp", dir, key);
    FILE *stale = fopen(path, "wb");
    CHECK(stale != NULL);
    CHECK(fputs("obsolete\n", stale) >= 0);
    CHECK(fclose(stale) == 0);
    nvn_xlate_added_reset();
    nvn_shader_pending_note(key, prog, sizeof prog);
    CHECK(nvn_xlate_missing(key, why, sizeof why));
    nvn_xlate_added_reset();
    CHECK(nvn_shader_added_has(key));
    snprintf(path, sizeof path, "%s/added", dir);
    DIR *added = opendir(path);
    CHECK(added != NULL);
    struct dirent *entry;
    while ((entry = readdir(added)))
        CHECK(strstr(entry->d_name, ".tmp-") == NULL);
    closedir(added);
    nvn_xlate_added_stats(&translated, &refused, &longest);
    CHECK_EQ(translated, 0);
    rl_nvn_set_driver(NULL);
    nvn_xlate_added_reset();
    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_SHADERS");
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

/**
 * @brief A trace-mode table in RELIFT_NVN_TABLES is never replaced: though it fits neither the device (no
 * table.device) nor the translator (another stamp) while <shader folder>/tables fits both, the translation leaves
 * the trace table as the table folder, so the stamp check takes it or stops the run.
 */
TEST(nvn_a_trace_table_is_never_replaced_by_the_device_tables)
{
    char dir[PATH_MAX], tdir[PATH_MAX + 16], path[PATH_MAX + 64];
    CHECK(make_scratch(dir));
    snprintf(tdir, sizeof tdir, "%s/trace", dir);
    CHECK(mkdir(tdir, 0755) == 0);
    snprintf(path, sizeof path, "%s/device.json", dir);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fputs("{}\n", f);
    fclose(f);
    snprintf(path, sizeof path, "%s/table.rlspv", tdir);
    f = fopen(path, "wb");
    CHECK(f != NULL);
    fputs("RLSPV002", f);
    fclose(f);
    snprintf(path, sizeof path, "%s/table.stamp", tdir);
    f = fopen(path, "wb");
    CHECK(f != NULL);
    fputs("fedcba9876543210 trace 002e2aeee7ebed18:Trace { handle: true }\n", f);
    fclose(f);
    static const char *const local[][2] = { { "table.rlspv", "RLSPV002" }, { "table.device", "{}\n" }, { "table.stamp", NULL } };
    snprintf(path, sizeof path, "%s/tables", dir);
    CHECK(mkdir(path, 0755) == 0);
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/tables/%s", dir, local[i][0]);
        f = fopen(path, "wb");
        CHECK(f != NULL);
        if (local[i][1])
            fputs(local[i][1], f);
        else
            fprintf(f, "%s\n", rlx_stamp());
        fclose(f);
    }
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    setenv("RELIFT_NVN_TABLES", tdir, 1);
    unsetenv("RELIFT_NVN_XLATE");
    rl_nvn_set_table_stamp(rlx_stamp());
    probe_fixture(dir);
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(nvn_xlate_table_dir() == NULL);
    CHECK(!strcmp(nvn_shader_table_dir(), tdir));
    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_TABLES");
    unsetenv("RELIFT_NVN_SHADERS");
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

/**
 * @brief The run-time translation makes exact tables only. With gpu.math at native and a native table of another
 * translator in the table folder it makes nothing (a 55 s translation of tables the run does not read), leaves the
 * folder alone, and the stamp check refuses at once, naming the native table and why it is not made here.
 */
TEST(nvn_a_stale_native_table_is_refused_without_making_exact_tables)
{
    char dir[PATH_MAX], path[PATH_MAX + 64], why[3072] = "";
    CHECK(make_scratch(dir));
    snprintf(path, sizeof path, "%s/device.json", dir);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fputs("{}\n", f);
    fclose(f);
    static const char *const files[][2] = { { "table-native.rlspv", "RLSPV002" },
                                            { "table-native.rlspi", "RLSPI006" },
                                            { "table-native.stamp", "ffffffffffffffff-native\n" } };
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, files[i][0]);
        f = fopen(path, "wb");
        CHECK(f != NULL);
        fputs(files[i][1], f);
        fclose(f);
    }
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    setenv("RELIFT_NVN_TABLES", dir, 1);
    unsetenv("RELIFT_NVN_XLATE");
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("gpu.math", "native") == RL_SETTING_OK);
    nvn_shader_tables_repick();
    rl_nvn_set_table_stamp(rlx_stamp());
    probe_fixture(dir);
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(nvn_xlate_table_dir() == NULL);
    snprintf(path, sizeof path, "%s/tables", dir);
    CHECK(access(path, F_OK) != 0);
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "ffffffffffffffff-native") != NULL);
    CHECK(strstr(why, "native-math") != NULL && strstr(why, "relift shaders --math native") != NULL);

    CHECK(!mkdir(path, 0755));
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/tables/%s", dir, files[i][0]);
        f = fopen(path, "wb");
        CHECK(f);
        if (i == 2)
            fprintf(f, "%s-native\n", rlx_stamp());
        else
            fputs(files[i][1], f);
        CHECK(!fclose(f));
    }
    const char *device = "{\"devices\":[{}]}";
    nvn_shader_set_device(device);
    snprintf(path, sizeof path, "%s/tables/table-native.device", dir);
    f = fopen(path, "wb");
    CHECK(f && fputs(device, f) >= 0 && !fclose(f));
    snprintf(path, sizeof path, "%s/programs.rlsp", dir);
    static const char pack[16] = "RLSPP004";
    f = fopen(path, "wb");
    CHECK(f && fwrite(pack, 1, sizeof pack, f) == sizeof pack && !fclose(f));
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(nvn_xlate_table_dir() == NULL);
    CHECK(rl_settings_set("gpu.math", "exact") == RL_SETTING_OK);
    nvn_shader_tables_repick();
    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_TABLES");
    unsetenv("RELIFT_NVN_SHADERS");
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

#endif
