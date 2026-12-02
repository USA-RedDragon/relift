/**
 * @file test_cpucheck.c
 * @brief The start check of a build's CPU: a baseline extension is present, an unknown name is unknown, a forced
 * missing extension (RELIFT_CPU_HIDE) is named in the stop message with the build's CPU and how to rebuild.
 */
#include "runner.h"

#include <relift/cpucheck.h>

#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__)
#define BASE "crc32"
#define HID "aes"
#else
#define BASE "sse3"
#define HID "sse4.2"
#endif

TEST(cpu_check_knows_the_baseline_and_not_made_up_names)
{
    unsetenv("RELIFT_CPU_HIDE");
#if defined(__x86_64__) || (defined(__aarch64__) && (defined(__linux__) || defined(__APPLE__)))
    CHECK_EQ(rl_cpu_has(BASE), 1);
#endif
    CHECK_EQ(rl_cpu_has("no-such-extension"), -1);
}

TEST(cpu_check_names_a_forced_missing_extension)
{
    static const char *const feats[] = {BASE, HID, "no-such-extension"};
    rl_cpu_build b = {"modern-pc", "AMD Ryzen 3000 / Intel Core 10th gen or newer", "x86-64-v3", feats, 3};
    const char *missing[4];
    unsetenv("RELIFT_CPU_HIDE");
#if defined(__x86_64__) || (defined(__aarch64__) && (defined(__linux__) || defined(__APPLE__)))
    int hid_present = rl_cpu_has(HID) == 1;
    if (hid_present)
        CHECK_EQ(rl_cpu_missing(&b, missing, 4), 0);
    setenv("RELIFT_CPU_HIDE", "avx512f," HID, 1);
    CHECK_EQ(rl_cpu_has(HID), 0);
    CHECK_EQ(rl_cpu_missing(&b, missing, 4), 1);
    CHECK(!strcmp(missing[0], HID));
    char msg[4096];
    int n = rl_cpu_message(&b, missing, 1, "Test CPU 9000", msg, sizeof msg);
    CHECK(n > 0 && (size_t)n < sizeof msg);
    CHECK(strstr(msg, "made for: AMD Ryzen 3000 / Intel Core 10th gen or newer (CPU type x86-64-v3)") != NULL);
    CHECK(strstr(msg, "This computer's CPU, Test CPU 9000, lacks " HID ",") != NULL);
    CHECK(strstr(msg, "relift build --cpu NAME") != NULL);
    CHECK(strstr(msg, "on this computer: relift build") != NULL);
    unsetenv("RELIFT_CPU_HIDE");
#endif
    char model[128];
    CHECK(rl_cpu_model(model, sizeof model)[0] != 0);
}

TEST(cpu_check_passes_a_build_with_nothing_to_check)
{
    rl_cpu_build b = {"x", "x", "x", NULL, 0};
    const char *missing[1];
    CHECK_EQ(rl_cpu_missing(&b, missing, 1), 0);
    rl_cpu_check(&b);
}
