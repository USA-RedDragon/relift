#include "orbis.h"
#include "runner.h"

#include <setjmp.h>
#include <stdio.h>
#include <string.h>

static jmp_buf stopped;
static char stop_kind[48];
static char stop_text[192];

static const uint64_t profile_data = UINT64_C(0x404000);
static const uint64_t profile_guard = UINT64_C(0xcccccccccccccccc);

static const rl_orbis_hle *profile_hle(const char *name)
{
    for (size_t i = 0; i < rl_orbis_hle_count; ++i)
        if (!strcmp(name, rl_orbis_hle_table[i].name))
            return &rl_orbis_hle_table[i];
    return NULL;
}

static void init_profile(void)
{
    const rl_orbis_hle *init = profile_hle("sceUserServiceInitialize");
    CHECK(init != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(profile_data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_write(profile_data, &profile_guard, sizeof profile_guard));
    rl_orbis_call k = { 0 };
    CHECK_EQ(init->fn(&k), 0);
}

TEST(orbis_profile_zoom_follow_focus_writes_one_word)
{
    const rl_orbis_hle *h = profile_hle("sceUserServiceGetAccessibilityZoomFollowFocus");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(!strcmp(h->library, "libSceUserService"));
    init_profile();
    rl_orbis_call k = { .a = { 1, profile_data } };
    CHECK_EQ(h->fn(&k), 0);
    CHECK_EQ(rl_orbis_ld64(profile_data), UINT64_C(0xcccccccc00000001));
    k.a[0] = UINT32_MAX;
    CHECK_EQ(h->fn(&k), UINT32_C(0x80960009));
    CHECK_EQ(rl_orbis_ld64(profile_data), UINT64_C(0xcccccccc00000001));
    k.a[0] = 1;
    k.a[1] = 0;
    CHECK_EQ(h->fn(&k), UINT32_C(0x80960005));
}

static void catch_profile_stop(const char *kind, const char *text)
{
    snprintf(stop_kind, sizeof stop_kind, "%s", kind);
    snprintf(stop_text, sizeof stop_text, "%s", text);
    longjmp(stopped, 1);
}

static void check_profile_stop(const char *name, const char *reason)
{
    const rl_orbis_hle *h = profile_hle(name);
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(!strcmp(h->library, "libSceUserService"));
    init_profile();
    rl_orbis_set_stop_hook(catch_profile_stop);
    const int hit = setjmp(stopped);
    if (!hit) {
        rl_orbis_call k = { .a = { 1, profile_data } };
        (void)h->fn(&k);
    }
    rl_orbis_set_stop_hook(NULL);
    CHECK(hit);
    CHECK(!strcmp(stop_kind, "orbis-user-profile"));
    CHECK(strstr(stop_text, name) != NULL);
    CHECK(strstr(stop_text, reason) != NULL);
    CHECK_EQ(rl_orbis_ld64(profile_data), profile_guard);
}

TEST(orbis_profile_age_rejects_the_measured_logged_out_user)
{
    const rl_orbis_hle *h = profile_hle("sceUserServiceGetAgeLevel");
    CHECK(h != NULL);
    init_profile();
    CHECK(rl_orbis_write(profile_data + 8, &profile_guard, sizeof profile_guard));
    volatile uint64_t rc = UINT64_MAX;
    rl_orbis_set_stop_hook(catch_profile_stop);
    if (!setjmp(stopped)) {
        rl_orbis_call k = { .a = { UINT64_C(0xabcdef01000000ff), profile_data } };
        rc = h->fn(&k);
    }
    rl_orbis_set_stop_hook(NULL);
    CHECK_EQ(rc, UINT32_C(0x80960009));
    CHECK_EQ(rl_orbis_ld64(profile_data), profile_guard);
    CHECK_EQ(rl_orbis_ld64(profile_data + 8), profile_guard);
}

TEST(orbis_profile_empty_event_poll_rejects_null_output)
{
    const rl_orbis_hle *h = profile_hle("sceUserServiceGetEvent");
    CHECK(h != NULL);
    init_profile();
    rl_orbis_call initial = { .a = { profile_data } };
    CHECK_EQ(h->fn(&initial), 0);
    volatile uint64_t rc = UINT64_MAX;
    rl_orbis_set_stop_hook(catch_profile_stop);
    if (!setjmp(stopped)) {
        rl_orbis_call empty = { 0 };
        rc = h->fn(&empty);
    }
    rl_orbis_set_stop_hook(NULL);
    CHECK_EQ(rc, UINT32_C(0x80960005));
    CHECK(rl_orbis_write(profile_data, &profile_guard, sizeof profile_guard));
    CHECK_EQ(h->fn(&initial), UINT32_C(0x80960007));
    CHECK_EQ(rl_orbis_ld64(profile_data), profile_guard);
}

TEST(orbis_profile_age_writes_one_local_adult_word)
{
    const rl_orbis_hle *h = profile_hle("sceUserServiceGetAgeLevel");
    CHECK(h != NULL);
    init_profile();
    CHECK(rl_orbis_write(profile_data + 8, &profile_guard, sizeof profile_guard));
    volatile uint64_t rc = UINT64_MAX;
    rl_orbis_set_stop_hook(catch_profile_stop);
    if (!setjmp(stopped)) {
        rl_orbis_call k = { .a = { UINT64_C(0xabcdef0100000001), profile_data } };
        rc = h->fn(&k);
    }
    rl_orbis_set_stop_hook(NULL);
    CHECK_EQ(rc, 0);
    CHECK_EQ(rl_orbis_ld64(profile_data), UINT64_C(0xcccccccc00000015));
    CHECK_EQ(rl_orbis_ld64(profile_data + 8), profile_guard);
}

TEST(orbis_profile_stops_before_inventing_game_presets)
{
    check_profile_stop("sceUserServiceGetGamePresets", "preset policy");
}
