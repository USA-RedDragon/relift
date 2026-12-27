#include "orbis.h"
#include "runner.h"

#include <setjmp.h>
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
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_write(data, &guard, sizeof guard));
}

TEST(orbis_system_refusals_preserve_param_output)
{
    const rl_orbis_hle *h = sys_find("sceSystemServiceParamGetInt");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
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
    check_stop(h, (rl_orbis_call){ .a = { 1, data } });
    check_stop(h, (rl_orbis_call){ .a = { 1002, data } });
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

TEST(orbis_system_refusals_never_invent_notice_policy)
{
    const rl_orbis_hle *h = sys_find("sceSystemServiceGetNoticeScreenSkipFlag");
    CHECK(h != NULL);
    prepare();
    check_stop(h, (rl_orbis_call){ .a = { data } });
}
