#include "../machine.h"
#include "../../genesis/machine.h"
#include "../../genesis/mdaccessory.h"
#include "runner.h"
#include <stdlib.h>

static const rl_guest_desc guest = {
    .name = "segacd-input-test",
    .page_size = 0x1000,
    .address_bits = 32,
    .tick_hz = SEGACD_MASTER_NTSC,
};

static void key(rl_input_snapshot *input, unsigned hid, bool down)
{
    uint64_t bit = UINT64_C(1) << (hid % 64);
    if (down)
        input->keys[hid / 64] |= bit;
    else
        input->keys[hid / 64] &= ~bit;
}

static uint8_t read_nibble(md_bus *bus, uint8_t tr)
{
    md_bus_write8(bus, 0, 0xA10005u, tr);
    return md_bus_read8(bus, 0, 0xA10005u) & 31u;
}

static void keypad_read(md_bus *bus, unsigned byte, unsigned value)
{
    md_bus_write8(bus, 0, 0xA10005u, 0x60);
    for (unsigned i = 0; i < 10; i++) {
        uint8_t lo = read_nibble(bus, 0x20);
        uint8_t hi = read_nibble(bus, 0);
        CHECK_EQ((hi << 4) | (lo & 15u), i == byte ? value : 0u);
        CHECK_EQ(lo & 16u, 16u);
        CHECK_EQ(hi & 16u, 0u);
    }
    md_bus_write8(bus, 0, 0xA10005u, 0x60);
}

static void keyboard_read(md_bus *bus, unsigned flags, unsigned code)
{
    md_bus_write8(bus, 0, 0xA10005u, 0x60);
    CHECK_EQ(read_nibble(bus, 0x20), 0x11u);
    uint8_t packet[12];
    for (unsigned i = 0; i < sizeof packet; i++) {
        uint8_t lines = read_nibble(bus, (i & 1u) ? 0x20 : 0);
        CHECK_EQ(lines & 16u, (i & 1u) << 4);
        packet[i] = lines & 15u;
    }
    CHECK_EQ(packet[0], 3u);
    CHECK_EQ(packet[1], 4u);
    CHECK_EQ(packet[7], flags);
    CHECK_EQ((packet[8] << 4) | packet[9], code);
    md_bus_write8(bus, 0, 0xA10005u, 0x60);
}

