/**
 * @file test_padart.c
 * @brief The controller pictures: every model resolves to a picture, the controls and anchors parse from the ids,
 * the roles and the family and device maps, themes and replacements, and a render smoke test of every styled picture
 * (well-formed, every control inside the view, the theme in the output).
 */
#include "runner.h"

#include <relift/input.h>
#include <relift/padart.h>
#include <relift/padview.h>
#include <relift/settings.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

static unsigned count(const char *hay, const char *needle)
{
    unsigned n = 0;
    for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += strlen(needle))
        n++;
    return n;
}

TEST(padart_every_model_resolves_to_a_picture)
{
    for (unsigned m = 0; m < RL_PAD_MODEL_COUNT; m++) {
        size_t len = 0;
        const char *svg = rl_pad_picture(m, &len);
        CHECK(svg != NULL);
        CHECK(len > 1000);
        CHECK(!strncmp(svg, "<svg", 4));
        CHECK(strstr(svg, "class=\"rl-pad rl-") != NULL);
        const rl_pad_info *i = rl_pad_info_of(m);
        CHECK(i != NULL);
        CHECK(i->vw > 50 && i->vh > 50);
        CHECK(i->ncontrols >= 10);
        CHECK_EQ((long)rl_pad_model_by_name(rl_pad_model_name(m)), (long)m);
    }
    CHECK(rl_pad_picture(RL_PAD_MODEL_COUNT, NULL) == NULL);
    CHECK(rl_pad_info_of(RL_PAD_MODEL_COUNT) == NULL);
    CHECK_EQ(rl_pad_model_by_name("nope"), -1);
    CHECK_EQ(rl_pad_model_by_name(NULL), -1);
}

TEST(padart_every_control_has_an_anchor_and_a_hit_area_inside_the_view)
{
    for (unsigned m = 0; m < RL_PAD_MODEL_COUNT; m++) {
        const rl_pad_info *i = rl_pad_info_of(m);
        CHECK(i != NULL);
        for (uint32_t k = 0; k < i->ncontrols; k++) {
            const rl_pad_control *c = &i->controls[k];
            CHECK(c->has_anchor);
            bool anchor_only = !strncmp(c->id, "dpad-", 5) || !strncmp(c->id, "mouse-", 6);
            CHECK(c->has_hit || anchor_only);
            if (!c->has_hit)
                continue;
            CHECK(c->x1 > c->x0 && c->y1 > c->y0);
            CHECK(c->x0 >= i->vx - 3 && c->y0 >= i->vy - 3);
            CHECK(c->x1 <= i->vx + i->vw + 3 && c->y1 <= i->vy + i->vh + 3);
            CHECK(c->ax >= c->x0 - 2 && c->ax <= c->x1 + 2);
            CHECK(c->ay >= c->y0 - 2 && c->ay <= c->y1 + 2);
            CHECK(c->ar > 0);
        }
    }
}

TEST(padart_a_round_button_reads_as_its_circle)
{
    const rl_pad_control *s = rl_pad_control_find(RL_PAD_STEAM2026, "steam");
    CHECK(s != NULL);
    CHECK(fabsf(s->x1 - s->x0 - 11.0f) < 0.1f);
    CHECK(fabsf(s->y1 - s->y0 - 11.0f) < 0.1f);
    CHECK(fabsf((s->x0 + s->x1) / 2 - s->ax) < 0.5f);
    const rl_pad_control *v = rl_pad_control_find(RL_PAD_STEAM2026, "view");
    CHECK(v != NULL);
    CHECK(v->x1 - v->x0 > 2 * (v->y1 - v->y0));
    CHECK(rl_pad_control_find(RL_PAD_STEAM2026, "nothing") == NULL);
}

TEST(padart_roles_name_controls_that_exist)
{
    for (unsigned m = 1; m < RL_PAD_MODEL_COUNT; m++) {
        unsigned found = 0;
        for (unsigned r = 0; r < RL_PAD_ROLE_COUNT; r++) {
            const char *id = rl_pad_role_id(m, r);
            if (!id)
                continue;
            CHECK(rl_pad_control_find(m, id) != NULL);
            found++;
        }
        CHECK(found >= 11);
    }
    CHECK_EQ(strcmp(rl_pad_role_id(RL_PAD_DS4, RL_PAD_ROLE_SOUTH), "cross"), 0);
    CHECK_EQ(strcmp(rl_pad_role_id(RL_PAD_SWITCHPRO, RL_PAD_ROLE_EAST), "a"), 0);
    CHECK_EQ(strcmp(rl_pad_role_id(RL_PAD_SWITCHPRO, RL_PAD_ROLE_SOUTH), "b"), 0);
    CHECK(rl_pad_role_id(RL_PAD_KBM, RL_PAD_ROLE_SOUTH) == NULL);
    CHECK(rl_pad_role_id(RL_PAD_XBOXONE, RL_PAD_ROLE_COUNT) == NULL);
}

