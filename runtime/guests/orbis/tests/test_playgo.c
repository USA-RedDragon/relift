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
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "scePlayGoInitialize", 1), 0);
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

static void expect_named_stop(const rl_orbis_hle *h, rl_orbis_call *k)
{
    rl_orbis_set_stop_hook(catch_stop);
    const int hit = setjmp(stopped);
    if (!hit)
        (void)h->fn(k);
    rl_orbis_set_stop_hook(NULL);
    CHECK(hit);
    CHECK(!strcmp(stop_kind, "orbis-import-abi"));
    CHECK(strstr(stop_text, h->name));
}

TEST(orbis_playgo_local_initializes_before_open_refuses_unavailable_metadata)
{
    const rl_orbis_hle *term = rl_orbis_hle_find(UINT64_C(0x30f7b411e04633f1));
    const rl_orbis_hle *open_api = rl_orbis_hle_find(UINT64_C(0x3351a66b5a1cac61));
    const rl_orbis_hle *init = rl_orbis_hle_find(UINT64_C(0xb6ce8695938a46b1));
    CHECK(term && open_api && init);
    CHECK(!strcmp(term->name, "scePlayGoTerminate"));
    CHECK(!strcmp(open_api->name, "scePlayGoOpen"));
    CHECK_EQ(term->profiles, RL_ORBIS_HLE_PS5);
    CHECK_EQ(open_api->profiles, RL_ORBIS_HLE_PS5);
    CHECK(!strcmp(term->library, "libScePlayGo"));
    CHECK(!strcmp(open_api->library, "libScePlayGo"));
    CHECK_EQ(rl_orbis_init(NULL), 0);
    rl_orbis_playgo_reset();
    enum { RECORD = 0x404000, WORK = 0x800000, SIZE = 0x200000, OUT = RECORD + 32 };
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(RECORD, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(WORK, SIZE, rw), 0);
    const uint64_t input[] = { WORK, SIZE };
    const uint64_t guard = UINT64_C(0x123456789abcdef0);
    CHECK(rl_orbis_write(RECORD, input, sizeof input));
    CHECK(rl_orbis_write(OUT, &guard, sizeof guard));
    CHECK(rl_orbis_write(WORK, &guard, sizeof guard));
    rl_orbis_call k = { .a = { 0, 1 } };
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "scePlayGoOpenX,scePlayGoTerminateX", 1), 0);
    CHECK_EQ(open_api->fn(&k), UINT32_C(0x80b2000a));
    k.a[0] = OUT;
    CHECK_EQ(open_api->fn(&k), UINT32_C(0x80b20004));
    k.a[1] = 0;
    expect_named_stop(open_api, &k);
    expect_named_stop(term, &k);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "scePlayGoInitialize,scePlayGoOpen,scePlayGoTerminate", 1), 0);
    CHECK_EQ(open_api->fn(&k), UINT32_C(0x80b20005));
    CHECK_EQ(term->fn(&k), UINT32_C(0x80b20005));
    rl_orbis_call setup = { .a = { RECORD } };
    CHECK_EQ(init->fn(&setup), 0);
    refusal(init, RECORD, "repeat");
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
    expect_named_stop(open_api, &k);
    CHECK(strstr(stop_text, "chunk metadata unsupported (mount not inspected)"));
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "scePlayGoOpen", 1), 0);
    CHECK_EQ(open_api->fn(&k), UINT32_C(0x80b2000e));
    k.a[0] = RECORD + RL_ORBIS_PAGE - 2;
    expect_named_stop(open_api, &k);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
    CHECK_EQ(term->fn(&k), 0);
    expect_named_stop(term, &k);
    static const struct { uint64_t nid; const char *name; } operations[] = {
        { UINT64_C(0x51ca352347650e2f), "scePlayGoClose" },
        { UINT64_C(0xef77c5d4c154f210), "scePlayGoGetChunkId" },
        { UINT64_C(0xfd125634c2b77c2f), "scePlayGoGetProgress" },
        { UINT64_C(0x367ef32b09c0e6ad), "scePlayGoGetToDoList" },
        { UINT64_C(0xe0001c4d4f51dd73), "scePlayGoSetInstallSpeed" },
        { UINT64_C(0x8143c688e435b664), "scePlayGoSetToDoList" },
    };
    rl_orbis_call query = { .a = { 1, OUT, 1, OUT } };
    for (size_t i = 0; i < sizeof operations / sizeof operations[0]; ++i) {
        const rl_orbis_hle *h = rl_orbis_hle_find(operations[i].nid);
        CHECK(h && h->profiles == RL_ORBIS_HLE_PS5 && !strcmp(h->library, "libScePlayGo"));
        CHECK(!strcmp(h->name, operations[i].name));
        expect_named_stop(h, &query);
        CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", h->name, 1), 0);
        CHECK_EQ(h->fn(&query), UINT32_C(0x80b20005));
        CHECK_EQ(init->fn(&setup), 0);
        CHECK_EQ(h->fn(&query), UINT32_C(0x80b20009));
        CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
        expect_named_stop(h, &query);
        CHECK_EQ(term->fn(&query), 0);
        CHECK_EQ(rl_orbis_ld64(OUT), guard);
        CHECK_EQ(rl_orbis_ld64(WORK), guard);
    }
}
