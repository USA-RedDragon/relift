/**
 * @file test_nvn_stamp.c
 * @brief The translator stamp of the shader tables (nvn_shader.c): the runtime
 * accepts tables whose table.stamp is the one the build expects, refuses any
 * other (or none) with a named report, and lets a deliberate A/B run through.
 * With gpu.math at native the run reads the native-math tables
 * (table-native.*), whose stamp ends in -native, and hands a missing one to the
 * table maker.
 */
#include "nvn/nvn_module.h"
#include "nvn/nvn_priv.h"
#include "tc.h"

#include <relift/appinfo.h>
#include <relift/settings.h>

#include <ftw.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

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
    snprintf(dir, PATH_MAX, "%s/relift-stamp-XXXXXX", base && *base ? base : "/tmp");
    return mkdtemp(dir) != NULL;
}

static void write_named(const char *dir, const char *name, const char *text)
{
    char path[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    if (!text) {
        remove(path);
        return;
    }
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static void write_stamp(const char *dir, const char *text) { write_named(dir, "table.stamp", text); }

/** @brief Switches gpu.math and has the run pick its tables again. */
static void set_math(const char *math)
{
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("gpu.math", math) == RL_SETTING_OK);
    nvn_shader_tables_repick();
}

static int g_made;
static char g_made_stamp[96];

static bool fake_maker(const char *dir, const char *base, const char *math, const char *stamp)
{
    g_made++;
    snprintf(g_made_stamp, sizeof g_made_stamp, "%s", stamp ? stamp : "");
    if (strcmp(base, "table-native") || strcmp(math, "native"))
        return false;
    write_named(dir, "table-native.rlspv", "RLSPV002");
    write_named(dir, "table-native.rlspi", "RLSPI006");
    char text[100];
    snprintf(text, sizeof text, "%s\n", stamp);
    write_named(dir, "table-native.stamp", text);
    return true;
}

TEST(nvn_native_math_reads_the_native_tables_and_their_stamp)
{
    char dir[PATH_MAX], why[512] = "";
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    write_stamp(dir, "0123456789abcdef\n");
    write_named(dir, "table-native.rlspv", "RLSPV002");
    write_named(dir, "table-native.rlspi", "RLSPI006");
    write_named(dir, "table-native.stamp", "0123456789abcdef-native\n");
    rl_nvn_set_table_stamp("0123456789abcdef");
    set_math("native");
    CHECK(nvn_shader_math_native());
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    write_named(dir, "table-native.stamp", "0123456789abcdef\n");
    nvn_shader_tables_repick();
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "0123456789abcdef-native") != NULL);
    set_math("exact");
    CHECK(!nvn_shader_math_native());
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    rl_nvn_set_table_stamp(NULL);
    nvn_shader_tables_repick();
    unsetenv("RELIFT_NVN_TABLES");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_a_missing_native_table_goes_to_the_table_maker)
{
    char dir[PATH_MAX], why[512] = "";
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    write_stamp(dir, "0123456789abcdef\n");
    rl_nvn_set_table_stamp("0123456789abcdef");
    set_math("native");
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "no native-math table") != NULL);
    g_made = 0;
    rl_nvn_set_table_maker(fake_maker);
    nvn_shader_tables_repick();
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    CHECK(g_made == 1);
    CHECK(!strcmp(g_made_stamp, "0123456789abcdef-native"));
    rl_nvn_set_table_maker(NULL);
    set_math("exact");
    rl_nvn_set_table_stamp(NULL);
    nvn_shader_tables_repick();
    unsetenv("RELIFT_NVN_TABLES");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_native_math_of_the_profile_reads_the_exact_tables_when_there_is_no_native_table)
{
    char dir[PATH_MAX], why[512] = "";
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    unsetenv("RELIFT_GPU_MATH");
    write_stamp(dir, "0123456789abcdef\n");
    rl_nvn_set_table_stamp("0123456789abcdef");
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_profile("gpu.math", "native") == RL_SETTING_OK);
    CHECK(rl_setting_source_of("gpu.math") == RL_SOURCE_DEFAULT);
    nvn_shader_tables_repick();
    CHECK(!nvn_shader_math_native());
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    write_named(dir, "table-native.rlspv", "RLSPV002");
    write_named(dir, "table-native.rlspi", "RLSPI006");
    write_named(dir, "table-native.stamp", "0123456789abcdef-native\n");
    nvn_shader_tables_repick();
    CHECK(nvn_shader_math_native());
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    CHECK(rl_settings_profile("gpu.math", "exact") == RL_SETTING_OK);
    rl_nvn_set_table_stamp(NULL);
    nvn_shader_tables_repick();
    unsetenv("RELIFT_NVN_TABLES");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_matching_stale_driver_and_table_cannot_bypass_the_runtime_shader_abi)
{
    char dir[PATH_MAX], why[512] = "";
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    rl_report_info("project", "stamp-game");
    write_stamp(dir, "6b2d0d8659c6c16d\n");
    rl_nvn_set_table_stamp("6b2d0d8659c6c16d");
    write_named(dir, "table.rlspi", "RLSPI005");
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "A2C_SPEC") && strstr(why, "RLSPI005"));
    CHECK(!strstr(why, "RLSPI001"));
    CHECK(strstr(why, "stamp-game") && strstr(why, "relift build"));
    setenv("RELIFT_NVN_TABLE_STAMP", "allow", 1);
    nvn_shader_tables_repick();
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    write_named(dir, "table.rlspi", "RLSPI006");
    nvn_shader_tables_repick();
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    rl_nvn_set_table_stamp(NULL);
    rl_report_info("project", "");
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    unsetenv("RELIFT_NVN_TABLES");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_tables_of_the_expected_translator_are_accepted)
{
    char dir[PATH_MAX], why[512] = "";
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    write_stamp(dir, "0123456789abcdef\n");
    rl_nvn_set_table_stamp("0123456789abcdef");
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_TABLES");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_tables_of_another_translator_stop_with_a_named_report)
{
    char dir[PATH_MAX], why[512] = "", key[65];
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    write_stamp(dir, "ffffffffffffffff\n");
    rl_nvn_set_table_stamp("0123456789abcdef");
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "shader table stamp mismatch") != NULL);
    CHECK(strstr(why, "ffffffffffffffff") != NULL);
    CHECK(strstr(why, "0123456789abcdef") != NULL);
    CHECK(strstr(why, "RELIFT_NVN_TABLE_STAMP=allow") != NULL);
    memset(key, '0', 64);
    key[64] = 0;
    why[0] = 0;
    CHECK(nvn_module_get(key, (int)NVN_STAGE_COMPUTE, why, sizeof why) == NULL);
    CHECK(strstr(why, "shader table stamp mismatch") != NULL);
    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_TABLES");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