TEST(padart_families_map_to_models_and_back)
{
    CHECK_EQ(rl_pad_model_for_family(RL_FAMILY_KEYBOARD), RL_PAD_KBM);
    CHECK_EQ(rl_pad_model_for_family(RL_FAMILY_XBOX), RL_PAD_XBOXONE);
    CHECK_EQ(rl_pad_model_for_family(RL_FAMILY_PLAYSTATION4), RL_PAD_DS4);
    CHECK_EQ(rl_pad_model_for_family(RL_FAMILY_PLAYSTATION5), RL_PAD_DUALSENSE);
    CHECK_EQ(rl_pad_model_for_family(RL_FAMILY_SWITCH), RL_PAD_SWITCHPRO);
    CHECK_EQ(rl_pad_model_for_family(RL_FAMILY_STEAM), RL_PAD_STEAM2026);
    CHECK_EQ(rl_pad_model_for_family(99), RL_PAD_XBOXONE);
    for (unsigned m = 0; m < RL_PAD_MODEL_COUNT; m++)
        CHECK(rl_pad_model_family(m) < RL_FAMILY_COUNT);
    for (unsigned f = 0; f < RL_FAMILY_COUNT; f++)
        CHECK_EQ(rl_pad_model_family(rl_pad_model_for_family(f)), f);
}

