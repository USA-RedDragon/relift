#include "orbis_int.h"
#include "relift/settings.h"
#include "runner.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

static const uint64_t data = UINT64_C(0x404000);
static const uint64_t guard = UINT64_C(0xa5a5a5a5a5a5a5a5);
static jmp_buf stopped;
static const char *expected;
static bool named;

static const rl_orbis_hle *sys_find(const char *name)
{
    for (size_t i = 0; i < rl_orbis_hle_count; ++i)
        if (!strcmp(name, rl_orbis_hle_table[i].name))
            return &rl_orbis_hle_table[i];
    return NULL;
}

static void catch_stop(const char *kind, const char *text)
{
    named = !strcmp(kind, "orbis-system-service") && strstr(text, expected) != NULL;
    longjmp(stopped, 1);
}

static void check_stop(const rl_orbis_hle *h, rl_orbis_call k)
{
    expected = h->name;
    named = false;
    rl_orbis_set_stop_hook(catch_stop);
    if (!setjmp(stopped))
        (void)h->fn(&k);
    rl_orbis_set_stop_hook(NULL);
    CHECK(named);
    CHECK_EQ(rl_orbis_ld64(data), guard);
}

static void prepare(void)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    CHECK_EQ(rl_orbis_map_fixed(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_write(data, &guard, sizeof guard));
}

TEST(orbis_system_disables_notice_auto_set_without_guest_io)
{
    const rl_orbis_hle *h = sys_find("sceSystemServiceDisableNoticeScreenSkipFlagAutoSet");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(!strcmp(h->library, "libSceSystemService"));
    prepare();
    rl_orbis_call k = { 0 };
    CHECK_EQ(h->fn(&k), 0);
    k = (rl_orbis_call){ .a = { data, UINT64_MAX, data + 1, 9, data + 2, 1 } };
    CHECK_EQ(h->fn(&k), 0);
    CHECK_EQ(rl_orbis_ld64(data), guard);
}

static uint64_t call_without_stop(const rl_orbis_hle *h, rl_orbis_call k)
{
    volatile uint64_t rc = UINT64_MAX;
    expected = h->name;
    rl_orbis_set_stop_hook(catch_stop);
    if (!setjmp(stopped))
        rc = h->fn(&k);
    rl_orbis_set_stop_hook(NULL);
    return rc;
}

TEST(orbis_system_refusals_preserve_param_output)
{
    const rl_orbis_hle *h = sys_find("sceSystemServiceParamGetInt");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_BOTH);
    CHECK(!strcmp(h->library, "libSceSystemService"));
    prepare();
    rl_orbis_call k = { .a = { 1000, data } };
    CHECK_EQ(h->fn(&k), UINT32_C(0x80a10003));
    k.a[0] = 1001;
    CHECK_EQ(h->fn(&k), UINT32_C(0x80a10003));
    k.a[0] = INT32_MAX;
    CHECK_EQ(h->fn(&k), UINT32_C(0x80a10003));
    k = (rl_orbis_call){ .a = { 1, 0 } };
    CHECK_EQ(h->fn(&k), UINT32_C(0x80a10003));
    CHECK_EQ(rl_orbis_ld64(data), guard);
    check_stop(h, (rl_orbis_call){ .a = { 1002, data } });
}

