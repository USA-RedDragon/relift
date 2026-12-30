#include "orbis.h"
#include "runner.h"

#include <setjmp.h>
#include <stdio.h>
#include <string.h>

static const uint64_t data = UINT64_C(0x404000);
static const uint64_t marker = UINT64_C(0xa5a5a5a5a5a5a5a5);
static jmp_buf stopped;
static char stop_kind[48], stop_text[160];

static const rl_orbis_hle *uds_find(const char *name)
{
    for (size_t i = 0; i < rl_orbis_hle_count; ++i)
        if (!strcmp(name, rl_orbis_hle_table[i].name))
            return &rl_orbis_hle_table[i];
    return NULL;
}

static void catch_stop(const char *kind, const char *text)
{
    snprintf(stop_kind, sizeof stop_kind, "%s", kind);
    snprintf(stop_text, sizeof stop_text, "%s", text);
    longjmp(stopped, 1);
}

static void check_uds_stop(const char *name, uint64_t first, uint64_t second)
{
    const rl_orbis_hle *h = uds_find(name);
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(!strcmp(h->library, "libSceNpUniversalDataSystem"));
    rl_orbis_set_stop_hook(catch_stop);
    const int hit = setjmp(stopped);
    if (!hit) {
        rl_orbis_call k = { .a = { first, second } };
        (void)h->fn(&k);
    }
    rl_orbis_set_stop_hook(NULL);
    CHECK(hit);
    CHECK(!strcmp(stop_kind, "orbis-np-uds"));
    CHECK(strstr(stop_text, name) != NULL);
}

TEST(orbis_uds_rejects_the_native_all_zero_case)
{
    const rl_orbis_hle *init = uds_find("sceNpUniversalDataSystemInitialize");
    CHECK(init != NULL);
    rl_orbis_call k = { 0 };
    CHECK_EQ(init->fn(&k), UINT32_C(0x80553118));
}

TEST(orbis_uds_stops_before_accepting_an_unverified_pool)
{
    check_uds_stop("sceNpUniversalDataSystemInitialize", data, 0);
}

static void check_no_output(const char *name, uint64_t second)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_write(data, &marker, sizeof marker));
    check_uds_stop(name, data, second);
    CHECK_EQ(rl_orbis_ld64(data), marker);
}

TEST(orbis_uds_does_not_invent_a_context_without_a_pool)
{
    check_no_output("sceNpUniversalDataSystemCreateContext", 1);
}

TEST(orbis_uds_does_not_invent_a_handle_without_a_pool)
{
    check_no_output("sceNpUniversalDataSystemCreateHandle", 0);
}

static uint64_t uds_invoke(const char *name, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    const rl_orbis_hle *h = uds_find(name);
    rl_orbis_call k = { .a = {a, b, c, d} };
    return h ? h->fn(&k) : UINT64_MAX;
}

TEST(orbis_uds_retires_only_live_handles_and_reports_repeat_destruction)
{
    const char *destroy = "sceNpUniversalDataSystemDestroyHandle";
    const char *reg = "sceNpUniversalDataSystemRegisterContext";
    const char *term = "sceNpUniversalDataSystemTerminate";
    const rl_orbis_hle *binding = uds_find(destroy);
    CHECK(binding != NULL);
    CHECK_EQ(binding->nid, UINT64_C(0x0142076fb8d45f72));
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t param = data + 64;
    rl_st64(rl_orbis_mem(), param, 16);
    rl_st64(rl_orbis_mem(), param + 8, 0x40000);
    check_uds_stop(destroy, 0x20001, 0);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemInitialize", param, 0, 0, 0), 0);
    CHECK(rl_orbis_write(data, &marker, sizeof marker));
    uint32_t handles[65];
    for (unsigned i = 0; i < 65; ++i) {
        CHECK_EQ(uds_invoke("sceNpUniversalDataSystemCreateHandle", data, 0, 0, 0), 0);
        handles[i] = (uint32_t)rl_orbis_ld64(data);
    }
    check_uds_stop(destroy, 0, 0);
    check_uds_stop(destroy, 0x40001, 0);
    check_uds_stop(destroy, UINT64_C(0x100000000) | handles[0], 0);
    check_uds_stop(destroy, handles[64] + 1, 0);
    CHECK_EQ(uds_invoke(destroy, handles[64], 0, 0, 0), 0);
    CHECK_EQ(uds_invoke(destroy, handles[64], 0, 0, 0), UINT32_C(0x80553106));
    check_uds_stop(reg, 0, handles[64]);
    CHECK_EQ(uds_invoke(reg, 0, handles[0], 0, 0), UINT32_C(0x80553104));
    for (unsigned i = 0; i < 64; ++i) {
        check_uds_stop(term, 0, 0);
        CHECK_EQ(uds_invoke(destroy, handles[i], 0, 0, 0), 0);
    }
    CHECK_EQ(rl_orbis_ld64(data), (marker & UINT64_C(0xffffffff00000000)) | handles[64]);
    CHECK_EQ(uds_invoke(term, 0, 0, 0, 0), 0);
    check_uds_stop(destroy, handles[0], 0);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemInitialize", param, 0, 0, 0), 0);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemCreateHandle", data, 0, 0, 0), 0);
    uint32_t fresh = (uint32_t)rl_orbis_ld64(data);
    CHECK(fresh != handles[0]);
    check_uds_stop(destroy, handles[0], 0);
    CHECK_EQ(uds_invoke(destroy, fresh, 0, 0, 0), 0);
    CHECK_EQ(uds_invoke(term, 0, 0, 0, 0), 0);
}

