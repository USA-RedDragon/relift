#include "runner.h"
#include "mdpins.h"
#include "mdio.h"

static uint8_t read_ea(md_io *io, uint64_t t, unsigned slot, bool th)
{
    md_io_write(io, t, 1, th ? 0x40 : 0);
    md_io_write(io, t, 2, (uint8_t)(0x0Cu | (slot << 4)));
    return md_io_read(io, t + 1000, 1) & 0x3F;
}

TEST(md_io_ea_tap_selects_pads_without_reclocking_their_shared_th)
{
    md_io io;
    md_io_reset(&io, 53693175, true, false, true, false);
    md_io_connect(&io, 0, MD_IO_EA_TAP);
    io.port[0].tap[0] = (md_io_slot){.device = MD_IO_PAD3, .buttons = MD_PAD_A | MD_PAD_LEFT};
    io.port[0].tap[1] = (md_io_slot){.device = MD_IO_PAD6, .buttons = MD_PAD_B | MD_PAD_Z};
    md_io_write(&io, 0, 4, 0x40);
    md_io_write(&io, 0, 5, 0x7F);
    CHECK_EQ(read_ea(&io, 1000, 7, true) & 3, 0);
    CHECK_EQ(read_ea(&io, 2000, 0, true), 0x3B);
    CHECK_EQ(read_ea(&io, 3000, 1, true), 0x2F);
    CHECK_EQ(read_ea(&io, 4000, 0, false), 0x23);
    CHECK_EQ(read_ea(&io, 5000, 1, false), 0x33);
    CHECK_EQ(read_ea(&io, 6000, 0, true), 0x3B);
    CHECK_EQ(read_ea(&io, 7000, 0, false), 0x23);
    CHECK_EQ(read_ea(&io, 8000, 0, true), 0x3B);
    CHECK_EQ(read_ea(&io, 9000, 0, false), 0x23);
    CHECK_EQ(read_ea(&io, 10000, 1, false), 0x30);
    CHECK_EQ(read_ea(&io, 11000, 0, true), 0x3B);
    CHECK_EQ(read_ea(&io, 12000, 1, true), 0x2E);
    CHECK_EQ(read_ea(&io, 13000, 2, true), 0x3F);
    CHECK_EQ(read_ea(&io, 300000, 1, true), 0x2F);
}

static void read_keyboard(md_io *io, uint64_t t, uint8_t status, uint8_t code)
{
    const uint8_t packet[] = {3, 4, 15, 15, status == 14 ? 7 : 15, 8, 4, status, (uint8_t)(code >> 4), (uint8_t)(code & 15), 0, 1};
    md_io_write(io, t, 2, 0x20);
    CHECK_EQ(md_io_read(io, t + 2000, 2) & 15, 1);
    for (unsigned i = 0; i < sizeof packet; i++) {
        uint8_t tr = (i % 2) ? 0x20 : 0;
        t += 2000;
        md_io_write(io, t, 2, tr);
        CHECK_EQ(md_io_read(io, t + 1999, 2) & 31, (tr >> 1) | packet[i]);
    }
    md_io_write(io, t + 2000, 2, 0x60);
}

TEST(md_io_saturn_keyboard_preserves_make_and_break_until_clocked_out)
{
    md_io io;
    md_io_reset(&io, 53693175, true, false, true, false);
    md_io_connect(&io, 1, MD_IO_SATURN_KEYBOARD);
    md_io_keyboard *keys = &io.port[1].keyboard;
    keys->event[0] = (md_io_key_event){.code = 0x1C, .down = true};
    keys->event[1] = (md_io_key_event){.code = 0x1C, .down = false};
    keys->locks = 4;
    keys->count = 2;
    md_io_write(&io, 0, 5, 0x60);
    md_io_write(&io, 1000, 2, 0x20);
    md_io_write(&io, 2000, 2, 0);
    md_io_write(&io, 3000, 2, 0x60);
    CHECK_EQ(keys->count, 2);
    read_keyboard(&io, 10000, 14, 0x1C);
    read_keyboard(&io, 60000, 7, 0x1C);
    read_keyboard(&io, 110000, 6, 0);
}

TEST(md_io_th_interrupt_requires_an_input_falling_edge_and_explicit_ack)
{
    md_io io;
    md_io_reset(&io, 48000, true, false, true, false);
    md_io_write(&io, 0, 4, 0xC0);
    md_io_drive(&io, 1, 10, md_pin_bit(7), 0);
    md_io_drive(&io, 0, 10, md_pin_bit(7), 0);
    CHECK_EQ(md_io_irq_at(&io, 10), false);
    md_io_drive(&io, 0, 20, 0, 0);
    md_io_write(&io, 20, 4, 0x80);
    md_io_drive(&io, 0, 30, md_pin_bit(7), 0);
    CHECK_EQ(md_io_read(&io, 30, 1) & 0x40, 0);
    CHECK_EQ(md_io_irq_at(&io, 30), true);
    md_io_ack_external(&io);
    md_io_drive(&io, 0, 40, md_pin_bit(7), 0);
    CHECK_EQ(md_io_irq_at(&io, 40), false);
    md_io_drive(&io, 0, 50, 0, 0);
    CHECK_EQ(md_io_read(&io, 50, 1) & 0x40, 0x40);
}

TEST(md_io_serial_rx_on_tr_uses_the_same_irq_request_as_th)
{
    md_io io;
    md_io_reset(&io, 48000, true, false, true, false);
    md_io_write(&io, 0, 15, 0x28);
    md_io_drive(&io, 2, 10, md_pin_bit(6), 0);
    for (unsigned bit = 0; bit < 8; bit++)
        md_io_drive(&io, 2, 20 + bit * 10, md_pin_bit(6), (0x96u >> bit) & 1u ? md_pin_bit(6) : 0);
    md_io_drive(&io, 2, 100, md_pin_bit(6), md_pin_bit(6));
    CHECK_EQ(md_io_irq_at(&io, 108), true);
    md_io_ack_external(&io);
    CHECK_EQ(md_io_irq_at(&io, 108), true);
    CHECK_EQ(md_io_read(&io, 108, 15), 0x2A);
    CHECK_EQ(md_io_read(&io, 108, 14), 0x96);
    CHECK_EQ(md_io_irq_at(&io, 108), false);
}
