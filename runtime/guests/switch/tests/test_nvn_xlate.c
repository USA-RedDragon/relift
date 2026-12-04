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
#include "nvn/nvn_priv.h"
#include "tc.h"

#include <ftw.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef RL_NVN_XLATE
#include "rlx.h"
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

#endif
