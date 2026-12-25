/**
 * @file machine_test.c
 * @brief The bus: HuCard bank layouts (straight, 384 KiB split mirroring,
 * 256 KiB mirrored, the SF2 window), RAM mirrors, open bus, the I/O buffer,
 * the timer period and its interrupt, the interrupt disable and status
 * registers, the pending bits for rl_huc6280_attach, and the joypad and
 * multitap protocol.
 */
#include "machine.h"
#include "runner.h"

#include <relift/mos6502/abi.h>

static pce_machine m;
static uint8_t rom[320 * 0x2000];

#define T PCE_TIMER_DIVIDER

static void card(size_t banks, pce_mapper mapper)
{
    for (size_t b = 0; b < banks; b++) {
        rom[b * 0x2000] = (uint8_t)b;
        rom[b * 0x2000 + 0x1fff] = (uint8_t)(b >> 8);
    }
    pce_machine_reset(&m, rom, banks, mapper, 48000);
}

static uint8_t bank_at(uint8_t logical) { return pce_read(&m, 0, (uint32_t)logical << 13); }

TEST(plain_512k_is_straight_and_mirrors_once)
{
    card(64, PCE_MAPPER_PLAIN);
    CHECK_EQ(bank_at(0x00), 0x00);
    CHECK_EQ(bank_at(0x3f), 0x3f);
    CHECK_EQ(bank_at(0x40), 0x00);
    CHECK_EQ(bank_at(0x7f), 0x3f);
}

TEST(split_384k_layout)
{
    card(48, PCE_MAPPER_PLAIN);
    CHECK_EQ(bank_at(0x00), 0x00);
    CHECK_EQ(bank_at(0x1f), 0x1f);
    CHECK_EQ(bank_at(0x20), 0x20);
    CHECK_EQ(bank_at(0x2f), 0x2f);
    CHECK_EQ(bank_at(0x30), 0x20);
    CHECK_EQ(bank_at(0x3f), 0x2f);
    CHECK_EQ(bank_at(0x40), 0x00);
    CHECK_EQ(bank_at(0x5f), 0x1f);
    CHECK_EQ(bank_at(0x60), 0x20);
    CHECK_EQ(bank_at(0x70), 0x20);
}

TEST(small_card_mirrors)
{
    card(32, PCE_MAPPER_PLAIN);
    CHECK_EQ(bank_at(0x20), 0x00);
    CHECK_EQ(bank_at(0x7f), 0x1f);
    card(8, PCE_MAPPER_PLAIN);
    CHECK_EQ(bank_at(0x09), 0x01);
}

TEST(sf2_window_register)
{
    card(320, PCE_MAPPER_SF2);
    CHECK_EQ(bank_at(0x3f), 0x3f);
    CHECK_EQ(bank_at(0x40), 0x40);
    pce_write(&m, 0, 0x001ff1, 0);
    CHECK_EQ(bank_at(0x40), 0x80);
    CHECK_EQ(bank_at(0x00), 0x00);
    pce_write(&m, 0, 0x001ff3, 0);
    CHECK_EQ(pce_rom_bank(&m, 0x7f), 0x13f);
    CHECK_EQ(pce_read(&m, 0, (0x7fu << 13) + 0x1fff), 0x01);
    pce_write(&m, 0, 0x001ff0, 0);
    CHECK_EQ(bank_at(0x41), 0x41);
    pce_write(&m, 0, 0x001fef, 0);
    CHECK_EQ(m.sf2_window, 0);
}

TEST(plain_card_ignores_sf2_writes)
{
    card(64, PCE_MAPPER_PLAIN);
    pce_write(&m, 0, 0x001ff1, 0);
    CHECK_EQ(bank_at(0x40), 0x00);
}

TEST(work_ram_mirrors_8k)
{
    card(8, PCE_MAPPER_PLAIN);
    pce_write(&m, 0, 0x1f0010, 0x5a);
    CHECK_EQ(pce_read(&m, 0, 0x1f2010), 0x5a);
    CHECK_EQ(pce_read(&m, 0, 0x1f6010), 0x5a);
    m.ram_size = 0x8000;
    pce_write(&m, 0, 0x1f2010, 0xa5);
    CHECK_EQ(pce_read(&m, 0, 0x1f0010), 0x5a);
    CHECK_EQ(pce_read(&m, 0, 0x1f2010), 0xa5);
}

TEST(open_bus)
{
    card(8, PCE_MAPPER_PLAIN);
    CHECK_EQ(pce_read(&m, 0, 0x100000), 0xff);
    CHECK_EQ(pce_read(&m, 0, 0x1fe000 + 0x1c00), 0xff);
    CHECK_EQ(pce_read(&m, 0, 0x1fe000 + 0x1800), 0xff);
    pce_write(&m, 0, 0x1fe800, 0x42);
    CHECK_EQ(pce_read(&m, 0, 0x1fe800), 0x42);
    CHECK_EQ(pce_read(&m, 0, 0x1fe000 + 0x1400), 0x42);
}