static void test_panel(md_machine *md)
{
    md_bus *bus = &md->bus;
    md_accessories accessories = {0};
    rl_input_snapshot input = {0};
    uint16_t buttons[RL_INPUT_PADS] = {0};
    md_io_connect(&md->io, 0, MD_IO_PAD3);
    md_bus_write8(bus, 0, 0xA10009u, 0x40);
    md_bus_write8(bus, 0, 0xA10003u, 0x40);
    const uint16_t sequence[] = {0, MD_PAD_B, MD_PAD_B, 0, MD_PAD_B};
    const unsigned pressed[] = {0, 0x10, 0, 0, 0x10};
    unsigned previous = 0;
    for (unsigned i = 0; i < sizeof sequence / sizeof sequence[0]; i++) {
        buttons[0] = sequence[i];
        md_accessories_sample(&accessories, &md->io, &input, buttons);
        unsigned current = ~(unsigned)md_bus_read8(bus, 0, 0xA10003u) & 0x10u;
        CHECK_EQ(current & ~previous, pressed[i]);
        previous = current;
    }

    md_io_connect(&md->io, 1, MD_IO_TEN_KEY);
    md_bus_write8(bus, 0, 0xA1000Bu, 0x60);
    const struct { uint8_t hid, byte, value; } layout[] = {
        {0x62, 4, 1}, {0x59, 4, 2}, {0x5A, 4, 4}, {0x5B, 4, 8}, {0x5C, 4, 16},
        {0x5D, 4, 32}, {0x5E, 4, 64}, {0x5F, 4, 128}, {0x60, 5, 1}, {0x61, 5, 2},
        {0x55, 6, 1}, {0x57, 5, 128}, {0x2A, 0, 128}, {0x29, 0, 64}, {0x45, 3, 16},
        {0x3E, 2, 32}, {0x3F, 3, 64}, {0x4B, 2, 128}, {0x4E, 6, 8}, {0x58, 3, 128},
        {0x52, 7, 4}, {0x4F, 7, 2}, {0x50, 9, 1}, {0x51, 9, 32},
    };
    for (unsigned i = 0; i < sizeof layout / sizeof layout[0]; i++) {
        key(&input, layout[i].hid, true);
        md_accessories_sample(&accessories, &md->io, &input, buttons);
        keypad_read(bus, layout[i].byte, layout[i].value);
        key(&input, layout[i].hid, false);
    }
    md_accessories_sample(&accessories, &md->io, &input, buttons);
    keypad_read(bus, 0, 0);

    md_io_connect(&md->io, 1, MD_IO_SATURN_KEYBOARD);
    md_bus_write8(bus, 0, 0xA1000Bu, 0x60);
    const uint8_t hid[] = {0xE0, 0xE4, 0xE1, 0xE5, 0xE2, 0xE6};
    const uint8_t code[] = {0x14, 0x18, 0x12, 0x59, 0x11, 0x17};
    for (unsigned i = 0; i < sizeof hid; i++) {
        key(&input, hid[i], true);
        md_accessories_sample(&accessories, &md->io, &input, buttons);
        keyboard_read(bus, 14, code[i]);
    }
    for (unsigned i = 0; i < sizeof hid; i++) {
        key(&input, hid[i], false);
        md_accessories_sample(&accessories, &md->io, &input, buttons);
        keyboard_read(bus, 7, code[i]);
    }
    keyboard_read(bus, 6, 0);
    md_accessories_free(&accessories, &md->io);
}

TEST(segacd_leaves_all_three_io_ports_on_the_genesis_bus_in_both_modes)
{
    static const uint8_t rom[] = {0x12, 0x34};
    for (unsigned mode = 1; mode <= 2; ++mode) {
        CHECK_EQ(rl_core_init(&guest, rl_m68k_cpu()), 0);
        segacd_machine *cd = calloc(1, sizeof *cd);
        md_machine *md = calloc(1, sizeof *md);
        CHECK(cd != NULL && md != NULL);
        CHECK_EQ(segacd_machine_init(cd, NULL), 0);
        segacd_machine_set_bios(cd, rom, sizeof rom);
        md_machine_expansion expansion = {0};
        md_machine_config cfg = {.expansion = &expansion};
        if (mode == 1)
            cfg.cart = (md_cart){.rom = rom, .rom_size = sizeof rom};
        segacd_machine_expansion(cd, &expansion.exp, &cfg.cart);
        CHECK_EQ(md_machine_init(md, &cfg), 0);

        CHECK_EQ(md_bus_read8(&md->bus, 0, 0xA10001u) & 0x20u, 0);
        for (unsigned port = 0; port < 3; ++port) {
            md_io_connect(&md->io, port, MD_IO_PAD3);
            md_io_set_buttons(&md->io, port, (uint16_t)(MD_PAD_UP << port));
            uint32_t data = 0xA10003u + 2u * port;
            md_bus_write8(&md->bus, 0, data + 6u, 0x40);
            md_bus_write8(&md->bus, 0, data, 0x40);
            CHECK_EQ(md_bus_read8(&md->bus, 0, data), (0x7Fu & ~(1u << port)));
        }
        md_bus_write16(&md->bus, 0, 0xA12010u, 0xCAFE);
        CHECK_EQ(md_bus_read16(&md->bus, 0, 0xA12010u), 0xCAFE);
        CHECK_EQ(cd->gate.command[0], 0xCAFE);
        test_panel(md);
        md_machine_free(md);
        segacd_machine_free(cd);
        free(md);
        free(cd);
    }
}
