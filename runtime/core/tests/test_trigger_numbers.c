#include "runner.h"
#include "trigger.h"

#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(trigger_numeric_list_rejects_invalid_entries)
{
    static const char *bad[] = { "", "garbage", "-1", "3x", "1,,2", "1,", "18446744073709551616" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        int fds[2];
        CHECK_EQ(pipe(fds), 0);
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (!pid) {
            close(fds[0]);
            dup2(fds[1], STDERR_FILENO);
            close(fds[1]);
            unsetenv("RELIFT_TRIGGER_FILE");
            setenv("RELIFT_TRIGGER_AT", bad[i], 1);
            rl_trigger_reset();
            rl_trigger_poll(1);
            _exit(0);
        }
        close(fds[1]);
        char error[256] = {0};
        ssize_t n = read(fds[0], error, sizeof error - 1);
        close(fds[0]);
        int status;
        CHECK_EQ(waitpid(pid, &status, 0), pid);
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), 2);
        CHECK(n > 0);
        CHECK(strstr(error, "RELIFT_TRIGGER_AT") != NULL);
        CHECK(strstr(error, "18446744073709551615") != NULL);
    }
}

TEST(trigger_numeric_list_accepts_boundaries_and_more_than_64_entries)
{
    char list[512];
    size_t used = 0;
    for (unsigned i = 0; i < 70; i++)
        used += (size_t)snprintf(list + used, sizeof list - used, "%s%u", i ? "," : "", i);
    snprintf(list + used, sizeof list - used, ",18446744073709551615");
    setenv("RELIFT_TRIGGER_AT", list, 1);
    unsetenv("RELIFT_TRIGGER_FILE");
    rl_trigger_reset();
    rl_trigger_poll(0);
    rl_trigger_poll(69);
    rl_trigger_poll(UINT64_MAX);
    rl_trigger_hit hit;
    CHECK(rl_trigger_take(&hit));
    CHECK_EQ(hit.present, 0);
    CHECK(rl_trigger_take(&hit));
    CHECK_EQ(hit.present, 69);
    CHECK(rl_trigger_take(&hit));
    CHECK_EQ(hit.present, UINT64_MAX);
    CHECK(!rl_trigger_take(&hit));
    unsetenv("RELIFT_TRIGGER_AT");
    rl_trigger_reset();
}
