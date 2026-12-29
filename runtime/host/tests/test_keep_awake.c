#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "../keep_awake.h"

static unsigned sets, clears, warnings, clear_attempts;
static bool held, fail, release_fail;

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static bool request(bool active)
{
    if (active) {
        CHECK(!held);
        ++sets;
        if (fail)
            return false;
    } else {
        CHECK(held);
        ++clear_attempts;
        if (release_fail)
            return false;
        ++clears;
    }
    held = active;
    return true;
}

static void warning(void) { ++warnings; }

static void update(rl_keep_awake *state, bool onscreen, bool running, bool paused)
{
    rl_keep_awake_update(state, onscreen, running, paused, request, warning);
}

int main(void)
{
    rl_keep_awake state = {0};
    update(&state, false, false, false);
    update(&state, false, true, false);
    update(&state, true, false, false);
    CHECK(!held && sets == 0 && clears == 0);

    update(&state, true, true, false);
    CHECK(held && sets == 1 && clears == 0);
    update(&state, true, true, false);
    update(&state, true, true, false);
    update(&state, true, true, false);
    CHECK(held && sets == 1);

    update(&state, true, true, true);
    update(&state, true, true, true);
    CHECK(!held && clears == 1);
    update(&state, true, true, false);
    CHECK(held && sets == 2);
    update(&state, true, false, false);
    update(&state, false, false, false);
    CHECK(!held && clears == 2);

    fail = true;
    update(&state, true, true, false);
    update(&state, true, true, false);
    CHECK(!held && sets == 3 && clears == 2 && warnings == 1);
    update(&state, true, true, true);
    update(&state, true, true, false);
    CHECK(!held && sets == 4 && clears == 2 && warnings == 1);
    update(&state, false, false, false);
    fail = false;
    update(&state, true, true, false);
    CHECK(held && sets == 5);
    update(&state, false, true, false);
    update(&state, false, false, false);
    CHECK(!held && clears == 3 && warnings == 1);

    rl_keep_awake stopping = {0};
    update(&stopping, true, true, false);
    CHECK(held);
    release_fail = true;
    update(&stopping, true, true, true);
    CHECK(held && clear_attempts == 4 && warnings == 2);
    update(&stopping, true, true, true);
    CHECK(held && clear_attempts == 4);
    release_fail = false;
    update(&stopping, false, false, false);
    CHECK(!held && clear_attempts == 5 && clears == 4 && warnings == 2);

    rl_keep_awake after_gap = {0};
    rl_keep_awake_tick(&after_gap, true, true, false, 1, request, warning);
    CHECK(held && sets == 7);
    rl_keep_awake_tick(&after_gap, true, true, false, 10001, request, warning);
    CHECK(held && sets == 7 && clears == 4);
    rl_keep_awake_tick(&after_gap, true, true, false, 20002, request, warning);
    CHECK(held && sets == 8 && clears == 5);
    rl_keep_awake_tick(&after_gap, true, true, false, 20003, request, warning);
    rl_keep_awake_tick(&after_gap, true, true, true, 20004, request, warning);
    rl_keep_awake_tick(&after_gap, true, true, true, 32004, request, warning);
    CHECK(!held && sets == 8 && clears == 6);
    puts("keep-awake policy: pass");
    return 0;
}