TEST(orbis_system_policy_uses_settings_and_writes_fixed_scalar_widths)
{
    const rl_orbis_hle *h = sys_find("sceSystemServiceParamGetInt");
    CHECK(h != NULL);
    prepare();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("language", "ja"), RL_SETTING_OK);
    rl_orbis_call k = { .a = { UINT64_C(0xabcdef0100000001), data } };
    CHECK_EQ(call_without_stop(h, k), 0);
    CHECK_EQ(rl_orbis_ld64(data), UINT64_C(0xa5a5a5a500000000));
    CHECK_EQ(rl_settings_set("language", "en-GB"), RL_SETTING_OK);
    CHECK_EQ(call_without_stop(h, k), 0);
    CHECK_EQ(rl_orbis_ld64(data), UINT64_C(0xa5a5a5a500000012));
    static const struct { const char *tag; uint32_t code; } cases[] = {
        { "zh-Hant-TW", 10 }, { "zh-Hant-HK", 10 }, { "zh-Hans-SG", 11 },
        { "es-MX", 20 }, { "es-AR", 20 }, { "es-US", 20 }, { "es-ES", 3 },
        { "no", 15 }, { "nn-NO", 15 }, { "C.UTF-8", 1 }, { "zz-ZZ", 1 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        CHECK_EQ(rl_settings_set("language", cases[i].tag), RL_SETTING_OK);
        CHECK_EQ(call_without_stop(h, k), 0);
        CHECK_EQ(rl_orbis_ld64(data), UINT64_C(0xa5a5a5a500000000) | cases[i].code);
    }
    CHECK_EQ(rl_settings_set("language", ""), RL_SETTING_OK);
    const char *local = getenv("LC_ALL");
    const size_t old_size = local ? strlen(local) + 1 : 0;
    char *old = old_size ? malloc(old_size) : NULL;
    if (old_size) {
        CHECK(old != NULL);
        memcpy(old, local, old_size);
    }
#ifdef _WIN32
    const int set_locale = _putenv_s("LC_ALL", "fr_CA.UTF-8");
#else
    const int set_locale = setenv("LC_ALL", "fr_CA.UTF-8", 1);
#endif
    const uint64_t locale_rc = call_without_stop(h, k);
    const uint64_t locale_result = rl_orbis_ld64(data);
#ifdef _WIN32
    const int restore_locale = _putenv_s("LC_ALL", old ? old : "");
#else
    const int restore_locale = old ? setenv("LC_ALL", old, 1) : unsetenv("LC_ALL");
#endif
    free(old);
    CHECK_EQ(set_locale, 0);
    CHECK_EQ(restore_locale, 0);
    CHECK_EQ(locale_rc, 0);
    CHECK_EQ(locale_result, UINT64_C(0xa5a5a5a500000016));
    for (unsigned i = 2; i <= 3; i++) {
        k.a[0] = i;
        CHECK_EQ(call_without_stop(h, k), 0);
        CHECK_EQ(rl_orbis_ld64(data), UINT64_C(0xa5a5a5a500000001));
    }
    k.a[0] = 5;
    CHECK_EQ(call_without_stop(h, k), 0);
    const uint64_t result = rl_orbis_ld64(data);
    CHECK((uint32_t)result <= 1);
    CHECK_EQ(result >> 32, UINT32_C(0xa5a5a5a5));
}

