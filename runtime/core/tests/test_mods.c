/**
 * @file test_mods.c
 * @brief Bundled mods: their settings' defaults and values, the flags a lifted
 * function reads for a combination, exclusive pairs and the data writes in mod order.
 */
#include <string.h>
#include "runner.h"
#include "gdbstub.h"

#include <relift/mods.h>
#include <relift/pad.h>
#include <relift/settings.h>

#include <pthread.h>
#include <unistd.h>

/** @brief The flags of mods a and b in the newest snapshot, bit 0 for a: the combination a lifted function runs. */
static unsigned ab(void)
{
    const uint64_t *w = rl_mods_words();
    return w ? (unsigned)(w[0] & 3u) : 0u;
}
static const uint8_t g_a[] = {1, 2};
static const uint8_t g_b[] = {3};
static const rl_mod_data g_da[] = {{0x2000, 2, g_a}};
static const rl_mod_data g_db[] = {{0x2001, 1, g_b}};
static const char *const g_hooks[] = {"rl_hook_1_at_main_0x34 main+0x34 at 0x1034", NULL};
static const rl_mod g_list[] = {
    {"mod.a", 1, g_da, 0, NULL},
    {"mod.b", 1, g_db, 0, g_hooks},
    {"mod.c", 0, NULL, 0, NULL},
};
static const rl_setting_def g_defs[] = {
    {.key = "mod.a", .type = RL_SETTING_BOOL},
    {.key = "mod.b", .type = RL_SETTING_BOOL, .def_int = 1},
    {.key = "mod.c", .type = RL_SETTING_BOOL},
};

static void declare(void)
{
    rl_settings_reset();
    rl_settings_declare(g_defs, 3);
}
static const uint16_t g_excl[] = {1, 2};
static const rl_mods g_mods = {RL_MODS_ABI_V2, sizeof(rl_mod), 3, g_list, 1, g_excl, 0, NULL};

static uint8_t g_mem[4];

static void write_mem(void *user, uint64_t addr, const uint8_t *bytes, uint32_t size)
{
    (void)user;
    for (uint32_t i = 0; i < size; i++)
        g_mem[addr - 0x2000 + i] = bytes[i];
}

#if defined(RL_DEBUG_STUB) /* rl_log_tail reads the diagnostic snapshot ring. */
TEST(mods_refuse_pre_hooks_table_at_start)
{
    /* Freeze both layouts as emitted before hooks. The first mod is off, so the old reader silently accepted it. */
    static const struct old_mod {
        const char *key;
        uint32_t data_count;
        const rl_mod_data *data;
        uint32_t live;
    } list[] = {{"mod.a", 0, NULL, 0}};
    static const struct {
        uint32_t count;
        const struct old_mod *mods;
        uint32_t exclusive_count;
        const uint16_t *exclusive;
    } legacy = {1, list, 0, NULL};
    rl_mods table = {0};
    memcpy(&table, &legacy, sizeof legacy);
    declare();
    CHECK_EQ(rl_mods_attach(&table, NULL, NULL, NULL), -1);
    CHECK_EQ(rl_mods_choose(&table, NULL), -1);
    char log[4096];
    rl_log_tail(log, sizeof log, 4);
    CHECK(strstr(log, "bundled mod ABI mismatch; rebuild project"));
    CHECK(strstr(log, "core_tests"));
}

TEST(mods_log_hook_once_at_start)
{
    declare();
    CHECK_EQ(rl_mods_attach(&g_mods, NULL, NULL, NULL), 0);
    CHECK_EQ(rl_mods_frame(), 0u);
    char log[4096];
    rl_log_tail(log, sizeof log, 16);
    const char *hook = "mod.b hook rl_hook_1_at_main_0x34 main+0x34 at 0x1034";
    const char *line = strstr(log, hook);
    CHECK(line && !strstr(line + 1, hook));
    rl_mods_reset();
}