TEST(padart_devices_map_to_models_with_fallbacks)
{
    rl_pad_ident x360 = { RL_PAD_KIND_XBOX360, 0x045e, 0x028e, "Xbox 360 Controller" };
    rl_pad_ident xone = { RL_PAD_KIND_XBOXONE, 0x045e, 0x02ea, "Xbox One Controller" };
    rl_pad_ident ps3 = { RL_PAD_KIND_PS3, 0, 0, NULL };
    rl_pad_ident ps4 = { RL_PAD_KIND_PS4, 0x054c, 0x09cc, "PS4 Controller" };
    rl_pad_ident ps5 = { RL_PAD_KIND_PS5, 0x054c, 0x0ce6, "DualSense Wireless Controller" };
    rl_pad_ident pro = { RL_PAD_KIND_SWITCH_PRO, 0x057e, 0x2009, "Pro Controller" };
    rl_pad_ident joy = { RL_PAD_KIND_SWITCH_JOYCON, 0x057e, 0x2006, "Joy-Con (L)" };
    rl_pad_ident s15 = { RL_PAD_KIND_UNKNOWN, 0x28de, 0x1102, "Steam Controller" };
    rl_pad_ident s15d = { RL_PAD_KIND_STEAM, 0x28de, 0x1142, NULL };
    rl_pad_ident s26 = { RL_PAD_KIND_STEAM, 0x28de, 0x1302, "Steam Controller" };
    rl_pad_ident s26n = { RL_PAD_KIND_UNKNOWN, 0, 0, "STEAM CONTROLLER" };
    rl_pad_ident deck = { RL_PAD_KIND_STEAM, 0x28de, 0x1205, "Steam Deck" };
    rl_pad_ident decn = { RL_PAD_KIND_UNKNOWN, 0, 0, "Valve Steam Deck Controller" };
    rl_pad_ident std = { RL_PAD_KIND_STANDARD, 0x1234, 0x5678, "Generic Pad" };
    rl_pad_ident unk = { RL_PAD_KIND_UNKNOWN, 0, 0, NULL };
    /* Series: Microsoft's wired (0x0b12) and Bluetooth (0x0b13) ids, or "Xbox Series" in the name; the One S (0x02ea, 0x02fd),
     * the Elite Series 2 (0x0b00) and a 360 type never become it. */
    rl_pad_ident xs_usb = { RL_PAD_KIND_XBOXONE, 0x045e, 0x0b12, NULL };
    rl_pad_ident xs_bt = { RL_PAD_KIND_UNKNOWN, 0x045e, 0x0b13, NULL };
    rl_pad_ident xs_name = { RL_PAD_KIND_XBOXONE, 0, 0, "Xbox Series X|S Controller" };
    rl_pad_ident xs_std = { RL_PAD_KIND_STANDARD, 0x045e, 0x0b12, "Controller" };
    rl_pad_ident xone_s = { RL_PAD_KIND_XBOXONE, 0x045e, 0x02fd, "Xbox Wireless Controller" };
    rl_pad_ident elite = { RL_PAD_KIND_XBOXONE, 0x045e, 0x0b00, "Xbox Elite Series 2 Controller" };
    rl_pad_ident elite_name = { RL_PAD_KIND_XBOXONE, 0, 0, "Xbox Series Elite 2 Controller" };
    rl_pad_ident xs_360 = { RL_PAD_KIND_XBOX360, 0x045e, 0x0b12, NULL };
    rl_pad_ident gc = { RL_PAD_KIND_GAMECUBE, 0, 0, "GameCube Adapter" };
    CHECK_EQ(rl_pad_model_detect(&x360), RL_PAD_XBOX360);
    CHECK_EQ(rl_pad_model_detect(&xone), RL_PAD_XBOXONE);
    CHECK_EQ(rl_pad_model_detect(&ps3), RL_PAD_DS4);
    CHECK_EQ(rl_pad_model_detect(&ps4), RL_PAD_DS4);
    CHECK_EQ(rl_pad_model_detect(&ps5), RL_PAD_DUALSENSE);
    CHECK_EQ(rl_pad_model_detect(&pro), RL_PAD_SWITCHPRO);
    CHECK_EQ(rl_pad_model_detect(&joy), RL_PAD_SWITCHPRO);
    CHECK_EQ(rl_pad_model_detect(&s15), RL_PAD_STEAM2015);
    CHECK_EQ(rl_pad_model_detect(&s15d), RL_PAD_STEAM2015);
    CHECK_EQ(rl_pad_model_detect(&s26), RL_PAD_STEAM2026);
    static const uint16_t first_ids[] = { 0x1102, 0x1142, 0x1106 }, triton_ids[] = { 0x1302, 0x1303, 0x1304, 0x1305 };
    for (unsigned i = 0; i < 3; i++) {
        rl_pad_ident a = { RL_PAD_KIND_UNKNOWN, 0x28de, first_ids[i], NULL };
        CHECK_EQ(rl_pad_model_detect(&a), RL_PAD_STEAM2015);
    }
    for (unsigned i = 0; i < 4; i++) {
        rl_pad_ident a = { RL_PAD_KIND_UNKNOWN, 0x28de, triton_ids[i], NULL }, b = { RL_PAD_KIND_STEAM, 0x28de, triton_ids[i], NULL };
        CHECK_EQ(rl_pad_model_detect(&a), RL_PAD_STEAM2026);
        CHECK_EQ(rl_pad_model_detect(&b), RL_PAD_STEAM2026);
    }
    rl_pad_ident other_vendor = { RL_PAD_KIND_STANDARD, 0x1234, 0x1102, NULL };
    CHECK_EQ(rl_pad_model_detect(&other_vendor), RL_PAD_XBOXONE);
    CHECK_EQ(rl_pad_model_detect(&s26n), RL_PAD_STEAM2026);
    CHECK_EQ(rl_pad_model_detect(&deck), RL_PAD_STEAMDECK);
    CHECK_EQ(rl_pad_model_detect(&decn), RL_PAD_STEAMDECK);
    CHECK_EQ(rl_pad_model_detect(&std), RL_PAD_XBOXONE);
    CHECK_EQ(rl_pad_model_detect(&xs_usb), RL_PAD_XBOXSERIES);
    CHECK_EQ(rl_pad_model_detect(&xs_bt), RL_PAD_XBOXSERIES);
    CHECK_EQ(rl_pad_model_detect(&xs_name), RL_PAD_XBOXSERIES);
    CHECK_EQ(rl_pad_model_detect(&xs_std), RL_PAD_XBOXSERIES);
    CHECK_EQ(rl_pad_model_detect(&xone_s), RL_PAD_XBOXONE);
    CHECK_EQ(rl_pad_model_detect(&elite), RL_PAD_XBOXONE);
    CHECK_EQ(rl_pad_model_detect(&elite_name), RL_PAD_XBOXONE);
    CHECK_EQ(rl_pad_model_detect(&xs_360), RL_PAD_XBOX360);
    CHECK_EQ(rl_pad_model_detect(&unk), RL_PAD_XBOXONE);
    CHECK_EQ(rl_pad_model_detect(&gc), RL_PAD_XBOXONE);
    CHECK_EQ(rl_pad_model_detect(NULL), RL_PAD_XBOXONE);
}

