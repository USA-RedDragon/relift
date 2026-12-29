/**
 * @file test_settings.c
 * @brief The settings registry: types and ranges, layers and precedence,
 * the JSON file, the command line, unknown keys, the schema and the
 * per-user folder per host system.
 */
#include "runner.h"
#include "core.h"

#include <relift/override.h>
#include <relift/settings.h>

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(_WIN32)
#define TSEP "\\"
#else
#define TSEP "/"
#endif

static const char *const g_modes[] = { "off", "low", "high" };

static const rl_setting_def g_defs[] = {
    { .key = "hud", .type = RL_SETTING_BOOL, .label = "HUD", .def_int = 1 },
    { .key = "scale", .type = RL_SETTING_INT, .min_int = 1, .max_int = 9, .step_int = 2, .def_int = 3 },
    { .key = "gain", .type = RL_SETTING_FLOAT, .min_float = 0, .max_float = 1, .step_float = 0.25, .def_float = 0.5 },
    { .key = "mode", .type = RL_SETTING_ENUM, .choices = g_modes, .nchoices = 3, .def_int = 1 },
    { .key = "name", .type = RL_SETTING_STRING, .def_str = "anon", .env = "RL_TEST_NAME" },
    { .key = "jump", .type = RL_SETTING_BINDING, .def_str = "gamepad:south,key:z" },
    { .key = "mod.fast", .type = RL_SETTING_BOOL, .apply = RL_APPLY_START },
};
#define NDEFS (sizeof g_defs / sizeof g_defs[0])

static void fresh(void)
{
    rl_settings_reset();
    unsetenv("RL_TEST_NAME");
    CHECK_EQ(rl_settings_declare(g_defs, NDEFS), (int)NDEFS);
}

static char *last_sep(char *p)
{
    char *slash = strrchr(p, '/');
    char *back = strrchr(p, '\\');
    return back > slash ? back : slash;
}

static int make_dirs(const char *path)
{
    char buf[512];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof buf)
        return -1;
    memcpy(buf, path, n + 1);
    for (size_t i = 1; i <= n; i++) {
        if (buf[i] != '/' && buf[i] != '\\' && buf[i] != '\0')
            continue;
        char c = buf[i];
        buf[i] = '\0';
        if (mkdir(buf, 0700) != 0 && access(buf, F_OK) != 0)
            return -1;
        buf[i] = c;
    }
    return 0;
}

static void remove_dirs_up_to(const char *leaf, const char *top)
{
    char buf[512];
    size_t keep = strlen(top);
    snprintf(buf, sizeof buf, "%s", leaf);
    for (;;) {
        rmdir(buf);
        char *slash = strrchr(buf, '/');
        char *back = strrchr(buf, '\\');
        if (back > slash)
            slash = back;
        if (!slash || (size_t)(slash - buf) < keep)
            break;
        *slash = '\0';
    }
}