/**
 * @brief An interface table of the old format (RLSPI001, made before relift recorded the storage image arrays each
 * program uses) is refused even with the expected stamp: the runtime would size the image arrays wrongly.
 */
TEST(nvn_tables_without_the_image_array_records_are_refused_by_name)
{
    char dir[PATH_MAX], why[512] = "", path[PATH_MAX + 16];
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    write_stamp(dir, "0123456789abcdef\n");
    snprintf(path, sizeof path, "%s/table.rlspi", dir);
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite("RLSPI001\0\0\0\0", 1, 12, f) == 12);
    CHECK(fclose(f) == 0);
    rl_nvn_set_table_stamp("0123456789abcdef");
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "storage image array records") != NULL);
    CHECK(strstr(why, "RLSPI006") != NULL);
    /* RLSPI002 numbered the GS-compute and word-mask records alike: refused too. */
    f = fopen(path, "wb");
    CHECK(f && fwrite("RLSPI002\0\0\0\0", 1, 12, f) == 12);
    CHECK(fclose(f) == 0);
    nvn_shader_tables_repick();
    why[0] = 0;
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "RLSPI002") != NULL && strstr(why, "numbers two record kinds alike") != NULL);
    /* RLSPI003 has no affine store records: its programs would count their stores as unranged. Refused too. */
    f = fopen(path, "wb");
    CHECK(f && fwrite("RLSPI003\0\0\0\0", 1, 12, f) == 12);
    CHECK(fclose(f) == 0);
    nvn_shader_tables_repick();
    why[0] = 0;
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "RLSPI003") != NULL && strstr(why, "affine store records") != NULL);
    /* RLSPI004 has no load range records: its built-address readers would all count as reading anywhere. Refused. */
    f = fopen(path, "wb");
    CHECK(f && fwrite("RLSPI004\0\0\0\0", 1, 12, f) == 12);
    CHECK(fclose(f) == 0);
    nvn_shader_tables_repick();
    why[0] = 0;
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "RLSPI004") != NULL && strstr(why, "load range records") != NULL);
    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_TABLES");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