TEST(padart_the_series_controller_is_its_own_picture_with_a_share_button)
{
    CHECK_EQ(strcmp(rl_pad_model_name(RL_PAD_XBOXSERIES), "xboxseries"), 0);
    CHECK_EQ(rl_pad_model_by_name("xboxseries"), RL_PAD_XBOXSERIES);
    CHECK_EQ(rl_pad_model_family(RL_PAD_XBOXSERIES), RL_FAMILY_XBOX);
    CHECK_EQ(rl_pad_model_for_family(RL_FAMILY_XBOX), RL_PAD_XBOXONE);
    const char *one = rl_pad_picture(RL_PAD_XBOXONE, NULL), *xs = rl_pad_picture(RL_PAD_XBOXSERIES, NULL);
    CHECK(strcmp(one, xs) != 0);
    /* every control of the One picture is also on the Series one, the roles name the same ids, and Share is a drawn button */
    const rl_pad_info *i1 = rl_pad_info_of(RL_PAD_XBOXONE);
    for (uint32_t k = 0; k < i1->ncontrols; k++)
        CHECK(rl_pad_control_find(RL_PAD_XBOXSERIES, i1->controls[k].id) != NULL);
    for (unsigned r = 0; r < RL_PAD_ROLE_COUNT; r++)
        CHECK_EQ(strcmp(rl_pad_role_id(RL_PAD_XBOXSERIES, r), rl_pad_role_id(RL_PAD_XBOXONE, r)), 0);
    const rl_pad_control *share = rl_pad_control_find(RL_PAD_XBOXSERIES, "share");
    const rl_pad_control *view = rl_pad_control_find(RL_PAD_XBOXSERIES, "view");
    const rl_pad_control *menu = rl_pad_control_find(RL_PAD_XBOXSERIES, "menu");
    CHECK(share != NULL && view != NULL && menu != NULL);
    CHECK(share->has_hit && (share->x1 - share->x0) > 8.0f);      /* a drawn 8.6 mm button, not the One S's 6 mm hidden hit area */
    CHECK(share->ax > view->ax && share->ax < menu->ax);          /* between View and Menu */
    CHECK(share->ay > view->ay);                                  /* below them */
    CHECK((rl_pad_control_find(RL_PAD_XBOXONE, "share")->x1 - rl_pad_control_find(RL_PAD_XBOXONE, "share")->x0) < 7.0f);
    /* the d-pad is a round dish with the cross in it: the hit box is about as wide as it is tall, 25 mm across */
    const rl_pad_control *dp = rl_pad_control_find(RL_PAD_XBOXSERIES, "dpad");
    CHECK(dp != NULL && dp->has_hit);
    CHECK(fabsf((dp->x1 - dp->x0) - (dp->y1 - dp->y0)) < 1.5f);
    CHECK((dp->x1 - dp->x0) > 24.0f);
}

