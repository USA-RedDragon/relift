#include "runner.h"
#include "hwprofile_int.h"

#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(profile_vram_environment_checked)
{
    static const char *bad[] = { "", "garbage", "-1", "1x", " 1", "+1", "4294967296", "18446744073709551616" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        int fd[2];
        CHECK_EQ(pipe(fd), 0);
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (!pid) {
            close(fd[0]);
            dup2(fd[1], STDERR_FILENO);
            close(fd[1]);
            setenv("RELIFT_PROFILE_VRAM_MB", bad[i], 1);
            rl_hw_gpu_in gpu = { .name = "test" };
            rl_hwprofile_device(&gpu);
            _exit(0);
        }
        close(fd[1]);
        char error[2048] = { 0 };
        ssize_t n = read(fd[0], error, sizeof error - 1);
        close(fd[0]);
        int status;
        CHECK_EQ(waitpid(pid, &status, 0), pid);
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
