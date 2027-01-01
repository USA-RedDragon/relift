/**
 * @file test_menu.c
 * @brief The shared pause sheet and settings screen (menu.h): rows come from the schema, hosts and audiences hide
 * rows, keyboard and controller navigation, choices save, the all-games default, rebinding, the restart message, a
 * game with no console mode, and drawing at the desktop, small window, Thor and phone sizes.
 */
#include "runner.h"

#include <relift/appinfo.h>
#include <relift/audio.h>
#include <relift/frame.h>
#include <relift/menu.h>
#include <relift/scene_upscale.h>
#include <relift/upscale.h>
#include <relift/padart.h>
#include <relift/ports.h>
#include <relift/post.h>
#include <relift/settings.h>

#include "menu_int.h"
#include "menu_input.h"
#include "menu_wire.h"
#include "png.h"
#include "zip.h"
#include "present.h"
#include "ttf.h"
#include "gpucaps.h"
#include "hwprofile_int.h"
#include "pipeline_list.h"
#include "vkdev.h"
#include "warmup_int.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char g_rows[64][128];
static char g_title[192];
static uint32_t g_n;

static void look(void) { g_n = rl_menu_test_rows(g_title, sizeof g_title, g_rows, 64); }

static int find(const char *t)
{
    look();
    for (uint32_t i = 0; i < g_n; i++)
        if (!strcmp(g_rows[i], t))
            return (int)i;
    return -1;
}

static int g_closed = -1, g_restarts, g_closes;
static char g_action[64];
static void closed(int next) { g_closed = next; g_closes++; }
static void restart(void) { g_restarts++; }
static void action(const char *id) { snprintf(g_action, sizeof g_action, "%s", id); }
static const rl_menu_host k_host = { .closed = closed, .restart = restart, .action = action };

static const char *const g_console_modes[] = { "handheld", "docked" };
static const char *const g_console_labels[] = { "Handheld mode", "TV mode (docked)" };
static const rl_setting_def k_console = { .key = "system.console_mode", .type = RL_SETTING_ENUM, .label = "Console mode",
                                          .apply = RL_APPLY_LIVE, .choices = g_console_modes, .nchoices = 2,
                                          .page = "Graphics", .order = 45, .choice_labels = g_console_labels };

static const rl_port_decl *g_fresh_port;

/** @brief A fresh registry and menu in a scratch home; switch_guest also declares the Switch-only console mode. */
static void fresh(bool switch_guest, const char *home_tag)
{
    rl_menu_reset();
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_report_info("guest", switch_guest ? "switch" : "gba");
    if (switch_guest)
        CHECK_EQ(rl_settings_declare(&k_console, 1), 1);
    static const rl_control_decl ctl[] = { { "a", RL_CONTROL_BUTTON, "key:l,key:space,gamepad:east", NULL },
                                           { "b", RL_CONTROL_BUTTON, "key:k,gamepad:south", NULL } };
    static const rl_port_decl port = { "p1", "pad", 2, ctl };
    rl_ports_reset();
    rl_ports_declare(g_fresh_port ? g_fresh_port : &port, 1);
    char home[512];
    snprintf(home, sizeof home, "%s/rl_menu_%s_%d", t_tmpdir(), home_tag, (int)getpid());
    setenv("HOME", home, 1);
    unsetenv("XDG_DATA_HOME");
    rl_settings_test_all_layer(1);
    rl_settings_set_app("rlmenutest");
    rl_settings_set_game("gba-TEST");
    rl_menu_set_host(&k_host);
    rl_menu_set_game("Pocket Hero Adventure", "Nintendo Switch, version 1.2.0", NULL, 0, 0);
    rl_menu_view(1920, 1080, 0);
    g_closed = -1;
    g_closes = 0;
    g_restarts = 0;
    g_action[0] = 0;
}

static void cleanup(void)
{
    g_fresh_port = NULL;
    char f[600];
    if (rl_settings_game_file(f, sizeof f))
        unlink(f);
    if (rl_settings_all_file(f, sizeof f))
        unlink(f);
    rl_settings_test_all_layer(-1);
    rl_menu_reset();
    rl_settings_reset();
}

static void license_fixture(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/menu-notices-%d-XXXXXX", t_tmpdir(), (int)getpid());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    FILE *f = fdopen(fd, "wb");
    CHECK(f != NULL);
    fputs("Relift runtime source-component notices\nRuntime notice format: 1\n\n"
          "===== Custom font =====\nGroup: Game fonts\nLicense: OFL\n\nFull font notice.\n\n"
          "===== Custom shader =====\nGroup: Screen shaders\nLicense: MIT\n\n", f);
    for (int i = 0; i < 120; i++)
        fprintf(f, "Notice paragraph %d with the full conditions and copyright.\n\n", i);
    fputs("===== Newly audited library =====\nSource in relift: example/NOTICE\n\nFull library notice.\n"
          "\n---- End of relift runtime notices ----\n", f);
    CHECK_EQ(fclose(f), 0);
    bool loaded = rl_menu_load_notices(path);
    unlink(path);
    CHECK(loaded);
}

TEST(menu_licenses_is_a_settings_page)
{
    fresh(false, "licenses_page");
    const char *names[PAGES_MAX];
    int n = rl_menu_pages(names, PAGES_MAX);
    CHECK(n > 0 && !strcmp(names[n - 1], "Licenses"));
    CHECK(rl_menu_show_page("Licenses"));
    look();
    CHECK(!strcmp(g_title, "Licenses"));
    cleanup();
}

TEST(menu_licenses_keeps_its_sidebar_item_when_mods_add_pages)
{
    fresh(false, "licenses_sidebar_capacity");
    enum { EXTRA_PAGES = 20 };
    char keys[EXTRA_PAGES][24], titles[EXTRA_PAGES][24];
    rl_setting_def defs[EXTRA_PAGES];
    for (int i = 0; i < EXTRA_PAGES; i++) {
        snprintf(keys[i], sizeof keys[i], "extra.%d", i);
        snprintf(titles[i], sizeof titles[i], "Extra page %d", i);
        defs[i] = (rl_setting_def){ .key = keys[i], .type = RL_SETTING_BOOL, .label = "Enabled", .page = titles[i] };
    }
    CHECK_EQ(rl_settings_declare(defs, EXTRA_PAGES), EXTRA_PAGES);
    CHECK(rl_menu_show_page("Licenses"));
    CHECK(!strcmp(rl_menu_page_title("Licenses"), "Licenses"));
    look();
    CHECK(!strcmp(g_title, "Licenses"));
    cleanup();
}

TEST(menu_licenses_uses_groups_and_components_from_the_file)
{
    fresh(false, "licenses_file");
    CHECK(rl_menu_show_page("Licenses"));
    license_fixture();
    CHECK(find("Screen shaders") == 0 && find("Custom shader") == 1);
    CHECK(find("Game fonts") == 2 && find("Custom font") == 3);
    CHECK(find("Game components") == 4 && find("Newly audited library") == 5);
    rl_menu_nav(RL_MENU_ACCEPT);
    look();
    CHECK(!strcmp(g_title, "Custom shader"));
    rl_menu_nav(RL_MENU_BACK);
    CHECK_EQ(rl_menu_test_focus(), 1);
    CHECK(find("Custom shader") == 1 && !strcmp(g_title, "Licenses"));
    cleanup();
}

TEST(menu_licenses_reader_scrolls_to_both_bounds)
{
    fresh(false, "licenses_scroll");
    license_fixture();
    CHECK(rl_menu_show_page("Licenses"));
    rl_menu_view(390, 844, 0);
    rl_menu_nav(RL_MENU_ACCEPT);
    uint32_t w, h;
    int32_t dirty[4];
    CHECK(rl_menu_pixels(&w, &h, dirty));
    float max = 0;
    CHECK_EQ(rl_menu_test_notice_scroll(&max), 0);
    CHECK(max > 0);
    rl_menu_nav(RL_MENU_DOWN);
    CHECK(rl_menu_test_notice_scroll(NULL) > 0);
    rl_menu_pointer(0, 140, 400);
    rl_menu_pointer(1, 140, 300);
    rl_menu_pointer(2, 140, 300);
    CHECK(rl_menu_test_notice_scroll(NULL) >= 100);
    rl_menu_wheel(100000);
    CHECK_EQ(rl_menu_test_notice_scroll(NULL), max);
    rl_menu_wheel(-100000);
    CHECK_EQ(rl_menu_test_notice_scroll(NULL), 0);
    rl_menu_nav(RL_MENU_UP);
    CHECK_EQ(rl_menu_test_notice_scroll(NULL), 0);
    cleanup();
}

TEST(menu_licenses_reader_wraps_a_long_utf8_subtitle)
{
    char subtitle[401];
    for (int i = 0; i < 200; i++)
        memcpy(subtitle + i * 2, "\xc3\xa9", 2);
    subtitle[400] = 0;
    rl_notice doc = { .title = "Fixture", .license = "\xc3\xa9", .body = "Text.", .body_len = 5 };
    rl_menu_model m = { .w = 390, .h = 844, .notices.items = &doc, .notice_reader = true, .notice_link = -1 };
    m.cv = (rl_tp_canvas){ .w = m.w, .h = m.h, .px = calloc((size_t)m.w * m.h, 4) };
    CHECK(m.cv.px);
    rl_menu_draw_notices(&m);
    float single_line_top = m.notice_top;
    doc.license = subtitle;
    rl_menu_draw_notices(&m);
    free(m.cv.px);
    CHECK(m.notice_top > single_line_top + 22);
}

TEST(menu_licenses_portrait_reader_does_not_draw_partial_lines_at_the_bottom)
{
    char body[1201];
    for (int i = 0; i < 100; i++)
        memcpy(body + i * 12, "gggggggggg\n\n", 12);
    body[1200] = 0;
    rl_notice doc = { .title = "Fixture", .license = "MIT", .body = body, .body_len = strlen(body) };
    rl_menu_model m = { .w = 390, .h = 844, .dark = true, .notices.items = &doc,
                        .notice_reader = true, .notice_link = -1 };
    m.cv = (rl_tp_canvas){ .w = m.w, .h = m.h, .px = calloc((size_t)m.w * m.h, 4) };
    CHECK(m.cv.px);
    bool line_on_border = false;
    for (int offset = 0; offset < 26; offset++) {
        m.notice_y = (float)offset;
        rl_menu_draw_notices(&m);
        for (int y = (int)m.notice_bottom - 22; y < (int)m.notice_bottom - 2; y++)
            for (int x = 26; x < 343; x++) {
                const uint8_t *px = m.cv.px + ((size_t)y * m.w + (size_t)x) * 4;
                line_on_border |= px[0] > 150 && px[1] > 150 && px[2] > 150;
            }
    }
    CHECK(m.notice_max > 0);
    m.notice_y = m.notice_max;
    rl_menu_draw_notices(&m);
    bool last_line_visible = false;
    for (int y = (int)m.notice_bottom - 43; y < (int)m.notice_bottom - 17; y++)
        for (int x = 26; x < 343; x++) {
            const uint8_t *px = m.cv.px + ((size_t)y * m.w + (size_t)x) * 4;
            last_line_visible |= px[0] > 150 && px[1] > 150 && px[2] > 150;
        }
    free(m.cv.px);
    CHECK(!line_on_border);
    CHECK(last_line_visible);
}

TEST(menu_licenses_reader_does_not_draw_partial_edge_lines_while_scrolling)
{
    char body[1201];
    for (int i = 0; i < 100; i++)
        memcpy(body + i * 12, "gggggggggg\n\n", 12);
    body[1200] = 0;
    rl_notice doc = { .title = "Fixture", .license = "MIT", .body = body, .body_len = strlen(body) };
    const uint32_t sizes[][2] = {{ 390, 844 }, {1280, 800}};
    for (size_t k = 0; k < 2; k++) {
        rl_menu_model m = { .w = sizes[k][0], .h = sizes[k][1], .dark = true, .notices.items = &doc,
                            .notice_reader = true, .notice_link = -1 };
        m.cv = (rl_tp_canvas){ .w = m.w, .h = m.h, .px = calloc((size_t)m.w * m.h, 4) };
        CHECK(m.cv.px);
        bool line_on_border = false;
        for (int offset = 1; offset < 41; offset++) {
            m.notice_y = (float)offset;
            rl_menu_draw_notices(&m);
            for (int y = (int)m.notice_top + 2; y < (int)m.notice_bottom - 2; y++)
                for (int x = k ? 300 : 30; x < (k ? 520 : 343); x++) {
                    if (y >= (int)m.notice_top + (k ? 19 : 14) && y < (int)m.notice_bottom - (k ? 26 : 22))
                        continue;
                    const uint8_t *px = m.cv.px + ((size_t)y * m.w + (size_t)x) * 4;
                    line_on_border |= px[0] > 150 && px[1] > 150 && px[2] > 150;
                }
        }
        free(m.cv.px);
        CHECK(!line_on_border);
    }
}

TEST(menu_licenses_explains_a_missing_notice_file)
{
    fresh(false, "licenses_missing");
    CHECK(!rl_menu_load_notices(""));
    CHECK(rl_menu_show_page("Licenses"));
    CHECK(find("The bundled license notices file is missing.") >= 0);
    cleanup();
}

TEST(menu_licenses_rejects_non_utf8_before_drawing)
{
    fresh(false, "licenses_invalid");
    const char malformed[] = "===== Local notice =====\n\nText \x80\x80\x80\x80\x80\n";
    CHECK(!rl_menu_set_notices(malformed, sizeof malformed - 1));
    CHECK(rl_menu_show_page("Licenses"));
    CHECK(find("The bundled license notices could not be read.") >= 0);
    cleanup();
}

static void check_long_invalid_notice(const char *prefix)
{
    fresh(false, "licenses_invalid_run");
    char text[4096];
    size_t n = strlen(prefix);
    memcpy(text, prefix, n);
    memset(text + n, 0x80, sizeof text - n - 1);
    text[sizeof text - 1] = '\n';
    CHECK(!rl_menu_set_notices(text, sizeof text));
    cleanup();
}

TEST(menu_licenses_rejects_a_long_non_utf8_run_in_metadata)
{
    check_long_invalid_notice("===== Fixture =====\nLicense: MIT ");
}

TEST(menu_licenses_rejects_a_long_non_utf8_run_in_body)
{
    check_long_invalid_notice("===== Fixture =====\n\nNotice body ");
}

TEST(menu_licenses_rejects_a_header_without_any_body)
{
    fresh(false, "licenses_header_only");
    const char text[] = "===== Header without body =====\n";
    CHECK(!rl_menu_set_notices(text, sizeof text - 1));
    cleanup();
}

TEST(menu_licenses_rejects_a_truncated_legacy_body_line)
{
    fresh(false, "licenses_legacy_truncation");
    const char text[] = "===== Notice =====\n\nExpected more tex";
    CHECK(!rl_menu_set_notices(text, sizeof text - 1));
    cleanup();
}

TEST(menu_licenses_rejects_an_empty_section)
{
    fresh(false, "licenses_empty");
    const char text[] = "===== No notice here =====\nGroup: Game fonts\n\n";
    CHECK(!rl_menu_set_notices(text, sizeof text - 1));
    CHECK(rl_menu_show_page("Licenses"));
    CHECK(find("The bundled license notices could not be read.") >= 0);
    cleanup();
}

TEST(menu_licenses_rejects_back_to_back_headers)
{
    fresh(false, "licenses_adjacent");
    const char text[] = "===== Empty =====\n===== Has a body =====\n\nContents.\n";
    CHECK(!rl_menu_set_notices(text, sizeof text - 1));
    cleanup();
}

TEST(menu_licenses_rejects_a_truncated_versioned_notice_file)
{
    fresh(false, "licenses_truncated");
    const char text[] = "Relift runtime source-component notices\nRuntime notice format: 1\n\n"
                        "===== First =====\n\nA complete body line with more text to follow.\n";
    CHECK(!rl_menu_set_notices(text, sizeof text - 1));
    cleanup();
}

static const char crlf_framed[] = "Relift runtime source-component notices\r\nRuntime notice format: 1\r\n\r\n"
                                  "===== Fixture =====\r\nLicense: MIT\r\n\r\nFirst line.\r\nSecond line.\r\n"
                                  "---- End of relift runtime notices ----\r\n";

TEST(menu_licenses_strips_framing_and_normalizes_the_body_of_complete_crlf)
{
    rl_notices notices = { 0 };
    CHECK(rl_notices_parse(&notices, crlf_framed, sizeof crlf_framed - 1));
    const char expected[] = "First line.\nSecond line.\n";
    CHECK_EQ(notices.items[0].body_len, sizeof expected - 1);
    CHECK(!memcmp(notices.items[0].body, expected, sizeof expected - 1));
    rl_notices_parse(&notices, NULL, 0);
}

TEST(menu_licenses_rejects_crlf_cut_off_at_a_complete_line)
{
    rl_notices notices = { 0 };
    size_t len = (size_t)(strstr(crlf_framed, "---- End") - crlf_framed);
    bool valid = rl_notices_parse(&notices, crlf_framed, len);
    rl_notices_parse(&notices, NULL, 0);
    CHECK(!valid);
}

static const char markdown_notices[] =
    "# Third-party licenses\n\nText outside the generated section.\n\n"
    "<!-- docgen:output exec=\"scripts/licenses/render.sh\" code=false -->\n"
    "<!-- relift:component screen-shaders 57 4568c3c8d423df9d84cbc4e22b6a64b3d971932df2bae58bcf9f5adf6141f7ff -->\n"
    "## screen-shaders\n\nName: Filter Collection\nVersion: 1.2\nSPDX: MIT\n"
    "Source: https://example.org/filters\nArtifacts: cli, runtime\n\n"
    "````text\nPermission.\n## Not a heading\n```\n<!-- /docgen:output -->\n````\n"
    "<!-- relift:end-component screen-shaders -->\n\n"
    "<!-- relift:component launcher-ui 11 b7fc5efed2858abda16234d0640a733c8185c6262b32d7704c7ecfe33bb8a0a0 -->\n"
    "## launcher-ui\n\nName: Launcher only\nVersion: 3\nSPDX: MIT\n"
    "Source: https://example.org/launcher\nArtifacts: launcher\n\n```text\nSome text.\n```\n"
    "<!-- relift:end-component launcher-ui -->\n\n"
    "## Relift CLI Rust dependencies\n\nInventory: cargo\n\n"
    "<!-- relift:cargo-identities-v1 cli-cargo-identities 3 ca3d163bab055381827226140568f3bef7eaac187cebd76878e0b63e9e442356 -->\n"
    "<!--\n{}\n-->\n<!-- relift:end-cargo-identities-v1 cli-cargo-identities -->\n\n"
    "| Name | Version | License expression | Release targets | Full texts |\n| --- | --- | --- | --- | --- |\n\n"
    "<!-- relift:original cli-text-001 rust 47 94218d7fbe2204e92b185ef02a95546154b7c622656e62b8071c4a8c63eaf8ff none -->\n"
    "<!-- relift:rust-text cli-text-001 47 94218d7fbe2204e92b185ef02a95546154b7c622656e62b8071c4a8c63eaf8ff -->\n"
    "### cli text 001\n\nSources: LICENSE-MIT\n\n"
    "````text\n## not-a-component\n<!-- /docgen:output -->\n```\n````\n"
    "<!-- /docgen:output -->\n";