TEST(padart_a_styled_picture_is_well_formed_and_carries_the_theme)
{
    rl_pad_token theme[] = { { "body", "#102030" }, { "bad;name", "#fff" }, { "ctl", "red;}</style>" } };
    CHECK_EQ(rl_pad_theme_set(theme, 3), 1);
    rl_pad_token own[] = { { "glyph", "rgb(1, 2, 3)" }, { "body", "#abcdef" } };
    for (unsigned m = 0; m < RL_PAD_MODEL_COUNT; m++) {
        size_t len = 0, plain_len = 0;
        const char *plain = rl_pad_picture(m, &plain_len);
        char *svg = rl_pad_svg(m, own, 2, &len);
        CHECK(svg != NULL);
        CHECK_EQ(strlen(svg), len);
        CHECK(!strncmp(svg, "<svg", 4));
        CHECK_EQ(count(svg, "<g"), count(plain, "<g"));
        CHECK_EQ(count(svg, "<g"), count(svg, "</g>") + count(svg, "<g/>"));
        CHECK_EQ(count(svg, "<svg"), 1);
        CHECK_EQ(count(svg, "</svg>"), 1);
        CHECK_EQ(count(svg, "(") , count(svg, ")"));
        CHECK_EQ(count(svg, "var(--rl-body,"), 0);
        CHECK_EQ(count(svg, "var(--rl-glyph,"), 0);
        CHECK(count(svg, "var(--rl-ctl,") > 0);
        CHECK(strstr(svg, "color:#abcdef") != NULL);
        CHECK(strstr(svg, "rgb(1, 2, 3)") != NULL);
        CHECK(strstr(svg, "red;}") == NULL);
        CHECK(!strcmp(svg + len - 7, "</svg>\n"));
        char *themed = rl_pad_svg(m, NULL, 0, NULL);
        CHECK(themed != NULL && strstr(themed, "color:#102030") != NULL);
        CHECK_EQ(count(themed, "var(--rl-body,"), 0);
        free(themed);
        free(svg);
    }
    CHECK_EQ(rl_pad_theme_set(NULL, 0), 0);
    char *plain = rl_pad_svg(RL_PAD_DS4, NULL, 0, NULL);
    CHECK(plain != NULL);
    CHECK(strstr(plain, "var(--rl-body,") != NULL);
    free(plain);
    CHECK(rl_pad_svg(RL_PAD_MODEL_COUNT, NULL, 0, NULL) == NULL);
}

TEST(padart_a_game_theme_replaces_a_picture_and_can_restore_it)
{
    static const char custom[] =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" class=\"rl-pad rl-mine\" viewBox=\"0 0 40 20\">"
        "<g id=\"ctl-a\"><path d=\"M10 5H20V15H10Z\"/></g><circle id=\"anchor-a\" cx=\"15\" cy=\"10\" r=\"1\"/></svg>";
    CHECK(!rl_pad_replace(RL_PAD_DS4, "<svg viewBox=\"0 0 1 1\"></svg>", 28));
    CHECK(!rl_pad_replace(RL_PAD_DS4, "not a picture", 13));
    CHECK(!rl_pad_replace(RL_PAD_MODEL_COUNT, custom, strlen(custom)));
    CHECK_EQ(rl_pad_info_of(RL_PAD_DS4)->vw > 100, 1);
    CHECK(rl_pad_replace(RL_PAD_DS4, custom, strlen(custom)));
    const rl_pad_info *i = rl_pad_info_of(RL_PAD_DS4);
    CHECK_EQ(i->ncontrols, 1);
    CHECK_EQ(i->vw, 40);
    const rl_pad_control *a = rl_pad_control_find(RL_PAD_DS4, "a");
    CHECK(a != NULL && a->has_anchor && a->has_hit);
    CHECK(a->x0 == 10 && a->x1 == 20 && a->y0 == 5 && a->y1 == 15 && a->ax == 15);
    size_t len = 0;
    CHECK(strstr(rl_pad_picture(RL_PAD_DS4, &len), "rl-mine") != NULL);
    CHECK_EQ(rl_pad_info_of(RL_PAD_XBOXONE)->vw > 100, 1);
    CHECK(rl_pad_replace(RL_PAD_DS4, NULL, 0));
    CHECK(strstr(rl_pad_picture(RL_PAD_DS4, &len), "rl-ds4") != NULL);
    CHECK(rl_pad_control_find(RL_PAD_DS4, "cross") != NULL);
}

static void pads_source(void *user, rl_input_snapshot *out)
{
    const rl_input_pad *pads = user;
    for (int i = 0; i < 3; i++)
        out->pads[i] = pads[i];
}

