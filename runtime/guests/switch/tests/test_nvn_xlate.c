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
#include <ftw.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

TEST(nvn_without_the_translator_the_build_tables_stay)
{
#ifndef RL_NVN_XLATE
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
#endif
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
    data[12 + 48] = 0xab;
    CHECK_EQ(fwrite(data, 1, sizeof data, f), sizeof data);
    fclose(f);
    nvn_shader_tables_reopen();
    CHECK_EQ(nvn_shader_count(), 2u);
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
    if (!kat || !rust) {
        fprintf(stderr, "RELIFT_XLATE_KAT and RELIFT_XLATE_KAT_RUST unset: skipped\n");
        return;
    }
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

    nvn_xlate_start();
    nvn_xlate_wait();
    snprintf(path, sizeof path, "%s/tables", dir);
    CHECK(nvn_xlate_table_dir() && !strcmp(nvn_xlate_table_dir(), path));
    CHECK(!strcmp(nvn_shader_table_dir(), path));
    static const char *const files[] = { "table.rlspv", "table.rlspi", "table.stamp", "failed.txt" };
    for (int i = 0; i < 4; i++) {
        snprintf(table, sizeof table, "%s/tables/%s", dir, files[i]);
        snprintf(from, sizeof from, "%s/%s", rust, files[i]);
        CHECK(same(table, from));
    }
    snprintf(table, sizeof table, "%s/tables/table.device", dir);
    snprintf(from, sizeof from, "%s/device.json", dir);
    CHECK(same(table, from));
    char why[512] = "";
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    CHECK(nvn_shader_count() > 0);

    snprintf(table, sizeof table, "%s/tables/failed.txt", dir);
    mark(table);
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(marked(table));

    /* What the translator does not read (white space, the sample locations and counts) keeps the tables. */
    FILE *f = fopen(from, "ab");
    CHECK(f != NULL);
    fputs(" ", f);
    fclose(f);
    CHECK(replace_in(from, "\"maxComputeSharedMemorySize\": ",
                     "\"standardSampleLocations\": true, \"framebufferColorSampleCounts\": 31, "
                     "\"maxComputeSharedMemorySize\": "));
    nvn_xlate_start();
    nvn_xlate_wait();
    snprintf(path, sizeof path, "%s/tables/table.device", dir);
    CHECK(!same(path, from));
    CHECK(marked(table));

    /* What it reads makes them again, for the device the run describes. */
    CHECK(replace_in(from, "\"maxComputeSharedMemorySize\": 49152", "\"maxComputeSharedMemorySize\": 16384") ||
          replace_in(from, "\"maxComputeSharedMemorySize\": 32768", "\"maxComputeSharedMemorySize\": 16384") ||
          replace_in(from, "\"maxComputeSharedMemorySize\": 65536", "\"maxComputeSharedMemorySize\": 16384"));
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(same(path, from));
    CHECK(!marked(table));

    rl_nvn_set_table_stamp("0000000000000000");
    remove(path);
    mark(table);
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
    if (!kat) {
        fprintf(stderr, "RELIFT_XLATE_KAT unset: skipped\n");
        return;
    }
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
    printf("forced miss %s: registration %.3f ms, first lookup %.3f ms\n", key,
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
    if (nvn_vk_ready()) {
        nvn_pipe_rec *rec = calloc(1, sizeof *rec);
        CHECK(rec != NULL);
        rec->kind = NVN_REC_PROGRAM;
        memcpy(rec->keys[5], none, 65);
        rec->k.topology = NVN_STAGE_COMPUTE;
        nvn_pipe_recorded_take(rec, 1);
        CHECK(nvn_warm_check_recorded(0, why, sizeof why));
        nvn_pipe_recorded_take(NULL, 0);
    } else {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
        printf("  unseen-bytes warm-up step skipped: no host Vulkan device\n");
    }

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
    if (!kat) {
        fprintf(stderr, "RELIFT_XLATE_KAT unset: skipped\n");
        return;
    }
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
    nvn_xlate_start();
    nvn_xlate_wait();
    CHECK(nvn_xlate_table_dir() == NULL);
    snprintf(path, sizeof path, "%s/tables", dir);
    CHECK(access(path, F_OK) != 0);
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "ffffffffffffffff-native") != NULL);
    CHECK(strstr(why, "native-math") != NULL && strstr(why, "relift shaders --math native") != NULL);
    CHECK(rl_settings_set("gpu.math", "exact") == RL_SETTING_OK);
    nvn_shader_tables_repick();
    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_TABLES");
    unsetenv("RELIFT_NVN_SHADERS");
    nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

#endif