TEST(menu_licenses_reads_the_canonical_fenced_markdown)
{
    static const char expected[] = "Permission.\n## Not a heading\n```\n<!-- /docgen:output -->\n";
    rl_notices notices = { 0 };
    CHECK(rl_notices_parse(&notices, markdown_notices, sizeof markdown_notices - 1));
    CHECK_EQ(notices.count, 1);
    const rl_notice *doc = &notices.items[0];
    CHECK(!strcmp(doc->title, "Filter Collection"));
    CHECK(!strcmp(doc->license, "MIT"));
    CHECK_EQ(doc->group, NOTICE_SHADERS);
    CHECK_EQ(doc->body_len, sizeof expected - 1);
    CHECK(!memcmp(doc->body, expected, sizeof expected - 1));
    CHECK_EQ(doc->nlinks, 1);
    CHECK(!strcmp(notices.links[doc->first_link].url, "https://example.org/filters"));
    rl_notices_parse(&notices, NULL, 0);
}

static bool parse_notice_fixture(const char *text)
{
    rl_notices notices = { 0 };
    bool valid = rl_notices_parse(&notices, text, strlen(text));
    rl_notices_parse(&notices, NULL, 0);
    return valid;
}

#define NOTICE_PART(name, text) static const char cargo_fixture_##name[] = text;
#define NOTICE_FIXTURE(name, expected, text)                                              \
    TEST(menu_licenses_cargo_##name)                                                      \
    {                                                                                   \
        char page[4096];                                                                \
        int size = snprintf(page, sizeof page, "%s%s%s", cargo_fixture_prefix, text,     \
                            cargo_fixture_suffix);                                      \
        CHECK(size > 0 && (size_t)size < sizeof page);                                   \
        CHECK_EQ(parse_notice_fixture(page), expected);                                 \
    }
#include "fixtures/cargo-identity-frames.inc"
#undef NOTICE_FIXTURE
#undef NOTICE_PART

TEST(menu_licenses_rejects_a_truncated_cargo_frame)
{
    char edited[sizeof markdown_notices];
    memcpy(edited, markdown_notices, sizeof edited);
    char *marker = strstr(edited, "<!-- relift:end-cargo-identities-v1 ");
    CHECK(marker);
    memmove(marker, strchr(marker, '\n') + 1, strlen(strchr(marker, '\n') + 1) + 1);
    CHECK(!parse_notice_fixture(edited));
}

TEST(menu_licenses_rejects_bad_hashes_on_inventory_frames)
{
    static const char *markers[] = {
        "<!-- relift:cargo-identities-v1 cli-cargo-identities 3 ",
        "<!-- relift:rust-text cli-text-001 47 ",
    };
    for (size_t i = 0; i < sizeof markers / sizeof *markers; i++) {
        char edited[sizeof markdown_notices];
        memcpy(edited, markdown_notices, sizeof edited);
        char *marker = strstr(edited, markers[i]);
        CHECK(marker);
        marker[strlen(markers[i])] = '0';
        CHECK(!parse_notice_fixture(edited));
    }
}

TEST(menu_licenses_reads_the_generated_notice_page)
{
    const char *path = getenv("RELIFT_NOTICE_MARKDOWN");
    if (!path)
        return; /* The normal fixture above covers the same format without external inputs. */
    FILE *file = fopen(path, "rb");
    CHECK(file);
    CHECK_EQ(fseek(file, 0, SEEK_END), 0);
    long len = ftell(file);
    CHECK(len > 0 && (unsigned long)len < RL_NOTICES_LIMIT);
    rewind(file);
    char *text = malloc((size_t)len + 1);
    CHECK(text);
    CHECK_EQ(fread(text, 1, (size_t)len, file), (size_t)len);
    fclose(file);
    text[len] = '\0';
    CHECK(strstr(text, "<!-- relift:cargo-identities-v1 "));
    CHECK(strstr(text, "<!-- relift:rust-text "));
    bool valid = parse_notice_fixture(text);
    free(text);
    CHECK(valid);
}

TEST(menu_licenses_rejects_markdown_cut_off_after_a_complete_component)
{
    size_t length = sizeof markdown_notices - sizeof "<!-- /docgen:output -->\n";
    rl_notices notices = { 0 };
    bool valid = rl_notices_parse(&notices, markdown_notices, length);
    rl_notices_parse(&notices, NULL, 0);
    CHECK(!valid);
}

TEST(menu_licenses_rejects_a_body_of_only_unicode_whitespace)
{
    static const char text[] = "===== Fixture =====\n\n\xc2\xa0\xc2\xa0\n";
    rl_notices notices = { 0 };
    bool valid = rl_notices_parse(&notices, text, sizeof text - 1);
    rl_notices_parse(&notices, NULL, 0);
    CHECK(!valid);
}

static void check_notice_repeat_stops_on_pointer_exit(bool sidebar)
{
    fresh(false, sidebar ? "licenses_repeat_sidebar" : "licenses_repeat_arrow");
    license_fixture();
    CHECK(rl_menu_show_page("Licenses"));
    if (!sidebar)
        rl_menu_view(390, 844, 0);
    rl_menu_nav(RL_MENU_ACCEPT);
    uint32_t w, h;
    int32_t dirty[4];
    CHECK(rl_menu_pixels(&w, &h, dirty));
    CHECK(rl_menu_reading_notice());
    rl_menu_repeat repeat = { 0 };
    CHECK_EQ(rl_menu_notice_stick(&repeat, 42, 32000, 100), RL_MENU_DOWN);
    float x = sidebar ? 31 : 24, y = sidebar ? 112 : 35;
    rl_menu_pointer(0, x, y);
    rl_menu_pointer(2, x, y);
    CHECK(!rl_menu_reading_notice());
    CHECK(rl_menu_tick(&repeat, 600) < 0 && repeat.deadline == 0);
    cleanup();
}

TEST(menu_licenses_right_stick_stops_repeating_after_the_back_arrow)
{
    check_notice_repeat_stops_on_pointer_exit(false);
}

TEST(menu_licenses_right_stick_stops_repeating_after_a_sidebar_click)
{
    check_notice_repeat_stops_on_pointer_exit(true);
}

TEST(menu_pause_sheet_and_its_console_mode_switch_only_for_a_game_with_one)
{
    fresh(false, "pause");
    rl_menu_open(RL_MENU_PAUSE, false);
    look();
    CHECK(!strcmp(g_title, "Paused"));
    CHECK(find("Resume") == 0 && find("Settings") == 1 && find("Fullscreen") >= 0 && find("Leave game") >= 0);
    CHECK(find("Switch to TV mode") < 0);
    CHECK(!rl_menu_toggle_console_mode());
    fresh(true, "pause2");
    rl_menu_open(RL_MENU_PAUSE, false);
    CHECK(find("Switch to TV mode") == 2);
    /* it opens on Settings; one step down is the console mode */
    CHECK_EQ(rl_menu_test_focus(), 1);
    rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(rl_setting_enum("system.console_mode"), 1u);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    CHECK(rl_menu_toggle_console_mode());
    CHECK_EQ(rl_setting_enum("system.console_mode"), 0u);
    cleanup();
}

TEST(menu_a_non_switch_game_lists_no_console_mode_row)
{
    fresh(false, "gba");
    rl_menu_open(RL_MENU_SETTINGS, false);
    look();
    CHECK(!strcmp(g_title, "Graphics"));
    CHECK(find("Console mode") < 0);
    /* shader math is for the guests that translate GPU programs */
    CHECK(find("Vertical sync") >= 0 && find("Shader math") < 0 && find("Frame limit") >= 0);
    for (int p = 0; p < 12; p++, rl_menu_nav(RL_MENU_NEXT))
        CHECK(find("Game name language") < 0);
    fresh(true, "sw");
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(find("Console mode") >= 0 && find("Shader math") >= 0);
    cleanup();
}

TEST(menu_rows_follow_hosts_and_audiences_from_the_schema)
{
    fresh(false, "hosts");
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(find("Fullscreen") >= 0 && find("Window size") >= 0);
    char cards[2][128];
    CHECK((find("Graphics card") >= 0) == (rl_gpu_names(cards, 2) >= 2));
    CHECK(find("GPU driver") < 0);
    rl_menu_set_host_kind(RL_HOST_ANDROID, false);
    CHECK(find("Fullscreen") < 0 && find("GPU driver") >= 0);
    /* debug settings never show, advanced ones only on the Advanced page */
    rl_menu_set_host_kind(RL_HOST_DESKTOP, true);
    static const rl_setting_def advanced = {
        .key = "test.advanced", .type = RL_SETTING_BOOL, .label = "Advanced fixture", .audience = RL_AUDIENCE_ADVANCED,
    };
    CHECK_EQ(rl_settings_declare(&advanced, 1), 1);
    bool saw_advanced = false;
    for (int p = 0; p < 12; p++) {
        CHECK(find("Present trace") < 0 && find("RenderDoc capture") < 0 && find("Frame stats") < 0);
        CHECK(find("Text entry panel") < 0 && find("Frame rate cap") < 0);
        const bool on_advanced = !strcmp(g_title, "Advanced");
        CHECK((find("Advanced fixture") >= 0) == on_advanced);
        saw_advanced |= on_advanced;
        rl_menu_nav(RL_MENU_NEXT);
    }
    CHECK(saw_advanced);
    cleanup();
}

static uint32_t monitor_choices(const char *key, char (*values)[128], char (*labels)[128], uint32_t max)
{
    if (strcmp(key, "video.fullscreen_display") || max < 2)
        return 0;
    values[0][0] = 0;
    snprintf(labels[0], 128, "Automatic");
    snprintf(values[1], 128, "Side TV");
    snprintf(labels[1], 128, "Side TV");
    return 2;
}

TEST(menu_fullscreen_monitor_selection_is_saved)
{
    fresh(false, "monitor");
    static const rl_menu_host host = { .choices = monitor_choices };
    rl_menu_set_host(&host);
    rl_menu_open(RL_MENU_SETTINGS, false);
    int at = find("Fullscreen monitor");
    CHECK(at >= 0);
    for (int i = 0; i < 25 && rl_menu_test_focus() != at; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), at);
    rl_menu_nav(RL_MENU_ACCEPT);
    int display = find("Side TV");
    CHECK(display >= 0);
    for (int i = 0; i < 10 && rl_menu_test_focus() != display; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), display);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK(!strcmp(rl_setting_str("video.fullscreen_display"), "Side TV"));
    rl_menu_set_host_kind(RL_HOST_ANDROID, false);
    CHECK(find("Fullscreen monitor") < 0);
    cleanup();
}

TEST(menu_a_mods_own_rows_show_under_their_section_only_while_the_mod_is_on)
{
    fresh(false, "modrows");
    static const char *const pace[] = { "off", "every" };
    static const rl_setting_def defs[] = {
        { .key = "mod.recorder", .type = RL_SETTING_BOOL, .label = "Recorder", .apply = RL_APPLY_LIVE },
        { .key = "record_pace", .type = RL_SETTING_ENUM, .label = "Drift correction", .apply = RL_APPLY_LIVE,
          .choices = pace, .nchoices = 2, .page = "Debug", .order = 20, .section = "Input recording",
          .owner = "recorder" },
        { .key = "record_now", .type = RL_SETTING_BOOL, .label = "Record input", .apply = RL_APPLY_LIVE,
          .page = "Debug", .order = 10, .section = "Input recording", .owner = "recorder" },
        { .key = "god_mode", .type = RL_SETTING_BOOL, .label = "Debug tools", .apply = RL_APPLY_LIVE,
          .page = "Debug", .order = 1 },
    };
    CHECK_EQ(rl_settings_declare(defs, 4), 4);
    rl_menu_open(RL_MENU_SETTINGS, false);
    for (int p = 0; p < 16 && strcmp(g_title, "Debug"); p++) {
        look();
        if (strcmp(g_title, "Debug"))
            rl_menu_nav(RL_MENU_NEXT);
    }
    CHECK(!strcmp(g_title, "Debug"));
    /* the mod is off: its rows and their heading are not there, the page's own row is */
    CHECK(find("Debug tools") >= 0);
    CHECK(find("Record input") < 0 && find("Drift correction") < 0 && find("Input recording") < 0);
    CHECK_EQ(rl_settings_set("mod.recorder", "true"), RL_SETTING_OK);
    int head = find("Input recording"), rec = find("Record input"), drift = find("Drift correction");
    CHECK(find("Debug tools") >= 0 && head > find("Debug tools"));
    CHECK_EQ(rec, head + 1);
    CHECK_EQ(drift, rec + 1);
    /* one heading for the section */
    int heads = 0;
    for (uint32_t i = 0; i < g_n; i++)
        heads += !strcmp(g_rows[i], "Input recording");
    CHECK_EQ(heads, 1);
    CHECK_EQ(rl_settings_set("mod.recorder", "false"), RL_SETTING_OK);
    CHECK(find("Record input") < 0 && find("Input recording") < 0);
    cleanup();
}

TEST(menu_an_action_row_presses_its_setting)
{
    fresh(false, "action");
    static const char *const word[] = { "Mark" };
    static const rl_setting_def act = { .key = "mark", .type = RL_SETTING_ACTION, .label = "Mark position",
                                        .apply = RL_APPLY_LIVE, .choices = word, .nchoices = 1, .page = "Debug" };
    CHECK_EQ(rl_settings_declare(&act, 1), 1);
    const uint64_t *cell = rl_setting_cell("mark", RL_SETTING_ACTION);
    rl_menu_open(RL_MENU_SETTINGS, false);
    for (int p = 0; p < 16 && strcmp(g_title, "Debug"); p++) {
        look();
        if (strcmp(g_title, "Debug"))
            rl_menu_nav(RL_MENU_NEXT);
    }
    int at = find("Mark position");
    CHECK(at >= 0);
    for (int i = 0; i < 20 && rl_menu_test_focus() != at; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), at);
    CHECK_EQ(*cell, 0u);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(*cell, 1u);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(*cell, 2u);
    CHECK(rl_menu_state() == RL_MENU_SETTINGS);
    cleanup();
}

static int g_quits;
static void quit(void) { g_quits++; }

TEST(menu_resuming_notifies_the_host_once)
{
    fresh(false, "resume");
    rl_menu_open(RL_MENU_PAUSE, false);
    rl_menu_nav(RL_MENU_BACK);
    CHECK_EQ(g_closes, 1);
    CHECK_EQ(g_closed, RL_MENU_NEXT_RESUME);
    rl_menu_open(RL_MENU_SETTINGS, false);
    rl_menu_resume();
    rl_menu_resume();
    CHECK_EQ(g_closes, 2);
    CHECK_EQ(g_closed, RL_MENU_NEXT_RESUME);
    rl_menu_open(RL_MENU_SETTINGS, false);
    rl_menu_dismiss();
    CHECK_EQ(g_closes, 2);
    cleanup();
}

TEST(menu_restart_and_quit_take_two_presses_and_navigation_disarms)
{
    fresh(false, "confactions");
    static const rl_menu_host host = { .restart = restart, .leave = quit, .closed = closed };
    g_quits = 0;
    rl_menu_set_host(&host);
    const char *const labels[] = { "Restart", "Quit" };
    for (int j = 0; j < 2; j++) {
        rl_menu_open(RL_MENU_SETTINGS, false);
        for (int p = 0; p < 16; p++) {
            look();
            if (!strcmp(g_title, "Console"))
                break;
            rl_menu_nav(RL_MENU_NEXT);
        }
        int at = find(labels[j]);
        CHECK(at >= 0);
        for (int i = 0; i < 25 && rl_menu_test_focus() != at; i++)
            rl_menu_nav(RL_MENU_DOWN);
        CHECK_EQ(rl_menu_test_focus(), at);
        int *calls = j ? &g_quits : &g_restarts;
        rl_menu_nav(RL_MENU_ACCEPT);
        CHECK_EQ(*calls, 0);
        CHECK_EQ(rl_menu_state(), RL_MENU_SETTINGS);
        rl_menu_nav(j ? RL_MENU_UP : RL_MENU_DOWN);
        rl_menu_nav(j ? RL_MENU_DOWN : RL_MENU_UP);
        CHECK_EQ(rl_menu_test_focus(), at);
        rl_menu_nav(RL_MENU_ACCEPT);
        CHECK_EQ(*calls, 0);
        rl_menu_nav(RL_MENU_ACCEPT);
        CHECK_EQ(*calls, 1);
        CHECK_EQ(g_closes, j + 1);
        CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    }
    cleanup();
}

TEST(menu_an_action_row_can_open_the_controls_page_with_its_bindings)
{
    fresh(false, "opencontrols");
    static const rl_setting_def act = { .key = "controls_page", .type = RL_SETTING_ACTION, .label = "Controls",
                                        .apply = RL_APPLY_LIVE, .def_str = "Controls", .page = "Input" };
    CHECK_EQ(rl_settings_declare(&act, 1), 1);
    const char *names[16];
    int np = rl_menu_pages(names, 16);
    for (int i = 0; i < np; i++)
        CHECK(strcmp(names[i], "Controls") != 0);
    rl_menu_open(RL_MENU_SETTINGS, false);
    for (int p = 0; p < 16 && strcmp(g_title, "Input"); p++) {
        look();
        if (strcmp(g_title, "Input"))
            rl_menu_nav(RL_MENU_NEXT);
    }
    int at = find("Controls");
    CHECK(at >= 0);
    for (int i = 0; i < 20 && rl_menu_test_focus() != at; i++)
        rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    look();
    CHECK(!strcmp(g_title, "Controls"));
    CHECK(find("A") >= 0 && find("B") >= 0);
    rl_menu_nav(RL_MENU_BACK);
    look();
    CHECK(!strcmp(g_title, "Input"));
    cleanup();
}

static bool chosen_mode(uint32_t choice, void *user)
{
    return (*(const unsigned *)user & (1u << choice)) != 0;
}

static uint32_t preferred_mode(void *user) { return *(const uint32_t *)user; }