static char *write_tmp(const char *text)
{
    static char path[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(path, sizeof path, "%s/rl_settings_XXXXXX", tmp && *tmp ? tmp : "/tmp");
    int fd = mkstemp(path);
    if (fd < 0)
        return NULL;
    if (write(fd, text, strlen(text)) < 0) {
        close(fd);
        return NULL;
    }
    close(fd);
    return path;
}

TEST(settings_screenfx_strength_is_live_and_bounded_when_component_is_present)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    const char *const key = "picture.screen_shader_strength";
    const rl_setting_def *strength = rl_settings_def(key);
#if RL_HAVE_SCREENFX
    CHECK(strength != NULL);
    if (!strength)
        return;
    CHECK(rl_settings_def("picture.screen_shader") != NULL);
    CHECK_EQ(strength->type, RL_SETTING_INT);
    CHECK_EQ(strength->apply, RL_APPLY_LIVE);
    CHECK_EQ(strength->audience, RL_AUDIENCE_DEBUG);
    CHECK_EQ(strength->min_int, 0);
    CHECK_EQ(strength->max_int, 100);
    CHECK_EQ(strength->step_int, 5);
    CHECK_EQ(rl_setting_int(key), 100);
    CHECK_EQ(rl_settings_set(key, "0"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_int(key), 0);
    CHECK_EQ(rl_settings_set(key, "65"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set(key, "-5"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set(key, "66"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set(key, "105"), RL_SETTING_INVALID);
    CHECK_EQ(rl_setting_int(key), 65);
#else
    CHECK(strength == NULL);
    CHECK(rl_settings_def("picture.screen_shader") == NULL);
#endif
    rl_settings_reset();
}

TEST(settings_named_picture_techniques_preserve_old_values)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    const rl_setting_def *aa = rl_settings_def("picture.aa");
    CHECK(aa && !strcmp(aa->choice_labels[1], "FXAA 3.11") && !strcmp(aa->choice_labels[2], "SMAA 1x"));
    CHECK_EQ(rl_settings_set("picture.aa", "Light"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum("picture.aa"), 1u);
    CHECK_EQ(rl_settings_set("picture.aa", "Strong"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum("picture.aa"), 2u);
    CHECK_EQ(rl_settings_set("picture.aa", "cmaa2"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("picture.upscaler", "nis"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("picture.upscaler", "sgsr"), RL_SETTING_OK);
    rl_settings_reset();
}

TEST(settings_picture_backend_slots_are_stable)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_setting_choice("picture.upscaler", "sgsr2"), 16);
    CHECK_EQ(rl_setting_choice("picture.upscaler", "asr"), 17);
    CHECK_EQ(rl_setting_choice("picture.upscaler", "metalfx-spatial"), 18);
    CHECK_EQ(rl_setting_choice("picture.upscaler", "metalfx-temporal"), 19);
    CHECK_EQ(rl_setting_choice("picture.aa", "msaa2x"), 8);
    CHECK_EQ(rl_setting_choice("picture.aa", "msaa4x"), 9);
    CHECK_EQ(rl_setting_choice("picture.aa", "msaa8x"), 10);
    CHECK_EQ(rl_setting_choice("picture.aa", "smaa_t2x"), 11);
    CHECK_EQ(rl_setting_choice("picture.sharpening", "cas"), 1);
    CHECK_EQ(rl_setting_choice("picture.sharpening", "rcas"), 2);
    CHECK_EQ(rl_setting_int("picture.sharpness"), 50);
    CHECK_EQ(rl_setting_choice("picture.dlss_model", "j"), 7);
    CHECK_EQ(rl_setting_choice("video.frame_generation_method", "fsr3"), 1);
    CHECK_EQ(rl_setting_choice("video.frame_generation_method", "dlssg"), 2);
    CHECK_EQ(rl_setting_choice("video.frame_generation_method", "adreno"), 3);
    CHECK_EQ(rl_setting_choice("video.frame_generation_method", "fsr4"), 4);
    CHECK_EQ(rl_setting_choice("video.anisotropy", "16"), 4);
    CHECK_EQ(rl_setting_choice("picture.hdr", "hdr10"), 1);
    CHECK_EQ(rl_setting_int("picture.hdr_peak"), 1000);
    CHECK_EQ(rl_setting_int("picture.hdr_paper_white"), 203);
    rl_settings_reset();
}

static unsigned runtime_pipeline_requests;

static bool count_runtime_pipeline_request(char *path, size_t size)
{
    (void)path;
    (void)size;
    runtime_pipeline_requests++;
    return false;
}

TEST(settings_runtime_watchers_are_installed_once_per_reset)
{
    runtime_pipeline_requests = 0;
    rl_pipeline_list_register(count_runtime_pipeline_request);
    for (unsigned i = 0; i < 2; i++) {
        rl_settings_reset();
        CHECK(!rl_settings_def("picture.aa"));
        for (unsigned j = 0; j < 20; j++)
            rl_settings_declare_runtime();
        CHECK(rl_settings_def("picture.aa"));
        CHECK_EQ(rl_settings_set("video.save_pipeline_list", "press"), RL_SETTING_OK);
        CHECK_EQ(runtime_pipeline_requests, i + 1);
        CHECK_EQ(rl_settings_set("picture.aa", "smaa"), RL_SETTING_OK);
        CHECK_EQ(rl_settings_set("video.weak_laptop", "press"), RL_SETTING_OK);
        CHECK_EQ(rl_setting_enum("picture.aa"), 0u);
    }
    rl_pipeline_list_register(NULL);
    rl_settings_reset();
}

TEST(settings_reset_allows_runtime_settings_to_be_declared_again)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_def("picture.upscaler") != NULL);
    rl_settings_declare_runtime();
    CHECK(rl_settings_def("picture.upscaler") != NULL);
    rl_settings_reset();
    CHECK(rl_settings_def("picture.upscaler") == NULL);
    rl_settings_declare_runtime();
    CHECK(rl_settings_def("picture.upscaler") != NULL);
    rl_settings_reset();
}

TEST(settings_defaults)
{
    fresh();
    CHECK(rl_setting_bool("hud"));
    CHECK_EQ(rl_setting_int("scale"), 3);
    CHECK(rl_setting_float("gain") == 0.5);
    CHECK_EQ(rl_setting_enum("mode"), 1);
    CHECK(!strcmp(rl_setting_str("name"), "anon"));
    CHECK(!strcmp(rl_setting_binding("jump"), "gamepad:south,key:z"));
    CHECK(!rl_setting_bool("mod.fast"));
}

TEST(settings_cached_reads_follow_sets_and_resets_without_lookups)
{
    fresh();
    static rl_setting_cache c;
    CHECK_EQ(rl_setting_cached("mode", RL_SETTING_ENUM, &c), 1u);
    uint64_t n = rl_settings_lookups();
    for (int i = 0; i < 1000; i++)
        CHECK_EQ(rl_setting_cached("mode", RL_SETTING_ENUM, &c), 1u);
    CHECK_EQ(rl_settings_lookups(), n);
    CHECK_EQ(rl_settings_set("mode", "high"), RL_SETTING_OK);
    n = rl_settings_lookups();
    CHECK_EQ(rl_setting_cached("mode", RL_SETTING_ENUM, &c), 2u);
    CHECK_EQ(rl_settings_lookups(), n);
    /* after a reset the cell is taken again */
    fresh();
    CHECK_EQ(rl_setting_cached("mode", RL_SETTING_ENUM, &c), 1u);
    static rl_setting_cache h;
    CHECK_EQ(rl_setting_cached("hud", RL_SETTING_BOOL, &h), 1u);
    /* a key not declared reads 0 and is looked up again, so a later declaration is seen */
    static rl_setting_cache u;
    CHECK_EQ(rl_setting_cached("no.such", RL_SETTING_BOOL, &u), 0u);
    CHECK(u.cell == NULL);
}

TEST(settings_types_ranges_and_steps)
{
    fresh();
    CHECK_EQ(rl_settings_set("hud", "off"), RL_SETTING_OK);
    CHECK(!rl_setting_bool("hud"));
    CHECK_EQ(rl_settings_set("hud", "maybe"), RL_SETTING_INVALID);
    CHECK(!rl_setting_bool("hud"));
    CHECK_EQ(rl_settings_set("scale", "9"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_int("scale"), 9);
    CHECK_EQ(rl_settings_set("scale", "10"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("scale", "0"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("scale", "4"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("scale", "3x"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("scale", ""), RL_SETTING_INVALID);
    CHECK_EQ(rl_setting_int("scale"), 9);
    CHECK_EQ(rl_settings_set("gain", "0.75"), RL_SETTING_OK);
    CHECK(rl_setting_float("gain") == 0.75);
    CHECK_EQ(rl_settings_set("gain", "0.8"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("gain", "1.25"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("gain", "nan"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("mode", "high"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum("mode"), 2);
    CHECK_EQ(rl_settings_set("mode", "extreme"), RL_SETTING_INVALID);
    CHECK_EQ(rl_setting_enum("mode"), 2);
    CHECK_EQ(rl_settings_set("jump", "pad:a"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("jump", "key:nope"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("jump", "gamepad:south,"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("jump", "gamepad2:start, mouse:left"), RL_SETTING_OK);
    CHECK(!strcmp(rl_setting_binding("jump"), "gamepad2:start, mouse:left"));
    CHECK_EQ(rl_settings_set("jump", ""), RL_SETTING_OK);
    CHECK(!strcmp(rl_setting_binding("jump"), ""));
}

TEST(settings_unknown_keys_warn_and_never_fail)
{
    fresh();
    CHECK_EQ(rl_settings_set("nope", "1"), RL_SETTING_UNKNOWN);
    CHECK(!rl_setting_bool("nope"));
    CHECK(!rl_setting_bool("scale"));
    CHECK_EQ(rl_setting_int("hud"), 0);
    char *argv[] = { "x", "--relift-set", "nope=1", "--relift-set", "scale=5", "--relift-set", "bad", NULL };
    CHECK_EQ(rl_settings_args(7, argv), 1);
    CHECK_EQ(rl_setting_int("scale"), 5);
}

TEST(settings_json_file)
{
    fresh();
    const char *text = "{ \"hud\": false, \"scale\": 7, \"gain\": 0.25, \"mode\": \"low\","
                       " \"name\": \"a\\\"b\\u00e9\", \"jump\": \"key:x\", \"mod.fast\": true, \"extra\": 1, \"scale2\": null }";
    CHECK_EQ(rl_settings_load_json(text, "t"), 7);
    CHECK(!rl_setting_bool("hud"));
    CHECK_EQ(rl_setting_int("scale"), 7);
    CHECK(rl_setting_float("gain") == 0.25);
    CHECK_EQ(rl_setting_enum("mode"), 1);
    CHECK(!strcmp(rl_setting_str("name"), "a\"b\xc3\xa9"));
    CHECK(rl_setting_bool("mod.fast"));
    CHECK_EQ(rl_settings_load_json("{}", "t"), 0);
    CHECK_EQ(rl_settings_load_json("[1]", "t"), -1);
    CHECK_EQ(rl_settings_load_json("{\"hud\": }", "t"), -1);
    CHECK_EQ(rl_settings_load_json("{\"hud\": true} x", "t"), -1);
    CHECK_EQ(rl_settings_load_json("{\"name\": \"open", "t"), -1);
    CHECK_EQ(rl_settings_load_file("/nonexistent/rl.json"), -1);
}

TEST(settings_set_flag_beats_file_whatever_the_order)
{
    fresh();
    char *f = write_tmp("{\"scale\": 3, \"gain\": 1, \"mode\": \"off\"}");
    CHECK(f != NULL);
    char *argv[] = { "x", "--relift-set", "scale=5", "--relift-settings", f, "--relift-set=gain=0.25",
                     "--relift-set", "scale=7", NULL };
    CHECK_EQ(rl_settings_args(8, argv), 6);
    unlink(f);
    CHECK_EQ(rl_setting_int("scale"), 7);
    CHECK(rl_setting_float("gain") == 0.25);
    CHECK_EQ(rl_setting_enum("mode"), 0);
}

TEST(settings_later_file_wins_and_a_missing_file_is_skipped)
{
    fresh();
    char *a = strdup(write_tmp("{\"scale\": 3}"));
    char *b = strdup(write_tmp("{\"scale\": 5}"));
    char *argv[] = { "x", "--relift-settings", "/nonexistent/x.json", "--relift-settings", a, "--relift-settings=",
                     "--relift-settings", b, NULL };
    CHECK(rl_settings_args(8, argv) >= 2);
    unlink(a);
    unlink(b);
    free(a);
    free(b);
    CHECK_EQ(rl_setting_int("scale"), 5);
}

TEST(settings_scalar_environment_errors_name_bad_values_and_constraints)
{
    static const rl_setting_def defs[] = {
        { .key = "test.mode", .type = RL_SETTING_ENUM, .choices = g_modes, .nchoices = 3, .env = "RL_TEST_MODE" },
        { .key = "test.bool", .type = RL_SETTING_BOOL, .env = "RL_TEST_BOOL" },
        { .key = "test.int", .type = RL_SETTING_INT, .min_int = 1, .max_int = 9, .def_int = 1, .env = "RL_TEST_INT" },
        { .key = "test.float", .type = RL_SETTING_FLOAT, .min_float = 0, .max_float = 1, .env = "RL_TEST_FLOAT" },
    };
    static const struct { const char *value, *constraint; } cases[] = {
        { "medium", "off, low, high" }, { "maybe", "true or false" }, { "17", "1 to 9" }, { "2.125", "0 to 1" },
    };
    rl_settings_reset();
    CHECK_EQ(rl_settings_declare(defs, sizeof defs / sizeof defs[0]), 4);
    for (size_t i = 0; i < sizeof defs / sizeof defs[0]; ++i) {
        char err[256] = "";
        CHECK_EQ(setenv(defs[i].env, cases[i].value, 1), 0);
        CHECK(rl_setting_env_error(defs[i].key, err, sizeof err));
        CHECK_EQ(unsetenv(defs[i].env), 0);
        CHECK(strstr(err, cases[i].value) != NULL);
        CHECK(strstr(err, cases[i].constraint) != NULL);
    }
}

TEST(settings_dump_redacts_the_free_text_player_name)
{
    static const rl_setting_def player = { .key = "user.name", .type = RL_SETTING_STRING };
    rl_settings_reset();
    CHECK_EQ(rl_settings_declare(&player, 1), 1);
    CHECK_EQ(rl_settings_set("user.name", "private-player-id-for-test"), RL_SETTING_OK);
    CHECK(!strcmp(rl_setting_str("user.name"), "private-player-id-for-test"));
    FILE *out = tmpfile();
    CHECK(out != NULL);
    rl_settings_dump(out);
    rewind(out);
    char line[1024];
    bool redacted = false, leaked = false;
    while (fgets(line, sizeof line, out)) {
        redacted |= strstr(line, "user.name = <redacted> (set)") != NULL;
        leaked |= strstr(line, "private-player-id-for-test") != NULL;
    }
    fclose(out);
    CHECK(redacted);
    CHECK(!leaked);
}

TEST(settings_environment_overrides_every_layer)
{
    fresh();
    CHECK_EQ(rl_settings_set("name", "flag"), RL_SETTING_OK);
    CHECK(!strcmp(rl_setting_str("name"), "flag"));
    setenv("RL_TEST_NAME", "env", 1);
    CHECK(!strcmp(rl_setting_str("name"), "env"));
    setenv("RL_TEST_NAME", "env2", 1);
    CHECK(!strcmp(rl_setting_str("name"), "env2"));
    unsetenv("RL_TEST_NAME");
    CHECK(!strcmp(rl_setting_str("name"), "flag"));
}

TEST(settings_invalid_environment_is_ignored)
{
    fresh();
    static const rl_setting_def d = { .key = "lvl", .type = RL_SETTING_INT, .min_int = 0, .max_int = 3, .env = "RL_TEST_LVL" };
    CHECK_EQ(rl_settings_declare(&d, 1), 1);
    CHECK_EQ(rl_settings_set("lvl", "2"), RL_SETTING_OK);
    setenv("RL_TEST_LVL", "99", 1);
    CHECK_EQ(rl_setting_int("lvl"), 2);
    setenv("RL_TEST_LVL", "1", 1);
    CHECK_EQ(rl_setting_int("lvl"), 1);
    unsetenv("RL_TEST_LVL");
}

TEST(settings_declare_checks_defs)
{
    rl_settings_reset();
    static const rl_setting_def dup[] = { { .key = "a", .type = RL_SETTING_BOOL }, { .key = "a", .type = RL_SETTING_BOOL } };
    CHECK_EQ(rl_settings_declare(dup, 2), -1);
    static const rl_setting_def badkey = { .key = "Bad", .type = RL_SETTING_BOOL };
    CHECK_EQ(rl_settings_declare(&badkey, 1), -1);
    static const rl_setting_def badrange = { .key = "r", .type = RL_SETTING_INT, .min_int = 5, .max_int = 1, .def_int = 5 };
    CHECK_EQ(rl_settings_declare(&badrange, 1), -1);
    static const rl_setting_def outside = { .key = "r", .type = RL_SETTING_INT, .min_int = 1, .max_int = 5, .def_int = 6 };
    CHECK_EQ(rl_settings_declare(&outside, 1), -1);
    static const rl_setting_def noch = { .key = "e", .type = RL_SETTING_ENUM };
    CHECK_EQ(rl_settings_declare(&noch, 1), -1);
    CHECK_EQ(rl_settings_declare(g_defs, NDEFS), (int)NDEFS);
    CHECK_EQ(rl_settings_declare(g_defs, NDEFS), 0);
    static const rl_setting_def again = { .key = "hud", .type = RL_SETTING_BOOL };
    CHECK_EQ(rl_settings_declare(&again, 1), -1);
}

TEST(settings_schema_json)
{
    fresh();
    char buf[4096];
    size_t n = rl_settings_schema_json(buf, sizeof buf);
    CHECK_EQ(n, strlen(buf));
    CHECK(strstr(buf, "{\"key\":\"hud\",\"type\":\"bool\",\"label\":\"HUD\",\"description\":\"\",\"apply\":\"start\",\"default\":true}"));
    CHECK(strstr(buf, "\"key\":\"scale\",\"type\":\"int\""));
    CHECK(strstr(buf, "\"default\":3,\"min\":1,\"max\":9,\"step\":2"));
    CHECK(strstr(buf, "\"default\":\"low\",\"choices\":[\"off\",\"low\",\"high\"]"));
    CHECK(strstr(buf, "\"env\":\"RL_TEST_NAME\""));
    CHECK(strstr(buf, "\"type\":\"key_binding\""));
    CHECK(strstr(buf, "\"default\":\"gamepad:south,key:z\""));
    CHECK(buf[0] == '[' && buf[n - 1] == ']');
    char small[16];
    CHECK_EQ(rl_settings_schema_json(small, sizeof small), n);
    CHECK_EQ(strlen(small), sizeof small - 1);
    CHECK_EQ(rl_settings_schema_json(NULL, 0), n);
}

TEST(settings_schema_json_screen_fields)
{
    rl_settings_reset();
    static const char *const choices[] = { "exact", "native" };
    static const char *const labels[] = { "Exact", "Fast" };
    static const char *const help[] = { "The console's picture", NULL };
    static const rl_setting_def defs[] = {
        { .key = "math", .type = RL_SETTING_ENUM, .choices = choices, .nchoices = 2, .page = "Graphics", .order = 40,
          .hosts = RL_HOST_DESKTOP | RL_HOST_ANDROID, .scope = RL_SCOPE_DEVICE, .help = "Shader arithmetic",
          .choice_labels = labels, .choice_help = help },
        { .key = "trace", .type = RL_SETTING_STRING, .audience = RL_AUDIENCE_DEBUG },
        { .key = "plain", .type = RL_SETTING_BOOL },
    };
    CHECK_EQ(rl_settings_declare(defs, 3), 3);
    char buf[4096];
    rl_settings_schema_json(buf, sizeof buf);
    CHECK(strstr(buf, "\"choices\":[\"exact\",\"native\"],\"choice_labels\":[\"Exact\",\"Fast\"],"
                      "\"choice_help\":[\"The console's picture\",\"\"],\"page\":\"Graphics\",\"order\":40,"
                      "\"hosts\":[\"desktop\",\"android\"],\"scope\":\"device\",\"help\":\"Shader arithmetic\"}"));
    CHECK(strstr(buf, "{\"key\":\"trace\",\"type\":\"string\",\"label\":\"\",\"description\":\"\",\"apply\":\"start\","
                      "\"default\":\"\",\"audience\":\"debug\"}"));
    CHECK(strstr(buf, "{\"key\":\"plain\",\"type\":\"bool\",\"label\":\"\",\"description\":\"\",\"apply\":\"start\","
                      "\"default\":false}"));
    static const char *const short_labels[] = { "Exact", "" };
    static const rl_setting_def unlabeled = { .key = "u", .type = RL_SETTING_ENUM, .choices = choices, .nchoices = 2,
                                              .choice_labels = short_labels };
    CHECK_EQ(rl_settings_declare(&unlabeled, 1), -1);
    static const rl_setting_def badhost = { .key = "h", .type = RL_SETTING_BOOL, .hosts = 1u << 7 };
    CHECK_EQ(rl_settings_declare(&badhost, 1), -1);
    static const rl_setting_def badaudience = { .key = "a", .type = RL_SETTING_BOOL, .audience = (rl_setting_audience)9 };
    CHECK_EQ(rl_settings_declare(&badaudience, 1), -1);
}

TEST(settings_user_dir_per_host_system)
{
    char out[256];
    CHECK(rl_settings_dir_for(out, sizeof out, RL_DIR_XDG, "game", "/home/u", NULL, NULL));
    CHECK(!strcmp(out, "/home/u/.local/share/game"));
    CHECK(rl_settings_dir_for(out, sizeof out, RL_DIR_XDG, "game", "/home/u", "/data/", NULL));
    CHECK(!strcmp(out, "/data/game"));
    CHECK(rl_settings_dir_for(out, sizeof out, RL_DIR_XDG, "game", "/home/u", "relative", NULL));
    CHECK(!strcmp(out, "/home/u/.local/share/game"));
    CHECK(!rl_settings_dir_for(out, sizeof out, RL_DIR_XDG, "game", NULL, NULL, NULL));
    CHECK(rl_settings_dir_for(out, sizeof out, RL_DIR_MACOS, "game", "/Users/u", "/ignored", NULL));
    CHECK(!strcmp(out, "/Users/u/Library/Application Support/game"));
    CHECK(!rl_settings_dir_for(out, sizeof out, RL_DIR_MACOS, "game", "", NULL, NULL));
    CHECK(rl_settings_dir_for(out, sizeof out, RL_DIR_WINDOWS, "game", "C:\\Users\\u", NULL, "C:\\Users\\u\\AppData\\Roaming"));
    CHECK(!strcmp(out, "C:\\Users\\u\\AppData\\Roaming\\game"));
    CHECK(rl_settings_dir_for(out, sizeof out, RL_DIR_WINDOWS, "game", "C:\\Users\\u", NULL, NULL));
    CHECK(!strcmp(out, "C:\\Users\\u\\AppData\\Roaming\\game"));
    CHECK(!rl_settings_dir_for(out, sizeof out, RL_DIR_WINDOWS, "game", NULL, NULL, NULL));
    CHECK(rl_settings_dir_for(out, sizeof out, RL_DIR_WINDOWS_LOCAL, "relift", "C:\\Users\\u", NULL, "D:\\Data"));
    CHECK(!strcmp(out, "D:\\Data\\relift"));
    CHECK(rl_settings_dir_for(out, sizeof out, RL_DIR_WINDOWS_LOCAL, "relift", "C:\\Users\\u", NULL, "relative"));
    CHECK(!strcmp(out, "C:\\Users\\u\\AppData\\Local\\relift"));
    CHECK(!rl_settings_dir_for(out, sizeof out, RL_DIR_WINDOWS_LOCAL, "relift", NULL, NULL, NULL));
    CHECK(!rl_settings_dir_for(out, 8, RL_DIR_XDG, "game", "/home/u", NULL, NULL));
    CHECK(!rl_settings_dir_for(out, sizeof out, RL_DIR_XDG, "../x", "/home/u", NULL, NULL));
    CHECK(!rl_settings_dir_for(out, sizeof out, RL_DIR_XDG, "", "/home/u", NULL, NULL));
}

TEST(settings_user_file_is_read_only_with_an_app_and_no_launcher_file)
{
    fresh();
    char dir[256], path[300], cmd[600];
    const char *tmp = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/rl_home_%d", tmp && *tmp ? tmp : "/tmp", (int)getpid());
    setenv("HOME", dir, 1);
    unsetenv("XDG_DATA_HOME");
    char udir[400];
    CHECK(rl_settings_user_dir(udir, sizeof udir, "g"));
    CHECK_EQ(make_dirs(udir), 0);
    snprintf(cmd, sizeof cmd, "%s" TSEP "settings.json", udir);
    FILE *sf = fopen(cmd, "w");
    CHECK(sf != NULL);
    fputs("{\"scale\": 5}", sf);
    fclose(sf);
    char *argv[] = { "x", NULL };
    CHECK_EQ(rl_settings_args(1, argv), 0);
    rl_settings_set_app("g");
    CHECK(rl_settings_user_file(path, sizeof path));
    CHECK_EQ(rl_settings_args(1, argv), 1);
    CHECK_EQ(rl_setting_int("scale"), 5);
    CHECK_EQ(rl_settings_set("scale", "1"), RL_SETTING_OK);
    char *f = write_tmp("{\"gain\": 1}");
    char *argv2[] = { "x", "--relift-settings", f, NULL };
    CHECK_EQ(rl_settings_args(3, argv2), 1);
    unlink(f);
    CHECK_EQ(rl_setting_int("scale"), 1);
    snprintf(cmd, sizeof cmd, "%s" TSEP "settings.json", udir);
    unlink(cmd);
    remove_dirs_up_to(udir, dir);
}

TEST(override_api_reads_the_same_values)
{
    fresh();
    CHECK(relift_setting_bool("hud"));
    CHECK_EQ(relift_setting_int("scale"), 3);
    CHECK(relift_setting_float("gain") == 0.5);
    CHECK_EQ(relift_setting_enum("mode"), 1);
    CHECK(!strcmp(relift_setting_str("name"), "anon"));
    CHECK(!strcmp(relift_setting_binding("jump"), "gamepad:south,key:z"));
    CHECK(relift_setting_binding_value("jump") == 0.0f);
    CHECK_EQ(rl_settings_set("scale", "5"), RL_SETTING_OK);
    CHECK_EQ(relift_setting_int("scale"), 5);
}

TEST(cells_hold_the_effective_value_and_follow_changes)
{
    fresh();
    const uint64_t *gain = rl_setting_cell("gain", RL_SETTING_FLOAT);
    const uint64_t *scale = rl_setting_cell("scale", RL_SETTING_INT);
    double g;
    uint64_t bits = __atomic_load_n(gain, __ATOMIC_RELAXED);
    memcpy(&g, &bits, sizeof g);
    CHECK(g == 0.5);
    CHECK_EQ(__atomic_load_n(scale, __ATOMIC_RELAXED), 3u);
    CHECK_EQ(rl_settings_set("scale", "7"), RL_SETTING_OK);
    CHECK_EQ(__atomic_load_n(scale, __ATOMIC_RELAXED), 7u);
    CHECK_EQ(*rl_setting_cell("scale", RL_SETTING_FLOAT), 0u);
    CHECK_EQ(*rl_setting_cell("nope", RL_SETTING_INT), 0u);
    CHECK_EQ(*rl_setting_cell("hud", RL_SETTING_BOOL), 1u);
}

TEST(settings_mod_list_orders_file_then_flags)
{
    fresh();
    char *f = write_tmp("{\"mods\": [\"a\", \"b\"], \"scale\": 3}");
    CHECK(f != NULL);
    char *argv[] = { "x", "--relift-mods", "c", "--relift-settings", f, "--relift-mods=d", NULL };
    CHECK_EQ(rl_settings_args(6, argv), 5);
    unlink(f);
    CHECK_EQ(rl_settings_mod_count(), 4);
    CHECK(!strcmp(rl_settings_mod(0), "a") && !strcmp(rl_settings_mod(1), "b"));
    CHECK(!strcmp(rl_settings_mod(2), "c") && !strcmp(rl_settings_mod(3), "d"));
    CHECK(rl_settings_mod(4) == NULL);
    CHECK_EQ(rl_settings_load_json("{\"mods\": [1]}", "t"), -1);
    CHECK_EQ(rl_settings_load_json("{\"mods\": []}", "t"), 0);
}

static char *slurp(const char *path)
{
    static char buf[4096];
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return buf;
}

TEST(settings_save_keeps_other_entries_and_removes_defaults)
{
    fresh();
    char *path = write_tmp("{ \"mods\": [\"a\", \"b]\"], \"other\": \"keep, this\", \"scale\": 5 }");
    CHECK(path != NULL);
    char *argv[] = { "x", "--relift-settings", path, NULL };
    rl_settings_args(3, argv);
    char file[512];
    CHECK(rl_settings_file(file, sizeof file));
    CHECK(!strcmp(file, path));
    CHECK(rl_settings_save("scale", "7"));
    CHECK(rl_settings_save("name", "say \"hi\""));
    CHECK(rl_settings_save("mode", "high"));
    CHECK(rl_settings_save("hud", "off"));
    CHECK(!rl_settings_save("scale", "8"));
    CHECK(!rl_settings_save("nope", "1"));
    CHECK_EQ(rl_setting_int("scale"), 7);
    const char *t = slurp(path);
    CHECK(t != NULL);
    CHECK(strstr(t, "\"mods\": [\"a\", \"b]\"]") != NULL);
    CHECK(strstr(t, "\"other\": \"keep, this\"") != NULL);
    CHECK(strstr(t, "\"scale\": 7") != NULL);
    CHECK(strstr(t, "\"name\": \"say \\\"hi\\\"\"") != NULL);
    CHECK(strstr(t, "\"mode\": \"high\"") != NULL);
    CHECK(strstr(t, "\"hud\": false") != NULL);
    CHECK(rl_settings_save("scale", NULL));
    CHECK_EQ(rl_setting_int("scale"), 3);
    t = slurp(path);
    CHECK(strstr(t, "scale") == NULL);
    rl_settings_reset();
    CHECK_EQ(rl_settings_declare(g_defs, NDEFS), (int)NDEFS);
    CHECK_EQ(rl_settings_load_file(path), 5);
    CHECK(!strcmp(rl_setting_str("name"), "say \"hi\""));
    CHECK_EQ(rl_setting_enum("mode"), 2);
    CHECK(!rl_setting_bool("hud"));
    unlink(path);
}

TEST(settings_game_only_choice_warns_once_when_loaded_from_common_file)
{
    fresh();
    static const rl_setting_def private_choice = {
        .key = "private_choice", .type = RL_SETTING_BOOL, .game_only = true,
    };
    CHECK_EQ(rl_settings_declare(&private_choice, 1), 1);
    rl_settings_set_game("common-profile");
    rl_settings_set_game_only_id("private-profile");
    char *path = write_tmp("{\"private_choice\":true,\"hud\":false}");
    CHECK(path != NULL);
    FILE *log = tmpfile();
    CHECK(log != NULL);
    int saved = dup(STDERR_FILENO);
    CHECK(saved >= 0);
    fflush(stderr);
    CHECK(dup2(fileno(log), STDERR_FILENO) >= 0);
    char *argv[] = { "x", "--relift-settings", path, NULL };
    rl_settings_args(3, argv);
    fflush(stderr);
    CHECK(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    rewind(log);
    unsigned warnings = 0;
    char line[512];
    while (fgets(line, sizeof line, log))
        if (strstr(line, "private_choice: ignored outside the game's private settings"))
            warnings++;
    fclose(log);
    unlink(path);
    CHECK(!rl_setting_bool("private_choice"));
    CHECK(!rl_setting_bool("hud"));
    CHECK_EQ(warnings, 1u);
    rl_settings_reset();
}

TEST(settings_game_only_structured_value_does_not_drop_later_common_choices)
{
    fresh();
    static const rl_setting_def private_choice = {
        .key = "private_choice", .type = RL_SETTING_BOOL, .game_only = true,
    };
    CHECK_EQ(rl_settings_declare(&private_choice, 1), 1);
    rl_settings_set_game("common-profile");
    rl_settings_set_game_only_id("private-profile");
    char *path = write_tmp("{\"private_choice\":{\"nested\":[\"},\", {\"flag\":true}]},\"private_choice\":[1],\"hud\":false}");
    CHECK(path != NULL);
    char *argv[] = { "x", "--relift-settings", path, NULL };
    rl_settings_args(3, argv);
    unlink(path);
    CHECK(!rl_setting_bool("private_choice"));
    CHECK(!rl_setting_bool("hud"));
    rl_settings_reset();
}

TEST(settings_an_action_counts_presses_and_is_never_saved)
{
    fresh();
    static const char *const word[] = { "Mark" };
    static const char *const two[] = { "Mark", "Return" };
    const rl_setting_def act = { .key = "mark", .type = RL_SETTING_ACTION, .label = "Mark position",
                                 .apply = RL_APPLY_LIVE, .choices = word, .nchoices = 1 };
    const rl_setting_def bad = { .key = "marks", .type = RL_SETTING_ACTION, .choices = two, .nchoices = 2 };
    CHECK_EQ(rl_settings_declare(&act, 1), 1);
    CHECK_EQ(rl_settings_declare(&bad, 1), -1);
    const uint64_t *cell = rl_setting_cell("mark", RL_SETTING_ACTION);
    CHECK_EQ(*cell, 0u);
    CHECK_EQ(rl_settings_set("mark", "press"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("mark", "press"), RL_SETTING_OK);
    CHECK_EQ(*cell, 2u);
    CHECK_EQ(rl_settings_set("mark", "1"), RL_SETTING_INVALID);
    CHECK_EQ(*cell, 2u);
    /* a press from the settings screen counts and writes nothing */
    char *path = write_tmp("{ \"other\": 1 }");
    CHECK(path != NULL);
    char *argv[] = { "x", "--relift-settings", path, NULL };
    rl_settings_args(3, argv);
    CHECK(rl_settings_save("mark", "press"));
    CHECK_EQ(*cell, 3u);
    const char *t = slurp(path);
    CHECK(t != NULL && strstr(t, "mark") == NULL);
    unlink(path);
}

TEST(game_defaults_replace_the_declared_default_and_lose_to_the_player)
{
    rl_settings_reset();
    unsetenv("RL_TEST_NAME");
    static const char *const early[] = { "mode", "high", "scale", "8", "hud", "false" };
    CHECK_EQ(rl_settings_game_defaults(early, 3), 3);
    CHECK_EQ(rl_settings_declare(g_defs, NDEFS), (int)NDEFS);
    CHECK_EQ(rl_setting_enum("mode"), 2u);
    CHECK_EQ(rl_setting_int("scale"), 3);
    CHECK(!rl_setting_bool("hud"));
    CHECK_EQ(*rl_setting_cell("mode", RL_SETTING_ENUM), 2u);
    static const char *const late[] = { "gain", "0.75", "name", "game", "jump", "key:x", "nope", "1" };
    CHECK_EQ(rl_settings_game_defaults(late, 4), 4);
    CHECK_EQ(rl_setting_float("gain"), 0.75);
    CHECK(!strcmp(rl_setting_str("name"), "game"));
    CHECK(!strcmp(rl_setting_binding("jump"), "key:x"));
    char buf[4096];
    rl_settings_schema_json(buf, sizeof buf);
    CHECK(strstr(buf, "\"key\":\"mode\"") && strstr(buf, "\"default\":\"high\",\"choices\""));
    CHECK(strstr(buf, "\"default\":0.75,"));
    CHECK_EQ(rl_settings_set("mode", "off"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum("mode"), 0u);
    CHECK_EQ(*rl_setting_cell("mode", RL_SETTING_ENUM), 0u);
    char *path = write_tmp("{}");
    CHECK(path != NULL);
    char *argv[] = { "x", "--relift-settings", path, NULL };
    rl_settings_args(3, argv);
    CHECK(rl_settings_save("mode", NULL));
    CHECK_EQ(rl_setting_enum("mode"), 2u);
    unlink(path);
    setenv("RL_TEST_NAME", "env", 1);
    CHECK(!strcmp(rl_setting_str("name"), "env"));
    unsetenv("RL_TEST_NAME");
    rl_settings_reset();
    CHECK_EQ(rl_settings_declare(g_defs, NDEFS), (int)NDEFS);
    CHECK_EQ(rl_setting_enum("mode"), 1u);
}

TEST(game_menu_binding_default_survives_user_override_and_reset)
{
    static const char *const defaults[] = { "input.menu", "gamepad:back&gamepad:start@1s", "bind.p1.jump", "key:x" };
    static const rl_setting_def port = { .key = "bind.p1.jump", .type = RL_SETTING_BINDING, .def_str = "key:z" };
    rl_settings_reset();
    CHECK_EQ(rl_settings_game_defaults(defaults, 2), 2);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_declare(&port, 1), 1);
    char *path = write_tmp("{}");
    CHECK(path != NULL);
    char *argv[] = { "x", "--relift-settings", path, NULL };
    rl_settings_args(3, argv);
    CHECK(rl_settings_save("input.menu", "key:f5"));
    CHECK(!strcmp(rl_setting_binding("input.menu"), "key:f5"));
    char text[128];
    CHECK(rl_setting_has_game_default("input.menu"));
    CHECK(!rl_setting_has_game_default("bind.p1.jump"));
    CHECK(rl_setting_text("input.menu", RL_SOURCE_DEFAULT, text, sizeof text));
    CHECK(!strcmp(text, defaults[1]));
    CHECK(rl_settings_save("input.menu", NULL));
    CHECK(!strcmp(rl_setting_binding("input.menu"), defaults[1]));
    CHECK(!strcmp(rl_setting_binding("bind.p1.jump"), "key:z"));
    unlink(path);
    rl_settings_reset();
}

TEST(a_game_places_a_runtime_setting_on_its_own_page_before_or_after_it_is_declared)
{
    rl_settings_reset();
    CHECK_EQ(rl_settings_place("mode", "Debug", "Developer", 300, NULL, NULL), 0);
    CHECK_EQ(rl_settings_declare(g_defs, NDEFS), (int)NDEFS);
    const rl_setting_def *d = rl_settings_def("mode");
    CHECK(d && d->page && !strcmp(d->page, "Debug") && d->section && !strcmp(d->section, "Developer"));
    CHECK_EQ(d->order, 300);
    CHECK(!d->label && !d->description);
    CHECK_EQ(rl_settings_declare(g_defs, NDEFS), 0);
    CHECK_EQ(rl_settings_place("scale", "Debug", NULL, 5, "Game's scale", ""), 0);
    d = rl_settings_def("scale");
    CHECK(d && d->page && !strcmp(d->page, "Debug") && !d->section);
    CHECK(d->label && !strcmp(d->label, "Game's scale") && !d->description);
    CHECK_EQ(rl_settings_place("hud", "Debug", NULL, 6, NULL, "The game's words"), 0);
    d = rl_settings_def("hud");
    CHECK(d && d->label && !strcmp(d->label, "HUD") && d->description && !strcmp(d->description, "The game's words"));
    CHECK_EQ(rl_setting_int("scale"), 3);
    rl_settings_reset();
    CHECK_EQ(rl_settings_declare(g_defs, NDEFS), (int)NDEFS);
    d = rl_settings_def("mode");
    CHECK(d && (!d->page || strcmp(d->page, "Debug")));
    rl_settings_reset();
}

TEST(game_defaults_that_do_not_fit_are_ignored)
{
    fresh();
    static const char *const bad[] = { "mode", "loud", "scale", "4" };
    CHECK_EQ(rl_settings_game_defaults(bad, 2), 2);
    CHECK_EQ(rl_setting_enum("mode"), 1u);
    CHECK_EQ(rl_setting_int("scale"), 3);
    rl_settings_reset();
}

TEST(enum_choices_are_found_by_name)
{
    fresh();
    CHECK_EQ(rl_setting_choice("mode", "off"), 0);
    CHECK_EQ(rl_setting_choice("mode", "high"), 2);
    CHECK_EQ(rl_setting_choice("mode", "loud"), -1);
    CHECK_EQ(rl_setting_choice("scale", "off"), -1);
    CHECK(relift_setting_is("mode", "low"));
    CHECK(!relift_setting_is("mode", "high"));
    CHECK(!relift_setting_is("mode", "loud"));
    CHECK_EQ(rl_settings_set("mode", "high"), RL_SETTING_OK);
    CHECK(relift_setting_is("mode", "high"));
    rl_settings_reset();
}

TEST(frame_settings_are_held_until_the_frame_boundary)
{
    static const rl_setting_def defs[] = {
        { .key = "live", .type = RL_SETTING_INT, .apply = RL_APPLY_FRAME, .min_int = 0, .max_int = 9, .def_int = 1 },
        { .key = "now", .type = RL_SETTING_INT, .apply = RL_APPLY_LIVE, .min_int = 0, .max_int = 9 },
    };
    rl_settings_reset();
    CHECK_EQ(rl_settings_declare(defs, 2), 2);
    const uint64_t *cell = rl_setting_cell("live", RL_SETTING_INT);
    CHECK_EQ(rl_settings_set("live", "2"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_int("live"), 2);
    CHECK_EQ(rl_settings_frame(), 0u);
    CHECK_EQ(rl_settings_set("live", "3"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("live", "4"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("now", "5"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_int("live"), 2);
    CHECK_EQ(*cell, 2u);
    CHECK_EQ(rl_setting_int("now"), 5);
    CHECK_EQ(rl_settings_set("live", "12"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_frame(), 1u);
    CHECK_EQ(rl_setting_int("live"), 4);
    CHECK_EQ(*cell, 4u);
    CHECK_EQ(rl_settings_frame(), 0u);
    char *path = write_tmp("{}");
    CHECK(path != NULL);
    char *argv[] = { "x", "--relift-settings", path, NULL };
    rl_settings_args(3, argv);
    CHECK(rl_settings_save("live", NULL));
    CHECK_EQ(rl_setting_int("live"), 4);
    CHECK_EQ(rl_settings_frame(), 1u);
    CHECK_EQ(rl_setting_int("live"), 1);
    unlink(path);
    char buf[2048];
    rl_settings_schema_json(buf, sizeof buf);
    CHECK(strstr(buf, "\"key\":\"live\"") && strstr(buf, "\"apply\":\"live\""));
    rl_settings_reset();
}

TEST(settings_save_creates_the_user_file)
{
    fresh();
    char home[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(home, sizeof home, "%s/rl_save_XXXXXX", tmp && *tmp ? tmp : "/tmp");
    CHECK(mkdtemp(home) != NULL);
    char *old = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    char *oldx = getenv("XDG_DATA_HOME") ? strdup(getenv("XDG_DATA_HOME")) : NULL;
    setenv("HOME", home, 1);
    unsetenv("XDG_DATA_HOME");
    rl_settings_set_app("rltest");
    CHECK(rl_settings_save("gain", "0.75"));
    char file[600];
    CHECK(rl_settings_file(file, sizeof file));
    const char *t = slurp(file);
    CHECK(t != NULL);
    CHECK(strstr(t, "\"gain\": 0.75") != NULL);
    unlink(file);
    char dir[600];
    snprintf(dir, sizeof dir, "%s", file);
    *last_sep(dir) = 0;
    remove_dirs_up_to(dir, home);
    rmdir(home);
    if (old)
        setenv("HOME", old, 1);
    if (oldx)
        setenv("XDG_DATA_HOME", oldx, 1);
    free(old);
    free(oldx);
}

static size_t two_sizes(rl_render_size *out, size_t max)
{
    static const rl_render_size sizes[] = { { 1440, "1440 lines (console)", true }, { 720, "720 lines", false } };
    size_t n = max < 2 ? max : 2;
    for (size_t i = 0; i < n; i++)
        out[i] = sizes[i];
    return n;
}

TEST(render_resolution_is_a_core_setting_any_guest_reads)
{
    rl_settings_reset();
    unsetenv("RELIFT_RENDER_RESOLUTION");
    rl_settings_declare_runtime();
    CHECK_EQ(rl_render_resolution_lines(), 0u);
    CHECK_EQ(rl_setting_int("video.render_resolution"), 0);
    CHECK_EQ(rl_settings_set("video.render_resolution", "-2"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("video.render_resolution", "-1"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_int("video.render_resolution"), -1);
    CHECK_EQ(rl_render_resolution_lines(), 0u);
    CHECK_EQ(rl_settings_set("video.render_resolution", "1080"), RL_SETTING_OK);
    CHECK_EQ(rl_render_resolution_lines(), 1080u);
    setenv("RELIFT_RENDER_RESOLUTION", "720", 1);
    CHECK_EQ(rl_render_resolution_lines(), 720u);
    unsetenv("RELIFT_RENDER_RESOLUTION");
    CHECK_EQ(rl_settings_set("video.render_resolution", "4k"), RL_SETTING_INVALID);
    rl_settings_reset();
}

TEST(render_sizes_are_the_guests_list_and_empty_without_one)
{
    rl_render_size sizes[4];
    rl_render_sizes_register(NULL);
    CHECK_EQ(rl_render_sizes(sizes, 4), 0u);
    rl_render_sizes_register(two_sizes);
    CHECK_EQ(rl_render_sizes(sizes, 4), 2u);
    CHECK_EQ(sizes[0].lines, 1440u);
    CHECK(sizes[0].console && !sizes[1].console);
    CHECK_EQ(sizes[1].lines, 720u);
    rl_render_sizes_register(NULL);
}

static int g_heard;
static char g_heard_key[64];
static void heard(void *user, const char *key)
{
    (void)user;
    g_heard++;
    snprintf(g_heard_key, sizeof g_heard_key, "%s", key);
}

TEST(settings_game_file_over_the_all_games_file)
{
    fresh();
    static const rl_setting_def dev = { .key = "card", .type = RL_SETTING_STRING, .scope = RL_SCOPE_DEVICE };
    CHECK_EQ(rl_settings_declare(&dev, 1), 1);
    char home[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(home, sizeof home, "%s/rl_layers_XXXXXX", tmp && *tmp ? tmp : "/tmp");
    CHECK(mkdtemp(home) != NULL);
    char *old = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    char *oldx = getenv("XDG_DATA_HOME") ? strdup(getenv("XDG_DATA_HOME")) : NULL;
    setenv("HOME", home, 1);
    unsetenv("XDG_DATA_HOME");
    rl_settings_test_all_layer(1);
    rl_settings_set_app("rltest");
    rl_settings_set_game("0100aaaa00000000");
    char all[600], game[600];
    CHECK(rl_settings_all_file(all, sizeof all));
    CHECK(rl_settings_game_file(game, sizeof game));
    CHECK(strstr(game, TSEP "rltest" TSEP "games" TSEP "0100aaaa00000000" TSEP "settings.json") != NULL);
    CHECK(strstr(all, TSEP "rltest" TSEP "settings.json") != NULL);
    CHECK_EQ(rl_settings_watch(heard, NULL), 0);
    g_heard = 0;
    /* the all-games default, then this game's own, which wins */
    CHECK(rl_settings_save_all("scale", "7"));
    CHECK_EQ(rl_setting_int("scale"), 7);
    CHECK_EQ(rl_setting_source_of("scale"), RL_SOURCE_ALL_GAMES);
    CHECK(rl_settings_save("scale", "5"));
    CHECK_EQ(rl_setting_int("scale"), 5);
    CHECK_EQ(rl_setting_source_of("scale"), RL_SOURCE_GAME);
    char t[64];
    CHECK(rl_setting_text("scale", RL_SOURCE_ALL_GAMES, t, sizeof t));
    CHECK(!strcmp(t, "7"));
    CHECK(rl_setting_text("scale", RL_SOURCE_ENV, t, sizeof t));
    CHECK(!strcmp(t, "5"));
    CHECK(rl_setting_text("mode", RL_SOURCE_ENV, t, sizeof t));
    CHECK(!strcmp(t, "low"));
    CHECK(g_heard == 2 && !strcmp(g_heard_key, "scale"));
    /* a setting kept once per computer goes to the all-games file */
    CHECK(rl_settings_save("card", "RTX"));
    CHECK(strstr(slurp(all), "\"card\": \"RTX\"") != NULL);
    CHECK(strstr(slurp(game), "card") == NULL);
    /* Same as all games: the game's own value removed */
    CHECK(rl_settings_save("scale", NULL));
    CHECK_EQ(rl_setting_int("scale"), 7);
    /* a new run reads both files in order */
    CHECK(rl_settings_save("scale", "9"));
    fresh();
    CHECK_EQ(rl_settings_declare(&dev, 1), 1);
    rl_settings_set_app("rltest");
    rl_settings_set_game("0100aaaa00000000");
    char *argv[] = { "x", NULL };
    CHECK_EQ(rl_settings_args(1, argv), 3);
    CHECK_EQ(rl_setting_int("scale"), 9);
    CHECK(!strcmp(rl_setting_str("card"), "RTX"));
    CHECK(rl_setting_text("scale", RL_SOURCE_ALL_GAMES, t, sizeof t) && !strcmp(t, "7"));
    rl_settings_set_game("../x");
    CHECK(rl_settings_game() == NULL);
    rl_settings_test_all_layer(-1);
    unlink(game);
    unlink(all);
    char dir[600];
    snprintf(dir, sizeof dir, "%s", game);
    *last_sep(dir) = 0;
    remove_dirs_up_to(dir, home);
    rmdir(home);
    if (old)
        setenv("HOME", old, 1);
    if (oldx)
        setenv("XDG_DATA_HOME", oldx, 1);
    free(old);
    free(oldx);
}

TEST(settings_registry_audits_player_facing_workarounds)
{
    static const rl_setting_def bad = {
        .key = "test.workaround", .type = RL_SETTING_BOOL, .description = "A workaround for a host bug",
    };
    static const rl_setting_def good = {
        .key = "picture.test", .type = RL_SETTING_BOOL, .description = "It changes the picture from the console's",
    };
    static const rl_setting_def fixes[] = {
        { .key = "test.fix_player", .type = RL_SETTING_BOOL, .kind = RL_SETTING_FIX },
        { .key = "test.fix_advanced", .type = RL_SETTING_BOOL, .kind = RL_SETTING_FIX, .audience = RL_AUDIENCE_ADVANCED },
        { .key = "test.fix_debug", .type = RL_SETTING_BOOL, .kind = RL_SETTING_FIX, .audience = RL_AUDIENCE_DEBUG },
    };
    char reason[256];
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_check_rules(reason, sizeof reason), 0u);
    rl_settings_declare(&bad, 1);
    rl_settings_declare(&good, 1);
    CHECK_EQ(rl_settings_check_rules(reason, sizeof reason), 1u);
    CHECK(strstr(reason, bad.key));
    CHECK_EQ(rl_settings_check_rules(NULL, 0), 1u);
    CHECK_EQ(rl_settings_declare(&fixes[0], 1), -1);
    CHECK_EQ(rl_settings_declare(&fixes[1], 1), -1);
    CHECK_EQ(rl_settings_declare(&fixes[2], 1), 1);
    CHECK(rl_settings_def(fixes[0].key) == NULL);
    CHECK(rl_settings_def(fixes[1].key) == NULL);
    CHECK(rl_settings_def(fixes[2].key) != NULL);
    CHECK_EQ(rl_settings_check_rules(NULL, 0), 1u);
    rl_settings_reset();
}

TEST(settings_registry_lists_its_declarations)
{
    fresh();
    CHECK_EQ(rl_settings_count(), NDEFS);
    CHECK(!strcmp(rl_settings_def_at(0)->key, "hud"));
    CHECK(rl_settings_def_at(NDEFS) == NULL);
    CHECK(rl_settings_def("gain")->type == RL_SETTING_FLOAT);
    CHECK(rl_settings_def("nope") == NULL);
    setenv("RL_TEST_NAME", "env", 1);
    CHECK_EQ(rl_setting_source_of("name"), RL_SOURCE_ENV);
    char t[32];
    CHECK(rl_setting_text("name", RL_SOURCE_GAME, t, sizeof t) && !strcmp(t, "anon"));
    unsetenv("RL_TEST_NAME");
}

TEST(settings_android_has_no_all_games_layer)
{
    fresh();
    rl_settings_test_all_layer(0);
    char home[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(home, sizeof home, "%s/rl_mobile_XXXXXX", tmp && *tmp ? tmp : "/tmp");
    CHECK(mkdtemp(home) != NULL);
    char *old = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    char *oldx = getenv("XDG_DATA_HOME") ? strdup(getenv("XDG_DATA_HOME")) : NULL;
    setenv("HOME", home, 1);
    unsetenv("XDG_DATA_HOME");
    rl_settings_set_app("relift");
    rl_settings_set_game("0100aaaa00000000");
    char all[600], game[600], user[600];
    CHECK(!rl_settings_all_file(all, sizeof all));
    CHECK(rl_settings_game_file(game, sizeof game));
    CHECK(rl_settings_user_file(user, sizeof user));
    CHECK(!strcmp(game, user));
    char app_dir[512], watched[600];
    CHECK(rl_settings_user_dir(app_dir, sizeof app_dir, "relift"));
    snprintf(watched, sizeof watched, "%s" TSEP "settings.json", app_dir);
    CHECK(!strcmp(watched, game));
    rl_settings_declare_runtime();
    const char *companion = "display.second_screen_black";
    const rl_setting_def *def = rl_settings_def(companion);
    CHECK(def != NULL);
    CHECK_EQ(def->scope, RL_SCOPE_GAME);
    CHECK_EQ(def->hosts, RL_HOST_ANDROID);
    CHECK(!rl_setting_bool(companion));
    CHECK(rl_settings_save(companion, "true"));
    CHECK(strstr(slurp(watched), "\"display.second_screen_black\": true") != NULL);
    /* an all-games save is the app's own (per game) save, and only one file is read */
    CHECK(rl_settings_save_all("scale", "7"));
    CHECK_EQ(rl_setting_source_of("scale"), RL_SOURCE_GAME);
    char *argv[] = { "x", NULL };
    fresh();
    rl_settings_set_app("relift");
    CHECK_EQ(rl_settings_args(1, argv), 2);
    CHECK_EQ(rl_setting_source_of("scale"), RL_SOURCE_GAME);
    CHECK(rl_setting_bool(companion));
    CHECK(rl_settings_save(companion, "false"));
    CHECK(!rl_setting_bool(companion));
    char gdir[700];
    snprintf(gdir, sizeof gdir, "%s/games", app_dir);
    CHECK(access(gdir, F_OK) != 0);
    unlink(user);
    char dir[600];
    snprintf(dir, sizeof dir, "%s", user);
    *last_sep(dir) = 0;
    remove_dirs_up_to(dir, home);
    rmdir(home);
    rl_settings_test_all_layer(-1);
    if (old)
        setenv("HOME", old, 1);
    if (oldx)
        setenv("XDG_DATA_HOME", oldx, 1);
    free(old);
    free(oldx);
}

TEST(settings_a_game_with_no_app_name_keeps_its_settings_in_relift_s_folder)
{
    fresh();
    rl_settings_test_all_layer(1);
    char home[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(home, sizeof home, "%s/rl_noapp_XXXXXX", tmp && *tmp ? tmp : "/tmp");
    CHECK(mkdtemp(home) != NULL);
    char *old = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    char *oldx = getenv("XDG_DATA_HOME") ? strdup(getenv("XDG_DATA_HOME")) : NULL;
    setenv("HOME", home, 1);
    unsetenv("XDG_DATA_HOME");
    CHECK(rl_settings_app() == NULL);
    rl_settings_set_game("gba-AXYE");
    char game[600], all[600];
    CHECK(rl_settings_game_file(game, sizeof game));
    CHECK(rl_settings_all_file(all, sizeof all));
    CHECK(strstr(game, TSEP "relift" TSEP "games" TSEP "gba-AXYE" TSEP "settings.json") != NULL);
    CHECK(rl_settings_save("scale", "5"));
    CHECK(strstr(slurp(game), "\"scale\": 5") != NULL);
    CHECK(rl_settings_app() == NULL);
    unlink(game);
    char dir[600];
    snprintf(dir, sizeof dir, "%s", game);
    *last_sep(dir) = 0;
    remove_dirs_up_to(dir, home);
    rmdir(home);
    rl_settings_test_all_layer(-1);
    if (old)
        setenv("HOME", old, 1);
    if (oldx)
        setenv("XDG_DATA_HOME", oldx, 1);
    free(old);
    free(oldx);
}

TEST(a_placed_enum_shows_the_games_choice_words)
{
    rl_settings_reset();
    static const char *const words[] = { "Gentle", "", "Wild" };
    CHECK_EQ(rl_settings_place_choice_labels("mode", words, 3), -1);
    CHECK_EQ(rl_settings_place("mode", "Debug", NULL, 1, NULL, NULL), 0);
    CHECK_EQ(rl_settings_place_choice_labels("mode", words, 3), 0);
    CHECK_EQ(rl_settings_declare(g_defs, NDEFS), (int)NDEFS);
    const rl_setting_def *d = rl_settings_def("mode");
    CHECK(d && d->choice_labels && !strcmp(d->choice_labels[0], "Gentle") &&
          !strcmp(d->choice_labels[1], d->choices[1]) && !strcmp(d->choice_labels[2], "Wild"));
    CHECK_EQ(rl_settings_place("scale", "Debug", NULL, 2, NULL, NULL), 0);
    CHECK_EQ(rl_settings_place_choice_labels("scale", words, 2), 0);
    d = rl_settings_def("scale");
    CHECK(d && !d->choice_labels);
    rl_settings_reset();
}

TEST(settings_frame_generation_offers_only_what_one_made_frame_gives)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_setting_choice("video.frame_generation", "2x"), 2);
    CHECK(rl_setting_choice("video.frame_generation", "3x") < 0);
    CHECK(rl_setting_choice("video.frame_generation", "8x") < 0);
    CHECK_EQ(rl_settings_set("video.frame_generation", "4x"), RL_SETTING_INVALID);
    rl_settings_reset();
}
