#include "orbis.h"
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

static void check_app_content_stop(const char *api, const char *why)
{
    const rl_orbis_hle *h = NULL;
    for (size_t i = 0; i < rl_orbis_hle_count; i++)
        if (!strcmp(api, rl_orbis_hle_table[i].name))
            h = &rl_orbis_hle_table[i];
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(!strcmp(h->library, "libSceAppContent"));
    rl_orbis_set_stop_hook(catch_stop);
    const int hit = setjmp(stopped);
    if (!hit) {
        rl_orbis_call k = { .a = { UINT64_MAX, UINT64_MAX } };
        (void)h->fn(&k);
    }
    rl_orbis_set_stop_hook(NULL);
    CHECK(hit);
    CHECK(!strcmp(stop_kind, "orbis-app-content"));
    CHECK(strstr(stop_text, api) != NULL);
    CHECK(strstr(stop_text, why) != NULL);
}

TEST(orbis_app_content_stops_before_unverified_initialization)
{
    check_app_content_stop("sceAppContentInitialize", "initialization record");
}

TEST(orbis_app_content_stops_before_unverified_metadata_selector)
{
    check_app_content_stop("sceAppContentAppParamGetInt", "metadata selector");
}