TEST(settings_enum_callbacks_follow_live_state_and_respect_overrides)
{
    fresh(false, "enumcallbacks");
    static const char *const choices[] = { "one", "two", "three" };
    static const rl_setting_def pick = { .key = "test.pick", .type = RL_SETTING_ENUM, .choices = choices, .nchoices = 3 };
    CHECK_EQ(rl_settings_declare(&pick, 1), 1);
    unsigned allowed = 6;
    uint32_t preferred = 0;
    CHECK(rl_settings_set_choice_filter(pick.key, chosen_mode, &allowed));
    CHECK(rl_settings_set_default_resolver(pick.key, preferred_mode, &preferred));
    CHECK(!rl_setting_choice_available(pick.key, 0));
    CHECK(!rl_setting_choice_available(pick.key, 3));
    CHECK_EQ(rl_setting_enum(pick.key), 1u);
    preferred = 2;
    char value[16];
    CHECK(rl_setting_text(pick.key, RL_SOURCE_ENV, value, sizeof value));
    CHECK(!strcmp(value, "three"));
    CHECK_EQ(rl_settings_origin(pick.key), RL_SETTING_FROM_DEFAULT);
    CHECK_EQ(rl_settings_profile(pick.key, "two"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum(pick.key), 1u);
    allowed = 2;
    CHECK_EQ(rl_settings_set(pick.key, "three"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum(pick.key), 2u);
    CHECK(!rl_setting_choice_available(pick.key, 2));
    CHECK(rl_settings_save(pick.key, NULL));
    CHECK_EQ(rl_settings_profile(pick.key, NULL), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum(pick.key), 1u);
    CHECK(rl_settings_set_default_resolver(pick.key, NULL, NULL));
    CHECK_EQ(rl_setting_enum(pick.key), 0u);
    cleanup();
}

TEST(settings_picture_aa_default_follows_pixel_art_without_overwriting_a_pick)
{
    fresh(false, "aapolicy");
    rl_post_set_pixel_art(false);
    CHECK_EQ(rl_setting_enum("picture.aa"), RL_POST_AA_CMAA2);
    rl_post_set_pixel_art(true);
    CHECK_EQ(rl_setting_enum("picture.aa"), RL_POST_AA_OFF);
    CHECK_EQ(rl_settings_origin("picture.aa"), RL_SETTING_FROM_DEFAULT);
    CHECK_EQ(rl_settings_set("picture.aa", "smaa"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum("picture.aa"), RL_POST_AA_SMAA);
    rl_post_set_pixel_art(false);
    cleanup();
}

TEST(menu_picture_reports_native_aa_overrides_without_changing_the_upscaler)
{
    fresh(true, "native");
    const rl_setting_def *up = rl_settings_def("picture.upscaler");
    rl_scene_upscale scene = { .program = "fd029a31" };
    rl_scene_upscale_ask(&scene);
    CHECK_EQ(rl_settings_set("picture.aa", "fsr3"), RL_SETTING_OK);
    char title[128];
    rl_menu_choice_title(up, RL_UPSCALE_AUTO, title, sizeof title);
    CHECK(strstr(title, "FSR 3 Native AA"));
    CHECK_EQ(rl_settings_set("picture.upscaler", "nearest"), RL_SETTING_OK);
    rl_menu_choice_title(up, RL_UPSCALE_NEAREST, title, sizeof title);
    CHECK(strstr(title, "Nearest") && strstr(title, "FSR 3 Native AA"));
    CHECK_EQ(rl_setting_enum("picture.upscaler"), (uint32_t)RL_UPSCALE_NEAREST);
    rl_scene_upscale_drop();
    cleanup();
}

TEST(menu_picture_availability_tracks_the_renderer)
{
    fresh(true, "capabilities");
    char why[128];
    const rl_setting_def *aa = rl_settings_def("picture.aa");
    CHECK(rl_menu_choice_unavailable(aa, RL_POST_AA_MSAA2X, why, sizeof why));
    rl_post_msaa_samples(2 | 4);
    CHECK(!rl_menu_choice_unavailable(aa, RL_POST_AA_MSAA2X, why, sizeof why));
    CHECK(!rl_menu_choice_unavailable(aa, RL_POST_AA_MSAA4X, why, sizeof why));
    CHECK(rl_menu_choice_unavailable(aa, RL_POST_AA_MSAA8X, why, sizeof why));
    rl_post_msaa_samples(0);
    CHECK(rl_menu_choice_unavailable(aa, RL_POST_AA_MSAA4X, why, sizeof why));
    const rl_setting_def *up = rl_settings_def("picture.upscaler");
    CHECK(up);
    const rl_setting_def *fg = rl_settings_def("video.frame_generation_method");
    CHECK(rl_menu_choice_unavailable(fg, 4, why, sizeof why));
    char title[128];
    rl_menu_choice_title(fg, 0, title, sizeof title);
    CHECK(!strcmp(title, "Auto (Off)"));
    CHECK_EQ(rl_settings_set("video.frame_generation", "2x"), RL_SETTING_OK);
    rl_menu_choice_title(fg, 0, title, sizeof title);
    CHECK(strstr(title, "Auto (") && strlen(title) > 7);
    const char *asr = rl_menu_choice_unavailable(up, RL_UPSCALE_ASR, why, sizeof why);
    CHECK(asr && strstr(asr, "in-frame depth and motion"));
#ifndef RL_HAS_SGSR2
    CHECK(rl_menu_choice_unavailable(up, RL_UPSCALE_SGSR2, why, sizeof why));
#endif
#ifndef RL_HAS_METALFX
    CHECK(rl_menu_choice_unavailable(up, RL_UPSCALE_METALFX_TEMPORAL, why, sizeof why));
#endif
    cleanup();
}

static void pick_picture_aa(const char *choice)
{
    int row = find("Anti-aliasing");
    CHECK(row >= 0);
    for (int i = 0; i < 32 && rl_menu_test_focus() != row; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), row);
    rl_menu_nav(RL_MENU_ACCEPT);
    row = find(choice);
    CHECK(row >= 0);
    for (int i = 0; i < 32 && rl_menu_test_focus() != row; i++)
        rl_menu_nav(rl_menu_test_focus() < row ? RL_MENU_DOWN : RL_MENU_UP);
    CHECK_EQ(rl_menu_test_focus(), row);
    rl_menu_nav(RL_MENU_ACCEPT);
}

TEST(menu_gc_msaa_changes_ask_for_restart_but_post_aa_stays_live)
{
    fresh(false, "gc_msaa_restart");
    rl_report_info("guest", "gc");
    rl_post_msaa_samples(4);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Graphics"));
    pick_picture_aa("FXAA 3.11");
    CHECK_EQ(rl_setting_enum("picture.aa"), RL_POST_AA_FXAA);
    CHECK_EQ(rl_menu_test_next_start("Anti-aliasing"), -1);
    pick_picture_aa("Forced MSAA 4x");
    CHECK_EQ(rl_setting_enum("picture.aa"), RL_POST_AA_MSAA4X);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(g_restarts, 1);
    rl_post_msaa_samples(0);
    cleanup();
}

TEST(menu_picture_shows_the_auto_choice_and_keeps_unavailable_options)
{
    fresh(true, "picture");
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Graphics"));
    int at = find("Upscaling");
    CHECK(at >= 0);
    for (int i = 0; i < 25 && rl_menu_test_focus() != at; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), at);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK(find("Auto (Off in window)") >= 0);
    CHECK(find("NVIDIA Image Scaling") >= 0 && find("Snapdragon GSR 1") >= 0);
    char value[96];
    CHECK_EQ(rl_menu_test_row_value("Intel XeSS", value, sizeof value), 1);
    CHECK(strstr(value, "Unavailable:") && strlen(value) > strlen("Unavailable: "));
    at = find("Intel XeSS");
    int previous = -1;
    for (int i = 0; i < 32 && rl_menu_test_focus() != previous; i++) {
        previous = rl_menu_test_focus();
        CHECK(previous != at);
        rl_menu_nav(RL_MENU_DOWN);
    }
    CHECK_EQ(rl_setting_enum("picture.upscaler"), 0u);
    CHECK(find("Intel XeSS") >= 0);
    cleanup();
}

#ifndef __wasm__
TEST(menu_picture_exposes_standalone_sharpening)
{
    fresh(true, "sharpening");
    const rl_setting_def *d = rl_settings_def("picture.sharpening");
    char why[128];
    CHECK_EQ(rl_setting_enum("picture.sharpening"), (uint32_t)RL_POST_SHARPEN_OFF);
    CHECK_EQ(rl_setting_int("picture.sharpness"), 50);
    CHECK(!rl_menu_choice_unavailable(d, RL_POST_SHARPEN_CAS, why, sizeof why));
    CHECK(!rl_menu_choice_unavailable(d, RL_POST_SHARPEN_RCAS, why, sizeof why));
    cleanup();
}
#endif

TEST(menu_picture_picker_back_keeps_the_setting)
{
    fresh(false, "picture_picker_back");
    if (!T_CHECK_SETUP(rl_settings_set("picture.aa", "fxaa") == RL_SETTING_OK))
        return;
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Graphics"));
    int row = find("Anti-aliasing");
    CHECK(row > 0);
    for (int i = 0; i < 25 && rl_menu_test_focus() != row; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), row);
    rl_menu_nav(RL_MENU_ACCEPT);
    int smaa = find("SMAA 1x");
    CHECK(smaa >= 0 && find("FXAA 3.11") >= 0);
    for (int i = 0; i < 25 && rl_menu_test_focus() != smaa; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), smaa);
    rl_menu_nav(RL_MENU_BACK);
    CHECK_EQ(find("Anti-aliasing"), row);
    CHECK_EQ(rl_setting_enum("picture.aa"), RL_POST_AA_FXAA);
    cleanup();
}

TEST(menu_keyboard_and_controller_navigation_reach_every_page_and_choice)
{
    fresh(true, "nav");
    rl_menu_open(RL_MENU_SETTINGS, false);
    look();
    CHECK(!strcmp(g_title, "Graphics"));
    /* Tab or R: the next page; Shift+Tab or L back */
    rl_menu_nav(RL_MENU_NEXT);
    look();
    CHECK(!strcmp(g_title, "Picture"));
    rl_menu_nav(RL_MENU_PREV);
    look();
    CHECK(!strcmp(g_title, "Graphics"));
    /* down to Shader math, Enter opens its choices, down and Enter picks Fast */
    int at = find("Shader math");
    CHECK(at >= 0);
    for (int i = 0; i < 20 && rl_menu_test_focus() != at; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), at);
    rl_menu_nav(RL_MENU_ACCEPT);
    look();
    CHECK(!strcmp(g_title, "Shader math"));
    int fast = find("Fast");
    CHECK(find("Same as all games") >= 0 && fast >= 0);
    for (int i = 0; i < 10 && rl_menu_test_focus() != fast; i++)
        rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(rl_setting_enum("gpu.math"), 1u);
    CHECK_EQ(rl_setting_source_of("gpu.math"), RL_SOURCE_GAME);
    /* a setting that applies at the next start asks for a restart */
    look();
    CHECK(rl_menu_test_rows(g_title, sizeof g_title, g_rows, 64) > 0);
    rl_menu_nav(RL_MENU_RIGHT);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(g_restarts, 1);
    /* Same as all games puts the game's own value away */
    rl_menu_nav(RL_MENU_ACCEPT);
    int same = find("Same as all games");
    for (int i = 0; i < 10 && rl_menu_test_focus() != same; i++)
        rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    rl_menu_nav(RL_MENU_BACK);
    CHECK_EQ(rl_setting_source_of("gpu.math"), RL_SOURCE_DEFAULT);
    /* the all-games default */
    rl_menu_nav(RL_MENU_ACCEPT);
    int def = find("Default for all games");
    for (int i = 0; i < 10 && rl_menu_test_focus() != def; i++)
        rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    look();
    CHECK(!strcmp(g_title, "Default for all games"));
    fast = find("Fast");
    for (int i = 0; i < 10 && rl_menu_test_focus() != fast; i++)
        rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    rl_menu_nav(RL_MENU_BACK);
    CHECK_EQ(rl_setting_source_of("gpu.math"), RL_SOURCE_ALL_GAMES);
    CHECK_EQ(rl_setting_enum("gpu.math"), 1u);
    /* Esc or B: back to the choice, the page, the pages, then out */
    rl_menu_nav(RL_MENU_BACK);
    rl_menu_nav(RL_MENU_BACK);
    rl_menu_nav(RL_MENU_BACK);
    look();
    CHECK(!strcmp(g_title, "Graphics"));
    CHECK_EQ(rl_menu_test_focus(), -1);
    rl_menu_nav(RL_MENU_DOWN);
    look();
    CHECK(!strcmp(g_title, "Picture"));
    rl_menu_nav(RL_MENU_RIGHT);
    CHECK(rl_menu_test_focus() >= 0);
    rl_menu_nav(RL_MENU_BACK);
    rl_menu_nav(RL_MENU_BACK);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    CHECK_EQ(g_closed, RL_MENU_NEXT_RESUME);
    cleanup();
}

TEST(menu_live_switches_sliders_and_rebinding)
{
    fresh(false, "live");
    rl_menu_open(RL_MENU_SETTINGS, false);
    int fs = find("Fullscreen");
    for (int i = 0; i < 64 && rl_menu_test_focus() != fs; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), fs);
    rl_menu_nav(RL_MENU_ACCEPT);
    rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK(rl_setting_bool("video.fullscreen"));
    CHECK_EQ(g_restarts, 0);
    /* Sound: after confirming the slider, Left changes volume. */
    while (strcmp(g_title, "Sound"))
        rl_menu_nav(RL_MENU_NEXT), look();
    int vol = find("Volume");
    for (int i = 0; i < 10 && rl_menu_test_focus() != vol; i++)
        rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    rl_menu_nav(RL_MENU_LEFT);
    rl_menu_nav(RL_MENU_LEFT);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(rl_setting_int("audio.volume"), 90);
    /* Controls: a button asks for a replacement input. */
    while (strcmp(g_title, "Controls"))
        rl_menu_nav(RL_MENU_NEXT), look();
    int a = find("A");
    CHECK(a >= 0);
    for (int i = 0; i < 10 && rl_menu_test_focus() != a; i++)
        rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK(rl_menu_capturing());
    CHECK_EQ(rl_menu_input_owner(), RL_OWNER_BIND);
    rl_menu_capture("key:down");
    CHECK_EQ(rl_menu_input_owner(), RL_OWNER_MENU);
    CHECK_EQ(rl_menu_test_focus(), a);
    CHECK(!rl_menu_capturing());
    CHECK(!strcmp(rl_setting_binding("bind.p1.a"), "gamepad:east,key:down"));
    cleanup();
}

static void focus_button_a(void)
{
    rl_menu_open(RL_MENU_SETTINGS, false);
    for (int i = 0; i < 12 && find("A") < 0; i++)
        rl_menu_nav(RL_MENU_NEXT);
    int a = find("A");
    CHECK(a >= 0);
    for (int i = 0; i < 10 && rl_menu_test_focus() != a; i++)
        rl_menu_nav(RL_MENU_DOWN);
}

static void wire_stick(int x, int left, int right)
{
    const uint8_t event[16] = { RL_WIRE_AXES, 0, 0, 0,
                              (uint8_t)x, (uint8_t)((unsigned)x >> 8), x < 0 ? 255 : 0, x < 0 ? 255 : 0,
                              (uint8_t)left, (uint8_t)((unsigned)left >> 8), left < 0 ? 255 : 0, left < 0 ? 255 : 0,
                              (uint8_t)right, (uint8_t)((unsigned)right >> 8), right < 0 ? 255 : 0, right < 0 ? 255 : 0 };
    rl_menu_wire_event(event, 0);
}

TEST(wire_captures_both_vertical_sticks_in_gameplay_polarity)
{
    fresh(true, "stick_y_capture");
    focus_button_a();
    const struct { int left, right; const char *binding; } cases[] = {
        { -30000, 0, "key:l,key:space,gamepad:east,gamepad:left_y+" },
        { 30000, 0, "key:l,key:space,gamepad:east,gamepad:left_y-" },
        { 0, -30000, "key:l,key:space,gamepad:east,gamepad:right_y+" },
        { 0, 30000, "key:l,key:space,gamepad:east,gamepad:right_y-" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        rl_menu_nav(RL_MENU_ACCEPT);
        CHECK(rl_menu_capturing());
        wire_stick(0, -500, 500);
        CHECK(rl_menu_capturing());
        wire_stick(0, cases[i].left, cases[i].right);
        CHECK(!rl_menu_capturing());
        CHECK(!strcmp(rl_setting_binding("bind.p1.a"), cases[i].binding));
    }
    wire_stick(0, 0, 0);
    cleanup();
}

TEST(wire_rebind_ignores_an_unchanged_held_stick)
{
    fresh(true, "stick_y_held");
    wire_stick(0, -31000, 0);
    focus_button_a();
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK(rl_menu_capturing());
    wire_stick(22000, -31000, 0);
    CHECK(rl_menu_capturing());
    wire_stick(22000, -31000, -30000);
    CHECK(!rl_menu_capturing());
    CHECK(!strcmp(rl_setting_binding("bind.p1.a"), "key:l,key:space,gamepad:east,gamepad:right_y+"));
    wire_stick(0, 0, 0);
    cleanup();
}

TEST(menu_measurement_claims_navigation_until_the_last_sample)
{
    fresh(true, "measure");
    focus_button_a();
    int before = rl_menu_test_focus();
    rl_input_snapshot raw = { 0 };
    raw.pads[0].connected = true;
    raw.pads[0].ly = raw.pads[0].rx = 32767;
    rl_input_measure_begin(1);
    CHECK_EQ(rl_menu_input_owner(), RL_OWNER_MEASURE);
    rl_menu_filter_input(&raw, 2);
    CHECK_EQ(raw.pads[0].ly, 0);
    CHECK_EQ(raw.pads[0].rx, 0);
    CHECK(raw.pads[0].connected);
    rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), before);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK(!rl_menu_capturing());
    uint32_t w, h;
    int32_t dirty[4];
    CHECK(rl_menu_pixels(&w, &h, dirty));
    rl_menu_filter_input(&raw, 1 + RL_INPUT_MEASURE_MOVE_NS);
    CHECK(rl_menu_pixels(&w, &h, dirty) && dirty[2] > 0);
    rl_menu_filter_input(&raw, 1 + RL_INPUT_MEASURE_NS);
    CHECK(rl_menu_pixels(&w, &h, dirty) && dirty[2] > 0);
    rl_menu_nav(RL_MENU_DOWN);
    CHECK(rl_menu_test_focus() != before);
    cleanup();
}

TEST(menu_gamepad_rebinding_is_live_without_a_restart_prompt)
{
    fresh(true, "pad_live");
    focus_button_a();
    rl_control_ref ref = rl_ports_find("p1", "a");
    rl_input_snapshot input = { 0 };
    input.pads[0].connected = true;
    input.pads[0].buttons = 1u << RL_BTN_NORTH;
    CHECK(rl_ports_eval(ref, &input) == 0.0f);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK(rl_menu_capturing());
    rl_menu_capture("gamepad:north");
    CHECK(rl_ports_eval(ref, &input) == 1.0f);
    /* Accept must open capture again, not accept a restart dialog. */
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(g_restarts, 0);
    CHECK(rl_menu_capturing());
    rl_menu_capture("gamepad:west");
    CHECK(!strcmp(rl_setting_binding("bind.p1.a"), "key:l,key:space,gamepad:west"));
    CHECK(rl_ports_eval(ref, &input) == 0.0f);
    input.pads[0].buttons = 1u << RL_BTN_WEST;
    CHECK(rl_ports_eval(ref, &input) == 1.0f);
    cleanup();
}

TEST(menu_rebinding_keeps_keyboard_and_pad_independent_in_either_order)
{
    fresh(true, "slots");
    focus_button_a();
    rl_menu_nav(RL_MENU_ACCEPT);
    rl_menu_capture("key:down");
    rl_menu_nav(RL_MENU_ACCEPT);
    rl_menu_capture("gamepad:north");
    CHECK(!strcmp(rl_setting_binding("bind.p1.a"), "key:down,gamepad:north"));
    rl_menu_nav(RL_MENU_ACCEPT);
    rl_menu_capture("key:f");
    CHECK(!strcmp(rl_setting_binding("bind.p1.a"), "gamepad:north,key:f"));
    cleanup();
}

TEST(menu_gamepad_rebinding_moves_the_button_only_on_this_pad)
{
    fresh(true, "pad_move");
    CHECK(rl_settings_save("bind.p1.b", "gamepad2:south, gamepad1:south,key:k,gamepad:south"));
    focus_button_a();
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK(rl_menu_capturing());
    rl_menu_capture("gamepad:south");
    CHECK(!strcmp(rl_setting_binding("bind.p1.b"), "gamepad2:south,key:k"));
    rl_input_snapshot input = { 0 };
    input.pads[0].connected = true;
    input.pads[0].buttons = 1u << RL_BTN_SOUTH;
    CHECK(rl_ports_eval(rl_ports_find("p1", "a"), &input) == 1.0f);
    CHECK(rl_ports_eval(rl_ports_find("p1", "b"), &input) == 0.0f);
    cleanup();
}

TEST(menu_before_the_game_starts_has_no_next_start_and_starts_it)
{
    /* Shader math is a Switch-only setting; navigating to an absent row tested a coincidental neighbour. */
    fresh(true, "launch");
    rl_menu_open(RL_MENU_SETTINGS, true);
    CHECK(rl_menu_launcher());
    int at = find("Shader math");
    CHECK(at >= 0);
    for (int i = 0; i < 64 && rl_menu_test_focus() != at; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), at);
    rl_menu_nav(RL_MENU_ACCEPT);
    int fast = find("Fast");
    CHECK(fast >= 0);
    for (int i = 0; i < 10 && rl_menu_test_focus() != fast; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), fast);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(g_restarts, 0);
    rl_menu_nav(RL_MENU_BACK);
    rl_menu_nav(RL_MENU_BACK);
    rl_menu_nav(RL_MENU_BACK);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    CHECK_EQ(g_restarts, 1);
    cleanup();
}

