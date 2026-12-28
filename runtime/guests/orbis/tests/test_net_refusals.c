#include "orbis.h"
#include "runner.h"

#include <setjmp.h>
#include <string.h>

static const uint64_t data = UINT64_C(0x404000);
static const uint64_t sentinel = UINT64_C(0xa5a5a5a5cccccccc);
static jmp_buf stopped;
static const char *expected;
static bool named;

static const rl_orbis_hle *net_find(const char *name)
{
    for (size_t i = 0; i < rl_orbis_hle_count; ++i)
        if (!strcmp(name, rl_orbis_hle_table[i].name))
            return &rl_orbis_hle_table[i];
    return NULL;
}

static void catch_stop(const char *kind, const char *text)
{
    named = (!strcmp(kind, "orbis-net") || !strcmp(kind, "orbis-netctl")) && strstr(text, expected) != NULL;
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

TEST(orbis_offline_netctl_refuses_all_connection_details_without_writes)
{
    const rl_orbis_hle *h = net_find("sceNetCtlGetInfo");
    CHECK(h && h->profiles == RL_ORBIS_HLE_PS5 && h->library && !strcmp(h->library, "libSceNetCtl"));
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    uint8_t before[256], after[256];
    memset(before, 0xa5, sizeof before);
    CHECK(rl_orbis_write(data, before, sizeof before));
    for (unsigned code = 1; code <= 21; ++code) {
        rl_orbis_call k = { .a = { code, data } };
        CHECK_EQ(h->fn(&k), UINT32_C(0x80412108));
        k.a[1] = 0;
        CHECK_EQ(h->fn(&k), UINT32_C(0x80412107));
    }
    check_stop(h, (rl_orbis_call){ .a = { 0, data } });
    check_stop(h, (rl_orbis_call){ .a = { 22, data } });
    check_stop(h, (rl_orbis_call){ .a = { UINT32_MAX, data } });
    CHECK(rl_orbis_read(data, after, sizeof after));
    CHECK(!memcmp(before, after, sizeof before));
}

TEST(orbis_net_refusals_result_matches_only_native_offline_errors)
{
    const rl_orbis_hle *h = net_find("sceNetCtlGetResult");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(h->library && !strcmp(h->library, "libSceNetCtl"));
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_write(data, &sentinel, sizeof sentinel));
    rl_orbis_call k = { .a = { 1, 0 } };
    CHECK_EQ(h->fn(&k), UINT32_C(0x80412107));
    k = (rl_orbis_call){ .a = { 2, data } };
    CHECK_EQ(h->fn(&k), UINT32_C(0x8041210f));
    k.a[0] = 3;
    CHECK_EQ(h->fn(&k), UINT32_C(0x8041210f));
    check_stop(h, (rl_orbis_call){ .a = { 1, data } });
    check_stop(h, (rl_orbis_call){ .a = { 4, data } });
    check_stop(h, (rl_orbis_call){ .a = { 2, 0 } });
    CHECK_EQ(rl_orbis_ld64(data), sentinel);
}

TEST(orbis_net_refusals_do_not_invent_pool_handles)
{
    const rl_orbis_hle *h = net_find("sceNetPoolCreate");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(h->library && !strcmp(h->library, "libSceNet"));
    CHECK_EQ(rl_orbis_init(NULL), 0);
    check_stop(h, (rl_orbis_call){ .a = { data, 0x4000, 0 } });
    check_stop(h, (rl_orbis_call){ .a = { data, 0x4000, 1 } });
}

TEST(orbis_net_refusals_do_not_simulate_a_connected_receive)
{
    const rl_orbis_hle *h = net_find("sceNetRecv");
    CHECK(h != NULL);
    check_stop(h, (rl_orbis_call){ .a = { 1, data, 4, 0 } });
}

TEST(orbis_net_refusals_do_not_simulate_a_connected_send)
{
    const rl_orbis_hle *h = net_find("sceNetSend");
    CHECK(h != NULL);
    check_stop(h, (rl_orbis_call){ .a = { 1, data, 4, 0 } });
}
