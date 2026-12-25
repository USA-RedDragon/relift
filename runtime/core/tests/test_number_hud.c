#include "runner.h"

#include <relift/hud.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#endif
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

static int hud_log_child(const char *arg)
{
    setenv("RELIFT_HUD_LOG", arg, 1);
    run_hud();
    return 0;
}

TEST(hud_log_environment_checked)
{
    static const char *bad[] = { "", "junk", "1x", " 1", "+1", "2147483648", "-2147483649", "18446744073709551616" };
    char range[80];
    snprintf(range, sizeof range, "%d..%d", INT_MIN, INT_MAX);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        if (T_EMPTY_ENV_UNSETS && !*bad[i])
            continue;
        char error[2048] = { 0 };
        int status = t_child(hud_log_child, bad[i], error, sizeof error);
        ssize_t n = (ssize_t)strlen(error);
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