TEST(padart_the_picture_in_use_follows_the_pad_and_falls_back_to_the_family)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_input_use_reset();
    CHECK_EQ(rl_pad_model_in_use(), RL_PAD_KBM);
    rl_input_pad pads[3] = {
        { .connected = true, .family = RL_FAMILY_STEAM, .model = RL_PAD_STEAMDECK },
        { .connected = true, .family = RL_FAMILY_PLAYSTATION5, .model = RL_PAD_DUALSENSE },
        { .connected = true, .family = RL_FAMILY_XBOX },
    };
    rl_input_set_source(pads_source, pads);
    rl_input_use_reset();
    CHECK_EQ(rl_pad_model_in_use(), RL_PAD_STEAMDECK);
    rl_input_use_reset();
    pads[0].connected = false;
    CHECK_EQ(rl_pad_model_in_use(), RL_PAD_DUALSENSE);
    rl_input_use_reset();
    pads[1].connected = false;
    CHECK_EQ(rl_pad_model_in_use(), RL_PAD_XBOXONE);
    rl_input_use_reset();
    pads[2].connected = false;
    CHECK_EQ(rl_pad_model_in_use(), RL_PAD_KBM);
    rl_input_set_source(NULL, NULL);
    rl_input_use_reset();
}

static unsigned targets_text(unsigned model, const char *binding, char *out, size_t n)
{
    rl_padview_target t[RL_PADVIEW_TARGETS];
    unsigned c = rl_padview_targets(model, binding, t, RL_PADVIEW_TARGETS);
    out[0] = 0;
    for (unsigned i = 0; i < c; i++)
        snprintf(out + strlen(out), n - strlen(out), "%s%s", i ? "," : "", t[i].id);
    return c;
}

TEST(padview_a_binding_names_the_controls_of_the_picture_by_the_pads_own_ids)
{
    char s[200];
    CHECK_EQ(targets_text(RL_PAD_XBOXONE, "gamepad:east,key:x", s, sizeof s), 1u);
    CHECK(!strcmp(s, "b"));
    targets_text(RL_PAD_DS4, "gamepad:south,gamepad2:east", s, sizeof s);
    CHECK(!strcmp(s, "cross,circle"));
    targets_text(RL_PAD_SWITCHPRO, "gamepad:east", s, sizeof s);
    CHECK(!strcmp(s, "a"));
    targets_text(RL_PAD_XBOXONE, "gamepad:left_x-,gamepad:left_y+,gamepad:left_stick,gamepad:left_x+", s, sizeof s);
    CHECK(!strcmp(s, "lstick"));
    targets_text(RL_PAD_XBOXONE, "gamepad:left_shoulder,gamepad:right_trigger,gamepad:back,gamepad:start,gamepad:guide", s, sizeof s);
    CHECK(!strcmp(s, "lb,rt,view,menu,guide"));
    targets_text(RL_PAD_DS4, "gamepad:dpad_up", s, sizeof s);
    CHECK(!strcmp(s, "dpad-up"));
    targets_text(RL_PAD_XBOXONE, "gamepad:dpad_left", s, sizeof s);
    CHECK(!strcmp(s, "dpad-left"));
    targets_text(RL_PAD_XBOXONE, "gamepad:misc", s, sizeof s);
    CHECK(!strcmp(s, "share"));
    CHECK_EQ(targets_text(RL_PAD_XBOXONE, "key:x,touch:a,gamepad:nonsense,gamepad:", s, sizeof s), 0u);
    CHECK_EQ(targets_text(RL_PAD_STEAM2015, "gamepad:right_stick", s, sizeof s), 0u);
    rl_padview_target t[2];
    CHECK_EQ(rl_padview_targets(RL_PAD_DS4, "gamepad:south,gamepad:east,gamepad:west", t, 2), 2u);
    CHECK_EQ(rl_padview_targets(RL_PAD_XBOXONE, NULL, t, 2), 0u);
    CHECK_EQ(rl_padview_targets(RL_PAD_MODEL_COUNT, "gamepad:south", t, 2), 0u);
    for (unsigned m = 0; m < RL_PAD_MODEL_COUNT; m++) {
        static const char *const all = "gamepad:south,gamepad:east,gamepad:west,gamepad:north,gamepad:left_shoulder,"
                                       "gamepad:right_shoulder,gamepad:left_trigger,gamepad:right_trigger,gamepad:left_stick,"
                                       "gamepad:right_stick,gamepad:start,gamepad:back,gamepad:guide,gamepad:dpad_up,gamepad:dpad_down,"
                                       "gamepad:dpad_left,gamepad:dpad_right";
        rl_padview_target all_t[RL_PADVIEW_TARGETS];
        unsigned c = rl_padview_targets(m, all, all_t, RL_PADVIEW_TARGETS);
        CHECK(m == RL_PAD_KBM ? c == 0 : c >= 5);
        for (unsigned i = 0; i < c; i++) {
            CHECK(rl_pad_control_find(m, all_t[i].id) != NULL);
            CHECK(rl_pad_control_find(m, all_t[i].anchor) != NULL);
        }
    }
}

