#include "runner.h"
#include "capture.h"
#include <relift/settings.h>

#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(renderdoc_capture_rejects_invalid_numeric_specifications)
{
    static const char *bad[] = { "garbage", "-1", "1x", "0", "1:0", "1:-1", "1:2x", "1:",
                                 "18446744073709551616", "1:18446744073709551616",
                                 "18446744073709551615:2" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        int fds[2];
        CHECK_EQ(pipe(fds), 0);
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (!pid) {
            close(fds[0]);
            dup2(fds[1], STDERR_FILENO);
            close(fds[1]);
            rl_settings_declare_runtime();
            if (rl_settings_set("renderdoc.capture", bad[i]) != RL_SETTING_OK)
                _exit(3);
            rl_capture_vulkan_up();
            _exit(0);
        }
        close(fds[1]);
        char error[512] = {0};
        ssize_t n = read(fds[0], error, sizeof error - 1);
        close(fds[0]);
        int status;
        CHECK_EQ(waitpid(pid, &status, 0), pid);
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
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (!pid) {
            rl_settings_declare_runtime();
            if (rl_settings_set("renderdoc.capture", good[i]) != RL_SETTING_OK)
                _exit(3);
            rl_capture_vulkan_up();
            _exit(0);
        }
        int status;
        CHECK_EQ(waitpid(pid, &status, 0), pid);
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), 0);
    }
}
