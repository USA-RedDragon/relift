#include "runner.h"
#include "core.h"

#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#endif
#include <unistd.h>

/** @brief Sets one of RELIFT_HOST_PAGE and RELIFT_ADDRESS_BITS from arg ("NAME=value"), unsets the other, and loads the config. */
static int config_child(const char *arg)
{
    char name[64];
    const char *eq = strchr(arg, '=');
    snprintf(name, sizeof name, "%.*s", (int)(eq - arg), arg);
    unsetenv(strcmp(name, "RELIFT_HOST_PAGE") ? "RELIFT_HOST_PAGE" : "RELIFT_ADDRESS_BITS");
    setenv(name, eq + 1, 1);
    rl_config_load();
    return 0;
}

TEST(config_host_page_rejects_unusable_alignment)
{
    static const char *bad[] = { "3", "5000" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char error[256] = {0};
        char arg[300];
        snprintf(arg, sizeof arg, "RELIFT_HOST_PAGE=%s", bad[i]);
        int status = t_child(config_child, arg, error, sizeof error);
        ssize_t n = (ssize_t)strlen(error);
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), 2);
        CHECK(n > 0);
        CHECK(strstr(error, "RELIFT_HOST_PAGE") != NULL);
        CHECK(strstr(error, "power of two") != NULL);
    }
}

TEST(config_address_bits_rejects_unsupported_values)
{
    static const char *bad[] = { "0", "1", "35", "37", "38", "40", "4294967295", "0x0" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char error[256] = { 0 };
        char arg[300];
        snprintf(arg, sizeof arg, "RELIFT_ADDRESS_BITS=%s", bad[i]);
        int status = t_child(config_child, arg, error, sizeof error);
        ssize_t n = (ssize_t)strlen(error);
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), 2);
        CHECK(n > 0);
        CHECK(strstr(error, "RELIFT_ADDRESS_BITS") != NULL);
        CHECK(strstr(error, "36") != NULL);
        CHECK(strstr(error, "39") != NULL);
    }
    unsetenv("RELIFT_ADDRESS_BITS");
    unsetenv("RELIFT_HOST_PAGE");
    rl_config_load();
    CHECK_EQ(rl_cfg()->address_bits, 0);
}

TEST(config_numeric_environment_rejects_invalid_and_accepts_boundaries)
{
    static const char *names[] = { "RELIFT_HOST_PAGE", "RELIFT_ADDRESS_BITS" };
    static const char *bad[] = { "", "garbage", "-1", "1x", "4294967296", "18446744073709551616" };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        for (size_t j = 0; j < sizeof bad / sizeof bad[0]; j++) {
            if (T_EMPTY_ENV_UNSETS && !*bad[j])
                continue;
            char error[256] = { 0 };
            char arg[300];
            snprintf(arg, sizeof arg, "%s=%s", names[i], bad[j]);
            int status = t_child(config_child, arg, error, sizeof error);
            ssize_t n = (ssize_t)strlen(error);
            CHECK(WIFEXITED(status));
            CHECK_EQ(WEXITSTATUS(status), 2);
            CHECK(n > 0);
            CHECK(strstr(error, names[i]) != NULL);
            if (i) {
                CHECK(strstr(error, "36") != NULL);
                CHECK(strstr(error, "39") != NULL);
            } else {
                CHECK(strstr(error, "4294967295") != NULL);
            }
        }
        const char *good[] = { i ? "36" : "0", i ? "39" : "4096", i ? "0x24" : "2147483648",
                               i ? "0x27" : "0x80000000" };
        for (size_t j = 0; j < sizeof good / sizeof good[0]; j++) {
            if (!i && j == 1 && rl_os_page_size() > 4096)
                continue;
            unsetenv(names[1 - i]);
            setenv(names[i], good[j], 1);
            rl_config_load();
            uint32_t actual = i ? rl_cfg()->address_bits : rl_cfg()->host_page;
            CHECK_EQ(actual, i ? (j % 2 ? 39 : 36) : j == 0 ? 0 : j == 1 ? 4096 : UINT32_C(0x80000000));
        }
        unsetenv(names[i]);
    }
    rl_config_load();
}
