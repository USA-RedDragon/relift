#include "runner.h"

#include <relift/hud.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int names;

static rl_hud_class classify_number(uint64_t key, uint64_t group)
{
    (void)key;
    (void)group;
    return (rl_hud_class){ RL_HUD_PLAIN, RL_HUD_AUTO, RL_HUD_IS_HUD, 0 };
}

static void name_number(uint64_t key, uint64_t group, char *out, size_t size)
{
    (void)key;
    (void)group;
    ++names;
    snprintf(out, size, "test");
}

static void run_hud(void)
{
    rl_hud_game game = { classify_number, NULL, name_number };
    rl_hud_shape shape = { .ratio = 3.0f, .design = 2.0f, .half_w = 100.0f, .half_h = 100.0f, .edges = 1 };
    rl_hud_pane pane = { .key = 1, .group = 1 };
    rl_hud_move move;
    rl_hud_reset();
    rl_hud_setup(&game);
    rl_hud_set_shape(&shape);
    rl_hud_placed(&pane, &move);
}

TEST(hud_log_environment_checked)
{
    static const char *bad[] = { "", "junk", "1x", " 1", "+1", "2147483648", "-2147483649", "18446744073709551616" };
    char range[80];
    snprintf(range, sizeof range, "%d..%d", INT_MIN, INT_MAX);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        int fd[2];
        CHECK_EQ(pipe(fd), 0);
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (!pid) {
            close(fd[0]);
            dup2(fd[1], STDERR_FILENO);
            close(fd[1]);
            setenv("RELIFT_HUD_LOG", bad[i], 1);
            run_hud();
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
        CHECK(strstr(error, "RELIFT_HUD_LOG") != NULL);
        CHECK(strstr(error, range) != NULL);
    }
    static const struct { const char *text; int enabled; } good[] = {
        { "-2147483648", 0 }, { "-1", 0 }, { "0", 0 }, { "1", 1 }, { "2147483647", 1 }
    };
    for (size_t i = 0; i < sizeof good / sizeof good[0]; ++i) {
        setenv("RELIFT_HUD_LOG", good[i].text, 1);
        names = 0;
        run_hud();
        CHECK_EQ(names, good[i].enabled);
    }
    unsetenv("RELIFT_HUD_LOG");
}
