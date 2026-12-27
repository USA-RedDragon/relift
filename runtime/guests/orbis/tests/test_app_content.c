#include "orbis_int.h"
#include "runner.h"

#include <setjmp.h>
#include <stdio.h>
#include <string.h>

static jmp_buf stopped;
static char stop_kind[48];
static char stop_text[192];

static void catch_stop(const char *kind, const char *text)
{
    snprintf(stop_kind, sizeof stop_kind, "%s", kind);
    snprintf(stop_text, sizeof stop_text, "%s", text);
    longjmp(stopped, 1);
}

static const rl_orbis_hle *find_app_content(const char *api)
{
    for (size_t i = 0; i < rl_orbis_hle_count; i++)
        if (!strcmp(api, rl_orbis_hle_table[i].name))
            return &rl_orbis_hle_table[i];
    return NULL;
}

static void check_app_content_stop(const rl_orbis_hle *h, rl_orbis_call call, const char *why)
{
    rl_orbis_set_stop_hook(catch_stop);
    const int hit = setjmp(stopped);
    if (!hit)
        (void)h->fn(&call);
    rl_orbis_set_stop_hook(NULL);
    CHECK(hit);
    CHECK(!strcmp(stop_kind, "orbis-app-content"));
    CHECK(strstr(stop_text, h->name) != NULL);
    CHECK(strstr(stop_text, why) != NULL);
}

static uint64_t call_app_content(const rl_orbis_hle *h, rl_orbis_call call)
{
    volatile uint64_t rc = UINT64_MAX;
    rl_orbis_set_stop_hook(catch_stop);
    if (!setjmp(stopped))
        rc = h->fn(&call);
    rl_orbis_set_stop_hook(NULL);
    return rc;
}

TEST(orbis_app_content_initializes_with_one_boot_attribute_write)
{
    const rl_orbis_hle *h = find_app_content("sceAppContentInitialize");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(h->library && !strcmp(h->library, "libSceAppContent"));
    const uint64_t data = UINT64_C(0x404000);
    const uint64_t init = data + 16, boot = data + 80;
    uint8_t before[144], after[144];
    memset(before, 0xa5, sizeof before);
    memset(before + (init - data), 0, 32);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(data, 2 * RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_write(data, before, sizeof before));

    check_app_content_stop(h, (rl_orbis_call){ .a = { UINT64_MAX, boot } }, "initialization record");
    check_app_content_stop(h, (rl_orbis_call){ .a = { data, boot } }, "initialization record");
    check_app_content_stop(h, (rl_orbis_call){ .a = { init, init + 8 } }, "initialization record");
    const uint64_t edge = data + RL_ORBIS_PAGE - 8;
    const uint64_t sentinel = UINT64_C(0xa5a5a5a5a5a5a5a5);
    CHECK(rl_orbis_write(edge, &sentinel, sizeof sentinel));
    CHECK_EQ(rl_orbis_protect(data + RL_ORBIS_PAGE, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    check_app_content_stop(h, (rl_orbis_call){ .a = { init, edge } }, "initialization record");
    CHECK_EQ(rl_orbis_ld64(edge), sentinel);
    CHECK(rl_orbis_read(data, after, sizeof after));
    CHECK(!memcmp(before, after, sizeof before));

    rl_orbis_call call = { .a = { init, boot, UINT64_MAX, 17, 19, 23 } };
    CHECK_EQ(call_app_content(h, call), 0);
    memset(before + (boot - data) + 4, 0, 4);
    CHECK(rl_orbis_read(data, after, sizeof after));
    CHECK(!memcmp(before, after, sizeof before));
    memset(before + (boot - data) + 4, 0xa5, 4);
    CHECK(rl_orbis_write(data, before, sizeof before));
    check_app_content_stop(h, call, "already initialized");
    CHECK(rl_orbis_read(data, after, sizeof after));
    CHECK(!memcmp(before, after, sizeof before));
    rl_orbis_app_content_reset();
    CHECK_EQ(call_app_content(h, call), 0);
    memset(before + (boot - data) + 4, 0, 4);
    CHECK(rl_orbis_read(data, after, sizeof after));
    CHECK(!memcmp(before, after, sizeof before));
    rl_orbis_app_content_reset();
}

TEST(orbis_app_content_stops_before_unverified_metadata_selector)
{
    const rl_orbis_hle *h = find_app_content("sceAppContentAppParamGetInt");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(h->library && !strcmp(h->library, "libSceAppContent"));
    check_app_content_stop(h, (rl_orbis_call){ .a = { UINT64_MAX, UINT64_MAX } }, "metadata selector");
}
