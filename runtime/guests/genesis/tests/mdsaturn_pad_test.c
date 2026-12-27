#include "runner.h"
#include "mdaccessory.h"
#include <relift/settings.h>

TEST(md_saturn_pad_reports_id_and_all_four_select_phases)
{
    md_io io;
    md_accessories accessories = {0};
    md_io_reset(&io, 53693175, true, false, true, false);
    CHECK(md_accessories_declare());
    CHECK_EQ(rl_settings_set("genesis.p1.device", "saturn-pad"), RL_SETTING_OK);
    md_accessories_attach(&accessories, &io);

    md_io_write(&io, 0, 4, 0x40);
    md_io_write(&io, 0, 1, 0x40);
    CHECK_EQ(md_io_read(&io, 1024, 1) & 15, 12);
    md_io_write(&io, 2048, 1, 0);
    CHECK_EQ(md_io_read(&io, 3072, 1) & 15, 15);

    rl_input_snapshot snapshot = {0};
    snapshot.pads[0].connected = true;
    snapshot.pads[0].buttons = 1u << RL_BTN_LEFT_TRIGGER | 1u << RL_BTN_RIGHT_TRIGGER;
    uint16_t buttons[RL_INPUT_PADS] = {MD_PAD_X | MD_PAD_Z | MD_PAD_B | MD_PAD_START | MD_PAD_DOWN | MD_PAD_RIGHT};
    md_accessories_sample(&accessories, &io, &snapshot, buttons);
    md_io_write(&io, 4096, 4, 0x60);
    static const uint8_t expected[] = {2, 6, 5, 4};
    for (unsigned i = 0; i < sizeof expected; i++) {
        uint64_t t = 5120 + 2048 * i;
        md_io_write(&io, t, 1, (uint8_t)(i << 5));
        CHECK_EQ(md_io_read(&io, t + 1024, 1) & 31, 16 | expected[i]);
    }
    md_accessories_free(&accessories, &io);
}
