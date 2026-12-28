#include "orbis_int.h"
#include "runner.h"

#include <setjmp.h>
#include <string.h>

static const uint64_t record = UINT64_C(0x404000);
static const uint64_t callback = UINT64_C(0x408000);
static jmp_buf stopped;
static const char *expected;
static bool named;

static const rl_orbis_hle *ime_find(const char *name)
{
    for (size_t i = 0; i < rl_orbis_hle_count; ++i)
        if (!strcmp(name, rl_orbis_hle_table[i].name))
            return &rl_orbis_hle_table[i];
    return NULL;
}

static void prepare(void)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(record, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(rl_orbis_map_fixed(callback, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_EXEC), 0);
}

static void catch_stop(const char *kind, const char *text)
{
    named = !strcmp(kind, "orbis-ime") && strstr(text, expected) != NULL;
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

TEST(orbis_ime_keyboard_accepts_records_with_unrelated_trailing_bytes)
{
    prepare();
    const rl_orbis_hle *open = ime_find("sceImeKeyboardOpen");
    CHECK(open);
    uint64_t words[8] = {3, 0, callback, 0, 1, 2, 3, 4};
    CHECK(rl_orbis_write(record, words, sizeof words));
    rl_orbis_call call = { .a = {1, record} };
    CHECK_EQ(open->fn(&call), 0);
}

TEST(orbis_ime_keyboard_accepts_exactly_one_record_at_the_end_of_a_mapping)
{
    prepare();
    const rl_orbis_hle *open = ime_find("sceImeKeyboardOpen");
    CHECK(open);
    uint64_t words[4] = {3, 0, callback, 0};
    const uint64_t last = UINT64_C(0x420000);
    CHECK_EQ(rl_orbis_map_fixed(last, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    uint64_t end = last + RL_ORBIS_PAGE;
    CHECK(!rl_orbis_guest_accessible(end, 1, RL_VM_R));
    CHECK(rl_orbis_write(end - sizeof words, words, sizeof words));
    rl_orbis_call call = { .a = {1, end - sizeof words} };
    CHECK_EQ(open->fn(&call), 0);
}

TEST(orbis_ime_local_keyboard_accepts_the_measured_no_event_sequence)
{
    const rl_orbis_hle *open = ime_find("sceImeKeyboardOpen");
    const rl_orbis_hle *update = ime_find("sceImeUpdate");
    const rl_orbis_hle *close = ime_find("sceImeKeyboardClose");
    CHECK(open && update && close);
    prepare();
    uint64_t before[8] = { 3, 0, callback }, after[8];
    CHECK(rl_orbis_write(record, before, sizeof before));
    rl_orbis_call session = { .a = { 1, record } }, poll = { .a = { callback } };
    CHECK_EQ(open->fn(&session), 0);
    CHECK(rl_orbis_read(record, after, sizeof after));
    CHECK(!memcmp(before, after, sizeof before));
    CHECK_EQ(update->fn(&poll), 0);
    CHECK_EQ(open->fn(&session), UINT32_C(0x80bc0001));
    CHECK_EQ(close->fn(&session), 0);
    CHECK_EQ(update->fn(&poll), UINT32_C(0x80bc0002));
    check_stop(close, session);
}

TEST(orbis_ime_refusals_open_leaves_native_invalid_user_record_unchanged)
{
    const rl_orbis_hle *h = ime_find("sceImeKeyboardOpen");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(h->library && !strcmp(h->library, "libSceIme"));
    prepare();
    uint64_t before[8] = { 3, 0, callback }, after[8];
    CHECK(rl_orbis_write(record, before, sizeof before));
    rl_orbis_call k = { .a = { UINT32_MAX, record } };
    CHECK_EQ(h->fn(&k), UINT32_C(0x80bc0010));
    check_stop(h, (rl_orbis_call){ .a = { 2, record } });
    check_stop(h, (rl_orbis_call){ .a = { UINT32_MAX, 0 } });
    CHECK(rl_orbis_read(record, after, sizeof after));
    CHECK(!memcmp(before, after, sizeof before));
    before[3] = 1;
    CHECK(rl_orbis_write(record, before, sizeof before));
    check_stop(h, k);
}

TEST(orbis_ime_refusals_close_matches_the_measured_unopened_user)
{
    const rl_orbis_hle *h = ime_find("sceImeKeyboardClose");
    CHECK(h != NULL);
    rl_orbis_call k = { .a = { UINT32_MAX } };
    CHECK_EQ(h->fn(&k), UINT32_C(0x80bc0002));
    check_stop(h, (rl_orbis_call){ .a = { 1 } });
}

TEST(orbis_ime_refusals_update_requires_a_mapped_callback)
{
    const rl_orbis_hle *h = ime_find("sceImeUpdate");
    CHECK(h != NULL);
    prepare();
    rl_orbis_call k = { .a = { callback } };
    CHECK_EQ(h->fn(&k), UINT32_C(0x80bc0002));
    check_stop(h, (rl_orbis_call){ .a = { 0 } });
    check_stop(h, (rl_orbis_call){ .a = { record } });
}