/** @brief With RELIFT_MENU_SHOTS=<dir>, writes what the menu shows now as <dir>/<name>.png (review). */
static void shot(const char *name)
{
    const char *dir = getenv("RELIFT_MENU_SHOTS");
    if (!dir || !*dir)
        return;
    uint32_t pw, ph;
    int32_t d[4];
    const uint8_t *px = rl_menu_pixels(&pw, &ph, d);
    char path[600];
    snprintf(path, sizeof path, "%s/%s.png", dir, name);
    if (px)
        rl_png_write_rgb(path, pw, ph, px, (size_t)pw * 4, false);
}

TEST(menu_slider_edit_requires_confirm_and_cancel_restores_value)
{
    for (int keyboard = 0; keyboard < 2; keyboard++) {
        fresh(false, keyboard ? "keyboard_edit" : "controller_edit");
        rl_menu_set_host_kind(RL_HOST_DESKTOP, keyboard != 0);
        rl_menu_open(RL_MENU_SETTINGS, false);
        CHECK(rl_menu_show_page("Sound"));
        int vol = find("Volume");
        CHECK(vol >= 0);
        for (int i = 0; i < 10 && rl_menu_test_focus() != vol; i++)
            rl_menu_nav(RL_MENU_DOWN);
        CHECK_EQ(rl_menu_test_focus(), vol);
        rl_menu_nav(RL_MENU_LEFT);
        CHECK_EQ(rl_setting_int("audio.volume"), 100);
        CHECK(rl_menu_show_page("Sound"));
        for (int i = 0; i < 10 && rl_menu_test_focus() != vol; i++)
            rl_menu_nav(RL_MENU_DOWN);
        rl_menu_nav(RL_MENU_ACCEPT);
        rl_menu_nav(RL_MENU_LEFT);
        CHECK_EQ(rl_setting_int("audio.volume"), 95);
        rl_menu_nav(RL_MENU_BACK);
        CHECK_EQ(rl_setting_int("audio.volume"), 100);
        CHECK_EQ(rl_setting_source_of("audio.volume"), RL_SOURCE_DEFAULT);
        CHECK_EQ(rl_menu_test_focus(), vol);
        rl_menu_nav(RL_MENU_ACCEPT);
        rl_menu_nav(RL_MENU_LEFT);
        rl_menu_nav(RL_MENU_ACCEPT);
        CHECK_EQ(rl_setting_int("audio.volume"), 95);
        shot(keyboard ? "r564-sound-keyboard" : "r564-sound-controller");
        cleanup();
    }
}

static void volume_slider_left(const char *game, const char *env)
{
    fresh(false, "volume_layers");
    CHECK_EQ(unsetenv("RELIFT_VOLUME"), 0);
    if (game)
        CHECK(rl_settings_save("audio.volume", game));
    if (env)
        CHECK_EQ(setenv("RELIFT_VOLUME", env, 1), 0);
    CHECK_EQ(rl_setting_int("audio.volume"), env ? 80 : 25);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Sound"));
    int vol = find("Volume");
    CHECK(vol >= 0);
    for (int i = 0; i < 10 && rl_menu_test_focus() != vol; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), vol);
    rl_menu_nav(RL_MENU_ACCEPT);
    rl_menu_nav(RL_MENU_LEFT);
}

TEST(menu_slider_cancel_restores_game_value_under_env)
{
    volume_slider_left("25", "80");
    rl_menu_nav(RL_MENU_BACK);
    CHECK_EQ(rl_setting_int("audio.volume"), 80);
    CHECK_EQ(unsetenv("RELIFT_VOLUME"), 0);
    CHECK_EQ(rl_setting_int("audio.volume"), 25);
    CHECK_EQ(rl_setting_source_of("audio.volume"), RL_SOURCE_GAME);
    cleanup();
}

TEST(menu_leave_requires_a_second_press_and_moving_disarms_it)
{
    fresh(false, "armed_leave");
    rl_menu_open(RL_MENU_PAUSE, false);
    for (int i = 0; i < 6; i++)
        rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    CHECK(find("Press again to leave") >= 0);
    rl_menu_nav(RL_MENU_UP);
    rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    cleanup();
}

static uint32_t g_disk_at = 1, g_disk_count = 2, g_disk_asked;

static uint32_t disks_now(uint32_t *inserted)
{
    *inserted = g_disk_at;
    return g_disk_count;
}

static void disk_asked(uint32_t index) { g_disk_asked = index; }

TEST(menu_change_disk_shows_only_with_two_disks_lists_them_and_swaps)
{
    fresh(false, "disks");
    rl_menu_open(RL_MENU_PAUSE, false);
    look();
    CHECK(find("Change disk\xe2\x80\xa6") < 0);
    rl_menu_set_disks(disks_now, disk_asked);
    g_disk_count = 1;
    look();
    CHECK(find("Change disk\xe2\x80\xa6") < 0);
    g_disk_count = 2;
    g_disk_at = 1;
    look();
    CHECK(find("Change disk\xe2\x80\xa6") == 2);
    for (int dark = 0; dark < 2; dark++) {
        rl_menu_set_dark(dark);
        rl_menu_view(1920, 1080, 0);
        shot(dark ? "change-disk-pause-desktop-dark" : "change-disk-pause-desktop-light");
        rl_menu_set_host_kind(RL_HOST_ANDROID, false);
        rl_menu_view(1080, 2400, 1.0f);
        shot(dark ? "change-disk-pause-phone-dark" : "change-disk-pause-phone-light");
        rl_menu_set_host_kind(RL_HOST_DESKTOP, true);
    }
    rl_menu_view(1920, 1080, 0);
    rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    look();
    CHECK(find("Disk 1") == 0 && find("Disk 2") == 1 && find("Back") == 2);
    CHECK(!strcmp(g_title, "Change disk"));
    rl_menu_nav(RL_MENU_DOWN);
    for (int dark = 0; dark < 2; dark++) {
        rl_menu_set_dark(dark);
        rl_menu_view(1920, 1080, 0);
        shot(dark ? "change-disk-list-desktop-dark" : "change-disk-list-desktop-light");
        rl_menu_set_host_kind(RL_HOST_ANDROID, false);
        rl_menu_view(1080, 2400, 1.0f);
        shot(dark ? "change-disk-list-phone-dark" : "change-disk-list-phone-light");
        rl_menu_set_host_kind(RL_HOST_DESKTOP, true);
    }
    rl_menu_nav(RL_MENU_BACK);
    look();
    CHECK(find("Change disk\xe2\x80\xa6") == 2 && rl_menu_state() == RL_MENU_PAUSE);
    rl_menu_nav(RL_MENU_ACCEPT);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(g_disk_asked, 0u);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(g_disk_asked, 2u);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    rl_menu_set_disks(NULL, NULL);
    g_disk_asked = 0;
    cleanup();
}

static void open_disk_list(uint32_t count, uint32_t at)
{
    fresh(false, "disk_window");
    g_disk_count = count;
    g_disk_at = at;
    rl_menu_set_disks(disks_now, disk_asked);
    rl_menu_set_host_kind(RL_HOST_ANDROID, false);
    rl_menu_view(1080, 2400, 1.0f);
    rl_menu_set_dark(true);
    rl_menu_open(RL_MENU_PAUSE, false);
    rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    look();
}

TEST(menu_change_disk_opens_on_inserted_disk)
{
    open_disk_list(23, 22);
    CHECK_EQ(find("Disk 22"), 3);
    CHECK_EQ(rl_menu_test_focus(), 3);
    CHECK_EQ(find("Back"), 5);
    rl_menu_set_disks(NULL, NULL);
    cleanup();
}

TEST(menu_change_disk_scrollbar_tracks_window_only_for_long_lists)
{
    for (int i = 0; i < 4; ++i) {
        open_disk_list(i ? 23 : 5, i < 2 ? 1 : i == 2 ? 12 : 23);
        uint32_t w, h;
        int32_t dirty[4];
        const uint8_t *pixels = rl_menu_pixels(&w, &h, dirty);
        CHECK(pixels && w == 1080 && h == 2400);
        for (int j = 1; j <= 3; ++j) {
            int y = j == 1 ? 860 : j == 2 ? 1145 : 1430;
            CHECK_EQ(pixels[((size_t)y * w + 1000) * 4 + 2] == 255, i == j);
        }
        if (i)
            shot(i == 1 ? "disk-window-top" : i == 2 ? "disk-window-middle" : "disk-window-end");
        rl_menu_set_disks(NULL, NULL);
        cleanup();
    }
}

TEST(menu_change_disk_reaches_last_disk_without_scrolling_back_offscreen)
{
    fresh(false, "many_disks");
    g_disk_count = 23;
    g_disk_at = 1;
    rl_menu_set_disks(disks_now, disk_asked);
    for (int mode = 0; mode < 3; ++mode) {
        bool phone = mode == 2;
        rl_menu_set_host_kind(phone ? RL_HOST_ANDROID : RL_HOST_DESKTOP, mode == 0);
        rl_menu_view(phone ? 1080 : 1920, phone ? 2400 : 1080, phone ? 1.0f : 0);
        g_disk_asked = 0;
        rl_menu_open(RL_MENU_PAUSE, false);
        rl_menu_nav(RL_MENU_DOWN);
        rl_menu_nav(RL_MENU_ACCEPT);
        for (int i = 1; i < 23; ++i) {
            rl_menu_nav(RL_MENU_DOWN);
            look();
            CHECK(find("Back") >= 0);
        }
        CHECK(find("Disk 23") == rl_menu_test_focus());
        CHECK_EQ(find("Back"), 5);
        for (int i = 1; i < 23; ++i)
            rl_menu_nav(RL_MENU_UP);
        look();
        CHECK_EQ(find("Disk 1"), 0);
        for (int i = 1; i < 23; ++i)
            rl_menu_nav(RL_MENU_DOWN);
        shot(phone ? "many-disks-phone" : mode ? "many-disks-pad" : "many-disks-desktop");
        rl_menu_nav(RL_MENU_DOWN);
        CHECK_EQ(rl_menu_test_focus(), find("Back"));
        rl_menu_nav(RL_MENU_UP);
        rl_menu_nav(RL_MENU_ACCEPT);
        CHECK_EQ(g_disk_asked, 23u);
        CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    }
    for (int phone = 0; phone < 2; ++phone) {
        g_disk_asked = 0;
        rl_menu_set_host_kind(phone ? RL_HOST_ANDROID : RL_HOST_DESKTOP, !phone);
        rl_menu_view(phone ? 1080 : 1920, phone ? 2400 : 1080, phone ? 1.0f : 0);
        rl_menu_open(RL_MENU_PAUSE, false);
        rl_menu_nav(RL_MENU_DOWN);
        rl_menu_nav(RL_MENU_ACCEPT);
        uint32_t w, h;
        int32_t dirty[4];
        CHECK(rl_menu_pixels(&w, &h, dirty));
        float x = (float)w / 2, y = (float)h / 2;
        for (int i = 0; i < (phone ? 4 : 18); ++i) {
            if (phone) {
                rl_menu_pointer(0, x, y - 55);
                rl_menu_pointer(1, x, y - 300);
                rl_menu_pointer(2, x, y - 300);
            } else {
                rl_menu_wheel(1);
            }
            CHECK(rl_menu_pixels(&w, &h, dirty));
            CHECK_EQ(g_disk_asked, 0u);
        }
        look();
        CHECK_EQ(find("Disk 23"), 4);
        CHECK_EQ(find("Back"), 5);
        float last = y + (phone ? 225 : 111);
        rl_menu_pointer(0, x, last);
        rl_menu_pointer(2, x, last);
        CHECK_EQ(g_disk_asked, 23u);
    }
    rl_menu_set_disks(NULL, NULL);
    g_disk_asked = 0;
    g_disk_count = 2;
    cleanup();
}

TEST(menu_slider_cancel_leaves_game_value_unset_under_env)
{
    volume_slider_left(NULL, "80");
    rl_menu_nav(RL_MENU_BACK);
    CHECK_EQ(unsetenv("RELIFT_VOLUME"), 0);
    CHECK_EQ(rl_setting_int("audio.volume"), 100);
    CHECK_EQ(rl_setting_source_of("audio.volume"), RL_SOURCE_DEFAULT);
    cleanup();
}

TEST(menu_slider_cancel_restores_game_value_without_env)
{
    volume_slider_left("25", NULL);
    CHECK_EQ(rl_setting_int("audio.volume"), 20);
    rl_menu_nav(RL_MENU_BACK);
    CHECK_EQ(rl_setting_int("audio.volume"), 25);
    CHECK_EQ(rl_setting_source_of("audio.volume"), RL_SOURCE_GAME);
    cleanup();
}

TEST(menu_slider_confirm_saves_game_value_under_env)
{
    volume_slider_left("25", "80");
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(rl_setting_int("audio.volume"), 80);
    CHECK_EQ(unsetenv("RELIFT_VOLUME"), 0);
    CHECK_EQ(rl_setting_int("audio.volume"), 75);
    CHECK_EQ(rl_setting_source_of("audio.volume"), RL_SOURCE_GAME);
    cleanup();
}

TEST(menu_dragging_a_slider_does_not_require_keyboard_edit_mode)
{
    fresh(false, "touch_slider");
    rl_menu_view(390, 844, 0);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Sound"));
    int vol = find("Volume");
    CHECK(vol >= 0);
    uint32_t w, h;
    int32_t d[4];
    CHECK(rl_menu_pixels(&w, &h, d));
    for (unsigned y = 0; y < h; y++) {
        int row = -1;
        if (rl_menu_default_presenter.hit(NULL, (float)w / 2, (float)y, &row) != H_ROW || row != vol)
            continue;
        rl_menu_pointer(0, (float)w / 2, (float)y);
        rl_menu_pointer(1, (float)w / 3, (float)y);
        rl_menu_pointer(2, (float)w / 3, (float)y);
        CHECK(rl_setting_int("audio.volume") > 0 && rl_setting_int("audio.volume") < 90);
        cleanup();
        return;
    }
    CHECK(false);
}

TEST(menu_localized_slider_help_wraps_inside_the_phone_row)
{
    fresh(false, "localized_slider");
    static const rl_setting_def defs[] = {
        { .key = "fixture.long_slider", .type = RL_SETTING_INT, .page = "Sound", .order = 1,
          .label = "Räumlicher Klang", .help = "Gleichmäßige Lautstärke für leise und laute Geräusche bei wechselnder Entfernung. "
                                       "MehrkanallautstärkeeinstellungenfürBarrierefreiheit bleiben getrennt.",
          .min_int = 0, .max_int = 100, .def_int = 75 },
        { .key = "fixture.next_slider", .type = RL_SETTING_INT, .page = "Sound", .order = 2,
          .label = "Nächster Regler", .min_int = 0, .max_int = 100, .def_int = 30 },
    };
    CHECK_EQ(rl_settings_declare(defs, 2), 2);
    rl_menu_view(390, 844, 0);
    rl_menu_set_dark(true);
    CHECK(rl_menu_show_page("Sound"));
    int first = find(defs[0].label), next = find(defs[1].label);
    CHECK(first >= 0 && next > first);
    uint32_t w, h;
    int32_t dirty[4];
    const uint8_t *pixels = rl_menu_pixels(&w, &h, dirty);
    CHECK(pixels && w == 390 && h == 844);
    unsigned y0 = h, y1 = 0, next_y = h, x0 = w, x1 = 0;
    for (unsigned y = 0; y < h; ++y) {
        int row = -1;
        if (rl_menu_default_presenter.hit(NULL, (float)w / 2, (float)y, &row) != H_ROW)
            continue;
        if (row == first) {
            if (y < y0)
                y0 = y;
            y1 = y;
        } else if (row == next && y < next_y) {
            next_y = y;
        }
    }
    CHECK(y0 < y1 && y1 < next_y && next_y < h);
    for (unsigned x = 0; x < w; ++x) {
        int row = -1;
        if (rl_menu_default_presenter.hit(NULL, (float)x, (float)(y0 + y1) / 2, &row) != H_ROW || row != first)
            continue;
        if (x < x0)
            x0 = x;
        x1 = x;
    }
    CHECK(x0 < x1);
    unsigned glyph_rows = 0;
    for (unsigned y = y0 + 40; y < next_y + 24; ++y) {
        bool ink = false;
        for (unsigned x = 0; x < w; ++x) {
            const uint8_t *p = pixels + ((size_t)y * w + x) * 4;
            if (p[0] != 0x9a || p[1] != 0xa1 || p[2] != 0xad)
                continue; /* subtitle ink in the approved dark palette */
            ink = true;
            CHECK(x > x0 + 12 && x < x1 - 12 && y < y1);
        }
        glyph_rows += ink;
    }
    CHECK(glyph_rows >= 18); /* several lines, not one clipped line */
    shot("r567-localized-slider-phone");
    cleanup();
}

static bool drawn(uint32_t w, uint32_t h, float scale, int state, bool dark)
{
    rl_menu_view(w, h, scale);
    rl_menu_set_dark(dark);
    rl_menu_open(state, false);
    uint32_t pw, ph;
    int32_t d[4];
    const uint8_t *px = rl_menu_pixels(&pw, &ph, d);
    char name[96];
    snprintf(name, sizeof name, "%s-%ux%u-%s", state == RL_MENU_PAUSE ? "pause" : "settings", w, h, dark ? "dark" : "light");
    shot(name);
    if (!px || pw != w || ph != h || d[2] != (int32_t)w)
        return false;
    /* opaque background on the settings screen, something drawn on the sheet */
    size_t opaque = 0, n = (size_t)w * h;
    for (size_t i = 0; i < n; i++)
        opaque += px[i * 4 + 3] == 255;
    return state == RL_MENU_SETTINGS ? opaque == n : opaque > 0;
}

TEST(menu_draws_at_every_size_in_both_themes)
{
    fresh(true, "draw");
    CHECK(drawn(1920, 1080, 0, RL_MENU_SETTINGS, true));
    CHECK(drawn(1920, 1080, 0, RL_MENU_SETTINGS, false));
    CHECK(drawn(960, 540, 0, RL_MENU_SETTINGS, true));
    CHECK(drawn(1920, 1080, 1.0f, RL_MENU_SETTINGS, true));
    CHECK(drawn(1080, 2400, 1.0f, RL_MENU_SETTINGS, false));
    CHECK(drawn(1920, 1080, 0, RL_MENU_PAUSE, true));
    /* a phone shows the list of pages first */
    rl_menu_view(1080, 2400, 1.0f);
    rl_menu_open(RL_MENU_SETTINGS, false);
    look();
    CHECK(!strcmp(g_title, "Settings") && find("Graphics") >= 0 && find("About") >= 0);
    cleanup();
}

/** @brief With RELIFT_MENU_SHOTS, writes the drawing now as every-<w>x<h>-<seq>.png (a presenter change compares them). */
static void shot_every(uint32_t w, uint32_t h)
{
    static unsigned seq;
    char name[96];
    snprintf(name, sizeof name, "every-%ux%u-%03u", w, h, seq++);
    shot(name);
}

/** @brief Run the regular presenter and font lookup with all raster writes clipped away. */
static void glyphs_draw_pause(rl_menu_model *m)
{
    rl_tp_canvas saved = m->cv;
    m->cv.w = m->cv.h = 0;
    rl_menu_default_presenter.draw_pause(m);
    m->cv = saved;
}

