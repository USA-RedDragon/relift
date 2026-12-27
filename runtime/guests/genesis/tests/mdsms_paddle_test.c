#include "runner.h"
#include "mdaccessory.h"
#include <relift/settings.h>

TEST(md_sms_paddle_outputs_clocked_nibbles_and_active_low_fire)
{
    md_io io;
    md_accessories accessories = {0};
    md_io_reset(&io, 53693175, true, false, true, false);
    CHECK(md_accessories_declare());
    int setting = rl_settings_set("genesis.p2.device", "sms-paddle");
    md_accessories_attach(&accessories, &io);

    md_io_write(&io, 0, 5, 0x40);
    md_io_write(&io, 0, 2, 0x40);
    CHECK_EQ(md_io_read(&io, 0, 2), 0x50);
    md_io_write(&io, 10, 2, 0);
    CHECK_EQ(md_io_read(&io, 10, 2), 0x10);
    CHECK_EQ(md_io_read(&io, 20, 2), 0x10);

    rl_input_snapshot snapshot = {0};
    uint16_t buttons[RL_INPUT_PADS] = {0};
    snapshot.pointer.dx = 37;
    snapshot.pointer.dy = 100;
    snapshot.pointer.buttons = 1;
    md_accessories_sample(&accessories, &io, &snapshot, buttons);
    CHECK_EQ(md_io_read(&io, 4000, 2), 0x28);
    md_io_write(&io, 4001, 5, 0x60);
    CHECK_EQ(md_io_read(&io, 4001, 2), 0x08);
    md_io_write(&io, 4002, 5, 0x40);
    CHECK_EQ(md_io_read(&io, 4002, 2), 0x28);
    CHECK_EQ(md_io_read(&io, 8000, 2), 0x05);
    CHECK_EQ(md_io_read(&io, 11000, 2), 0x2a);

    snapshot.pointer.dx = INT32_MAX;
    snapshot.pointer.buttons = 0;
    buttons[1] = MD_PAD_B;
    md_accessories_sample(&accessories, &io, &snapshot, buttons);
    CHECK_EQ(md_io_read(&io, 15000, 2), 0x0f);
    CHECK_EQ(md_io_read(&io, 18000, 2), 0x2f);
    snapshot.pointer.dx = INT32_MIN;
    buttons[1] = 0;
    md_accessories_sample(&accessories, &io, &snapshot, buttons);
    CHECK_EQ(md_io_read(&io, 22000, 2), 0x10);
    CHECK_EQ(md_io_read(&io, 25000, 2), 0x30);
    CHECK_EQ(md_io_read(&io, 25000, 1), 0x7f);
    CHECK_EQ(setting, RL_SETTING_OK);
    md_accessories_free(&accessories, &io);
}