TEST(timer_period_and_irq)
{
    card(8, PCE_MAPPER_PLAIN);
    pce_write(&m, 0, 0x1fec00, 0x10);
    pce_write(&m, 1000, 0x1fec01, 0x01);
    uint64_t at = 1000 + 17u * T;
    CHECK_EQ(pce_next_event(&m) <= at, 1);
    CHECK_EQ(pce_timer_next_irq(&m.timer), at);
    CHECK_EQ(pce_read(&m, 1000 + T, 0x1fec00) & 0x7f, 0x0f);
    CHECK_EQ(pce_pending(&m, at - 1), 0);
    CHECK_EQ(pce_pending(&m, at), RL_MOS6502_PEND_TIMER);
    CHECK_EQ(pce_read(&m, at, 0x1fe000 + 0x1403) & 7, PCE_IRQ_TIMER);
    CHECK_EQ(pce_read(&m, at, 0x1fec00) & 0x7f, 0x10);
    pce_write(&m, at, 0x1fe000 + 0x1403, 0);
    CHECK_EQ(pce_pending(&m, at), 0);
    CHECK_EQ(pce_timer_next_irq(&m.timer), at + 17u * T);
    CHECK_EQ(pce_pending(&m, at + 17u * T), RL_MOS6502_PEND_TIMER);
}

TEST(timer_stops_and_restarts_from_reload)
{
    card(8, PCE_MAPPER_PLAIN);
    pce_write(&m, 0, 0x1fec00, 0x05);
    pce_write(&m, 0, 0x1fec01, 0x01);
    pce_write(&m, 3 * T, 0x1fec01, 0x00);
    CHECK_EQ(pce_read(&m, 3 * T, 0x1fec00) & 0x7f, 0x02);
    CHECK_EQ(pce_timer_next_irq(&m.timer), UINT64_MAX);
    pce_write(&m, 100 * T, 0x1fec01, 0x01);
    CHECK_EQ(pce_read(&m, 100 * T, 0x1fec00) & 0x7f, 0x05);
}

TEST(irq_disable_masks_pending)
{
    card(8, PCE_MAPPER_PLAIN);
    pce_write(&m, 0, 0x1fec00, 0x00);
    pce_write(&m, 0, 0x1fec01, 0x01);
    pce_write(&m, 0, 0x1fe000 + 0x1402, 0x04);
    CHECK_EQ(pce_read(&m, 0, 0x1fe000 + 0x1402) & 7, 4);
    CHECK_EQ(pce_pending(&m, T), 0);
    CHECK_EQ(pce_read(&m, T, 0x1fe000 + 0x1403) & 4, 4);
    pce_write(&m, T, 0x1fe000 + 0x1402, 0x00);
    CHECK_EQ(pce_pending(&m, T), RL_MOS6502_PEND_TIMER);
    m.irq2_line = 1;
    CHECK_EQ(pce_pending(&m, T), RL_MOS6502_PEND_TIMER | RL_MOS6502_PEND_IRQ2);
}

TEST(vdc_drives_irq1)
{
    card(8, PCE_MAPPER_PLAIN);
    pce_write(&m, 0, 0x1fe000, 0x05);
    pce_write(&m, 0, 0x1fe002, 0x08);
    CHECK_EQ(pce_pending(&m, 260u * PCE_LINE_CLOCKS), RL_MOS6502_PEND_IRQ);
    pce_write(&m, 260u * PCE_LINE_CLOCKS, 0x1fe000 + 0x1402, 0x02);
    CHECK_EQ(pce_pending(&m, 260u * PCE_LINE_CLOCKS), 0);
    CHECK_EQ(pce_read(&m, 260u * PCE_LINE_CLOCKS, 0x1fe000 + 0x1403) & 2, 2);
}

TEST(joypad_select_halves)
{
    card(8, PCE_MAPPER_PLAIN);
    m.pad.buttons[0] = PCE_PAD_I | PCE_PAD_RUN | PCE_PAD_LEFT;
    pce_write(&m, 0, 0x1ff000, 0x00);
    CHECK_EQ(pce_read(&m, 0, 0x1ff000), 0xb6);
    pce_write(&m, 0, 0x1ff000, 0x01);
    CHECK_EQ(pce_read(&m, 0, 0x1ff000), 0xb7);
    pce_write(&m, 0, 0x1ff000, 0x03);
    CHECK_EQ(pce_read(&m, 0, 0x1ff000), 0xb0);
    m.pad.japan = 1;
    m.pad.cd = 1;
    CHECK_EQ(pce_read(&m, 0, 0x1ff000), 0x70);
}

TEST(multitap_steps_through_five_pads)
{
    card(8, PCE_MAPPER_PLAIN);
    pce_pad_reset(&m.pad, 1);
    for (unsigned i = 0; i < 5; i++)
        m.pad.buttons[i] = (uint8_t)(1u << (i % 4));
    pce_write(&m, 0, 0x1ff000, 0x01);
    pce_write(&m, 0, 0x1ff000, 0x03);
    pce_write(&m, 0, 0x1ff000, 0x01);
    pce_write(&m, 0, 0x1ff000, 0x00);
    CHECK_EQ(pce_read(&m, 0, 0x1ff000) & 15, 0x0e);
    for (unsigned i = 1; i < 5; i++) {
        pce_write(&m, 0, 0x1ff000, 0x01);
        pce_write(&m, 0, 0x1ff000, 0x00);
        CHECK_EQ(pce_read(&m, 0, 0x1ff000) & 15, (uint8_t)(~(1u << (i % 4)) & 15u));
    }
    pce_write(&m, 0, 0x1ff000, 0x01);
    pce_write(&m, 0, 0x1ff000, 0x00);
    CHECK_EQ(pce_read(&m, 0, 0x1ff000) & 15, 0);
}
