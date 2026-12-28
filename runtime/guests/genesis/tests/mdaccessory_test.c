#include "runner.h"
#include "mdaccessory.h"
#include "../run/genesismain.h"
#include <relift/appinfo.h>
#include <relift/filesave.h>
#include <relift/menu.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <stdlib.h>
#include <string.h>

static bool menu_choose(const char *name)
{
    char title[192], rows[64][128];
    uint32_t count = rl_menu_test_rows(title, sizeof title, rows, 64);
    for (uint32_t step = 0; step <= count; step++) {
        int focus = rl_menu_test_focus();
        if (focus >= 0 && (uint32_t)focus < count && !strcmp(rows[focus], name)) {
            rl_menu_nav(RL_MENU_ACCEPT);
            return true;
        }
        rl_menu_nav(RL_MENU_DOWN);
    }
    return false;
}

TEST(md_controller_choices_are_independent_and_persist_for_the_next_start)
{
    T_SCOPED_DIR(dir);
    if (!t_scoped_dir_make(&dir, "relift-mdchooser-XXXXXX")) {
        CHECK(false);
        return;
    }
    CHECK_EQ(setenv("XDG_DATA_HOME", dir.path, 1), 0);
    rl_settings_set_app("relift");
    CHECK(md_accessories_declare());
    rl_settings_set_game("chooser-fixture");
    rl_report_info("guest", "genesis");
    CHECK(md_declare_pads());
    rl_ports_bind_defaults();
    rl_menu_set_game("Genesis", NULL, NULL, 0, 0);
    rl_menu_view(960, 600, 0);

    md_io io;
    md_accessories accessories;
    md_io_reset(&io, 53693175, true, false, true, false);
    md_accessories_attach(&accessories, &io);
    CHECK_EQ(io.port[0].device, MD_IO_PAD6);
    CHECK_EQ(io.port[1].device, MD_IO_PAD6);
    md_accessories_free(&accessories, &io);

    CHECK(rl_menu_show_page("Controls"));
    bool found = menu_choose("Controller 1");
    CHECK(found);
    if (!found)
        return;
    CHECK(menu_choose("Sports Pad"));
    CHECK(rl_menu_show_page("Controls"));
    CHECK(menu_choose("Controller 2"));
    char selected[64];
    CHECK(menu_choose("Mega Mouse"));
    rl_setting_text("genesis.p1.device", RL_SOURCE_ENV, selected, sizeof selected);
    CHECK(!strcmp(selected, "sports-relative"));
    rl_setting_text("genesis.p2.device", RL_SOURCE_ENV, selected, sizeof selected);
    CHECK(!strcmp(selected, "mouse"));

    rl_menu_reset();
    rl_settings_reset();
    CHECK(md_accessories_declare());
    rl_settings_set_app("relift");
    rl_settings_set_game("chooser-fixture");
    char *argv[] = {"fixture"};
    rl_settings_args(1, argv);
    md_io_reset(&io, 53693175, true, false, true, false);
    md_accessories_attach(&accessories, &io);
    CHECK_EQ(io.port[0].device, MD_IO_SPORTS_PAD_RELATIVE);
    CHECK_EQ(io.port[1].device, MD_IO_MOUSE);
    md_accessories_free(&accessories, &io);

    rl_report_info("guest", "genesis");
    CHECK(rl_menu_show_page("Controls"));
    CHECK(menu_choose("Controller 2"));
    char title[192], rows[64][128];
    uint32_t count = rl_menu_test_rows(title, sizeof title, rows, 64);
    CHECK(!strcmp(title, "Controller 2"));
    bool printer = false, ea = false;
    for (uint32_t i = 0; i < count; i++) {
        printer |= !strcmp(rows[i], "Thermal Printer");
        ea |= !strcmp(rows[i], "EA 4-Way Play");
    }
    CHECK(printer && !ea);
    CHECK(rl_menu_show_page("Controls"));
    CHECK(menu_choose("Controller 1"));
    CHECK(menu_choose("EA 4-Way Play"));
    rl_setting_text("genesis.p1.device", RL_SOURCE_ENV, selected, sizeof selected);
    CHECK(!strcmp(selected, "ea-tap"));
    CHECK(rl_menu_show_page("Controls"));
    rl_menu_view(960, 600, 0);
    uint32_t w, h;
    int32_t dirty[4];
    CHECK(rl_menu_pixels(&w, &h, dirty));
    count = rl_menu_test_rows(title, sizeof title, rows, 64);
    CHECK(count >= 2 && !strcmp(rows[0], "Controller 1") && !strcmp(rows[1], "Controller 2"));
    for (uint32_t i = 2; i < count; i++)
        CHECK(strcmp(rows[i], "Controller 1") && strcmp(rows[i], "Controller 2"));
    CHECK_EQ(rl_menu_test_focus(), 0);
    rl_menu_nav(RL_MENU_DOWN);
    CHECK(rl_menu_test_focus() > 1);
    rl_menu_nav(RL_MENU_ACCEPT);
    rl_menu_test_rows(title, sizeof title, rows, 64);
    CHECK(!strcmp(title, "Controls"));
}