static void glyphs_draw_settings(rl_menu_model *m, rl_menu_row *rows, int n, const char *title, bool two_ok)
{
    rl_tp_canvas saved = m->cv;
    m->cv.w = m->cv.h = 0;
    rl_menu_default_presenter.draw_settings(m, rows, n, title, two_ok);
    m->cv = saved;
}

/** @brief Visits every page, every choice page and the pause sheet; returns the text the font could not draw. */
static uint32_t draw_everything(uint32_t w, uint32_t h, float scale, char *bad, size_t bad_size)
{
    /* Keep the real viewport, navigation and text layout. Only capture pixels for review PNGs. */
    const char *shots = getenv("RELIFT_MENU_SHOTS");
    bool capture = shots && *shots;
    rl_menu_presenter glyphs = rl_menu_default_presenter;
    if (!capture) {
        glyphs.draw_pause = glyphs_draw_pause;
        glyphs.draw_settings = glyphs_draw_settings;
        rl_menu_set_presenter(&glyphs);
    }
    rl_wu_missing_glyphs(NULL, 0);
    uint32_t pw, ph;
    int32_t d[4];
    rl_menu_view(w, h, scale);
    rl_menu_open(RL_MENU_PAUSE, false);
    rl_menu_pixels(&pw, &ph, d);
    shot_every(w, h);
    rl_menu_open(RL_MENU_SETTINGS, false);
    char first[192];
    look();
    snprintf(first, sizeof first, "%s", g_title);
    for (int page = 0; page < 16; page++) {
        rl_menu_view(w + 1, h, scale);
        rl_menu_view(w, h, scale);
        rl_menu_pixels(&pw, &ph, d);
        shot_every(w, h);
        /* open each row's choices (or page) and come back */
        look();
        uint32_t n = g_n;
        for (uint32_t i = 0; i < n; i++) {
            rl_menu_nav(RL_MENU_DOWN);
            int f = rl_menu_test_focus();
            char t[192];
            snprintf(t, sizeof t, "%s", g_title);
            if (f >= 0 && strcmp(g_rows[f], "A") && strcmp(g_rows[f], "B") && strncmp(g_rows[f], "Reset", 5) &&
                strcmp(g_rows[f], "Fullscreen") && strcmp(g_rows[f], "Copy details for a bug report")) {
                rl_menu_nav(RL_MENU_ACCEPT);
                rl_menu_pixels(&pw, &ph, d);
                shot_every(w, h);
                look();
                if (strcmp(g_title, t)) {
                    rl_menu_nav(RL_MENU_BACK);
                    rl_menu_pixels(&pw, &ph, d);
                    shot_every(w, h);
                }
                look();
            }
        }
        rl_menu_nav(RL_MENU_NEXT);
        look();
        if (!strcmp(g_title, first))
            break;
    }
    if (!capture)
        rl_menu_set_presenter(NULL);
    return rl_wu_missing_glyphs(bad, bad_size);
}

static const char k_switch_version[] = "Nintendo Switch \u00b7 version 1.2.0";
static const char k_japanese_title[] = "\u30c6\u30b9\u30c8 \u30b2\u30fc\u30e0 \u6f22\u5b57";

static void assert_missing_with_ascii_ttf(const char *title, const char *version, const char *missing)
{
    static const uint8_t ascii_ttf[] = {
#include "font_ascii.inc"
    };
    fresh(true, "ascii_ttf");
    CHECK(!rl_wu_has_font()); /* No packaged fonts beside the core test binary. */
    rl_ttf font;
    CHECK(rl_ttf_init(&font, ascii_ttf, sizeof ascii_ttf));
    CHECK(rl_ttf_glyph(&font, 'A') != 0);
    CHECK_EQ(rl_ttf_glyph(&font, 0x00b7), 0u);
    CHECK_EQ(rl_ttf_glyph(&font, 0x30c6), 0u);
    rl_wu_add_font(ascii_ttf, sizeof ascii_ttf);
    CHECK(rl_wu_has_font());
    char bad[128];
    rl_menu_set_game(title, version, NULL, 0, 0);
    uint32_t n = draw_everything(1920, 1080, 0, bad, sizeof bad);
    rl_wu_reset_fonts();
    cleanup();
    CHECK(n > 0);
    if (!strstr(bad, missing))
        fprintf(stderr, "    last text not drawable: \"%s\"\n", bad);
    CHECK(strstr(bad, missing) != NULL);
}

TEST(menu_ascii_ttf_reports_missing_middle_dot)
{
    assert_missing_with_ascii_ttf("Pocket Hero Adventure", k_switch_version, k_switch_version);
}

TEST(menu_ascii_ttf_reports_missing_japanese_title)
{
    assert_missing_with_ascii_ttf(k_japanese_title, "Nintendo Switch, version 1.2.0", k_japanese_title);
}

TEST(menu_every_word_it_shows_is_drawable_by_the_font)
{
    fresh(true, "glyphs");
    char bad[128];
    /* the stroke font every build has: printable ASCII only */
    uint32_t n = draw_everything(1920, 1080, 0, bad, sizeof bad);
    if (n)
        fprintf(stderr, "    not drawable: \"%s\"\n", bad);
    CHECK_EQ(n, 0u);
    /* a word the stroke font lacks fails */
    rl_menu_set_game("Pocket Hero Adventure", "Nintendo Switch \u00b7 version 1.2.0", NULL, 0, 0);
    if (!rl_wu_has_font()) {
        CHECK(draw_everything(1920, 1080, 0, bad, sizeof bad) > 0);
        CHECK(strstr(bad, "version 1.2.0") != NULL);
    }
    rl_menu_set_game("Pocket Hero Adventure", "Nintendo Switch, version 1.2.0", NULL, 0, 0);
    rl_menu_set_host_kind(RL_HOST_ANDROID, false);
    n = draw_everything(1080, 2400, 1.0f, bad, sizeof bad);
    if (n)
        fprintf(stderr, "    not drawable: \"%s\"\n", bad);
    CHECK_EQ(n, 0u);
    /* the shipped fonts (a build's fonts/<n>.ttf) when RELIFT_TEST_FONTS names their folder */
    const char *dir = getenv("RELIFT_TEST_FONTS");
    if (dir && *dir) {
        int loaded = 0;
        for (int i = 0; i < 5; i++) {
            char path[600];
            snprintf(path, sizeof path, "%s/%d.ttf", dir, i);
            FILE *f = fopen(path, "rb");
            if (!f)
                continue;
            fseek(f, 0, SEEK_END);
            long len = ftell(f);
            fseek(f, 0, SEEK_SET);
            uint8_t *data = malloc((size_t)len);
            if (data && fread(data, 1, (size_t)len, f) == (size_t)len) {
                rl_wu_add_font(data, (size_t)len);
                loaded++;
            }
            fclose(f);
        }
        CHECK(loaded > 0);
        CHECK(rl_wu_has_font());
        rl_menu_set_host_kind(RL_HOST_DESKTOP, true);
        rl_menu_set_game("Pocket Hero Adventure", "Nintendo Switch \u00b7 version 1.2.0", NULL, 0, 0);
        n = draw_everything(1920, 1080, 0, bad, sizeof bad);
        if (n)
            fprintf(stderr, "    not drawable: \"%s\"\n", bad);
        CHECK_EQ(n, 0u);
        /* a game's name from its own data: Japanese and accented */
        rl_menu_set_game("\u30c6\u30b9\u30c8 \u30b2\u30fc\u30e0 \u6f22\u5b57 / \u00c9dition No\u00ebl \u00e0\u00e7\u00fc",
                         "Nintendo Switch \u00b7 version 1.0.0", NULL, 0, 0);
        n = draw_everything(1920, 1080, 0, bad, sizeof bad);
        if (n)
            fprintf(stderr, "    not drawable: \"%s\"\n", bad);
        CHECK_EQ(n, 0u);
        rl_wu_reset_fonts();
    }
    cleanup();
}

TEST(menu_next_start_pill_is_muted_until_a_change_waits_and_again_when_it_is_undone)
{
    fresh(true, "pill");
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK_EQ(rl_menu_test_next_start("Shader math"), 0);
    CHECK_EQ(rl_menu_test_next_start("Frame limit"), -1);
    CHECK_EQ(rl_settings_save("gpu.math", "native"), true);
    CHECK_EQ(rl_menu_test_next_start("Shader math"), 1);
    CHECK_EQ(rl_menu_test_next_start("Window size"), 0);
    CHECK_EQ(rl_settings_save("gpu.math", "exact"), true);
    CHECK_EQ(rl_menu_test_next_start("Shader math"), 0);
    /* closing and opening again keeps what the game started with */
    rl_menu_resume();
    CHECK_EQ(rl_settings_save("gpu.math", "native"), true);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK_EQ(rl_menu_test_next_start("Shader math"), 1);
    cleanup();
}

TEST(menu_only_graphics_places_picker_values_at_the_right)
{
    fresh(true, "values");
    rl_menu_view(1920, 1080, 0);
    rl_menu_open(RL_MENU_SETTINGS, false);
    char first[192];
    look();
    snprintf(first, sizeof first, "%s", g_title);
    uint32_t pages = 0;
    do {
        CHECK((rl_menu_test_values_at_right() > 0) == !strcmp(g_title, "Graphics"));
        rl_menu_nav(RL_MENU_NEXT);
        look();
        pages++;
    } while (strcmp(g_title, first) && pages < 16);
    CHECK(pages > 3);
    cleanup();
}

TEST(menu_pause_hints_sit_on_one_line_below_the_sheet_when_the_window_is_wide)
{
    fresh(false, "hints");
    CHECK_EQ(rl_settings_set("input.menu", "gamepad:back&gamepad:start@1s"), RL_SETTING_OK);
    rl_menu_view(1920, 1080, 0);
    rl_menu_open(RL_MENU_PAUSE, false);
    CHECK_EQ(rl_menu_test_focus(), 1);
    CHECK_EQ(rl_menu_test_pause_hint_lines(), 1);
    rl_menu_view(1280, 720, 0);
    CHECK_EQ(rl_menu_test_pause_hint_lines(), 1);
    rl_menu_view(600, 1200, 1.0f);
    CHECK_EQ(rl_menu_test_pause_hint_lines(), 2);
    cleanup();
}

TEST(menu_pause_does_not_advertise_an_unconfigured_chord)
{
    fresh(false, "no_chord");
    rl_menu_view(600, 1200, 1.0f);
    rl_menu_open(RL_MENU_PAUSE, false);
    CHECK_EQ(rl_menu_test_pause_hint_lines(), 1);
    cleanup();
}

static size_t g_nsizes;
static size_t fake_sizes(rl_render_size *out, size_t max)
{
    static const rl_render_size all[] = { { 1440, "1440 lines (console)", true }, { 1152, "1152 lines", false },
                                          { 960, "960 lines", false } };
    size_t n = g_nsizes < max ? g_nsizes : max;
    for (size_t i = 0; i < n; i++)
        out[i] = all[i];
    return n;
}

TEST(menu_a_row_with_shown_when_shows_only_while_that_setting_has_the_value)
{
    fresh(false, "shownwhen");
    static const char *const layouts[] = { "edges", "custom" };
    static const rl_setting_def defs[] = {
        { .key = "layout", .type = RL_SETTING_ENUM, .label = "HUD layout", .apply = RL_APPLY_LIVE, .choices = layouts,
          .nchoices = 2, .page = "Debug", .order = 10 },
        { .key = "place_x", .type = RL_SETTING_INT, .label = "Hearts across", .apply = RL_APPLY_LIVE,
          .min_int = -15, .max_int = 15, .page = "Debug", .order = 20, .shown_when = "layout=custom" },
    };
    CHECK_EQ(rl_settings_declare(defs, 2), 2);
    rl_menu_open(RL_MENU_SETTINGS, false);
    for (int p = 0; p < 16 && strcmp(g_title, "Debug"); p++) {
        look();
        if (strcmp(g_title, "Debug"))
            rl_menu_nav(RL_MENU_NEXT);
    }
    CHECK(find("HUD layout") >= 0);
    CHECK(find("Hearts across") < 0);
    CHECK_EQ(rl_settings_set("layout", "custom"), RL_SETTING_OK);
    CHECK(find("Hearts across") >= 0);
    cleanup();
}

TEST(menu_a_locked_row_shows_its_note_takes_no_input_and_formats_its_number)
{
    fresh(false, "locked");
    static const char *const states[] = { "none", "preset", "edited" };
    static const rl_setting_def defs[] = {
        { .key = "area_state", .type = RL_SETTING_ENUM, .label = "Area state", .apply = RL_APPLY_LIVE,
          .choices = states, .nchoices = 3, .page = "Debug", .order = 10 },
        { .key = "area_fade", .type = RL_SETTING_FLOAT, .label = "Fade start", .apply = RL_APPLY_LIVE,
          .min_float = 0, .max_float = 64.9, .step_float = 0.1, .page = "Debug", .order = 20,
          .locked_when = "area_state=none", .locked_note = "Load an area", .number_format = "0.0" },
        { .key = "area_reset", .type = RL_SETTING_ACTION, .label = "Reset", .apply = RL_APPLY_LIVE, .page = "Debug",
          .order = 30, .locked_when = "area_state=none;area_state=preset",
          .locked_note = "Load an area;Using preset" },
    };
    CHECK_EQ(rl_settings_declare(defs, 3), 3);
    rl_menu_open(RL_MENU_SETTINGS, false);
    for (int p = 0; p < 16 && strcmp(g_title, "Debug"); p++) {
        look();
        if (strcmp(g_title, "Debug"))
            rl_menu_nav(RL_MENU_NEXT);
    }
    char v[96];
    CHECK_EQ(rl_menu_test_row_value("Fade start", v, sizeof v), 1);
    CHECK(strcmp(v, "Load an area") == 0);
    CHECK_EQ(rl_menu_test_row_value("Reset", v, sizeof v), 1);
    CHECK(strcmp(v, "Load an area") == 0);
    CHECK_EQ(rl_settings_set("area_state", "preset"), RL_SETTING_OK);
    CHECK_EQ(rl_menu_test_row_value("Fade start", v, sizeof v), 0);
    CHECK(strcmp(v, "0.0") == 0);
    CHECK_EQ(rl_menu_test_row_value("Reset", v, sizeof v), 1);
    CHECK(strcmp(v, "Using preset") == 0);
    CHECK_EQ(rl_settings_set("area_state", "edited"), RL_SETTING_OK);
    CHECK_EQ(rl_menu_test_row_value("Reset", v, sizeof v), 0);
    cleanup();
}

static unsigned output_count;

static uint32_t fixture_outputs(char (*names)[128], uint32_t max)
{
    static const char *const devices[] = { "Speakers", "Headphones" };
    uint32_t n = output_count < max ? output_count : max;
    for (uint32_t i = 0; i < n; i++)
        snprintf(names[i], 128, "%s", devices[i]);
    return n;
}

static const rl_audio_backend output_backend = { .name = "fixture", .outputs = fixture_outputs };

static void open_output(void)
{
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Sound"));
    int out = find("Output");
    CHECK(out >= 0);
    for (int i = 0; i < 30 && rl_menu_test_focus() != out; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), out);
    rl_menu_nav(RL_MENU_ACCEPT);
    look();
}

TEST(menu_output_capability_options_and_selection)
{
    fresh(false, "output_snapshot");
    output_count = 2;
    rl_audio_set_backend(&output_backend);
    open_output();
    int a = find("System default"), b = find("Speakers"), c = find("Headphones");
    CHECK(a >= 0 && b == a + 1 && c == b + 1);
    char why[256];
    CHECK_EQ(rl_menu_test_row_value("System default", why, sizeof why), 0);
    CHECK(!*why);
    CHECK_EQ(rl_menu_test_row_value("Speakers", why, sizeof why), 0);
    CHECK(!*why);
    CHECK_EQ(rl_menu_test_row_value("Headphones", why, sizeof why), 0);
    CHECK(!*why);
    for (int i = 0; i < 30 && rl_menu_test_focus() != c; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), c);
    rl_menu_nav(RL_MENU_ACCEPT);
    char selected[128];
    rl_setting_text("audio.output", RL_SOURCE_ENV, selected, sizeof selected);
    CHECK(!strcmp(selected, "Headphones"));
    rl_audio_set_backend(NULL);
    cleanup();
}

TEST(menu_output_empty_capability_image)
{
    fresh(false, "output_empty_snapshot");
    output_count = 0;
    rl_audio_set_backend(&output_backend);
    rl_menu_view(390, 844, 0);
    open_output();
    CHECK(find("System default") >= 0);
    CHECK(find("Speakers") < 0 && find("Headphones") < 0);
    uint32_t w, h;
    int32_t dirty[4];
    const uint8_t *pixels = rl_menu_pixels(&w, &h, dirty);
    CHECK(pixels);
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < (size_t)w * h * 4; i++)
        hash = (hash ^ pixels[i]) * 1099511628211ull;
    CHECK_EQ(w, 390);
    CHECK_EQ(h, 844);
    CHECK_EQ(hash, 13636133895081392881ull);
    rl_audio_set_backend(NULL);
    cleanup();
}

TEST(menu_sound_output_is_a_choice_of_the_backends_outputs_with_any_window_host)
{
    fresh(false, "output");
    rl_menu_open(RL_MENU_SETTINGS, false);
    look();
    while (strcmp(g_title, "Sound"))
        rl_menu_nav(RL_MENU_NEXT), look();
    int out = find("Output");
    CHECK(out >= 0);
    for (int i = 0; i < 10 && rl_menu_test_focus() != out; i++)
        rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    look();
    CHECK(find("System default") >= 0);
    cleanup();
}

TEST(menu_render_resolution_row_lists_the_games_own_sizes_and_hides_with_none)
{
    fresh(true, "sizes");
    rl_render_sizes_register(fake_sizes);
    rl_menu_view(1920, 1080, 0);
    /* a game with no list has no row */
    g_nsizes = 0;
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(find("Render resolution") < 0);
    /* a list gives the row, its choices the game's words, the console's size first and the default */
    g_nsizes = 3;
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(find("Render resolution") >= 0);
    CHECK(rl_menu_test_values_at_right() > 0);
    int at = find("Render resolution");
    while (rl_menu_test_focus() != at)
        rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    look();
    CHECK(find("1440 lines (console)") >= 0 && find("1152 lines") >= 0 && find("960 lines") >= 0);
    CHECK(find("1440 lines (console)") < find("1152 lines") && find("1152 lines") < find("960 lines"));
    /* choosing the second saves its lines; the console's own size is 0 */
    int second = find("1152 lines"), first = find("1440 lines (console)");
    int match = find("Match window");
    CHECK(match > find("960 lines"));
    CHECK_EQ(rl_setting_int("video.render_resolution"), 0);
    for (int i = 0; i < 10 && rl_menu_test_focus() != match; i++)
        rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(rl_setting_int("video.render_resolution"), -1);
    rl_menu_nav(RL_MENU_BACK);
    rl_menu_nav(RL_MENU_ACCEPT);
    look();
    for (int i = 0; i < 10 && rl_menu_test_focus() != first; i++)
        rl_menu_nav(RL_MENU_UP);
    for (int i = 0; i < 10 && rl_menu_test_focus() != second; i++)
        rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ((long)rl_setting_int("video.render_resolution"), 1152);
    /* the change waits for the next start and asks about a restart: leave that question */
    rl_menu_nav(RL_MENU_BACK);
    rl_menu_nav(RL_MENU_ACCEPT);
    look();
    for (int i = 0; i < 10 && rl_menu_test_focus() != first; i++)
        rl_menu_nav(RL_MENU_UP);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ((long)rl_setting_int("video.render_resolution"), 0);
    /* a stored size the list no longer has (another console mode) reads as the size at or below it */
    CHECK(rl_settings_save("video.render_resolution", "1000"));
    g_nsizes = 3;
    cleanup();
    rl_render_sizes_register(NULL);
}

