#include "orbis.h"
#include "runner.h"

#include <setjmp.h>
#include <stdio.h>
#include <string.h>

static jmp_buf stopped;
static char stop_kind[48];
static char stop_text[144];

enum { RTC_TEST_DATA = 0x404000 };

static void catch_stop(const char *kind, const char *text)
{
    snprintf(stop_kind, sizeof stop_kind, "%s", kind);
    snprintf(stop_text, sizeof stop_text, "%s", text);
    longjmp(stopped, 1);
}

static void check_rtc_stop(const char *api, uint64_t arg)
{
    const rl_orbis_hle *h = NULL;
    for (size_t i = 0; i < rl_orbis_hle_count; i++)
        if (!strcmp(api, rl_orbis_hle_table[i].name))
            h = &rl_orbis_hle_table[i];
    CHECK(h != NULL);
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(RTC_TEST_DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t poison = UINT64_C(0xcccccccccccccccc);
    CHECK(rl_orbis_write(RTC_TEST_DATA, &poison, sizeof poison));
    rl_orbis_set_stop_hook(catch_stop);
    const int hit = setjmp(stopped);
    if (!hit) {
        rl_orbis_call k = { .a = { RTC_TEST_DATA, arg } };
        (void)h->fn(&k);
    }
    rl_orbis_set_stop_hook(NULL);
    CHECK(hit);
    CHECK(!strcmp(stop_kind, "orbis-rtc"));
    CHECK(strstr(stop_text, api) != NULL);
    CHECK_EQ(rl_orbis_ld64(RTC_TEST_DATA), poison);
}

TEST(orbis_rtc_stops_for_unverified_current_tick)
{
    check_rtc_stop("sceRtcGetCurrentTick", 0);
}

TEST(orbis_rtc_stops_for_unverified_nonnegative_set_time_t)
{
    check_rtc_stop("sceRtcSetTime_t", UINT64_C(4294967296));
}