TEST(orbis_uds_releases_only_owned_objects_before_terminating)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t param = data + 64;
    rl_st64(rl_orbis_mem(), param, 16);
    rl_st64(rl_orbis_mem(), param + 8, 0x40000);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemInitialize", param, 0, 0, 0), 0);
    CHECK_EQ(uds_invoke("sceUserServiceInitialize", 0, 0, 0, 0), 0);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemCreateContext", data, 1, 0, 0), 0);
    uint32_t id = (uint32_t)rl_orbis_ld64(data);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemCreateContext", data, 1, 0, 0), 0);
    uint32_t next = (uint32_t)rl_orbis_ld64(data);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemDestroyContext", id, 0, 0, 0), 0);
    check_uds_stop("sceNpUniversalDataSystemDestroyContext", id, 0);
    check_uds_stop("sceNpUniversalDataSystemDestroyContext", next + 1, 0);
    check_uds_stop("sceNpUniversalDataSystemTerminate", 0, 0);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemDestroyContext", next, 0, 0, 0), 0);
    CHECK(rl_orbis_write(data + 32, "activityTerminate", sizeof "activityTerminate"));
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemCreateEvent", data + 32, 0, data + 8, 0), 0);
    uint64_t event = rl_orbis_ld64(data + 8), word;
    CHECK(event && rl_orbis_read(event, &word, sizeof word));
    check_uds_stop("sceNpUniversalDataSystemDestroyEvent", data, 0);
    check_uds_stop("sceNpUniversalDataSystemTerminate", 0, 0);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemDestroyEvent", event, 0, 0, 0), 0);
    CHECK(!rl_orbis_read(event, &word, sizeof word));
    check_uds_stop("sceNpUniversalDataSystemDestroyEvent", event, 0);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemTerminate", 0, 0, 0, 0), 0);
    check_uds_stop("sceNpUniversalDataSystemTerminate", 0, 0);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemInitialize", param, 0, 0, 0), 0);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemCreateHandle", data, 0, 0, 0), 0);
    check_uds_stop("sceNpUniversalDataSystemTerminate", 0, 0);
}

TEST(orbis_uds_retains_the_local_pool_across_reinitialization_without_posting)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint64_t param = data + RL_ORBIS_PAGE - 16;
    rl_st64(rl_orbis_mem(), param, 16);
    rl_st64(rl_orbis_mem(), param + 8, 0x40000);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemInitialize", param, 0, 0, 0), 0);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemInitialize", param, 0, 0, 0), UINT32_C(0x80553118));
    CHECK(rl_orbis_write(data, &marker, sizeof marker));
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemCreateContext", data, 1, 0, 0), UINT32_C(0x80960002));
    CHECK_EQ(rl_orbis_ld64(data), marker);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemCreateHandle", data, 0, 0, 0), 0);
    uint32_t handle = (uint32_t)rl_orbis_ld64(data);
    CHECK(handle && rl_orbis_ld64(data) >> 32 == marker >> 32);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemRegisterContext", 0, handle, 0, 0), UINT32_C(0x80553104));
    const char event[] = "activityTerminate";
    CHECK(rl_orbis_write(data + 32, event, sizeof event));
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemCreateEvent", data + 32, 0, data + 8, 0), 0);
    uint64_t object = rl_orbis_ld64(data + 8);
    CHECK(object);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemPostEvent", 0, handle, object, 0), UINT32_C(0x80553104));
    CHECK_EQ(uds_invoke("sceUserServiceInitialize", 0, 0, 0, 0), 0);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemCreateContext", data, 1, 0, 0), 0);
    uint32_t context = (uint32_t)rl_orbis_ld64(data);
    CHECK(context && context != handle && rl_orbis_ld64(data) >> 32 == marker >> 32);
    CHECK_EQ(uds_invoke("sceNpUniversalDataSystemCreateContext", data, 1, 0, 0), 0);
    CHECK((uint32_t)rl_orbis_ld64(data) != context);
    check_uds_stop("sceNpUniversalDataSystemRegisterContext", context, handle);
    CHECK_EQ(rl_orbis_ld64(param + 8), 0x40000);
}
