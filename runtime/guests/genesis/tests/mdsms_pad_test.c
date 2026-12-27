#include "runner.h"
#include "mdaccessory.h"
#include <relift/settings.h>

TEST(md_master_system_pad_keeps_directions_and_buttons_when_th_changes)
{
    md_io io;
    md_accessories accessories = {0};
    md_io_reset(&io, 53693175, true, false, true, false);
    CHECK(md_accessories_declare());
    CHECK_EQ(rl_settings_set("genesis.p2.device", "sms-pad"), RL_SETTING_OK);
    md_accessories_attach(&accessories, &io);

    const rl_input_snapshot snapshot = {0};
    uint16_t buttons[RL_INPUT_PADS] = {0, MD_PAD_LEFT | MD_PAD_B};
    md_accessories_sample(&accessories, &io, &snapshot, buttons);
    md_io_write(&io, 0, 5, 0x40);
    md_io_write(&io, 10, 2, 0x40);
    CHECK_EQ(md_io_read(&io, 20, 2) & 0x7f, 0x6b);
    md_io_write(&io, 30, 2, 0);
    CHECK_EQ(md_io_read(&io, 40, 2) & 0x7f, 0x2b);

    buttons[1] = MD_PAD_UP | MD_PAD_C;
    md_accessories_sample(&accessories, &io, &snapshot, buttons);
    CHECK_EQ(md_io_read(&io, 50, 2) & 0x7f, 0x1e);
    md_io_write(&io, 60, 5, 0);
    CHECK_EQ(md_io_read(&io, 70, 2) & 0x7f, 0x5e);

    buttons[1] = MD_PAD_X | MD_PAD_Y | MD_PAD_A | MD_PAD_START;
    md_accessories_sample(&accessories, &io, &snapshot, buttons);
    CHECK_EQ(md_io_read(&io, 80, 2) & 0x7f, 0x7f);
    md_accessories_free(&accessories, &io);
}
