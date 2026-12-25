#include "runner.h"
#include "hwprofile_int.h"

#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#endif
#include <unistd.h>

static int vram_child(const char *arg)
{
    setenv("RELIFT_PROFILE_VRAM_MB", arg, 1);
    rl_hw_gpu_in gpu = { .name = "test" };
    rl_hwprofile_device(&gpu);
    return 0;
}

TEST(profile_vram_environment_checked)
{
    static const char *bad[] = { "", "garbage", "-1", "1x", " 1", "+1", "4294967296", "18446744073709551616" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        if (T_EMPTY_ENV_UNSETS && !*bad[i])
            continue;
        char error[2048] = { 0 };
        int status = t_child(vram_child, bad[i], error, sizeof error);
        ssize_t n = (ssize_t)strlen(error);
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), 2);
        CHECK(n > 0);
        CHECK(strstr(error, "RELIFT_PROFILE_VRAM_MB") != NULL);
        CHECK(strstr(error, "0..4294967295") != NULL);
    }
    static const struct { const char *text; uint32_t value; } good[] = {
        { "0", 0 }, { "1", 1 }, { "4294967295", UINT32_MAX }
    };
    setenv("RELIFT_PROFILE", "false", 1);
    for (size_t i = 0; i < sizeof good / sizeof good[0]; ++i) {
        setenv("RELIFT_PROFILE_VRAM_MB", good[i].text, 1);
        rl_hw_gpu_in gpu = { .name = "test" };
        rl_hwprofile_device(&gpu);
        rl_hw hw;
        CHECK(rl_hwprofile_get(&hw));
        CHECK_EQ(hw.vram_mb, good[i].value);
    }
    unsetenv("RELIFT_PROFILE_VRAM_MB");
    unsetenv("RELIFT_PROFILE");
}