TEST(mods_log_owned_effective_settings_at_start)
{
    static const rl_setting_def defs[] = {
        {.key = "game.scale", .type = RL_SETTING_FLOAT, .owner = "b", .def_float = 1, .max_float = 3},
        {.key = "game.disabled", .type = RL_SETTING_BOOL, .owner = "a"},
    };
    declare();
    rl_settings_declare(defs, 2);
    CHECK_EQ(rl_settings_set("game.scale", "1.5"), RL_SETTING_OK);
    CHECK_EQ(rl_mods_choose(&g_mods, NULL), 0);
    char log[4096];
    rl_log_tail(log, sizeof log, 16);
    CHECK(strstr(log, "mod.b setting game.scale = 1.5") != NULL);
    CHECK(!strstr(log, "game.disabled"));
}
#endif

TEST(mods_refuse_a_different_stride_before_reading_records)
{
    rl_mods wrong = g_mods;
    wrong.mod_size = offsetof(rl_mod, hooks);
    wrong.mods = NULL;
    CHECK_EQ(rl_mods_attach(&wrong, NULL, NULL, NULL), -1);
}

TEST(mods_reject_unmet_requirements_before_publishing_or_writing)
{
    static const rl_mod_requirement edge[] = {{1, 0}};
    rl_mods table = g_mods;
    table.requirement_count = 1;
    table.requirements = edge;
    declare();
    rl_mods_reset();
    g_mem[1] = 42;
    CHECK_EQ(rl_mods_choose(&table, NULL), -1);
    CHECK_EQ(rl_mods_attach(&table, NULL, write_mem, NULL), -1);
    CHECK_EQ(g_mem[1], 42);
    CHECK_EQ(ab(), 0u);
    CHECK(!rl_setting_bool("mod.a"));
    CHECK_EQ(rl_settings_set("mod.a", "true"), RL_SETTING_OK);
    CHECK_EQ(rl_mods_choose(&table, NULL), 0);
    CHECK_EQ(ab(), 3u);
    rl_mods_reset();
}

TEST(mods_reject_stale_or_invalid_requirements)
{
    static const rl_mod_requirement bad[] = {{1, 3}};
    rl_mods table = g_mods;
    table.abi = UINT32_C(0x524d0001); /* v1 has no requirements tail. */
    CHECK_EQ(rl_mods_choose(&table, NULL), -1);
    table = g_mods;
    table.requirement_count = 1;
    CHECK_EQ(rl_mods_choose(&table, NULL), -1);
    table.requirements = bad;
    CHECK_EQ(rl_mods_choose(&table, NULL), -1);
}

TEST(mods_reject_invalid_exclusive_tables_before_start)
{
    static const uint16_t outside[] = {1, 3}, self[] = {1, 1};
    rl_mods table = g_mods;
    declare();
    rl_mods_reset();
    g_mem[1] = 42;
    table.exclusive = outside;
    CHECK_EQ(rl_mods_attach(&table, NULL, write_mem, NULL), -1);
    CHECK_EQ(g_mem[1], 42);
    CHECK_EQ(ab(), 0u);
    table.exclusive = self;
    CHECK(!rl_mods_valid_layout(&table));
    table.exclusive = NULL;
    CHECK(!rl_mods_valid_layout(&table));
    table.exclusive_count = 0;
    CHECK(rl_mods_valid_layout(&table));
}

TEST(mods_defaults_publish_their_flags)
{
    bool on[3];
    declare();
    CHECK_EQ(rl_mods_choose(&g_mods, on), 0);
    CHECK(!on[0] && on[1] && !on[2]);
    CHECK(ab() == 2u);
}

TEST(mods_settings_choose_and_later_wins)
{
    bool on[3];
    char *argv[] = {"game", "--relift-set", "mod.a=true", "--relift-set", "mod.b=false", "--relift-set", "mod.b=true"};
    declare();
    rl_settings_args(7, argv);
    CHECK_EQ(rl_mods_choose(&g_mods, on), 0);
    CHECK(on[0] && on[1]);
    CHECK(ab() == 3u);
    g_mem[0] = g_mem[1] = g_mem[2] = 0;
    rl_mods_each_data(&g_mods, on, write_mem, NULL);
    CHECK_EQ(g_mem[0], 1);
    CHECK_EQ(g_mem[1], 3);
    char *off[] = {"game", "--relift-set", "mod.a=false", "--relift-set", "mod.b=false"};
    rl_settings_args(5, off);
    CHECK_EQ(rl_mods_choose(&g_mods, on), 0);
    CHECK(ab() == 0u);
}

