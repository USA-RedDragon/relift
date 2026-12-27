#include "orbis.h"
#include "runner.h"

#include <setjmp.h>
#include <string.h>

static const uint64_t data = UINT64_C(0x404000);
static const uint64_t guard = UINT64_C(0xcccccccccccccccc);
static jmp_buf stopped;
static bool named;

static void catch_stop(const char *kind, const char *text)
{
    named = !strcmp(kind, "orbis-json2") && strstr(text, "_ZN3sce4Json11InitializerC1Ev") != NULL;
    longjmp(stopped, 1);
}

static void check_constructor_stop(const rl_orbis_hle *h, uint64_t object)
{
    named = false;
    rl_orbis_set_stop_hook(catch_stop);
    if (!setjmp(stopped)) {
        rl_orbis_call k = { .a = { object } };
        (void)h->fn(&k);
    }
    rl_orbis_set_stop_hook(NULL);
    CHECK(named);
}

TEST(orbis_json2_initializer_constructor_changes_only_the_measured_byte)
{
    const rl_orbis_hle *h = rl_orbis_hle_find(UINT64_C(0x70ae9b6077ff4391));
    CHECK(h != NULL);
    CHECK(!strcmp(h->name, "_ZN3sce4Json11InitializerC1Ev"));
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(h->library && !strcmp(h->library, "libSceJson2"));
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_write(data, &guard, sizeof guard));
    check_constructor_stop(h, 0);
    CHECK_EQ(rl_orbis_protect(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    check_constructor_stop(h, data);
    CHECK_EQ(rl_orbis_ld64(data), guard);
    CHECK_EQ(rl_orbis_protect(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_orbis_call k = { .a = { data, UINT64_MAX, 2, 3, 4, 5 } };
    (void)h->fn(&k);
    CHECK_EQ(rl_orbis_ld64(data), UINT64_C(0xcccccccccccccc00));
}