/** @brief The pixels of a PNG rl_png_write_rgb or rl_png_write_rgba wrote (stored deflate blocks), 4 bytes each with
 * alpha 255 for RGB; NULL when the file is not one of theirs. */
static uint8_t *png_read(const char *path, uint32_t *w, uint32_t *h)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    static uint8_t file[1 << 23];
    size_t n = fread(file, 1, sizeof file, f);
    fclose(f);
    static uint8_t z[1 << 23];
    size_t zn = 0, at = 8;
    uint32_t type = 0;
    while (at + 12 <= n) {
        uint32_t len = (uint32_t)file[at] << 24 | (uint32_t)file[at + 1] << 16 | (uint32_t)file[at + 2] << 8 | file[at + 3];
        const uint8_t *d = file + at + 8;
        if (!memcmp(file + at + 4, "IHDR", 4)) {
            *w = (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3];
            *h = (uint32_t)d[4] << 24 | (uint32_t)d[5] << 16 | (uint32_t)d[6] << 8 | d[7];
            type = d[9];
        } else if (!memcmp(file + at + 4, "IDAT", 4) && zn + len <= sizeof z) {
            memcpy(z + zn, d, len);
            zn += len;
        }
        at += 12 + (size_t)len;
    }
    size_t ch = type == 6 ? 4 : 3, row = 1 + (size_t)*w * ch;
    uint8_t *raw = malloc(row * *h), *out = malloc((size_t)*w * *h * 4);
    size_t got = 0;
    for (size_t p = 2; p + 5 <= zn && raw;) {
        size_t len = (size_t)z[p + 1] | (size_t)z[p + 2] << 8;
        bool last = z[p] & 1;
        memcpy(raw + got, z + p + 5, len);
        got += len;
        p += 5 + len;
        if (last)
            break;
    }
    if (!raw || !out || got != row * *h || (type != 2 && type != 6)) {
        free(raw);
        free(out);
        return NULL;
    }
    for (uint32_t y = 0; y < *h; y++)
        for (uint32_t x = 0; x < *w; x++)
            for (size_t k = 0; k < 4; k++)
                out[((size_t)y * *w + x) * 4 + k] = k < ch ? raw[y * row + 1 + x * ch + k] : 255;
    free(raw);
    return out;
}

TEST(menu_shot_keeps_the_menus_alpha_and_a_headless_window_shot_composes_it_over_the_game)
{
    fresh(true, "shot");
    char dir[512], path[600];
    snprintf(dir, sizeof dir, "%s/rl_menu_shot_XXXXXX", t_tmpdir());
    CHECK(mkdtemp(dir) != NULL);
    const uint8_t pm[8] = { 128, 64, 0, 128, 0, 0, 0, 0 };
    snprintf(path, sizeof path, "%s/a.png", dir);
    CHECK(rl_png_write_rgba(path, 2, 1, pm, 8, true));
    uint32_t w = 0, h = 0;
    uint8_t *a = png_read(path, &w, &h);
    CHECK(a && w == 2 && h == 1);
    if (a) {
        CHECK(a[0] == 255 && a[1] == 128 && a[2] == 0 && a[3] == 128);
        CHECK(a[7] == 0);
    }
    free(a);
    unlink(path);
    rl_menu_view(640, 540, 0);
    rl_menu_open(RL_MENU_PAUSE, false);
    snprintf(path, sizeof path, "%s/window.png", dir);
    CHECK(!rl_menu_window_shot(path, 0));
    CHECK(rl_menu_window_shot_wanted());
    uint32_t mw, mh;
    int32_t d[4];
    const uint8_t *now = rl_menu_pixels(&mw, &mh, d);
    static uint8_t asked[640 * 540 * 4];
    CHECK(now && mw == 640 && mh == 540);
    if (now)
        memcpy(asked, now, sizeof asked);
    rl_menu_resume();
    static uint8_t game[320 * 180 * 4];
    for (size_t i = 0; i < sizeof game; i += 4)
        game[i] = 200, game[i + 1] = 10, game[i + 2] = 20, game[i + 3] = 255;
    rl_menu_window_shot_frame(game, 320, 180, 320 * 4, false);
    CHECK(!rl_menu_window_shot_wanted());
    uint8_t *shot = png_read(path, &w, &h);
    CHECK(shot && w == 640 && h == 540);
    const uint8_t *menu = asked;
    if (shot) {
        size_t bad = 0, see_through = 0;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t *m = menu + ((size_t)y * w + x) * 4, *o = shot + ((size_t)y * w + x) * 4;
                bool in = y >= 90 && y < 450;
                uint32_t g = in ? 200u | 10u << 8 | 20u << 16 : 0;
                uint32_t want = rl_present_overlay_blend(g, (uint32_t)m[0] | (uint32_t)m[1] << 8 | (uint32_t)m[2] << 16 |
                                                                (uint32_t)m[3] << 24);
                see_through += m[3] < 255;
                for (int k = 0; k < 3; k++)
                    bad += abs((int)o[k] - (int)((want >> (8 * k)) & 255)) > 1;
            }
        CHECK_EQ((long)bad, 0);
        CHECK(see_through > 0);
    }
    free(shot);
    unlink(path);
    rmdir(dir);
    cleanup();
}

TEST(menu_compact_bar_shows_with_a_presenter_that_draws_it_and_back_closes_it)
{
    fresh(true, "compact");
    rl_menu_open(RL_MENU_SETTINGS, false);
    rl_menu_nav(RL_MENU_COMPACT);
    CHECK(!rl_menu_compact());
    static rl_menu_presenter p;
    p = rl_menu_default_presenter;
    p.compact_bar = true;
    rl_menu_set_presenter(&p);
    rl_menu_resume();
    rl_menu_open(RL_MENU_SETTINGS, false);
    uint32_t w, h;
    int32_t d[4];
    rl_menu_pixels(&w, &h, d);
    rl_menu_nav(RL_MENU_COMPACT);
    CHECK(rl_menu_compact());
    int was = rl_menu_test_focus();
    rl_menu_nav(RL_MENU_DOWN);
    CHECK(rl_menu_test_focus() != was);
    rl_menu_nav(RL_MENU_COMPACT);
    CHECK(!rl_menu_compact());
    rl_menu_nav(RL_MENU_COMPACT);
    rl_menu_nav(RL_MENU_BACK);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(!rl_menu_compact());
    rl_menu_set_presenter(NULL);
    cleanup();
}

TEST(menu_controls_page_without_bind_head_starts_at_the_first_binding)
{
    fresh(true, "bindhead");
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Controls"));
    int with = find("A");
    CHECK(with >= 2);
    static rl_menu_presenter p;
    p = rl_menu_default_presenter;
    p.no_bind_head = true;
    rl_menu_set_presenter(&p);
    rl_menu_resume();
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Controls"));
    CHECK_EQ(find("A"), with - 2);
    CHECK_EQ(rl_menu_test_focus(), find("A"));
    rl_menu_set_presenter(NULL);
    cleanup();
}

TEST(menu_weak_laptop_row_shows_on_integrated_graphics_and_its_press_sets_the_light_settings)
{
    fresh(true, "laptop");
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Graphics"));
    CHECK(find("Set up for a weak laptop") < 0);
    setenv("RELIFT_TEST_INTEGRATED_GPU", "1", 1);
    CHECK(find("Set up for a weak laptop") >= 0);
    CHECK(rl_settings_save("picture.aa", "smaa"));
    CHECK(rl_settings_save("video.weak_laptop", "press"));
    CHECK_EQ(rl_setting_enum("picture.aa"), 0u);
    CHECK_EQ(rl_setting_choice("picture.upscaler", "game"), (int)rl_setting_enum("picture.upscaler"));
    CHECK_EQ(rl_setting_enum("system.console_mode"), 0u);
    unsetenv("RELIFT_TEST_INTEGRATED_GPU");
    cleanup();
}

static bool fake_list(char *out, size_t n)
{
    return snprintf(out, n, "%s/rl_fake_keys_%d.bin", t_tmpdir(), (int)getpid()) < (int)n;
}

TEST(pipeline_report_contains_all_max_length_metadata)
{
    char field[256];
    memset(field, 'x', sizeof field - 1);
    field[sizeof field - 1] = 0;
    char *report = rl_pipeline_report(field, field, field, "20261217-090000", 12);
    CHECK(report != NULL);
    CHECK(strstr(report, "Nothing was uploaded.\n") != NULL);
    free(report);
}

TEST(menu_save_my_pipeline_list_shows_with_a_guests_list_and_zips_it_into_downloads)
{
    fresh(true, "pipes");
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Graphics"));
    CHECK(find("Save my pipeline list") < 0);
    char keys[600], dir[600], zip[1200];
    CHECK(fake_list(keys, sizeof keys));
    FILE *f = fopen(keys, "wb");
    CHECK(f != NULL);
    if (f) {
        fwrite("RLPLK001keys", 1, 12, f);
        fclose(f);
    }
    rl_pipeline_list_register(fake_list);
    CHECK(find("Save my pipeline list") >= 0);
    snprintf(dir, sizeof dir, "%s/rl_dl_XXXXXX", t_tmpdir());
    CHECK(mkdtemp(dir) != NULL);
    setenv("XDG_DOWNLOAD_DIR", dir, 1);
    CHECK(rl_pipeline_list_save(zip, sizeof zip));
    CHECK(!strncmp(zip, dir, strlen(dir)) && strstr(zip, "-pipelines-") && strstr(zip, ".zip"));
    FILE *z = fopen(zip, "rb");
    uint8_t buf[4096];
    size_t n = z ? fread(buf, 1, sizeof buf, z) : 0;
    if (z)
        fclose(z);
    CHECK(n > 100 && buf[0] == 'P' && buf[1] == 'K' && buf[2] == 3 && buf[3] == 4);
    uint32_t crc = (uint32_t)buf[14] | (uint32_t)buf[15] << 8 | (uint32_t)buf[16] << 16 | (uint32_t)buf[17] << 24;
    CHECK_EQ(crc, rl_zip_crc32((const uint8_t *)"RLPLK001keys", 12));
    CHECK(!memcmp(buf + 30, "pipeline-keys.bin", 17) && !memcmp(buf + 47, "RLPLK001keys", 12));
    unlink(zip);
    rmdir(dir);
    unlink(keys);
    unsetenv("XDG_DOWNLOAD_DIR");
    rl_pipeline_list_register(NULL);
    cleanup();
}

TEST(menu_format_shows_values_through_a_template)
{
    char out[64];
    rl_frame_reset();
    CHECK(!strcmp(rl_menu_format("{value}%", "100", out, sizeof out), "100%"));
    CHECK(!strcmp(rl_menu_format("{value:.2f}", "1", out, sizeof out), "1.00"));
    CHECK(!strcmp(rl_menu_format("{value:.2f}", "0.5", out, sizeof out), "0.50"));
    CHECK(!strcmp(rl_menu_format("Quality {percent}% ({size})", "0.67", out, sizeof out), "Quality 67% ()"));
    rl_frame_set_picture(1920, 1080);
    CHECK(!strcmp(rl_menu_format("Quality {percent}% ({size})", "0.67", out, sizeof out), "Quality 67% (1286x724)"));
    CHECK(!strcmp(rl_menu_format("{percent}% ({size})", "0.5", out, sizeof out), "50% (960x540)"));
    CHECK(!strcmp(rl_menu_format("{{value}} {other} {value:%n}", "2", out, sizeof out), "{value} {other} {value:%n}"));
    CHECK(!strcmp(rl_menu_format("{value}", "123456789", out, 5), "1234"));
    rl_frame_reset();
}

TEST(menu_opens_with_the_keys_and_button_the_settings_name)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_menu_opens_with(RL_MENU_KEY_F1, false));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_INSERT, false));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_ESCAPE, false));
    CHECK(rl_menu_opens_with(RL_MENU_PAD_HOME, false));
    CHECK(!rl_menu_opens_with(RL_MENU_PAD_PADDLE_LEFT, false));
    CHECK_EQ(rl_settings_set("menu.shortcut", "f1_insert_escape"), RL_SETTING_OK);
    CHECK(rl_menu_opens_with(RL_MENU_KEY_INSERT, false));
    CHECK(rl_menu_opens_with(RL_MENU_KEY_ESCAPE, false));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_ESCAPE, true));
    CHECK_EQ(rl_settings_set("menu.pad_button", "paddle_right"), RL_SETTING_OK);
    CHECK(!rl_menu_opens_with(RL_MENU_PAD_HOME, false));
    CHECK(rl_menu_opens_with(RL_MENU_PAD_PADDLE_RIGHT, false));
    CHECK_EQ(rl_settings_set("menu.pad_button", "none"), RL_SETTING_OK);
    CHECK(!rl_menu_opens_with(RL_MENU_PAD_HOME, false) && !rl_menu_opens_with(RL_MENU_PAD_PADDLE_LEFT, false));
    rl_settings_reset();
}

TEST(menu_f12_only_leaves_f1_insert_and_esc_to_the_game)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_F12, false));
    CHECK_EQ(rl_settings_set("menu.shortcut", "f12"), RL_SETTING_OK);
    CHECK(rl_menu_opens_with(RL_MENU_KEY_F12, false));
    CHECK(rl_menu_opens_with(RL_MENU_KEY_F12, true));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_F1, false));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_F1, true));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_INSERT, false));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_ESCAPE, false));
    CHECK(rl_menu_opens_with(RL_MENU_PAD_HOME, false));
    const rl_setting_def *d = rl_settings_def("menu.shortcut");
    CHECK(d && d->nchoices == 4);
    CHECK(!strcmp(d->choices[0], "f1") && !strcmp(d->choices[1], "f1_insert") &&
          !strcmp(d->choices[2], "f1_insert_escape") && !strcmp(d->choices[3], "f12"));
    CHECK(!strcmp(d->choice_labels[0], "F1 only") && !strcmp(d->choice_labels[3], "F12 only"));
    CHECK(!strcmp(rl_menu_key_shortcut(), "F12"));
    CHECK_EQ(rl_settings_set("menu.shortcut", "f1_insert"), RL_SETTING_OK);
    CHECK(!strcmp(rl_menu_key_shortcut(), "F1"));
    rl_settings_reset();
}

TEST(menu_a_full_keyboard_guest_defaults_to_f12_and_a_saved_choice_wins)
{
    rl_settings_reset();
    rl_menu_full_keyboard(true);
    char text[32];
    CHECK(rl_setting_text("menu.shortcut", RL_SOURCE_ENV, text, sizeof text));
    CHECK(!strcmp(text, "f12"));
    CHECK(rl_menu_opens_with(RL_MENU_KEY_F12, false));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_F1, false));
    CHECK(rl_menu_opens_with(RL_MENU_PAD_HOME, false));
    CHECK_EQ(rl_settings_set("menu.shortcut", "f1_insert"), RL_SETTING_OK);
    CHECK(rl_menu_opens_with(RL_MENU_KEY_F1, false));
    CHECK(rl_menu_opens_with(RL_MENU_KEY_INSERT, false));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_F12, false));
    rl_settings_reset();
    rl_menu_full_keyboard(true);
    CHECK(rl_menu_opens_with(RL_MENU_KEY_F12, false));
    rl_menu_full_keyboard(false);
    CHECK(rl_menu_opens_with(RL_MENU_KEY_F1, false));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_F12, false));
    CHECK(rl_setting_text("menu.shortcut", RL_SOURCE_ENV, text, sizeof text));
    CHECK(!strcmp(text, "f1"));
    rl_settings_reset();
}

TEST(menu_names_the_current_controller_shortcuts_in_plain_words)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    const char *action = NULL;
    const char *word = rl_menu_pad_shortcut();
    CHECK(word && !strcmp(word, "Home or touchpad click"));
    CHECK_EQ(rl_settings_set("menu.pad_button", "paddle_left"), RL_SETTING_OK);
    word = rl_menu_pad_shortcut();
    CHECK(word && !strcmp(word, "Back left button"));
    CHECK_EQ(rl_settings_set("menu.pad_button", "paddle_right"), RL_SETTING_OK);
    word = rl_menu_pad_shortcut();
    CHECK(word && !strcmp(word, "Back right button"));
    CHECK_EQ(rl_settings_set("menu.pad_button", "none"), RL_SETTING_OK);
    CHECK(!rl_menu_pad_shortcut());
    CHECK_EQ(rl_settings_set("input.menu", "gamepad:back&gamepad:start@1s"), RL_SETTING_OK);
    word = rl_menu_extra_shortcut(&action);
    CHECK(word && !strcmp(word, "Minus + Plus") && action && !strcmp(action, "held for 1 second"));
    CHECK_EQ(rl_settings_set("input.menu", "gamepad:back&gamepad:start"), RL_SETTING_OK);
    word = rl_menu_extra_shortcut(&action);
    CHECK(word && !strcmp(word, "Minus + Plus") && action && !strcmp(action, "pressed together"));
    rl_settings_reset();
}

TEST(frame_watched_programs_say_the_frame_they_last_ran_in)
{
    rl_frame_reset();
    CHECK(!rl_frame_watch_program("3c3b"));
    CHECK(!rl_frame_watch_program("3C3BBD6CC0E65ABD"));
    CHECK(rl_frame_watch_program("3c3bbd6cc0e65abd"));
    CHECK(rl_frame_watch_program("3c3bbd6cc0e65abd"));
    CHECK(rl_frame_program_seen("3c3bbd6cc0e65abd") == 0);
    rl_frame_presented();
    rl_frame_presented();
    rl_frame_program_ran("3c3bbd6cc0e65abd00112233445566778899aabbccddeeff00112233445566");
    rl_frame_program_ran("ffffffffffffffff00112233445566778899aabbccddeeff00112233445566");
    CHECK(rl_frame_program_seen("3c3bbd6cc0e65abd") == 2);
    rl_frame_presented();
    CHECK(rl_frame_program_seen("3c3bbd6cc0e65abd") == 2);
    CHECK(rl_frame_program_seen("ffffffffffffffff") == 0);
    rl_frame_reset();
    CHECK(rl_frame_program_seen("3c3bbd6cc0e65abd") == 0);
}
static void mock_controls(void)
{
    static const rl_control_decl ctl[] = {
        { "a", RL_CONTROL_BUTTON, "key:space,key:l,gamepad:south", NULL },
        { "b", RL_CONTROL_BUTTON, "key:k,key:escape,gamepad:east", NULL },
        { "x", RL_CONTROL_BUTTON, "key:i,gamepad:west", NULL },
        { "y", RL_CONTROL_BUTTON, "key:j,gamepad:north", NULL },
        { "lstick", RL_CONTROL_BUTTON, "key:w,key:a,key:s,key:d,gamepad:left_stick", NULL },
        { "rstick", RL_CONTROL_BUTTON, "mouse:look_x,mouse:look_y,gamepad:right_stick", NULL },
        { "l", RL_CONTROL_BUTTON, "key:q,gamepad:left_shoulder", NULL },
        { "r", RL_CONTROL_BUTTON, "key:e,gamepad:right_shoulder", NULL },
        { "zl", RL_CONTROL_BUTTON, "key:z,gamepad:left_trigger", NULL },
        { "zr", RL_CONTROL_BUTTON, "key:c,gamepad:right_trigger", NULL },
        { "minus", RL_CONTROL_BUTTON, "key:backspace,gamepad:back", NULL },
        { "plus", RL_CONTROL_BUTTON, "key:enter,gamepad:start", NULL },
    };
    static const rl_port_decl port = { "p1", "pad", 12, ctl };
    g_fresh_port = &port;
}

