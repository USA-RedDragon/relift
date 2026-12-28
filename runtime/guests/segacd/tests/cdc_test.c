/**
 * @file cdc_test.c
 * @brief The LC8951 controller: the register file behind $FF8004/$FF8006,
 * mode 1 decoding into the buffer with the header and status registers,
 * the level 5 interrupt, host reads and DMA to each destination
 * (ares md/mcd/cdc.cpp, cdc-transfer.cpp, io-internal.cpp).
 */
#include "runner.h"
#include "cdc.h"

#include <string.h>

static segacd_cdc c;
static uint8_t raw[SEGACD_SECTOR];

static struct {
    uint32_t n;
    uint32_t addr[64];
    uint16_t value[64];
    int kind[64];
} log_;

static void pcm_write(void *user, uint16_t addr, uint8_t value)
{
    (void)user;
    if (log_.n < 64) {
        log_.addr[log_.n] = addr;
        log_.value[log_.n] = value;
        log_.kind[log_.n++] = 4;
    }
}

static void prg_write(void *user, uint32_t addr, uint16_t value)
{
    (void)user;
    if (log_.n < 64) {
        log_.addr[log_.n] = addr;
        log_.value[log_.n] = value;
        log_.kind[log_.n++] = 5;
    }
}

static void wram_write(void *user, uint32_t addr, uint16_t value)
{
    (void)user;
    if (log_.n < 64) {
        log_.addr[log_.n] = addr;
        log_.value[log_.n] = value;
        log_.kind[log_.n++] = 7;
    }
}

static void reg(uint8_t r, uint8_t v)
{
    segacd_cdc_io_write(&c, 0x004, r, false, true);
    segacd_cdc_io_write(&c, 0x006, v, false, true);
}

static uint8_t get(uint8_t r)
{
    segacd_cdc_io_write(&c, 0x004, r, false, true);
    return (uint8_t)segacd_cdc_io_read(&c, 0x006);
}

static void setup(void)
{
    memset(&c, 0, sizeof c);
    memset(&log_, 0, sizeof log_);
    c.bus.pcm_write = pcm_write;
    c.bus.prg_write = prg_write;
    c.bus.wram_write = wram_write;
    segacd_cdc_reset(&c);
    c.irq.enable = true;
    memset(raw, 0xFF, 12);
    raw[0] = raw[11] = 0;
    raw[12] = 0x00;
    raw[13] = 0x02;
    raw[14] = 0x10;
    raw[15] = 0x01;
    for (uint32_t i = 16; i < SEGACD_SECTOR; i++)
        raw[i] = (uint8_t)i;
}

static void decode_one(int32_t lba)
{
    reg(0x1, 0x20 | 0x02);
    reg(0xA, 0x80 | 0x04);
    reg(0xB, 0x00);
    segacd_cdc_decode_source(&c, lba, raw, true);
}

TEST(cdc_register_address_autoincrements_and_wraps)
{
    setup();
    reg(0x2, 0x34);
    CHECK_EQ(c.address, 3);
    segacd_cdc_io_write(&c, 0x006, 0x01, false, true);
    CHECK_EQ(c.transfer.length, 0x134);
    segacd_cdc_io_write(&c, 0x004, 0x2, false, true);
    CHECK_EQ(segacd_cdc_io_read(&c, 0x006), 0x34);
    CHECK_EQ(segacd_cdc_io_read(&c, 0x006), 0x01);
    CHECK_EQ(segacd_cdc_io_read(&c, 0x004) & 0x1F, 4);
    segacd_cdc_io_write(&c, 0x004, 0x0, false, true);
    segacd_cdc_io_read(&c, 0x006);
    CHECK_EQ(c.address, 0);
    reg(0x8, 0x00);
    segacd_cdc_io_write(&c, 0x006, 0x40, false, true);
    CHECK_EQ(c.transfer.target, 0x4000);
    reg(0xC, 0x22);
    segacd_cdc_io_write(&c, 0x006, 0x11, false, true);
    CHECK_EQ(c.transfer.pointer, 0x1122);
    CHECK_EQ(get(0x8), 0x22);
    CHECK_EQ(get(0x9), 0x11);
    CHECK_EQ(get(0xA), 0x00);
    CHECK_EQ(get(0xB), 0x40);
    get(0xF);
    CHECK_EQ(c.address, 0);
}