/** @brief Two device descriptions (trimmed from test_nvn_fit.c): the second lacks what the first offers. */
static const char dev_turnip[] =
    "{\n \"capabilities\": {\n  \"device\": {\n   \"extensions\": {\n    \"VK_EXT_shader_atomic_float\": 1,\n"
    "    \"VK_KHR_shader_clock\": 1\n   },\n   \"features\": {\n"
    "    \"VkPhysicalDeviceFeatures\": { \"shaderInt64\": true },\n"
    "    \"VkPhysicalDeviceShaderClockFeaturesKHR\": { \"shaderDeviceClock\": true, \"shaderSubgroupClock\": true },\n"
    "    \"VkPhysicalDeviceVulkan12Features\": { \"shaderBufferInt64Atomics\": true, \"storageBuffer8BitAccess\": false }\n"
    "   },\n   \"properties\": {\n"
    "    \"VkPhysicalDeviceProperties\": { \"deviceName\": \"Turnip Adreno (TM) 740\", \"vendorID\": 20803,\n"
    "     \"limits\": { \"maxComputeWorkGroupInvocations\": 2048, \"maxComputeWorkGroupSize\": [1024, 1024, 1024] } },\n"
    "    \"VkPhysicalDeviceVulkan11Properties\": { \"subgroupSize\": 128,\n"
    "     \"subgroupSupportedStages\": [\"VK_SHADER_STAGE_VERTEX_BIT\", \"VK_SHADER_STAGE_FRAGMENT_BIT\"] },\n"
    "    \"VkPhysicalDeviceVulkan12Properties\": { \"driverID\": \"VK_DRIVER_ID_MESA_TURNIP\" },\n"
    "    \"ReliftDeviceProbes\": { \"canonicalNan32\": false, \"denormFlushMode32\": true }\n"
    "   }\n  }\n },\n \"source\": \"relift runtime, Turnip Adreno (TM) 740\"\n}\n";

static const char dev_qualcomm[] =
    "{\n \"capabilities\": {\n  \"device\": {\n   \"extensions\": {\n    \"VK_EXT_shader_atomic_float\": 1\n   },\n"
    "   \"features\": {\n"
    "    \"VkPhysicalDeviceFeatures\": { \"shaderInt64\": false },\n"
    "    \"VkPhysicalDeviceShaderClockFeaturesKHR\": { \"shaderDeviceClock\": false, \"shaderSubgroupClock\": false },\n"
    "    \"VkPhysicalDeviceVulkan12Features\": { \"shaderBufferInt64Atomics\": false, \"storageBuffer8BitAccess\": true }\n"
    "   },\n   \"properties\": {\n"
    "    \"VkPhysicalDeviceProperties\": { \"deviceName\": \"Adreno (TM) 740\", \"vendorID\": 20803,\n"
    "     \"limits\": { \"maxComputeWorkGroupInvocations\": 1024, \"maxComputeWorkGroupSize\": [1024, 1024, 1024] } },\n"
    "    \"VkPhysicalDeviceVulkan11Properties\": { \"subgroupSize\": 64,\n"
    "     \"subgroupSupportedStages\": [\"VK_SHADER_STAGE_FRAGMENT_BIT\"] },\n"
    "    \"VkPhysicalDeviceVulkan12Properties\": { \"driverID\": \"VK_DRIVER_ID_QUALCOMM_PROPRIETARY\" },\n"
    "    \"ReliftDeviceProbes\": { \"canonicalNan32\": false, \"denormFlushMode32\": false }\n"
    "   }\n  }\n },\n \"source\": \"relift runtime, Adreno (TM) 740\"\n}\n";

static void write_device(const char *dir, const char *name, const char *text) { write_named(dir, name, text); }

/**
 * @brief The native table has its own device record (table-native.device): a native table made for a device that
 * offers what this one lacks is refused when the tables load, naming the table, not stopped at a program mid-run
 * (the table of another device bound a memory set the Thor does not bind). Without the record the exact table's
 * device is what is checked, as before.
 */