TEST(mods_exclusive_pair_on_is_refused)
{
    char *argv[] = {"game", "--relift-set", "mod.c=true"};
    declare();
    rl_settings_args(3, argv);
    CHECK_EQ(rl_mods_choose(&g_mods, NULL), -1);
}

static const rl_mod g_live_list[] = {
    {"mod.a", 1, g_da, 1, NULL},
    {"mod.b", 1, g_db, 1, g_hooks},
    {"mod.c", 0, NULL, 1, NULL},
};
static const rl_setting_def g_live_defs[] = {
    {.key = "mod.a", .type = RL_SETTING_BOOL, .apply = RL_APPLY_FRAME},
    {.key = "mod.b", .type = RL_SETTING_BOOL, .apply = RL_APPLY_FRAME},
    {.key = "mod.c", .type = RL_SETTING_BOOL, .apply = RL_APPLY_FRAME},
};
static const rl_mods g_live_mods = {RL_MODS_ABI_V2, sizeof(rl_mod), 3, g_live_list, 1, g_excl, 0, NULL};

static void read_mem(void *user, uint64_t addr, uint8_t *bytes, uint32_t size)
{
    (void)user;
    for (uint32_t i = 0; i < size; i++)
        bytes[i] = g_mem[addr - 0x2000 + i];
}

static void press_x(uint32_t player, rl_pad_state *pad, void *user)
{
    (void)player;
    (void)user;
    pad->buttons |= RL_PAD_X;
}

