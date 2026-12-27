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

static uint64_t call_game_presets(const rl_orbis_hle *h, uint32_t user, uint64_t pointer)
{
    volatile uint64_t rc = UINT64_MAX;
    rl_orbis_set_stop_hook(catch_profile_stop);
    if (!setjmp(stopped)) {
        rl_orbis_call k = { .a = { user, pointer } };
        rc = h->fn(&k);
    }
    rl_orbis_set_stop_hook(NULL);
    return rc;
}

TEST(orbis_profile_game_presets_accepts_the_measured_zero_record)
{
    const rl_orbis_hle *h = profile_hle("sceUserServiceGetGamePresets");
    CHECK(h != NULL);
    init_profile();
    uint8_t before[64] = { 0x28 }, after[64];
    memset(before + 0x28, 0xb7, sizeof before - 0x28);
    CHECK(rl_orbis_write(profile_data, before, sizeof before));
    CHECK_EQ(call_game_presets(h, 1, profile_data), 0);
    CHECK(rl_orbis_read(profile_data, after, sizeof after));
    CHECK(!memcmp(before, after, sizeof before));
    before[0x27] = 1;
    CHECK(rl_orbis_write(profile_data, before, sizeof before));
    CHECK_EQ(call_game_presets(h, 1, profile_data), UINT64_MAX);
    CHECK(!strcmp(stop_kind, "orbis-user-profile"));
    CHECK(strstr(stop_text, "sceUserServiceGetGamePresets") != NULL);
    CHECK(rl_orbis_read(profile_data, after, sizeof after));
    CHECK(!memcmp(before, after, sizeof before));
    CHECK_EQ(call_game_presets(h, 0, profile_data), UINT64_MAX);
    CHECK_EQ(call_game_presets(h, 1, profile_data + RL_ORBIS_PAGE - 8), UINT64_MAX);
}

TEST(orbis_profile_game_presets_returns_the_measured_refusals)
{
    const rl_orbis_hle *h = profile_hle("sceUserServiceGetGamePresets");
    CHECK(h != NULL);
    init_profile();
    CHECK_EQ(call_game_presets(h, 1, 0), UINT32_C(0x80960005));
    CHECK_EQ(call_game_presets(h, 0, 0), UINT64_MAX);
    const uint32_t users[] = { 1, 1, 1, 0, UINT32_MAX };
    const uint8_t headers[] = { 0, 0x30, 0x40, 0x30, 0x30 };
    uint8_t before[64], after[64];
    for (size_t i = 0; i < sizeof headers; ++i) {
        memset(before, 0xcc, sizeof before);
        memset(before, 0, 8);
        before[0] = headers[i];
        CHECK(rl_orbis_write(profile_data, before, sizeof before));
        CHECK_EQ(call_game_presets(h, users[i], profile_data), UINT32_C(0x80960009));
        CHECK(rl_orbis_read(profile_data, after, sizeof after));
        CHECK(!memcmp(before, after, sizeof before));
    }
    CHECK_EQ(call_game_presets(h, 3, profile_data), UINT64_MAX);
}