TEST(nvn_a_native_table_made_for_another_device_is_refused_at_load)
{
    char dir[PATH_MAX], why[3072] = "";
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    setenv("RELIFT_NVN_SHADERS", dir, 1);
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    unsetenv("RELIFT_NVN_TABLE_DEVICE");
    write_device(dir, "device.json", dev_qualcomm);
    write_stamp(dir, "0123456789abcdef\n");
    write_device(dir, "table.device", dev_qualcomm);
    write_named(dir, "table-native.rlspv", "RLSPV002");
    write_named(dir, "table-native.rlspi", "RLSPI006");
    write_named(dir, "table-native.stamp", "0123456789abcdef-native\n");
    rl_nvn_set_table_stamp("0123456789abcdef");
    set_math("native");
    /* No native record: the exact table's device is taken, which fits. */
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    /* A native record of a device this one lacks features of: refused, naming the native table. */
    write_device(dir, "table-native.device", dev_turnip);
    nvn_shader_tables_repick();
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "table-native.device") != NULL);
    CHECK(strstr(why, "shaderInt64") != NULL);
    /* The exact math run still reads the exact table and its record. */
    set_math("exact");
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    /* The record of this device: taken. */
    write_device(dir, "table-native.device", dev_qualcomm);
    set_math("native");
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    set_math("exact");
    rl_nvn_set_table_stamp(NULL);
    nvn_shader_tables_repick();
    unsetenv("RELIFT_NVN_TABLES");
    unsetenv("RELIFT_NVN_SHADERS");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

/** @brief The getter memo (same getter, state bytes and arguments give the same answer) is on unless RELIFT_NVN_GETTER_MEMO=0. */
TEST(nvn_the_getter_memo_is_on_by_default_and_off_only_when_asked)
{
    const char *cases[3] = { NULL, "0", "1" };
    const int want[3] = { 1, 0, 1 };
    for (int i = 0; i < 3; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            if (cases[i])
                setenv("RELIFT_NVN_GETTER_MEMO", cases[i], 1);
            else
                unsetenv("RELIFT_NVN_GETTER_MEMO");
            _exit(nvn_vk_getter_memo_enabled() == want[i] ? 0 : 1);
        }
        int st = 0;
        CHECK(waitpid(pid, &st, 0) == pid);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
}

TEST(nvn_tables_without_a_stamp_are_refused_when_the_build_expects_one)
{
    char dir[PATH_MAX], why[512] = "";
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    write_stamp(dir, NULL);
    rl_nvn_set_table_stamp("0123456789abcdef");
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "no translator stamp") != NULL);
    rl_nvn_set_table_stamp(NULL);
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    unsetenv("RELIFT_NVN_TABLES");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

/**
 * @brief A trace-mode table (relift shaders --trace) is recognised by its stamp; without RELIFT_NVN_TABLE_STAMP=allow
 * it stops the run with a report that names it as one, and with it the run takes it.
 */
TEST(nvn_a_trace_table_is_taken_or_stops_naming_it)
{
    char dir[PATH_MAX], why[512] = "";
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    CHECK(!nvn_tables_traced(dir));
    write_stamp(dir, "ffffffffffffffff\n");
    CHECK(!nvn_tables_traced(dir));
    write_stamp(dir, "fedcba9876543210 trace 002e2aeee7ebed18,0033fcbe1a6301d3:Trace { handle: true }\n");
    CHECK(nvn_tables_traced(dir));
    rl_nvn_set_table_stamp("0123456789abcdef");
    CHECK(!nvn_shader_stamp_check(why, sizeof why));
    CHECK(strstr(why, "trace-mode table") != NULL);
    CHECK(strstr(why, "fedcba9876543210") != NULL);
    CHECK(strstr(why, "RELIFT_NVN_TABLE_STAMP=allow") != NULL);
    setenv("RELIFT_NVN_TABLE_STAMP", "allow", 1);
    rl_nvn_set_table_stamp("0123456789abcdef");
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    CHECK(!strcmp(nvn_shader_table_dir(), dir));
    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    unsetenv("RELIFT_NVN_TABLES");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}

TEST(nvn_a_deliberate_run_may_use_tables_of_another_translator)
{
    char dir[PATH_MAX], why[512] = "";
    CHECK(make_scratch(dir));
    setenv("RELIFT_NVN_TABLES", dir, 1);
    setenv("RELIFT_NVN_TABLE_STAMP", "allow", 1);
    write_stamp(dir, "ffffffffffffffff\n");
    rl_nvn_set_table_stamp("0123456789abcdef");
    CHECK(nvn_shader_stamp_check(why, sizeof why));
    rl_nvn_set_table_stamp(NULL);
    unsetenv("RELIFT_NVN_TABLE_STAMP");
    unsetenv("RELIFT_NVN_TABLES");
    nftw(dir, rm_entry, 4, FTW_DEPTH | FTW_PHYS);
}