TEST(md_io_accessories_take_startup_settings_and_feed_host_keys_and_pointer)
{
    md_io io;
    md_accessories accessories = {0};
    md_io_reset(&io, 53693175, true, false, true, false);
    CHECK(md_accessories_declare());
    char *argv[] = {"fixture", "--relift-set", "genesis.p1.device=mouse", "--relift-set", "genesis.p2.device=keyboard"};
    rl_settings_args(5, argv);
    md_accessories_attach(&accessories, &io);
    CHECK_EQ(io.port[0].device, MD_IO_MOUSE);
    CHECK_EQ(io.port[1].device, MD_IO_SATURN_KEYBOARD);
    CHECK_EQ(io.port[2].device, MD_IO_NONE);

    rl_input_snapshot s = {0};
    s.pointer.dx = 9;
    s.pointer.dy = -42;
    s.pointer.buttons = 4;
    s.keys[0] = UINT64_C(1) << 4;
    s.modifiers = 16;
    uint16_t buttons[RL_INPUT_PADS] = {MD_PAD_START};
    md_accessories_sample(&accessories, &io, &s, buttons);
    CHECK_EQ(io.port[0].mouse.dx, 9);
    CHECK_EQ(io.port[0].mouse.dy, 42);
    CHECK_EQ(io.port[0].mouse.buttons, 12);
    CHECK_EQ(io.port[1].keyboard.count, 1);
    CHECK_EQ(io.port[1].keyboard.event[0].code, 0x1C);
    CHECK_EQ(io.port[1].keyboard.event[0].down, true);
    CHECK_EQ(io.port[1].keyboard.locks, 4);
    s.keys[0] = 0;
    s.pointer.dx = s.pointer.dy = 0;
    md_accessories_sample(&accessories, &io, &s, buttons);
    md_accessories_sample(&accessories, &io, &s, buttons);
    CHECK_EQ(io.port[1].keyboard.count, 2);
    CHECK_EQ(io.port[1].keyboard.event[1].code, 0x1C);
    CHECK_EQ(io.port[1].keyboard.event[1].down, false);
    md_accessories_free(&accessories, &io);
}

TEST(md_io_accessories_prints_pin_data_to_the_supplied_game_directory)
{
    md_io io;
    md_accessories accessories = {0};
    md_io_reset(&io, 53693175, true, false, true, false);
    CHECK(md_accessories_declare());
    CHECK_EQ(rl_settings_set("genesis.p2.device", "printer"), RL_SETTING_OK);
    md_accessories_attach(&accessories, &io);
    CHECK_EQ(io.port[1].device, MD_IO_PRINTER);
    md_io_write(&io, 0, 2, 0xFF);
    md_io_write(&io, 0, 5, 7);
    const uint8_t bytes[] = {0x1B, 'L', 1, 0, 0x80};
    uint64_t t = 0;
    for (unsigned i = 0; i < sizeof bytes; i++) {
        CHECK_EQ(md_io_read(&io, t, 2) & 8u, 0);
        for (unsigned j = 0; j < 8; j++) {
            uint8_t d = (uint8_t)((bytes[i] >> (7 - j)) & 1u);
            md_io_write(&io, ++t, 2, 0xFC | d);
            md_io_write(&io, ++t, 2, 0xFE | d);
        }
        md_io_write(&io, ++t, 2, 0xFB);
        md_io_write(&io, ++t, 2, 0xFF);
    }
    T_SCOPED_DIR(dir);
    if (!t_scoped_dir_make(&dir, "relift-mdaccessories-XXXXXX")) {
        CHECK(false);
        md_accessories_free(&accessories, &io);
        return;
    }
    CHECK(md_accessories_flush(&accessories, dir.path));
    md_accessories_free(&accessories, &io);
    char path[1024];
    CHECK(rl_file_save_path_in(path, sizeof path, dir.path, "printer.pbm"));
    FILE *file = rl_file_save_open(path);
    CHECK(file != NULL);
    if (!file)
        return;
    uint8_t image[24] = {0};
    const uint8_t expected[24] = {'P', '4', '\n', '1', ' ', '1', '6', '\n', 0x80, 0x80};
    CHECK_EQ(fread(image, 1, sizeof image, file), sizeof image);
    CHECK_EQ(memcmp(image, expected, sizeof image), 0);
    CHECK_EQ(fgetc(file), EOF);
    CHECK_EQ(fclose(file), 0);
}