TEST(padview_the_keyboard_picture_reads_keys_and_the_mouse)
{
    char s[300];
    targets_text(RL_PAD_KBM, "key:space,key:w+,mouse:left,mouse:look_x,key:escape,key:enter,key:left_shift,key:left_bracket,key:f5", s, sizeof s);
    CHECK(!strcmp(s, "key-space,key-w,mouse-left,mouse-move,key-esc,key-enter,key-lshift,key-lbracket,key-f5") ||
          !strcmp(s, "key-space,key-w,mouse-left,mouse-move,key-esc,key-enter,key-lshift,key-lbracket"));
    CHECK_EQ(targets_text(RL_PAD_KBM, "gamepad:south,key:nonsense,mouse:nothing", s, sizeof s), 0u);
}

TEST(padview_names_the_detected_model_exactly)
{
    CHECK(!strcmp(rl_padview_name(RL_PAD_XBOXONE), "Xbox One pad"));
    CHECK(!strcmp(rl_padview_name(RL_PAD_XBOXSERIES), "Xbox Series pad"));
}

TEST(padview_shows_mouse_movement_as_mouse_and_a_button_as_a_click)
{
    char w[64];
    rl_padview_mouse_word("look_x", w, sizeof w);
    CHECK(!strcmp(w, "Mouse"));
    rl_padview_mouse_word("look_y", w, sizeof w);
    CHECK(!strcmp(w, "Mouse"));
    rl_padview_mouse_word("left", w, sizeof w);
    CHECK(!strcmp(w, "Left click"));
    rl_padview_mouse_word("wheel_up", w, sizeof w);
    CHECK(!strcmp(w, "Mouse wheel_up"));
}

TEST(padview_words_use_the_names_of_the_pad_in_the_picture)
{
    char w[64];
    rl_padview_pad_word(RL_PAD_XBOXONE, "east", w, sizeof w);
    CHECK(!strcmp(w, "B"));
    rl_padview_pad_word(RL_PAD_DS4, "east", w, sizeof w);
    CHECK(!strcmp(w, "Circle"));
    rl_padview_pad_word(RL_PAD_SWITCHPRO, "east", w, sizeof w);
    CHECK(!strcmp(w, "A"));
    rl_padview_pad_word(RL_PAD_SWITCHPRO, "left_trigger", w, sizeof w);
    CHECK(!strcmp(w, "ZL"));
    rl_padview_pad_word(RL_PAD_XBOXONE, "left_x-", w, sizeof w);
    CHECK(!strcmp(w, "Left stick left"));
    rl_padview_pad_word(RL_PAD_XBOXONE, "left_stick", w, sizeof w);
    CHECK(!strcmp(w, "Left stick press"));
    rl_padview_pad_word(RL_PAD_DUALSENSE, "back", w, sizeof w);
    CHECK(!strcmp(w, "Create"));
    rl_padview_pad_word(RL_PAD_XBOXONE, "dpad_up", w, sizeof w);
    CHECK(!strcmp(w, "D-pad up"));
    rl_padview_pad_word(RL_PAD_XBOXONE, "something", w, sizeof w);
    CHECK(!strcmp(w, "something"));
    rl_padview_pad_word(RL_PAD_KBM, "south", w, sizeof w);
    CHECK(!strcmp(w, "A (south)"));
    rl_padview_pad_word(RL_PAD_XBOXONE, NULL, w, sizeof w);
    CHECK(!w[0]);
    for (unsigned m = 0; m < RL_PAD_MODEL_COUNT; m++)
        CHECK(rl_padview_name(m)[0] != 0);
}

TEST(padview_vertical_stick_words_follow_runtime_polarity)
{
    const struct { const char *token; const char *word; } cases[] = {
        { "left_y+", "Left stick up" }, { "left_y-", "Left stick down" },
        { "right_y+", "Right stick up" }, { "right_y-", "Right stick down" },
        { "right_y", "Right stick" }, { "right_x+", "Right stick right" },
    };
    char w[64];
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        rl_padview_pad_word(RL_PAD_XBOXONE, cases[i].token, w, sizeof w);
        CHECK(!strcmp(w, cases[i].word));
    }
}