TEST(cdc_decodes_mode1_sector_with_header_status_and_irq5)
{
    setup();
    reg(0xC, 0x00);
    reg(0xD, 0x00);
    decode_one(10);
    CHECK_EQ(c.decoded, 1u);
    CHECK(c.irq.pending);
    CHECK_EQ(get(0x1) & 0x20, 0);
    CHECK_EQ(get(0x4), 0x00);
    CHECK_EQ(get(0x5), 0x02);
    CHECK_EQ(get(0x6), 0x10);
    CHECK_EQ(get(0x7), 0x01);
    CHECK_EQ(c.transfer.pointer, SEGACD_SECTOR);
    CHECK_EQ(c.transfer.target, SEGACD_SECTOR);
    uint32_t p = SEGACD_SECTOR;
    CHECK_EQ(c.ram[p + 0], 0x00);
    CHECK_EQ(c.ram[p + 1], 0x02);
    CHECK_EQ(c.ram[p + 2], 0x10);
    CHECK_EQ(c.ram[p + 3], 0x01);
    CHECK_EQ(c.ram[p + 4], 16);
    CHECK_EQ(c.ram[p + 2340], 0x00);
    CHECK_EQ(c.ram[p + 2341], 0xFF);
    CHECK_EQ(c.ram[p + 2351], 0x00);
    CHECK_EQ(get(0xE), 0x00);
    CHECK_EQ(get(0xC), 0);
    CHECK_EQ(get(0xF), 0x00);
    CHECK(!c.irq.pending);
    CHECK_EQ(get(0xF), 0x80);
    reg(0xB, 0x01);
    CHECK_EQ(get(0x4), 0x10);
    CHECK_EQ(get(0x7), 0x13);
    reg(0xB, 0x0C);
    reg(0xA, 0x90);
    CHECK_EQ(get(0xE), 0x0C);
}

TEST(cdc_decoder_disabled_or_unreadable_sector_does_nothing)
{
    setup();
    segacd_cdc_decode_source(&c, 0, raw, true);
    CHECK_EQ(c.decoded, 0u);
    reg(0xA, 0x80);
    segacd_cdc_decode_source(&c, 0, NULL, false);
    CHECK_EQ(c.decoded, 0u);
    segacd_cdc_decode_source(&c, 0, raw, true);
    CHECK_EQ(c.decoded, 1u);
    CHECK_EQ(c.transfer.pointer, 0);
}

TEST(cdc_mode1_crcok_tracks_the_sector_check_not_decoder_enable)
{
    setup();
    memset(raw + 16, 0, SEGACD_SECTOR - 16);
    raw[14] = 0;
    const uint8_t edc[] = {0xc5, 0x13, 0x68, 0x2b};
    memcpy(raw + 2064, edc, sizeof edc);
    reg(0xA, 0x84);
    CHECK_EQ(get(0xC) & 0x80, 0);
    segacd_cdc_decode_source(&c, 0, raw, true);
    CHECK_EQ(get(0xC) & 0x80, 0x80);
    raw[16] = 1;
    segacd_cdc_decode_source(&c, 0, raw, true);
    CHECK_EQ(get(0xC) & 0x80, 0);
    CHECK_EQ(c.decoded, 2u);
    CHECK_EQ(get(0xF), 0);
}

static void start(uint8_t dest, uint16_t src, uint16_t len)
{
    segacd_cdc_io_write(&c, 0x004, (uint16_t)(dest << 8), true, false);
    reg(0x1, 0x40 | 0x02);
    reg(0x2, (uint8_t)len);
    reg(0x3, (uint8_t)(len >> 8));
    reg(0x4, (uint8_t)src);
    reg(0x5, (uint8_t)(src >> 8));
    reg(0x6, 0);
}

TEST(cdc_host_reads_move_words_then_complete_with_edt)
{
    setup();
    decode_one(0);
    reg(0x1, 0x00);
    CHECK_EQ(segacd_cdc_host_read(&c), 0xFFFF);
    start(SEGACD_CDC_DEST_SUB, (uint16_t)(SEGACD_SECTOR + 4), 3);
    CHECK(c.transfer.ready);
    CHECK_EQ(segacd_cdc_main_ctrl(&c), 0x4300);
    CHECK_EQ(get(0x1) & 0x0A, 0);
    CHECK_EQ(segacd_cdc_io_read(&c, 0x008), 0x1011);
    CHECK(!c.transfer.completed);
    CHECK_EQ(segacd_cdc_io_read(&c, 0x008), 0x1213);
    CHECK(c.transfer.completed);
    CHECK(!c.transfer.ready);
    CHECK_EQ(segacd_cdc_main_ctrl(&c), 0x8300);
    CHECK(c.irq.pending);
    CHECK_EQ(segacd_cdc_host_read(&c), 0xFFFF);
    reg(0x7, 0);
    CHECK(!c.irq.pending);

    start(SEGACD_CDC_DEST_MAIN, (uint16_t)(SEGACD_SECTOR + 4), 1);
    CHECK_EQ(segacd_cdc_main_ctrl(&c) & 0x4700, 0x4200);
    CHECK_EQ(segacd_cdc_host_read(&c), 0x1011);
    CHECK(c.transfer.completed);
}

