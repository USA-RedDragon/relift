#include "runner.h"
#include "present.h"
#include <relift/window.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#endif
#include <unistd.h>

static int hz_child(const char *arg)
{
    setenv("RELIFT_OFFSCREEN_HZ", arg, 1);
    rl_offscreen_backend()->refresh_mhz(NULL);
    return 0;
}

TEST(offscreen_refresh_rejects_invalid_values)
{
    static const char *bad[] = { "", "junk", "120junk", "-1", "0", "0.000999", "inf", "-inf", "nan",
                                 "1e9999", "1e-9999", "4294967.296", "0.0015", " 120", "120 ",
                                 "120.000000000000001", "4294967.295000000000001", "1.00000000000000001e-3",
                                 "0x1.0000000000000001p0", "0x1p-4", "0x1p999999999999999999999" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        if (T_EMPTY_ENV_UNSETS && !*bad[i])
            continue;
        char error[512] = {0};
        int status = t_child(hz_child, bad[i], error, sizeof error);
        ssize_t n = (ssize_t)strlen(error);
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), 2);
        CHECK(n > 0);
        CHECK(strstr(error, "RELIFT_OFFSCREEN_HZ") != NULL);
        CHECK(strstr(error, "0.001..4294967.295") != NULL);
        CHECK(strstr(error, "whole millihertz") != NULL);
    }
}

TEST(offscreen_refresh_accepts_representable_bounds)
{
    static const struct { const char *text; uint32_t mhz; } good[] = {
        { "0.001", 1 }, { ".001", 1 }, { "59.94", 59940 },
        { "10000", 10000000 }, { "4294967.295", UINT32_MAX },
        { "120.000000000000000000000", 120000 }, { "4294967295e-3", UINT32_MAX },
        { "0x1p0", 1000 }, { "0x1.2p0", 1125 }, { "1.000000e-3", 1 },
        { "0x1.0000000000000000p0", 1000 }, { "0X.8P+1", 1000 },
        { "001200000e-4", 120000 }, { "4.294967295e+6", UINT32_MAX }
    };
    unsetenv("RELIFT_OFFSCREEN_HZ");
    CHECK_EQ(rl_offscreen_backend()->refresh_mhz(NULL), 120000);
    for (size_t i = 0; i < sizeof good / sizeof good[0]; ++i) {
        setenv("RELIFT_OFFSCREEN_HZ", good[i].text, 1);
        CHECK_EQ(rl_offscreen_backend()->refresh_mhz(NULL), good[i].mhz);
    }
    unsetenv("RELIFT_OFFSCREEN_HZ");
}

TEST(offscreen_refresh_exact_integer_samples)
{
    uint32_t state = 0x12345678u;
    char text[80];
    for (unsigned i = 0; i < 10000; ++i) {
        state = state * 1664525u + 1013904223u;
        uint32_t mhz = state ? state : 1;
        snprintf(text, sizeof text, "%u.%03u", mhz / 1000, mhz % 1000);
        setenv("RELIFT_OFFSCREEN_HZ", text, 1);
        CHECK_EQ(rl_offscreen_backend()->refresh_mhz(NULL), mhz);
        snprintf(text, sizeof text, "%u000000e-9", mhz);
        setenv("RELIFT_OFFSCREEN_HZ", text, 1);
        CHECK_EQ(rl_offscreen_backend()->refresh_mhz(NULL), mhz);
        uint32_t hex = state % 30000000u + 1;
        snprintf(text, sizeof text, "0x%xp-3", hex);
        setenv("RELIFT_OFFSCREEN_HZ", text, 1);
        CHECK_EQ(rl_offscreen_backend()->refresh_mhz(NULL), hex * 125u);
    }
    unsetenv("RELIFT_OFFSCREEN_HZ");
}

TEST(offscreen_refresh_long_decimal_and_exponent)
{
    char *text = malloc(20032);
    CHECK(text != NULL);
    text[0] = '1';
    memset(text + 1, '0', 20000);
    strcpy(text + 20001, "e-20000");
    setenv("RELIFT_OFFSCREEN_HZ", text, 1);
    CHECK_EQ(rl_offscreen_backend()->refresh_mhz(NULL), 1000);
    text[0] = '1';
    text[1] = '.';
    memset(text + 2, '0', 20000);
    strcpy(text + 20002, "e+00000000000000000000");
    setenv("RELIFT_OFFSCREEN_HZ", text, 1);
    CHECK_EQ(rl_offscreen_backend()->refresh_mhz(NULL), 1000);
    text[20002] = '1';
    text[20003] = '\0';
    char error[256] = {0};
    int status = t_child(hz_child, text, error, sizeof error);
    ssize_t n = (ssize_t)strlen(error);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 2);
    CHECK(n > 0);
    CHECK(strstr(error, "whole millihertz") != NULL);
    unsetenv("RELIFT_OFFSCREEN_HZ");
    free(text);
}