TEST(live_mods_switch_at_the_frame_boundary_and_restore_the_game_bytes)
{
    rl_settings_reset();
    rl_mods_reset();
    rl_pad_filters_reset();
    rl_settings_declare(g_live_defs, 3);
    g_mem[0] = 7, g_mem[1] = 8, g_mem[2] = 9;
    CHECK_EQ(rl_mods_attach(&g_live_mods, read_mem, write_mem, NULL), 0);
    CHECK(ab() == 0u && !rl_mod_on(0));
    CHECK_EQ(rl_mods_frame(), 0u);
    CHECK_EQ(rl_settings_frame(), 0u);
    CHECK_EQ(rl_pad_filter_add(press_x, NULL, 0), 0);
    rl_pad_state pad = {true, 0, 0, 0, 0, 0};
    rl_pad_filter(0, &pad);
    CHECK_EQ(pad.buttons, 0u);
    CHECK_EQ(rl_settings_set("mod.a", "true"), RL_SETTING_OK);
    CHECK(!rl_setting_bool("mod.a"));
    char text[16];
    CHECK(rl_setting_text("mod.a", RL_SOURCE_ENV, text, sizeof text) && !strcmp(text, "true"));
    CHECK(rl_setting_text("mod.a", RL_SOURCE_DEFAULT, text, sizeof text) && !strcmp(text, "false"));
    CHECK_EQ(rl_mods_frame(), 0u);
    CHECK(ab() == 0u);
    CHECK_EQ(rl_settings_frame(), 1u);
    CHECK_EQ(rl_mods_frame(), 1u);
    CHECK(ab() == 1u && rl_mod_on(0));
    CHECK(g_mem[0] == 1 && g_mem[1] == 2 && g_mem[2] == 9);
    rl_pad_filter(0, &pad);
    CHECK_EQ(pad.buttons, (uint32_t)RL_PAD_X);
    CHECK_EQ(rl_settings_set("mod.b", "true"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK_EQ(rl_mods_frame(), 1u);
    CHECK(ab() == 3u);
    CHECK(g_mem[0] == 1 && g_mem[1] == 3);
    CHECK_EQ(rl_settings_set("mod.a", "false"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK_EQ(rl_mods_frame(), 1u);
    CHECK(ab() == 2u && !rl_mod_on(0) && rl_mod_on(1));
    CHECK(g_mem[0] == 7 && g_mem[1] == 3 && g_mem[2] == 9);
    pad.buttons = 0;
    rl_pad_filter(0, &pad);
    CHECK_EQ(pad.buttons, 0u);
    CHECK_EQ(rl_settings_set("mod.b", "false"), RL_SETTING_OK);
    rl_settings_frame();
    rl_mods_frame();
    CHECK(g_mem[0] == 7 && g_mem[1] == 8 && g_mem[2] == 9 && ab() == 0u);
    rl_pad_filters_reset();
    rl_mods_reset();
}

TEST(live_mods_reject_orphaned_hooks_without_changing_requested_settings)
{
    static const rl_mod_requirement edge[] = {{1, 0}};
    rl_mods table = g_live_mods;
    table.requirement_count = 1;
    table.requirements = edge;
    rl_settings_reset();
    rl_mods_reset();
    rl_settings_declare(g_live_defs, 3);
    CHECK_EQ(rl_mods_attach(&table, read_mem, write_mem, NULL), 0);
    CHECK_EQ(rl_settings_set("mod.b", "true"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK_EQ(rl_mods_frame(), 0u);
    CHECK_EQ(ab(), 0u);
    CHECK_EQ(rl_mods_frame(), 0u);
#if defined(RL_DEBUG_STUB)
    char log[4096];
    rl_log_tail(log, sizeof log, 2);
    const char *line = strstr(log, "mod.b requires mod.a");
    CHECK(line && !strstr(line + 1, "mod.b requires mod.a"));
#endif
    CHECK_EQ(rl_settings_set("mod.a", "true"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK_EQ(rl_mods_frame(), 2u);
    CHECK_EQ(rl_settings_set("mod.a", "false"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK_EQ(rl_mods_frame(), 0u);
    CHECK_EQ(ab(), 3u);
    CHECK(!rl_setting_bool("mod.a"));
    CHECK_EQ(rl_settings_set("mod.b", "false"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK_EQ(rl_mods_frame(), 2u);
    CHECK_EQ(ab(), 0u);
    rl_mods_reset();
}

TEST(live_mods_excluding_a_transitive_requirement_reject_the_whole_frame_once)
{
    /* Hidden is launcher metadata: its mod and setting have ordinary indices in the generated tables. */
    static const rl_mod list[] = {
        {"mod.a", 1, g_da, 1, NULL},
        {"mod.b", 1, g_db, 1, g_hooks},
        {"mod.hidden", 0, NULL, 1, NULL},
        {"mod.other", 0, NULL, 1, NULL},
    };
    static const rl_setting_def defs[] = {
        {.key = "mod.hidden", .type = RL_SETTING_BOOL, .apply = RL_APPLY_FRAME},
        {.key = "mod.other", .type = RL_SETTING_BOOL, .apply = RL_APPLY_FRAME},
    };
    static const rl_mod_requirement edges[] = {{0, 1}, {1, 2}};
    static const uint16_t exclusive[] = {2, 3};
    static const rl_mods table = {RL_MODS_ABI_V2, sizeof(rl_mod), 4, list, 1, exclusive, 2, edges};
    rl_settings_reset();
    rl_mods_reset();
    rl_settings_declare(g_live_defs, 2);
    rl_settings_declare(defs, 2);
    g_mem[0] = 7, g_mem[1] = 8;
    CHECK_EQ(rl_settings_set("mod.other", "true"), RL_SETTING_OK);
    CHECK_EQ(rl_mods_attach(&table, read_mem, write_mem, NULL), 0);
    rl_settings_frame();
    CHECK_EQ(rl_settings_set("mod.a", "true"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("mod.b", "true"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("mod.hidden", "true"), RL_SETTING_OK);
    for (int frame = 0; frame < 3; frame++) {
        rl_settings_frame();
        CHECK_EQ(rl_mods_frame(), 0u);
        CHECK_EQ(rl_mods_words()[0], UINT64_C(8));
        CHECK(g_mem[0] == 7 && g_mem[1] == 8);
        CHECK(rl_setting_bool("mod.hidden"));
    }
#if defined(RL_DEBUG_STUB)
    char log[4096];
    rl_log_tail(log, sizeof log, 12);
    const char *line = strstr(log, "mod.hidden stays off");
    CHECK(line && !strstr(line + 1, "mod.hidden stays off"));
    CHECK(strstr(log, "mod.b requires mod.hidden"));
#endif
    CHECK_EQ(rl_settings_set("mod.other", "false"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK_EQ(rl_mods_frame(), 4u);
    CHECK_EQ(rl_mods_words()[0], UINT64_C(7));
    CHECK(g_mem[0] == 1 && g_mem[1] == 3);
    rl_mods_reset();
}

TEST(a_live_mod_beside_an_exclusive_one_stays_off)
{
    rl_settings_reset();
    rl_mods_reset();
    rl_settings_declare(g_live_defs, 3);
    CHECK_EQ(rl_settings_set("mod.b", "true"), RL_SETTING_OK);
    CHECK_EQ(rl_mods_attach(&g_live_mods, read_mem, write_mem, NULL), 0);
    rl_settings_frame();
    CHECK(rl_mod_on(1));
    CHECK_EQ(rl_settings_set("mod.c", "true"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK_EQ(rl_mods_frame(), 0u);
    CHECK(rl_mod_on(1) && !rl_mod_on(2));
    rl_settings_frame();
    CHECK(!rl_setting_bool("mod.c"));
    CHECK_EQ(rl_mods_frame(), 0u);
    rl_mods_reset();
}

TEST(start_mods_ignore_changes_while_running)
{
    bool on[3];
    declare();
    CHECK_EQ(rl_mods_attach(&g_mods, read_mem, write_mem, NULL), 0);
    (void)on;
    CHECK(ab() == 2u);
    CHECK_EQ(rl_settings_set("mod.a", "true"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK_EQ(rl_mods_frame(), 0u);
    CHECK(ab() == 2u && !rl_mod_on(0));
    rl_mods_reset();
}

enum { MANY = 1000 };

TEST(a_thousand_live_mods_are_chosen_and_switched)
{
    static char keys[MANY][16];
    static rl_setting_def defs[MANY];
    static rl_mod list[MANY];
    for (unsigned k = 0; k < MANY; k++) {
        snprintf(keys[k], sizeof keys[k], "mod.n%u", k);
        defs[k] = (rl_setting_def){.key = keys[k], .type = RL_SETTING_BOOL, .def_int = k % 3 == 0};
        list[k] = (rl_mod){keys[k], 0, NULL, k % 2, NULL};
    }
    const rl_mods many = {RL_MODS_ABI_V2, sizeof(rl_mod), MANY, list, 0, NULL, 0, NULL};
    rl_settings_reset();
    rl_mods_reset();
    rl_settings_declare(defs, MANY);
    CHECK_EQ(rl_mods_attach(&many, read_mem, write_mem, NULL), 0);
    for (unsigned k = 0; k < MANY; k++)
        CHECK_EQ(rl_mod_on(k), k % 3 == 0);
    CHECK(!rl_mod_on(MANY) && !rl_mod_on(100000));
    CHECK_EQ(rl_settings_set("mod.n997", "true"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("mod.n998", "true"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("mod.n3", "false"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK_EQ(rl_mods_frame(), 2u);
    CHECK(rl_mod_on(997) && rl_mod_on(999) && !rl_mod_on(998) && !rl_mod_on(3));
    CHECK(!rl_mod_on(1) && rl_mod_on(0) && rl_mod_on(996));
    rl_mods_reset();
    CHECK(!rl_mod_on(0) && !rl_mod_on(999));
}

TEST(mods_readers_keep_flags_across_many_publications)
{
    declare();
    CHECK_EQ(rl_mods_choose(&g_mods, NULL), 0);
    const uint64_t *words = rl_mods_words();
    const rl_mod_snapshot *snapshot = rl_mods_snapshot();
    CHECK(words && snapshot);
    CHECK_EQ(words[0], 2u);
    CHECK(rl_mod_snapshot_on(snapshot, 1));
    for (int i = 0; i < 256; ++i)
        rl_mods_reset();
    CHECK(!rl_mod_on(1));
    CHECK_EQ(rl_mod_snapshot_count(snapshot), 3u);
    CHECK(rl_mod_snapshot_on(snapshot, 1));
    CHECK_EQ(words[0], 2u);
}

enum { FLIP_MODS = 200 };

static volatile bool g_flip_done;
static volatile uint32_t g_flip_mixed, g_flip_reads, g_flip_seen_on;

static void *flip_reader(void *unused)
{
    (void)unused;
    while (!g_flip_done) {
        const rl_mod_snapshot *s = rl_mods_snapshot();
        uint32_t on = 0;
        for (uint32_t k = 0; k < rl_mod_snapshot_count(s); k++)
            on += rl_mod_snapshot_on(s, k);
        g_flip_reads++;
        if (on == FLIP_MODS)
            g_flip_seen_on++;
        if (on != 0 && on != FLIP_MODS)
            g_flip_mixed++;
    }
    return NULL;
}

TEST(a_snapshot_never_mixes_the_flags_of_two_live_switches)
{
    static char keys[FLIP_MODS][16];
    static rl_setting_def defs[FLIP_MODS];
    static rl_mod list[FLIP_MODS];
    for (unsigned k = 0; k < FLIP_MODS; k++) {
        snprintf(keys[k], sizeof keys[k], "mod.f%u", k);
        defs[k] = (rl_setting_def){.key = keys[k], .type = RL_SETTING_BOOL, .apply = RL_APPLY_FRAME};
        list[k] = (rl_mod){keys[k], 0, NULL, 1, NULL};
    }
    const rl_mods many = {RL_MODS_ABI_V2, sizeof(rl_mod), FLIP_MODS, list, 0, NULL, 0, NULL};
    rl_settings_reset();
    rl_mods_reset();
    rl_settings_declare(defs, FLIP_MODS);
    CHECK_EQ(rl_mods_attach(&many, read_mem, write_mem, NULL), 0);
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, flip_reader, NULL), 0);
    for (int round = 0; round < 1500; round++) {
        const char *v = round % 2 ? "false" : "true";
        for (unsigned k = 0; k < FLIP_MODS; k++)
            CHECK_EQ(rl_settings_set(keys[k], v), RL_SETTING_OK);
        rl_settings_frame();
        CHECK_EQ(rl_mods_frame(), (uint32_t)FLIP_MODS);
    }
    g_flip_done = true;
    pthread_join(t, NULL);
    CHECK(g_flip_reads > 100);
    CHECK_EQ(g_flip_mixed, 0u);
    rl_mods_reset();
}

TEST(mods_log_a_line_under_the_mod_tag)
{
    int fds[2];
    CHECK_EQ(pipe(fds), 0);
    fflush(stderr);
    int saved = dup(2);
    dup2(fds[1], 2);
    relift_log("teleport to %s: %d", "Market_Child", 1);
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    close(fds[1]);
    char text[512] = "";
    ssize_t n = read(fds[0], text, sizeof text - 1);
    close(fds[0]);
    CHECK(n > 0);
    CHECK(strstr(text, "mod] teleport to Market_Child: 1") != NULL);
}

static uint64_t g_mapped[4];
static uint32_t g_nmapped;

static uint64_t fake_memory(uint64_t size)
{
    if (g_nmapped >= 4)
        return 0;
    uint64_t at = 0x100000000ull + g_nmapped * 0x1000000ull;
    g_mapped[g_nmapped++] = size;
    return at;
}

TEST(mods_guest_memory_comes_in_chunks_from_the_guest_layer)
{
    rl_mods_set_memory(NULL);
    CHECK_EQ(relift_guest_memory(16), 0u);
    g_nmapped = 0;
    rl_mods_set_memory(fake_memory);
    uint64_t a = relift_guest_memory(5), b = relift_guest_memory(512);
    CHECK_EQ(a, 0x100000000ull);
    CHECK_EQ(b, a + 16);
    CHECK_EQ(g_nmapped, 1u);
    CHECK_EQ(g_mapped[0], 0x10000u);
    uint64_t big = relift_guest_memory(0x30000);
    CHECK_EQ(big, 0x101000000ull);
    CHECK_EQ(g_mapped[1], 0x30000u);
    CHECK_EQ(relift_guest_memory(0), 0u);
    rl_mods_set_memory(NULL);
}