/** @brief The controls page drawn at a size with its first binding row selected. */
static rl_menu_controls_info controls_page(uint32_t w, uint32_t h, float scale, bool dark, const char *shot_name)
{
    rl_menu_controls_info info;
    rl_menu_view(w, h, scale);
    rl_menu_set_dark(dark);
    rl_menu_open(RL_MENU_SETTINGS, false);
    rl_menu_show_page("Controls");
    uint32_t pw, ph;
    int32_t d[4];
    rl_menu_pixels(&pw, &ph, d);
    rl_menu_nav(RL_MENU_DOWN);
    rl_menu_pixels(&pw, &ph, d);
    if (shot_name)
        shot(shot_name);
    rl_menu_test_controls(&info);
    return info;
}

static float mid(const float *b, int axis) { return axis ? (b[1] + b[3]) / 2 : (b[0] + b[2]) / 2; }

static bool inside_box(const float *b, float x, float y) { return x >= b[0] && x <= b[2] && y >= b[1] && y <= b[3]; }

TEST(menu_controls_follow_the_first_declared_pad)
{
    static const rl_control_decl controls[] = {
        { "a", RL_CONTROL_BUTTON, "gamepad:east,key:x", "Action A" },
        { "b", RL_CONTROL_BUTTON, "gamepad:south,key:z", "Action B" },
    };
    static const char *const ids[] = { "pad", "pad1", "p1" };
    for (size_t i = 0; i < sizeof ids / sizeof ids[0]; ++i) {
        const rl_port_decl port = { ids[i], "pad", 2, controls };
        g_fresh_port = &port;
        fresh(false, ids[i]);
        rl_menu_controls_info info = controls_page(390, 844, 0.36f, true, NULL);
        CHECK(find("Action A") >= 0 && find("Action B") >= 0);
        CHECK(info.first_row[2] > info.first_row[0]);
        float x = mid(info.first_row, 0), y = mid(info.first_row, 1);
        rl_menu_pointer(0, x, y);
        rl_menu_pointer(2, x, y);
        CHECK(rl_menu_capturing());
        rl_menu_capture("gamepad:south");
        char a[32], b[32];
        snprintf(a, sizeof a, "bind.%s.a", ids[i]);
        snprintf(b, sizeof b, "bind.%s.b", ids[i]);
        CHECK(!strcmp(rl_setting_binding(a), "key:x,gamepad:south"));
        CHECK(!strcmp(rl_setting_binding(b), "key:z"));
        rl_menu_pointer(0, x, y);
        rl_menu_pointer(2, x, y);
        CHECK(rl_menu_capturing());
        rl_menu_nav(RL_MENU_CLEAR);
        CHECK(!rl_menu_capturing());
        CHECK(!*rl_setting_binding(a));
        int reset = find("Reset player 1");
        CHECK(reset >= 0);
        for (int j = 0; j < 10 && rl_menu_test_focus() != reset; j++)
            rl_menu_nav(RL_MENU_DOWN);
        CHECK_EQ(rl_menu_test_focus(), reset);
        rl_menu_nav(RL_MENU_ACCEPT);
        CHECK(!strcmp(rl_setting_binding(a), controls[0].defaults));
        CHECK(!strcmp(rl_setting_binding(b), controls[1].defaults));
        cleanup();
    }
}

TEST(menu_controls_use_declared_labels_and_load_bindings_by_id)
{
    char label[] = "Left stick horizontal";
    rl_control_decl controls[] = {
        { "left_x", RL_CONTROL_AXIS, "gamepad:left_x", NULL },
        { "extra_button", RL_CONTROL_BUTTON, NULL, NULL },
        { "other_button", RL_CONTROL_BUTTON, NULL, "" },
    };
    const rl_port_decl port = { "p1", "pad", 3, controls };
    g_fresh_port = &port;
    fresh(false, "control_labels");
    CHECK(rl_settings_save("bind.p1.left_x", "gamepad:right_x"));
    controls[0].label = label;
    fresh(false, "control_labels");
    label[0] = 0;
    char *args[] = { "test", NULL };
    CHECK(rl_settings_args(1, args) > 0);
    CHECK(!strcmp(rl_setting_binding("bind.p1.left_x"), "gamepad:right_x"));
    controls_page(390, 844, 0.36f, true, NULL);
    CHECK(find("Left stick horizontal") >= 0);
    CHECK(find("Left x") < 0);
    CHECK(find("Extra button") >= 0);
    CHECK(find("Other button") >= 0);
    cleanup();
}

TEST(menu_controls_keeps_long_controller_bindings_inside_phone_rows)
{
    static const rl_control_decl controls[] = {
        { "up", RL_CONTROL_BUTTON, "key:up,gamepad:dpad_up,gamepad:left_y+", NULL },
        { "down", RL_CONTROL_BUTTON, "key:down,gamepad:south", NULL },
    };
    static const rl_port_decl port = { "p1", "pad", 2, controls };
    g_fresh_port = &port;
    fresh(true, "narrow_binding");
    rl_menu_controls_info info = controls_page(390, 844, 0.36f, true, NULL);
    uint32_t w, h;
    int32_t dirty[4];
    const uint8_t *px = rl_menu_pixels(&w, &h, dirty);
    CHECK(px && w == 390 && h == 844);
    const float *row = info.first_row;
    CHECK(row[0] > 0 && row[2] < w && row[1] > 0 && row[3] < h);
    bool first_line = false, second_line = false, outside = false;
    for (int y = (int)row[1] + 4; y < (int)row[3] - 4; y++)
        for (int x = (int)(row[0] + 0.68f * (row[2] - row[0])); x < (int)w; x++) {
            const uint8_t *p = px + ((size_t)y * w + (size_t)x) * 4;
            if (p[0] <= 150 || p[1] <= 150 || p[2] <= 150)
                continue;
            if (x >= (int)row[2] - 3)
                outside = true;
            else if (y < (int)mid(row, 1))
                first_line = true;
            else if (y > (int)mid(row, 1) + 5)
                second_line = true;
        }
    CHECK(!outside);
    CHECK(first_line && second_line);
    cleanup();
}

TEST(menu_controls_page_puts_the_picture_left_of_the_rows_on_a_wide_window_and_over_them_on_a_narrow_one)
{
    mock_controls();
    fresh(true, "layouts");
    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    rl_menu_controls_info wide = controls_page(1920, 1080, 0, true, NULL);
    CHECK_EQ(wide.layout, 1);
    CHECK_EQ(wide.model, RL_PAD_XBOXONE);
    CHECK(wide.card[2] <= wide.first_row[0]);
    CHECK(wide.card[1] < wide.first_row[1] + 10 && wide.card[3] > wide.first_row[1]);
    rl_menu_controls_info narrow = controls_page(1024, 768, 0, true, NULL);
    CHECK_EQ(narrow.layout, 2);
    CHECK(narrow.card[3] <= narrow.first_row[1]);
    CHECK(fabsf(narrow.card[0] - narrow.first_row[0]) < 2 && fabsf(narrow.card[2] - narrow.first_row[2]) < 2);
    rl_menu_controls_info phone = controls_page(1080, 2400, 1.0f, false, NULL);
    CHECK_EQ(phone.layout, 2);
    CHECK(phone.card[3] <= phone.first_row[1]);
    CHECK(phone.card[2] - phone.card[0] > 900);
    /* the threshold is the content's width: 16:10 is wide, 3:2 is not */
    CHECK_EQ(controls_page(1600, 1000, 0, true, NULL).layout, 1);
    CHECK_EQ(controls_page(1500, 1000, 0, true, NULL).layout, 2);
    cleanup();
}

TEST(menu_controls_page_lights_the_control_of_the_selected_row_with_a_callout_from_its_edge)
{
    mock_controls();
    fresh(true, "callout");
    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    rl_menu_controls_info a = controls_page(1920, 1080, 0, true, NULL);
    CHECK_EQ(a.highlighted, 1);
    CHECK(a.callout);
    CHECK(!strcmp(a.label_text, "A: Space, L"));
    float cx = mid(a.control, 0), cy = mid(a.control, 1);
    float half = fminf(a.control[2] - a.control[0], a.control[3] - a.control[1]) / 2;
    float r = hypotf(a.line[0] - cx, a.line[1] - cy);
    CHECK(r > half * 0.85f && r < half * 1.2f);
    CHECK(!inside_box(a.label, a.line[0], a.line[1]));
    CHECK(inside_box(a.card, a.label[0], a.label[1]) && inside_box(a.card, a.label[2], a.label[3]));
    CHECK(a.label[2] - a.label[0] > 100);
    /* the next row lights another control, and a stick row lights the stick */
    rl_menu_nav(RL_MENU_DOWN);
    rl_menu_controls_info b;
    rl_menu_test_controls(&b);
    CHECK(!strcmp(b.label_text, "B: K, Esc"));
    CHECK(fabsf(mid(b.control, 0) - cx) > 20 || fabsf(mid(b.control, 1) - cy) > 20);
    for (int i = 0; i < 3; i++)
        rl_menu_nav(RL_MENU_DOWN);
    uint32_t pw, ph;
    int32_t d[4];
    rl_menu_pixels(&pw, &ph, d);
    rl_menu_test_controls(&b);
    CHECK(!strncmp(b.label_text, "Left stick: W, A", 16));
    CHECK_EQ(b.highlighted, 1);
    CHECK(b.callout);
    cleanup();
}

TEST(menu_controls_page_shows_the_keyboard_picture_to_keyboard_players_and_the_pad_in_use_otherwise)
{
    mock_controls();
    fresh(true, "kbm");
    rl_menu_controls_info k = controls_page(1920, 1080, 0, true, NULL);
    CHECK_EQ(k.model, RL_PAD_KBM);
    CHECK_EQ(k.highlighted, 2);
    CHECK(k.callout && !strcmp(k.label_text, "A: Space, L"));
    CHECK(!inside_box(k.label, k.line[0], k.line[1]));
    static const struct {
        const char *prompts;
        int model;
    } t[] = { { "playstation4", RL_PAD_DS4 }, { "playstation5", RL_PAD_DUALSENSE }, { "switch", RL_PAD_SWITCHPRO },
              { "steam", RL_PAD_STEAM2026 }, { "xbox", RL_PAD_XBOXONE } };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        CHECK_EQ(rl_settings_set("input.prompts", t[i].prompts), RL_SETTING_OK);
        rl_menu_controls_info p = controls_page(1920, 1080, 0, true, NULL);
        CHECK_EQ(p.model, t[i].model);
        CHECK_EQ(p.highlighted, 1);
        CHECK(p.callout);
    }
    cleanup();
}

TEST(menu_controls_page_a_press_on_a_control_of_the_picture_opens_the_rebind_of_its_row)
{
    mock_controls();
    fresh(true, "click");
    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    rl_menu_controls_info a = controls_page(1920, 1080, 0, true, NULL);
    float x = mid(a.control, 0), y = mid(a.control, 1);
    CHECK(!rl_menu_capturing());
    rl_menu_pointer(0, x, y);
    rl_menu_pointer(2, x, y);
    CHECK(rl_menu_capturing());
    char t[192];
    uint32_t n = rl_menu_test_rows(t, sizeof t, g_rows, 64);
    (void)n;
    rl_menu_nav(RL_MENU_BACK);
    CHECK(!rl_menu_capturing());
    cleanup();
}

TEST(menu_rebind_takes_the_back_button_on_a_short_press_and_cancels_on_a_hold)
{
    fresh(false, "live");
    rl_menu_open(RL_MENU_SETTINGS, false);
    look();
    while (strcmp(g_title, "Controls"))
        rl_menu_nav(RL_MENU_NEXT), look();
    int a = find("A");
    CHECK(a >= 0);
    for (int i = 0; i < 10 && rl_menu_test_focus() != a; i++)
        rl_menu_nav(RL_MENU_DOWN);
    /* B is a button like any other while a control waits for one: a short press binds it */
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK(rl_menu_capturing());
    rl_menu_capture_held("gamepad:east", 200000000ull);
    CHECK(!rl_menu_capturing());
    CHECK(strstr(rl_setting_binding("bind.p1.a"), "gamepad:east") != NULL);
    /* holding a button cancels, so a pad alone can still leave without binding */
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK(rl_menu_capturing());
    rl_menu_capture_held("gamepad:west", RL_MENU_CAPTURE_CANCEL_NS);
    CHECK(!rl_menu_capturing());
    CHECK(strstr(rl_setting_binding("bind.p1.a"), "gamepad:west") == NULL);
    cleanup();
}

/** @brief Read the center line of the painted scrollbar, not a second copy of its geometry. */
static void check_scrollbar(uint32_t w, uint32_t h, float scale, int columns, int x, int top, int end)
{
    rl_menu_model m = { .w = w, .h = h, .scale = scale, .dark = true, .sidebar = true };
    m.cv = (rl_tp_canvas){ .w = w, .h = h, .px = calloc((size_t)w * h, 4) };
    CHECK(m.cv.px);
    rl_menu_row rows[24] = { 0 };
    for (int i = 0; i < 24; i++)
        rows[i] = (rl_menu_row){ .kind = K_PLAIN, .col = -1, .title = "Setting" };
    const rl_menu_presenter *p = &rl_menu_default_presenter;
    p->draw_settings(&m, rows, 24, "Graphics", true);
    CHECK_EQ(rows[12].x > rows[0].x, columns == 2);
    const rl_menu_row *last_row = &rows[23];
    float content = last_row->y + last_row->h - rows[0].y;
    float view = (float)h / scale - 116 - rows[0].y;
    CHECK(content > view);
    m.sidebar = false;
    m.focus = 24 / columns - 2;
    p->draw_settings(&m, rows, 24, "Graphics", true);
    const rl_menu_row *r = &rows[m.focus];
    int edge = (int)((r->y + r->h - m.scroll) * scale);
    int center = (int)((r->x + r->w / 2) * scale);
    CHECK_EQ(m.cv.px[((size_t)edge * w + (size_t)center) * 4 + 2], 255);
    float thumb = (float)(end - top) * view / content;
    for (int pos = 0; pos <= 3; pos++) {
        m.sidebar = pos != 2;
        m.focus = 23;
        m.scroll = pos == 1 ? (content - view) / 2 : 0;
        p->draw_settings(&m, rows, pos == 3 ? 2 : 24, "Graphics", true);
        int first = -1, last = -1, track = 0;
        for (int y = 0; y < (int)h; y++) {
            const uint8_t *px = m.cv.px + ((size_t)y * w + (size_t)x) * 4;
            if (px[0] == 0x41 && px[1] == 0x49 && px[2] == 0x56)
                track++;
            if (px[0] == 0x89 && px[1] == 0xb4 && px[2] == 0xff) {
                if (first < 0)
                    first = y;
                last = y;
            }
        }
        if (pos == 3) {
            CHECK_EQ(first, -1);
            CHECK_EQ(track, 0);
        } else {
            CHECK(fabsf((float)(last - first + 1) - thumb) < 2);
            CHECK(fabsf((float)(first - top) - ((float)(end - top) - thumb) * (float)pos / 2) < 2);
            CHECK(fabsf((float)(end - top - track) - thumb) < 3);
        }
    }
    free(m.cv.px);
}

TEST(menu_scrollbar_follows_the_whole_list)
{
    fresh(true, "bar");
    check_scrollbar(1920, 1080, 0.6f, 2, 1899, 205, 1021);
    check_scrollbar(1280, 720, 0.5f, 1, 1100, 170, 672);
    cleanup();
}

TEST(menu_controls_page_keeps_the_picture_in_place_while_the_rows_scroll)
{
    mock_controls();
    fresh(true, "scroll");
    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    rl_menu_controls_info first = controls_page(800, 600, 0, true, NULL);
    CHECK_EQ(first.layout, 2);
    for (int i = 0; i < 11; i++)
        rl_menu_nav(RL_MENU_DOWN);
    uint32_t pw, ph;
    int32_t d[4];
    rl_menu_pixels(&pw, &ph, d);
    rl_menu_controls_info last;
    rl_menu_test_controls(&last);
    CHECK(fabsf(last.card[1] - first.card[1]) < 1 && fabsf(last.card[3] - first.card[3]) < 1);
    CHECK(last.callout);
    CHECK(!strncmp(last.label_text, "Plus", 4));
    CHECK(last.first_row[1] < first.first_row[1] - 50);
    CHECK(last.card[3] < (float)ph * 0.7f);
    cleanup();
}

static void load_test_fonts(void)
{
    const char *dir = getenv("RELIFT_TEST_FONTS");
    for (int i = 0; dir && *dir && i < 5; i++) {
        char path[600];
        snprintf(path, sizeof path, "%s/%d.ttf", dir, i);
        FILE *f = fopen(path, "rb");
        if (!f)
            continue;
        fseek(f, 0, SEEK_END);
        long len = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *data = malloc((size_t)len);
        if (data && fread(data, 1, (size_t)len, f) == (size_t)len)
            rl_wu_add_font(data, (size_t)len);
        fclose(f);
    }
}

TEST(menu_graphics_hints_use_drawable_symbols)
{
    fresh(true, "graphics_hint_font");
    uint8_t *font = NULL;
    const char *path = getenv("RELIFT_TEST_HINT_FONT");
    if (path) {
        CHECK(!rl_wu_has_font());
        FILE *f = fopen(path, "rb");
        CHECK(f != NULL);
        CHECK_EQ(fseek(f, 0, SEEK_END), 0);
        long len = ftell(f);
        CHECK(len > 0);
        rewind(f);
        font = malloc((size_t)len);
        CHECK(font != NULL);
        size_t got = fread(font, 1, (size_t)len, f);
        CHECK_EQ(fclose(f), 0);
        CHECK_EQ(got, (size_t)len);
        rl_wu_add_font(font, got);
        CHECK(rl_wu_has_font());
    }
    uint32_t w, h;
    int32_t dirty[4];
    char page_missing[128], picker_missing[128];
    rl_wu_missing_glyphs(NULL, 0);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Graphics"));
    CHECK_EQ(find("Upscaling"), 0);
    CHECK(rl_menu_pixels(&w, &h, dirty));
    uint32_t page = rl_wu_missing_glyphs(page_missing, sizeof page_missing);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(find("NVIDIA DLSS"), 1);
    CHECK(rl_menu_pixels(&w, &h, dirty));
    uint32_t picker = rl_wu_missing_glyphs(picker_missing, sizeof picker_missing);
    if (page || picker)
        fprintf(stderr, "    Graphics missing: %s; chooser missing: %s\n", page_missing, picker_missing);
    rl_wu_reset_fonts();
    free(font);
    cleanup();
    CHECK_EQ(page + picker, 0u);
}

TEST(menu_graphics_profile_auto_keeps_the_gpu_profile_after_accept)
{
    fresh(true, "graphics_profile");
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    rl_upscale_set_in_frame(true);
    bool seeded = rl_settings_profile("picture.upscaler", "dlss") == RL_SETTING_OK;
    rl_menu_open(RL_MENU_SETTINGS, false);
    bool opened = rl_menu_show_page("Graphics");
    rl_menu_nav(RL_MENU_ACCEPT);
    int auto_row = find("Auto (DLSS on this GPU)");
    int focus = rl_menu_test_focus();
    rl_menu_nav(RL_MENU_ACCEPT);
    int source = rl_settings_origin("picture.upscaler");
    rl_upscale_set_in_frame(false);
    cleanup();
    CHECK(seeded && opened);
    CHECK_EQ(auto_row, 0);
    CHECK_EQ(focus, auto_row);
    CHECK_EQ(source, RL_SETTING_FROM_PROFILE);
}

static bool graphics_header_has_adapter(void)
{
    uint32_t w, h;
    int32_t dirty[4];
    const uint8_t *pixels = rl_menu_pixels(&w, &h, dirty);
    if (!pixels || h < 140)
        return false;
    for (uint32_t y = 85; y < 135; y++) {
        const uint8_t *right = pixels + (size_t)y * w * 4;
        for (uint32_t x = w * 3 / 4; x < w - 25; x++)
            if (memcmp(right + x * 4, right + (w - 1) * 4, 4))
                return true;
    }
    return false;
}

