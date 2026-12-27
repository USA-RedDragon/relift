#include "orbis.h"
#include "runner.h"

#include <setjmp.h>
#include <string.h>

static const uint64_t data = UINT64_C(0x404000);
static const uint64_t sentinel = UINT64_C(0xa5a5a5a5cccccccc);
static jmp_buf stopped;
static const char *expected;
static bool named;

static const rl_orbis_hle *service_find(const char *name)
{
    for (size_t i = 0; i < rl_orbis_hle_count; ++i)
        if (!strcmp(name, rl_orbis_hle_table[i].name))
            return &rl_orbis_hle_table[i];
    return NULL;
}

static void catch_stop(const char *kind, const char *text)
{
    named = (!strcmp(kind, "orbis-np") || !strcmp(kind, "orbis-rtc")) && strstr(text, expected) != NULL;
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
}

static void prepare(void)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_write(data, &sentinel, sizeof sentinel));
}

TEST(orbis_np_rtc_refusals_account_country_never_invents_an_account)
{
    const rl_orbis_hle *h = service_find("sceNpGetAccountCountryA");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(h->library && !strcmp(h->library, "libSceNpManager"));
    rl_orbis_call k = { 0 };
    CHECK_EQ(h->fn(&k), UINT32_C(0x80550003));
    prepare();
    check_stop(h, (rl_orbis_call){ .a = { data } });
    CHECK_EQ(rl_orbis_ld64(data), sentinel);
}

TEST(orbis_np_rtc_refusals_game_intent_requires_a_local_lifecycle)
{
    const rl_orbis_hle *h = service_find("sceNpGameIntentInitialize");
    CHECK(h != NULL);
    CHECK(h->library && !strcmp(h->library, "libSceNpGameIntent"));
    check_stop(h, (rl_orbis_call){ 0 });
}

TEST(orbis_np_rtc_refusals_check_callback_does_not_claim_to_dispatch)
{
    const rl_orbis_hle *h = service_find("sceNpCheckCallback");
    CHECK(h != NULL);
    CHECK(h->library && !strcmp(h->library, "libSceNpManager"));
    check_stop(h, (rl_orbis_call){ 0 });
}

TEST(orbis_np_rtc_refusals_network_time_does_not_substitute_the_host_clock)
{
    const rl_orbis_hle *h = service_find("sceRtcGetCurrentNetworkTick");
    CHECK(h != NULL);
    CHECK(h->library && !strcmp(h->library, "libSceRtc"));
    prepare();
    check_stop(h, (rl_orbis_call){ .a = { data } });
    CHECK_EQ(rl_orbis_ld64(data), sentinel);
}