TEST(cdc_dma_to_prg_ram)
{
    setup();
    decode_one(0);
    segacd_cdc_io_write(&c, 0x00A, 0x0100, true, true);
    CHECK_EQ(segacd_cdc_io_read(&c, 0x00A), 0x0100);
    start(SEGACD_CDC_DEST_PRG, (uint16_t)(SEGACD_SECTOR + 4), 3);
    CHECK(!c.transfer.ready);
    segacd_cdc_step(&c, 5);
    CHECK_EQ(log_.n, 0u);
    segacd_cdc_step(&c, 7);
    CHECK_EQ(log_.n, 2u);
    CHECK_EQ(log_.kind[0], 5);
    CHECK_EQ(log_.addr[0], 0x800u);
    CHECK_EQ(log_.value[0], 0x1011);
    CHECK_EQ(log_.addr[1], 0x802u);
    CHECK_EQ(log_.value[1], 0x1213);
    CHECK(c.transfer.completed);
    segacd_cdc_step(&c, 60);
    CHECK_EQ(log_.n, 2u);
}

TEST(cdc_dma_to_word_ram_in_2m_and_1m)
{
    setup();
    decode_one(0);
    segacd_cdc_io_write(&c, 0x00A, 0x0002, true, true);
    start(SEGACD_CDC_DEST_WORD, (uint16_t)(SEGACD_SECTOR + 4), 1);
    segacd_cdc_dma(&c);
    CHECK_EQ(log_.kind[0], 7);
    CHECK_EQ(log_.addr[0], 0x080010u);
    c.wram_1m = true;
    segacd_cdc_io_write(&c, 0x00A, 0x4000, true, true);
    start(SEGACD_CDC_DEST_WORD, (uint16_t)(SEGACD_SECTOR + 4), 1);
    segacd_cdc_dma(&c);
    CHECK_EQ(log_.addr[1], 0x0C0000u);
    CHECK_EQ(log_.value[1], 0x1011);
}

TEST(cdc_dma_to_pcm_writes_bytes_and_steps_address_twice)
{
    setup();
    decode_one(0);
    segacd_cdc_io_write(&c, 0x00A, 0x0000, true, true);
    start(SEGACD_CDC_DEST_PCM, (uint16_t)(SEGACD_SECTOR + 4), 3);
    segacd_cdc_dma(&c);
    segacd_cdc_dma(&c);
    CHECK_EQ(log_.n, 4u);
    CHECK_EQ(log_.kind[0], 4);
    CHECK_EQ(log_.addr[0], 0x1001u);
    CHECK_EQ(log_.value[0], 0x10);
    CHECK_EQ(log_.addr[1], 0x1000u);
    CHECK_EQ(log_.value[1], 0x11);
    CHECK_EQ(log_.addr[2], 0x1003u);
    CHECK_EQ(log_.addr[3], 0x1002u);
    CHECK_EQ(c.transfer.address, 8u);
}

TEST(cdc_host_destinations_do_not_dma)
{
    setup();
    decode_one(0);
    start(SEGACD_CDC_DEST_SUB, 0, 3);
    segacd_cdc_step(&c, 600);
    CHECK_EQ(log_.n, 0u);
    CHECK(c.transfer.active);
}

TEST(cdc_stopwatch_counts_every_384_clocks)
{
    setup();
    segacd_cdc_step(&c, 383);
    CHECK_EQ(segacd_cdc_io_read(&c, 0x00C), 0);
    segacd_cdc_step(&c, 1 + 384 * 9);
    CHECK_EQ(segacd_cdc_io_read(&c, 0x00C), 10);
    segacd_cdc_io_write(&c, 0x00C, 0, true, true);
    CHECK_EQ(segacd_cdc_io_read(&c, 0x00C), 0);
}

TEST(cdc_status_fifo_and_soft_reset)
{
    setup();
    reg(0x1, 0xE2);
    CHECK(c.transfer.enable);
    reg(0x0, 0x55);
    CHECK(!c.status.empty);
    CHECK_EQ(get(0x1) & 0x05, 0);
    reg(0xF, 0);
    CHECK(!c.transfer.enable);
    CHECK(!c.decoder_irq.enable);
    CHECK_EQ(get(0x1) & 0x0F, 0x0F);
    CHECK(!c.irq.pending);
}
