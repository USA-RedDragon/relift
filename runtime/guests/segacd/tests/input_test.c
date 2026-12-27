#include "../machine.h"
#include "../../genesis/machine.h"
#include "runner.h"
#include <stdlib.h>

static const rl_guest_desc guest = {
    .name = "segacd-input-test",
    .page_size = 0x1000,
    .address_bits = 32,
    .tick_hz = SEGACD_MASTER_NTSC,
};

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
        md_machine_free(md);
        segacd_machine_free(cd);
        free(md);
        free(cd);
    }
}