TEST(menu_graphics_does_not_show_a_gpu_from_the_hardware_profile)
{
    fresh(true, "gpu_header_unavailable");
    CHECK_EQ(rl_settings_set("profile", "false"), RL_SETTING_OK);
    rl_hwprofile_apply(&(rl_hw){ .gpu = "Not the active Vulkan device" });
    rl_menu_view(1280, 800, 0);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Graphics"));
    uint32_t w, h;
    int32_t dirty[4];
    CHECK(rl_menu_pixels(&w, &h, dirty));
    CHECK(!graphics_header_has_adapter());
    cleanup();
}

TEST(menu_graphics_anti_aliasing_off_explains_what_is_disabled)
{
    fresh(true, "aa_help");
    const rl_setting_def *aa = rl_settings_def("picture.aa");
    CHECK(aa && aa->nchoices && aa->choice_help);
    CHECK(!strcmp(aa->choices[0], "off"));
    CHECK(!strcmp(aa->choice_help[0], "Skips extra smoothing of jagged edges"));
    cleanup();
}

TEST(menu_graphics_cards_render_and_open_ordered_choices_at_both_sizes)
{
    fresh(true, "graphics_design");
    load_test_fonts();
    const rlvk_dev *device = NULL;
    if (getenv("RELIFT_MENU_SHOTS")) {
        CHECK_EQ(rl_settings_set("profile", "false"), RL_SETTING_OK);
        device = rl_vkdev();
        if (device)
            CHECK(!strcmp(rl_vkdev_active_name(), device->name));
        CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    }
    const uint32_t widths[] = {1280, 390}, heights[] = {800, 844};
    const char *const graphics[] = {"graphics-desktop-light", "graphics-desktop-dark",
                                    "graphics-phone-light", "graphics-phone-dark"};
    const char *const picker[] = {"picker-desktop-light", "picker-desktop-dark",
                                  "picker-phone-light", "picker-phone-dark"};
    for (int size = 0; size < 2; ++size) {
        for (int dark = 0; dark < 2; ++dark) {
            rl_menu_view(widths[size], heights[size], 0);
            rl_menu_set_dark(dark);
            rl_menu_open(RL_MENU_SETTINGS, false);
            CHECK(rl_menu_show_page("Graphics"));
            CHECK_EQ(find("Upscaling"), 0);
            CHECK_EQ(find("Anti-aliasing"), 1);
            CHECK_EQ(find("Frame generation"), 2);
            CHECK(rl_menu_test_values_at_right() > 0);
            if (device && *device->name && !size)
                CHECK(graphics_header_has_adapter());
            shot(graphics[2 * size + dark]);
            uint32_t w, h;
            int32_t dirty[4];
            CHECK(rl_menu_pixels(&w, &h, dirty));
            int hit = -1;
            float x = size ? 350 : 1215;
            uint32_t y = 0;
            for (; y < h; ++y)
                if (rl_menu_default_presenter.hit(NULL, x, (float)y, &hit) == H_ROW && hit == 0)
                    break;
            CHECK(y < h);
            rl_menu_pointer(0, x, (float)y + 4);
            rl_menu_pointer(2, x, (float)y + 4);
            CHECK_EQ(find("Auto (Off in window)"), 0);
            CHECK_EQ(find("NVIDIA DLSS"), 1);
            CHECK_EQ(find("AMD FSR 3"), 2);
            CHECK_EQ(find("AMD FSR 2"), 3);
            shot(picker[2 * size + dark]);
            rl_menu_nav(RL_MENU_BACK);
            CHECK_EQ(rl_menu_test_focus(), 0);
            rl_menu_resume();
        }
    }
    rl_wu_reset_fonts();
    cleanup();
}

TEST(menu_gb_border_keeps_all_graphics_rows_and_a_focused_screen_fit)
{
    static const rl_setting_def fixtures[] = {
        { .key = "video.sgb_border", .type = RL_SETTING_BOOL, .label = "Super Game Boy border",
          .page = "Picture", .def_int = 1, .apply = RL_APPLY_LIVE, .scope = RL_SCOPE_DEVICE },
        { .key = "video.gb_color_correction", .type = RL_SETTING_BOOL, .label = "Color correction",
          .page = "Picture", .def_int = 1, .apply = RL_APPLY_LIVE },
    };
    static const rl_menu_picture_preview preview = {
        .choice = "video.sgb_border", .secondary = "video.gb_color_correction",
        .absent_help = "No border", .normal_caption = "Normal", .expanded_caption = "Expanded",
    };
    const uint32_t sizes[][2] = {{1200, 850}, {390, 844}};
    for (size_t s = 0; s < sizeof sizes / sizeof *sizes; s++) {
        fresh(false, "gb_border_graphics");
        rl_report_info("guest", "gb");
        CHECK_EQ(rl_settings_declare(fixtures, 2), 2);
        rl_menu_view(sizes[s][0], sizes[s][1], 0);
        rl_menu_open(RL_MENU_SETTINGS, false);
        CHECK(rl_menu_show_page("Graphics"));
        look();
        char baseline[64][128], values[64][128] = {{0}};
        int focus[64];
        const uint32_t count = g_n;
        CHECK(count > 3 && count < 64);
        memcpy(baseline, g_rows, sizeof baseline);
        for (uint32_t i = 0; i < count; i++) {
            (void)rl_menu_test_row_value(baseline[i], values[i], sizeof values[i]);
            focus[i] = rl_menu_test_focus();
            rl_menu_nav(RL_MENU_DOWN);
        }
        CHECK(rl_menu_show_page("Picture"));
        look();
        char picture[64][128], picture_focus[64][128];
        uint32_t picture_count = 0, picture_focus_count = 0;
        for (uint32_t i = 0; i < g_n; i++)
            if (strcmp(g_rows[i], "Super Game Boy border"))
                snprintf(picture[picture_count++], sizeof picture[0], "%s", g_rows[i]);
        int prev = -1;
        for (uint32_t i = 0; i < g_n; i++) {
            int row = rl_menu_test_focus();
            if (row == prev)
                break;
            if (row >= 0 && (uint32_t)row < g_n && strcmp(g_rows[row], "Super Game Boy border"))
                snprintf(picture_focus[picture_focus_count++], sizeof picture_focus[0], "%s", g_rows[row]);
            prev = row;
            rl_menu_nav(RL_MENU_DOWN);
        }
        rl_menu_set_picture_preview(&preview);
        CHECK(rl_menu_show_page("Graphics"));
        look();
        CHECK_EQ(g_n, count);
        for (uint32_t i = 0; i < count; i++) {
            char value[128] = "";
            CHECK(!strcmp(g_rows[i], baseline[i]));
            (void)rl_menu_test_row_value(baseline[i], value, sizeof value);
            CHECK(!strcmp(value, values[i]));
            CHECK_EQ(rl_menu_test_focus(), focus[i]);
            rl_menu_nav(RL_MENU_DOWN);
        }
        CHECK(rl_menu_show_page("Picture"));
        for (uint32_t i = 0; i < picture_count; i++)
            CHECK(find(picture[i]) >= 0);
        prev = -1;
        bool visited[64] = {0};
        for (uint32_t i = 0; i < g_n; i++) {
            int row = rl_menu_test_focus();
            if (row == prev)
                break;
            for (uint32_t j = 0; row >= 0 && (uint32_t)row < g_n && j < picture_focus_count; j++)
                if (!strcmp(g_rows[row], picture_focus[j]))
                    visited[j] = true;
            prev = row;
            rl_menu_nav(RL_MENU_DOWN);
        }
        for (uint32_t i = 0; i < picture_focus_count; i++)
            CHECK(visited[i]);
        CHECK(rl_menu_show_page("Picture"));
        CHECK_EQ(find("Screen fit..."), 2);
        rl_menu_nav(RL_MENU_DOWN);
        rl_menu_nav(RL_MENU_DOWN);
        rl_menu_nav(RL_MENU_ACCEPT);
        CHECK_EQ(find("Screen fit"), 0);
        CHECK_EQ(find("Picture"), 1);
        CHECK_EQ(g_n, 3);
        rl_menu_nav(RL_MENU_ACCEPT);
        CHECK_EQ(find("Integer scaling"), 1);
        rl_menu_nav(RL_MENU_DOWN);
        rl_menu_nav(RL_MENU_ACCEPT);
        CHECK_EQ(rl_setting_enum("picture.filter"), RL_POST_FILTER_INTEGER);
        CHECK_EQ(find("Screen fit"), 0);
        rl_menu_nav(RL_MENU_DOWN);
        rl_menu_nav(RL_MENU_ACCEPT);
        CHECK_EQ(find("Super Game Boy border"), 0);
        rl_menu_set_picture_preview(NULL);
        cleanup();
    }
}

TEST(menu_gb_picture_keeps_the_full_integer_preview_at_browser_scale)
{
    static const rl_setting_def fixture = {
        .key = "video.sgb_border", .type = RL_SETTING_BOOL, .label = "Super Game Boy border",
        .page = "Picture", .def_int = 1, .apply = RL_APPLY_LIVE, .scope = RL_SCOPE_DEVICE,
    };
    static const rl_menu_picture_preview preview = {
        .choice = "video.sgb_border", .secondary = "video.gb_color_correction",
        .absent_help = "This game has not uploaded a border.", .normal_caption = "Game Boy picture only.",
        .expanded_caption = "Game Boy picture inside the border. Border artwork may cover parts of the picture.",
    };
    static uint8_t rgb[256 * 224 * 3];
    const uint32_t sizes[][2] = {{1200, 850}, {390, 844}};
    for (size_t s = 0; s < sizeof sizes / sizeof *sizes; s++) {
        for (size_t i = 0; i < sizeof rgb; i += 3) {
            rgb[i] = 201;
            rgb[i + 1] = 7;
            rgb[i + 2] = 247;
        }
        static const rl_setting_def secondary = {
            .key = "video.gb_color_correction", .type = RL_SETTING_BOOL, .label = "Color correction",
            .help = "The colors as the console's screen shows them.", .page = "Picture", .def_int = 1, .apply = RL_APPLY_LIVE,
        };
        fresh(false, "gb_preview_raster");
        CHECK_EQ(rl_settings_declare(&fixture, 1), 1);
        CHECK_EQ(rl_settings_declare(&secondary, 1), 1);
        rl_menu_set_picture_preview(&preview);
        rl_menu_publish_picture(rgb, 160, 144, rgb, 256, 224);
        uint32_t w = sizes[s][0], h = sizes[s][1];
        rl_menu_view(w, h, (float)(w < h ? w : h) / 1080.0f);
        rl_menu_open(RL_MENU_SETTINGS, false);
        CHECK(rl_menu_show_page("Picture"));
        int32_t dirty[4];
        const uint8_t *pixels = rl_menu_pixels(&w, &h, dirty);
        CHECK(pixels);
        uint32_t width = 0, rows = 0;
        for (uint32_t y = 0; y < h; y++) {
            uint32_t row = 0;
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t *p = pixels + ((size_t)y * w + x) * 4;
                row += p[0] == 201 && p[1] == 7 && p[2] == 247 && p[3] == 255;
            }
            if (row) {
                if (!width)
                    width = row;
                CHECK_EQ(row, width);
                rows++;
            }
        }
        CHECK(width == 256 || width == 512);
        CHECK_EQ(rows, width / 256 * 224);
        if (s == 0) {
            CHECK(rl_menu_show_page("Graphics"));
            rl_menu_publish_picture(rgb, 160, 144, NULL, 0, 0);
            CHECK(rl_menu_show_page("Picture"));
            pixels = rl_menu_pixels(&w, &h, dirty);
            CHECK(pixels);
            uint32_t visible = 0;
            for (size_t i = 0; i < (size_t)w * h * 4; i += 4)
                visible += pixels[i] == 201 && pixels[i + 1] == 7 && pixels[i + 2] == 247 && pixels[i + 3] == 255;
            CHECK_EQ(visible, 320 * 288);
        }
        rl_menu_set_picture_preview(NULL);
        cleanup();
    }
}
TEST(menu_gb_phone_preview_choices_keep_description_and_value_apart)
{
    static const rl_setting_def fixture = {
        .key = "video.sgb_border", .type = RL_SETTING_BOOL, .label = "Super Game Boy border",
        .help = "Shows the border drawn by the game.",
        .page = "Picture", .def_int = 1, .apply = RL_APPLY_LIVE, .scope = RL_SCOPE_DEVICE,
    };
    static const rl_menu_picture_preview preview = {
        .choice = "video.sgb_border", .secondary = "video.gb_color_correction",
        .absent_help = "This game has not uploaded a border.",
        .normal_caption = "Game Boy picture only.", .expanded_caption = "Game Boy picture inside the border.",
    };
    static const uint8_t normal[160 * 144 * 3], bordered[256 * 224 * 3];
    for (int dark = 0; dark < 2; dark++) {
        for (int host = 0; host < 2; host++) {
            fresh(false, "gb_phone_choice_rects");
            CHECK_EQ(rl_settings_declare(&fixture, 1), 1);
            rl_menu_set_picture_preview(&preview);
            rl_menu_view(390, 844, host ? 390.0f / 1080 : 0);
            rl_menu_set_dark(dark != 0);
            rl_menu_open(RL_MENU_SETTINGS, false);
            CHECK(rl_menu_show_page("Picture"));
            for (int state = 0; state < 3; state++) {
                if (state == 1)
                    rl_menu_publish_picture(normal, 160, 144, bordered, 256, 224);
                if (state == 2) {
                    rl_menu_nav(RL_MENU_DOWN);
                    rl_menu_nav(RL_MENU_ACCEPT);
                    CHECK_EQ(find("Screen fit"), 0);
                }
                uint32_t w, h;
                int32_t dirty[4];
                CHECK(rl_menu_pixels(&w, &h, dirty));
                rl_menu_controls_info info;
                rl_menu_test_controls(&info);
                CHECK(info.label[2] > info.label[0] && info.label[3] > info.label[1]);
                CHECK(info.control[2] > info.control[0] && info.control[3] > info.control[1]);
                CHECK(info.control[1] >= info.label[3] + 2);
            }
            rl_menu_set_picture_preview(NULL);
            cleanup();
        }
    }
}

TEST(menu_picture_shows_unavailable_screenfx_without_values)
{
    fresh(false, "screenfx_unavailable");
    rl_menu_view(1280, 800, 0);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Picture"));
    int grade = find("Color grade"), preset = find("ScreenFX preset"), strength = find("Strength");
    int fps = find("FPS counter");
    CHECK(grade >= 0 && preset == grade + 1 && strength == preset + 1 && fps == strength + 1);
    CHECK(find("HDR output") > fps);
    char value[96] = "";
    CHECK_EQ(rl_menu_test_row_value("ScreenFX preset", value, sizeof value), 1);
    CHECK(!*value);
    CHECK_EQ(rl_menu_test_row_value("Strength", value, sizeof value), 1);
    CHECK(!*value);
    cleanup();
}

TEST(menu_slider_edit_footer_appears_and_edits_stop_at_bounds)
{
    const uint32_t size[][2] = {{1280, 800}, {390, 844}};
    for (int i = 0; i < 2; ++i) {
        fresh(false, "edit_footer");
        rl_menu_view(size[i][0], size[i][1], 0);
        rl_menu_open(RL_MENU_SETTINGS, false);
        CHECK(rl_menu_show_page("Sound"));
        int volume = find("Volume");
        for (int j = 0; j < 10 && rl_menu_test_focus() != volume; ++j)
            rl_menu_nav(RL_MENU_DOWN);
        CHECK_EQ(rl_menu_test_focus(), volume);
        uint32_t w, h;
        int32_t box[4];
        const uint8_t *pixels = rl_menu_pixels(&w, &h, box);
        CHECK(pixels && h >= 55);
        size_t len = (size_t)w * 45 * 4;
        size_t start = (size_t)w * (h - 55) * 4;
        uint8_t *before = malloc(len);
        CHECK(before);
        memcpy(before, pixels + start, len);
        rl_menu_nav(RL_MENU_ACCEPT);
        pixels = rl_menu_pixels(&w, &h, box);
        bool changed = pixels && memcmp(before, pixels + start, len);
        free(before);
        CHECK(changed);
        rl_menu_nav(RL_MENU_RIGHT);
        CHECK_EQ(rl_setting_int("audio.volume"), 100);
        for (int j = 0; j < 25; ++j)
            rl_menu_nav(RL_MENU_LEFT);
        CHECK_EQ(rl_setting_int("audio.volume"), 0);
        rl_menu_nav(RL_MENU_BACK);
        CHECK_EQ(rl_setting_int("audio.volume"), 100);
        CHECK_EQ(rl_menu_test_focus(), volume);
        cleanup();
    }
}

TEST(menu_controls_page_screenshots_wide_narrow_phone_light_dark_and_keyboard)
{
    mock_controls();
    fresh(true, "shots");
    load_test_fonts();
    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    CHECK_EQ(controls_page(2400, 1350, 0, true, "controls-wide-dark").layout, 1);
    CHECK_EQ(controls_page(2400, 1350, 0, false, "controls-wide-light").layout, 1);
    CHECK_EQ(controls_page(1440, 1080, 0, true, "controls-narrow-dark").layout, 2);
    CHECK_EQ(controls_page(1440, 1080, 0, false, "controls-narrow-light").layout, 2);
    CHECK_EQ(controls_page(1080, 2400, 1.0f, true, "controls-phone-dark").layout, 2);
    CHECK_EQ(controls_page(1080, 2400, 1.0f, false, "controls-phone-light").layout, 2);
    CHECK_EQ(rl_settings_set("input.prompts", "playstation5"), RL_SETTING_OK);
    CHECK_EQ(controls_page(2400, 1350, 0, true, "controls-wide-dualsense").layout, 1);
    CHECK_EQ(rl_settings_set("input.prompts", "keyboard"), RL_SETTING_OK);
    CHECK_EQ(controls_page(2400, 1350, 0, true, "controls-wide-keyboard").layout, 1);
    CHECK_EQ(controls_page(1440, 1080, 0, false, "controls-narrow-keyboard").layout, 2);
    rl_wu_reset_fonts();
    cleanup();
}

TEST(menu_game_only_choice_is_absent_before_launch_but_present_in_game)
{
    fresh(true, "game_only_launcher");
    static const rl_setting_def game_only = {
        .key = "fixture.game_only", .type = RL_SETTING_BOOL, .label = "Cartridge choice", .page = "Graphics",
        .apply = RL_APPLY_START, .game_only = true,
    };
    CHECK_EQ(rl_settings_declare(&game_only, 1), 1);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Graphics"));
    CHECK(find("Cartridge choice") >= 0);
    rl_menu_resume();
    rl_menu_open(RL_MENU_SETTINGS, true);
    CHECK(rl_menu_show_page("Graphics"));
    CHECK(find("Upscaling") >= 0);
    CHECK_EQ(find("Cartridge choice"), -1);
    cleanup();
}

TEST(menu_settings_that_need_a_capability_show_only_where_the_host_has_it)
{
    fresh(false, "caps");
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Graphics"));
    CHECK(find("Window size") >= 0);
    rl_menu_set_caps(RL_CAP_ALL & ~RL_CAP_WINDOW_SIZE);
    CHECK(rl_menu_show_page("Graphics"));
    CHECK(find("Window size") < 0);
    rl_menu_set_caps(RL_CAP_ALL);
    CHECK(rl_menu_show_page("Graphics"));
    CHECK(find("Window size") >= 0);
    cleanup();
}