TEST(orbis_system_safe_area_full_display_preserves_reserved_bytes)
{
    const rl_orbis_hle *h = sys_find("sceSystemServiceGetDisplaySafeAreaInfo");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_BOTH);
    CHECK_EQ(h->nid, UINT64_C(0xd67dfbab506f7396));
    CHECK(!strcmp(h->library, "libSceSystemService"));
    prepare();
    CHECK_EQ(call_without_stop(h, (rl_orbis_call){ 0 }), UINT32_C(0x80a10003));
    uint8_t reserved[128] = { 0 }, after[128];
    for (unsigned i = 0; i < 3; i++) {
        CHECK(rl_orbis_write(data + 12, reserved, sizeof reserved));
        CHECK_EQ(call_without_stop(h, (rl_orbis_call){ .a = { data + 8 } }), 0);
        CHECK_EQ((uint32_t)rl_orbis_ld64(data + 8), UINT32_C(0x3f800000));
        CHECK(rl_orbis_read(data + 12, after, sizeof after));
        CHECK_EQ(memcmp(after, reserved, sizeof after), 0);
        CHECK_EQ(rl_orbis_ld64(data), guard);
        reserved[127] = 0x5a;
    }
    const uint64_t edge = data + RL_ORBIS_PAGE - 4;
    CHECK(rl_orbis_write(edge, &guard, 4));
    check_stop(h, (rl_orbis_call){ .a = { edge } });
    uint32_t sentinel;
    CHECK(rl_orbis_read(edge, &sentinel, 4));
    CHECK_EQ(sentinel, UINT32_C(0xa5a5a5a5));
    CHECK_EQ(rl_orbis_protect(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    check_stop(h, (rl_orbis_call){ .a = { data } });
}

TEST(orbis_system_refusals_never_invent_hdr_luminance)
{
    const rl_orbis_hle *h = sys_find("sceSystemServiceGetHdrToneMapLuminance");
    CHECK(h != NULL);
    prepare();
    rl_orbis_call k = { 0 };
    CHECK_EQ(h->fn(&k), UINT32_C(0x80a10003));
    check_stop(h, (rl_orbis_call){ .a = { data } });
}

TEST(orbis_system_policy_notice_flag_preserves_the_adjacent_bytes)
{
    const rl_orbis_hle *h = sys_find("sceSystemServiceGetNoticeScreenSkipFlag");
    CHECK(h != NULL);
    prepare();
    check_stop(h, (rl_orbis_call){ 0 });
    CHECK_EQ(call_without_stop(h, (rl_orbis_call){ .a = { data } }), 0);
    CHECK_EQ(rl_orbis_ld64(data), UINT64_C(0xa5a5a5a5a5a5a500));
}

TEST(orbis_system_power_tick_keeps_an_awake_console_unchanged)
{
    const rl_orbis_hle *h = sys_find("sceSystemServicePowerTick");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK_EQ(h->nid, UINT64_C(0x5db6c90b713e2f93));
    CHECK(!strcmp(h->library, "libSceSystemService"));
    prepare();
    uint8_t before[RL_ORBIS_PAGE], after[RL_ORBIS_PAGE];
    memset(before, 0xa5, sizeof before);
    CHECK(rl_orbis_write(data, before, sizeof before));
    CHECK_EQ(call_without_stop(h, (rl_orbis_call){ 0 }), 0);
    const rl_orbis_call k = { .a = { data, data + 8, data + 16, data + 24, data + 32, data + 40 } };
    CHECK_EQ(call_without_stop(h, k), 0);
    CHECK(rl_orbis_read(data, after, sizeof after));
    CHECK_EQ(memcmp(before, after, sizeof after), 0);
}

TEST(orbis_system_startup_hides_splash_without_guest_io)
{
    const rl_orbis_hle *h = sys_find("sceSystemServiceHideSplashScreen");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(!strcmp(h->library, "libSceSystemService"));
    prepare();
    CHECK_EQ(call_without_stop(h, (rl_orbis_call){ 0 }), 0);
    CHECK_EQ(call_without_stop(h, (rl_orbis_call){ .a = { data, UINT64_MAX } }), 0);
    CHECK_EQ(rl_orbis_ld64(data), guard);
}

static void check_notice_flag(const rl_orbis_hle *get, uint64_t value)
{
    CHECK(rl_orbis_write(data, &guard, sizeof guard));
    CHECK_EQ(call_without_stop(get, (rl_orbis_call){ .a = { data } }), 0);
    CHECK_EQ(rl_orbis_ld64(data), UINT64_C(0xa5a5a5a5a5a5a500) | value);
}

TEST(orbis_system_startup_notice_flag_follows_measured_setter_trials)
{
    const rl_orbis_hle *get = sys_find("sceSystemServiceGetNoticeScreenSkipFlag");
    const rl_orbis_hle *set = sys_find("sceSystemServiceSetNoticeScreenSkipFlag");
    const rl_orbis_hle *disable = sys_find("sceSystemServiceDisableNoticeScreenSkipFlagAutoSet");
    CHECK(get && set && disable);
    CHECK_EQ(set->profiles, RL_ORBIS_HLE_PS5);
    CHECK(!strcmp(set->library, "libSceSystemService"));
    prepare();
    check_notice_flag(get, 0);
    CHECK_EQ(call_without_stop(disable, (rl_orbis_call){ 0 }), 0);
    check_notice_flag(get, 0);
    CHECK(rl_orbis_write(data, &guard, sizeof guard));
    check_stop(set, (rl_orbis_call){ .a = { 2, data } });
    check_notice_flag(get, 0);
    CHECK_EQ(call_without_stop(set, (rl_orbis_call){ .a = { 0, data } }), 0);
    check_notice_flag(get, 1);
    rl_orbis_system_service_reset();
    check_notice_flag(get, 0);
    CHECK_EQ(call_without_stop(set, (rl_orbis_call){ .a = { UINT64_C(0xbeef00000001), data } }), 0);
    check_notice_flag(get, 1);
    rl_orbis_system_service_reset();
    check_notice_flag(get, 0);
}
