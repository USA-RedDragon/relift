#include "runner.h"
#include "capture.h"
#include <relift/settings.h>

#include <string.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#endif
#include <unistd.h>

static int capture_child(const char *arg)
{
    rl_settings_declare_runtime();
    if (rl_settings_set("renderdoc.capture", arg) != RL_SETTING_OK)
        return 3;
    rl_capture_vulkan_up();
    return 0;
}

TEST(renderdoc_capture_rejects_invalid_numeric_specifications)
{
    static const char *bad[] = { "garbage", "-1", "1x", "0", "1:0", "1:-1", "1:2x", "1:",
                                 "18446744073709551616", "1:18446744073709551616",
                                 "18446744073709551615:2" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char error[512] = {0};
        int status = t_child(capture_child, bad[i], error, sizeof error);
        ssize_t n = (ssize_t)strlen(error);
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), 2);
        CHECK(n > 0);
        CHECK(strstr(error, "renderdoc.capture") != NULL);
        CHECK(strstr(error, "18446744073709551615") != NULL);
    }
}

TEST(renderdoc_capture_accepts_numeric_boundaries)
{
    static const char *good[] = { "1", "1:1", "1:18446744073709551615", "18446744073709551615", "file" };
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
        int status = t_child(capture_child, good[i], NULL, 0);
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), 0);
    }
}
