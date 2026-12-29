#include "orbis.h"
#include "runner.h"

#include <setjmp.h>
#include <string.h>
#include <time.h>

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

TEST(orbis_game_intent_accepts_the_measured_local_init_once)
{
    const rl_orbis_hle *h = service_find("sceNpGameIntentInitialize");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(h->library && !strcmp(h->library, "libSceNpGameIntent"));
    prepare();
    uint64_t record[6] = { 0x28, 0, 0, 0, 0, sentinel };
    CHECK(rl_orbis_write(data, record, sizeof record));
    CHECK_EQ(h->fn(&(rl_orbis_call){ 0 }), UINT32_C(0x80553804));
    CHECK(rl_orbis_write(data + 32, &sentinel, sizeof sentinel));
    check_stop(h, (rl_orbis_call){ .a = { data } });
    CHECK(rl_orbis_write(data, record, sizeof record));
    volatile uint64_t rc = UINT64_MAX;
    expected = h->name;
    rl_orbis_set_stop_hook(catch_stop);
    if (!setjmp(stopped)) {
        rl_orbis_call k = { .a = { data, UINT64_MAX, 7, 11, 13, 17 } };
        rc = h->fn(&k);
    }
    rl_orbis_set_stop_hook(NULL);
    CHECK_EQ(rc, 0);
    check_stop(h, (rl_orbis_call){ .a = { data } });
    uint64_t after[6];
    CHECK(rl_orbis_read(data, after, sizeof after));
    CHECK(!memcmp(record, after, sizeof record));
}

TEST(orbis_np_local_state_writes_only_one_i32_and_refuses_unknown_inputs)
{
    const rl_orbis_hle *h = service_find("sceNpGetState");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(h->library && !strcmp(h->library, "libSceNpManager"));
    prepare();
    check_stop(h, (rl_orbis_call){ .a = { 2, data } });
    check_stop(h, (rl_orbis_call){ .a = { 1, 0 } });
    CHECK_EQ(rl_orbis_ld64(data), sentinel);
    CHECK_EQ(rl_orbis_protect(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    check_stop(h, (rl_orbis_call){ .a = { 1, data } });
    CHECK_EQ(rl_orbis_protect(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_orbis_call k = { .a = { UINT64_C(0xabcdef0000000001), data } };
    CHECK_EQ(h->fn(&k), 0);
    CHECK_EQ(rl_orbis_ld64(data), (sentinel & UINT64_C(0xffffffff00000000)) | 1);
}

TEST(orbis_np_check_callback_accepts_an_empty_queue)
{
    const rl_orbis_hle *h = service_find("sceNpCheckCallback");
    CHECK(h != NULL);
    CHECK(h->library && !strcmp(h->library, "libSceNpManager"));
    CHECK_EQ(h->fn(&(rl_orbis_call){ 0 }), 0);
}

static uint64_t wall_tick(struct timespec time)
{
    return UINT64_C(62135596800000000) + (uint64_t)time.tv_sec * UINT64_C(1000000) + (uint64_t)time.tv_nsec / 1000;
}

TEST(orbis_rtc_network_tick_writes_one_synchronized_utc_tick)
{
    const rl_orbis_hle *h = service_find("sceRtcGetCurrentNetworkTick");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(h->library && !strcmp(h->library, "libSceRtc"));
    prepare();
    CHECK(rl_orbis_write(data + 16, &sentinel, sizeof sentinel));
    CHECK(rl_orbis_write(data + 8, &sentinel, sizeof sentinel));
    struct timespec before, after;
    CHECK_EQ(timespec_get(&before, TIME_UTC), TIME_UTC);
    expected = h->name;
    named = false;
    volatile uint64_t rc = UINT64_MAX;
    rl_orbis_set_stop_hook(catch_stop);
    if (!setjmp(stopped)) {
        rl_orbis_call k = { .a = { data + 8, UINT64_MAX, 17, 23, 29, 31 } };
        rc = h->fn(&k);
    }
    rl_orbis_set_stop_hook(NULL);
    CHECK_EQ(rc, 0);
    CHECK_EQ(timespec_get(&after, TIME_UTC), TIME_UTC);
    const uint64_t tick = rl_orbis_ld64(data + 8);
    const uint64_t tolerance_usec = 250000;
    CHECK(tick + tolerance_usec >= wall_tick(before));
    CHECK(tick <= wall_tick(after) + tolerance_usec);
    CHECK_EQ(rl_orbis_ld64(data), sentinel);
    CHECK_EQ(rl_orbis_ld64(data + 16), sentinel);
}

TEST(orbis_rtc_network_tick_stops_for_unverified_output_errors)
{
    const rl_orbis_hle *h = service_find("sceRtcGetCurrentNetworkTick");
    CHECK(h != NULL);
    prepare();
    CHECK_EQ(rl_orbis_protect(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    check_stop(h, (rl_orbis_call){ 0 });
    check_stop(h, (rl_orbis_call){ .a = { data } });
    CHECK_EQ(rl_orbis_ld64(data), sentinel);
}
