#include "orbis_int.h"
#include "runner.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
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

static void refusal(const rl_orbis_hle *init, uint64_t record, const char *why)
{
    rl_orbis_set_stop_hook(catch_stop);
    const int hit = setjmp(stopped);
    if (!hit)
        (void)init->fn(&(rl_orbis_call){ .a = { record } });
    rl_orbis_set_stop_hook(NULL);
    CHECK(hit);
    CHECK(!strcmp(stop_kind, "orbis-playgo"));
    CHECK(strstr(stop_text, "scePlayGoInitialize") && strstr(stop_text, why));
}

TEST(orbis_playgo_first_initialization_only)
{
    const rl_orbis_hle *init = rl_orbis_hle_find(UINT64_C(0xb6ce8695938a46b1));
    CHECK(init != NULL);
    CHECK_EQ(init->profiles, RL_ORBIS_HLE_PS5);
    CHECK(!strcmp(init->library, "libScePlayGo"));
    CHECK(!strcmp(init->name, "scePlayGoInitialize"));
    CHECK(!rl_orbis_hle_find(UINT64_C(0x3351a66b5a1cac61)));
    CHECK_EQ(rl_orbis_init(NULL), 0);
    enum { RECORD = 0x404000, WORK = 0x800000, SIZE = 0x200000 };
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(RECORD, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(WORK, SIZE - RL_ORBIS_PAGE, rw), 0);
    rl_orbis_call k = { 0 };
    CHECK_EQ((uint32_t)init->fn(&k), UINT32_C(0x80B2000A));
    refusal(init, RECORD + RL_ORBIS_PAGE - 12, "record");
    k.a[0] = RECORD;
    uint64_t input[] = { 0, SIZE }, after[2];
    CHECK(rl_orbis_write(RECORD, input, sizeof input));
    CHECK_EQ((uint32_t)init->fn(&k), UINT32_C(0x80B2000A));
    input[0] = WORK;
    input[1] = SIZE - 1;
    CHECK(rl_orbis_write(RECORD, input, sizeof input));
    CHECK_EQ((uint32_t)init->fn(&k), UINT32_C(0x80B2000B));
    input[1] = SIZE;
    CHECK(rl_orbis_write(RECORD, input, sizeof input));
    refusal(init, RECORD, "workspace");
    CHECK_EQ(rl_orbis_map_fixed(WORK + SIZE - RL_ORBIS_PAGE, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_protect(WORK + RL_ORBIS_PAGE, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    refusal(init, RECORD, "workspace");
    CHECK_EQ(rl_orbis_protect(WORK + RL_ORBIS_PAGE, RL_ORBIS_PAGE, rw), 0);
    CHECK(rl_orbis_write(WORK, input, sizeof input));
    refusal(init, WORK, "workspace");
    input[1] |= UINT64_C(1) << 32;
    CHECK(rl_orbis_write(RECORD, input, sizeof input));
    refusal(init, RECORD, "reserved");
    input[1] = SIZE;
    CHECK(rl_orbis_write(RECORD, input, sizeof input));
    uint64_t guard = UINT64_C(0xaabbccddeeff0099);
    CHECK(rl_orbis_write(WORK, &guard, 8));
    CHECK(rl_orbis_write(WORK + SIZE - 8, &guard, 8));
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "scePlayGoInitialize", 1), 0);
    CHECK_EQ(init->fn(&k), UINT32_C(0x80b2000e));
    CHECK_EQ(init->fn(&k), UINT32_C(0x80b2000e));
    const uint64_t unsupported[] = { 0, SIZE };
    CHECK(rl_orbis_write(RECORD, unsupported, sizeof unsupported));
    CHECK_EQ(init->fn(&k), UINT32_C(0x80b2000a));
    const uint64_t short_work[] = { WORK, SIZE - 1 };
    CHECK(rl_orbis_write(RECORD, short_work, sizeof short_work));
    CHECK_EQ(init->fn(&k), UINT32_C(0x80b2000b));
    CHECK(rl_orbis_write(RECORD, input, sizeof input));
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
    CHECK_EQ(init->fn(&k), 0);
    refusal(init, RECORD, "repeat");
    CHECK(rl_orbis_read(RECORD, after, sizeof after));
    CHECK_EQ(memcmp(after, input, sizeof after), 0);
    CHECK_EQ(rl_orbis_ld64(WORK), guard);
    CHECK_EQ(rl_orbis_ld64(WORK + SIZE - 8), guard);
    rl_orbis_playgo_reset();
    CHECK_EQ(init->fn(&k), 0);
}
