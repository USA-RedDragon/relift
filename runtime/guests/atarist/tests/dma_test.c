/**
 * @file dma_test.c
 * @brief The DMA chip and WD1772 over a synthetic 9-sector MFM disk: the
 * mode and sector count registers, a restore and a one-sector DMA read
 * that ends in INTRQ on GPIP5 with the right bytes in RAM, multi-sector
 * reads, a DMA write, the error status when the count runs out, drive and
 * side select through YM port A and the MFP interrupt from INTRQ.
 */
#include "fixture.h"

static rl_st m;
static fx_disk disk;
static uint64_t now;
static unsigned dir;

#define CMD_RESTORE 0x00u
#define CMD_SEEK 0x10u
#define CMD_READ_SECTOR 0x80u
#define CMD_READ_MULTI 0x90u
#define CMD_WRITE_SECTOR 0xA0u

#define MODE_CMD 0x80u
#define MODE_TRACK 0x82u
#define MODE_SECTOR 0x84u
#define MODE_DATA 0x86u
#define MODE_COUNT 0x90u
#define MODE_WRITE_BIT 0x100u

static void setup(void)
{
    CHECK_EQ(boot(&m, RL_ST_MODEL_ST, false, false, 512), true);
    fx_disk_make(&disk);
    dir = 0;
    now = 1000;
    rl_st_insert_disk(&m, 0, &disk.img, now);
    wr8(&m, YM_SELECT, 7, now);
    wr8(&m, YM_DATA, 0xC0, now);
    wr8(&m, YM_SELECT, 14, now);
    wr8(&m, YM_DATA, 0xFD, now);
}

static void teardown(void)
{
    rl_st_free(&m);
    fx_disk_free(&disk);
}

static void set_dma_addr(uint32_t a)
{
    wr8(&m, 0xFF860D, (uint8_t)a, now);
    wr8(&m, 0xFF860B, (uint8_t)(a >> 8), now);
    wr8(&m, 0xFF8609, (uint8_t)(a >> 16), now);
}

static bool intrq_low(void)
{
    return !(rd8(&m, MFP_REG(RL_MFP_GPIP), now) & 0x20u);
}

static bool wait_intrq(uint64_t limit_ns)
{
    uint64_t end = now + limit_ns;
    while (now < end) {
        if (intrq_low())
            return true;
        now = run_to_next(&m, now);
        if (now == UINT64_MAX)
            return false;
    }
    return intrq_low();
}

static uint8_t fdc_status(void)
{
    wr16(&m, DMA_MODE, MODE_CMD | dir, now);
    return (uint8_t)rd16(&m, DMA_DATA, now);
}

static void fdc_command(uint8_t c)
{
    wr16(&m, DMA_MODE, MODE_CMD | dir, now);
    wr16(&m, DMA_DATA, c, now);
}

static void fdc_reg(unsigned mode, uint8_t v)
{
    wr16(&m, DMA_MODE, mode | dir, now);
    wr16(&m, DMA_DATA, v, now);
}

static void begin_dma(bool write, unsigned sectors)
{
    dir = write ? MODE_WRITE_BIT : 0;
    wr16(&m, DMA_MODE, MODE_COUNT | (write ? 0 : MODE_WRITE_BIT), now);
    wr16(&m, DMA_MODE, MODE_COUNT | dir, now);
    wr16(&m, DMA_DATA, (uint16_t)sectors, now);
}

static void restore(void)
{
    fdc_command(CMD_RESTORE | 3u);
    CHECK(wait_intrq(2000 * MS));
    fdc_status();
    CHECK(!intrq_low());
}

TEST(mode_register_and_sector_count_round_trip)
{
    setup();
    wr16(&m, DMA_MODE, MODE_COUNT, now);
    wr16(&m, DMA_DATA, 7, now);
    CHECK_EQ(rd16(&m, DMA_DATA, now), 7u);
    CHECK_EQ(rd16(&m, DMA_MODE, now) & 3u, 3u);
    wr16(&m, DMA_MODE, MODE_CMD, now);
    wr16(&m, DMA_MODE, MODE_COUNT, now);
    CHECK_EQ(rd16(&m, DMA_DATA, now), 7u);
    wr16(&m, DMA_MODE, MODE_COUNT, now);
    wr16(&m, DMA_DATA, 0, now);
    CHECK_EQ(rd16(&m, DMA_MODE, now) & 3u, 1u);
    teardown();
}

TEST(dma_address_registers_are_byte_wide_and_even)
{
    setup();
    set_dma_addr(0x012345);
    CHECK_EQ(rd8(&m, 0xFF8609, now), 0x01);
    CHECK_EQ(rd8(&m, 0xFF860B, now), 0x23);
    CHECK_EQ(rd8(&m, 0xFF860D, now), 0x44);
    teardown();
}

TEST(restore_ends_in_intrq_on_gpip5_and_status_read_clears_it)
{
    setup();
    CHECK(!intrq_low());
    fdc_command(CMD_RESTORE | 3u);
    CHECK(wait_intrq(2000 * MS));
    uint8_t st = fdc_status();
    CHECK_EQ(st & 0x04u, 0x04u);
    CHECK(!intrq_low());
    teardown();
}

TEST(dma_sector_read_lands_the_right_bytes_and_ends_in_intrq)
{
    setup();
    restore();
    set_dma_addr(0x10000);
    begin_dma(false, 1);
    fdc_reg(MODE_SECTOR, 3);
    fdc_command(CMD_READ_SECTOR);
    CHECK(wait_intrq(2000 * MS));
    uint8_t st = fdc_status();
    CHECK_EQ(st & 0x1Fu & ~0x00u, st & 0x1Fu);
    CHECK_EQ(st & 0x10u, 0u);
    CHECK_EQ(st & 0x08u, 0u);
    CHECK_EQ(st & 0x04u, 0u);
    for (unsigned i = 0; i < 512; i++)
        CHECK_EQ(rd8(&m, 0x10000u + i, now), fx_byte(0, 3, i));
    CHECK_EQ(rd8(&m, 0x10200, now), 0);
    CHECK_EQ(rd8(&m, 0xFF8609, now), 0x01);
    CHECK_EQ(rd8(&m, 0xFF860B, now), 0x02);
    CHECK_EQ(rd8(&m, 0xFF860D, now), 0x00);
    CHECK_EQ(rl_st_dma_status(&m) & 3u, 1u);
    teardown();
}

TEST(multi_sector_read_across_a_track)
{
    setup();
    restore();
    set_dma_addr(0x20000);
    begin_dma(false, 4);
    fdc_reg(MODE_SECTOR, 1);
    fdc_command(CMD_READ_MULTI);
    CHECK(wait_intrq(3000 * MS));
    fdc_status();
    for (unsigned s = 0; s < 4; s++)
        for (unsigned i = 0; i < 512; i += 37)
            CHECK_EQ(rd8(&m, 0x20000u + s * 512u + i, now), fx_byte(0, s + 1, i));
    CHECK_EQ(rd8(&m, 0x20800, now), 0);
    teardown();
}

TEST(seek_to_track_one_side_one_reads_that_side)
{
    setup();
    wr8(&m, YM_SELECT, 14, now);
    wr8(&m, YM_DATA, 0xFC, now);
    CHECK_EQ(m.side, 1u);
    restore();
    fdc_reg(MODE_DATA, 1);
    fdc_command(CMD_SEEK | 3u);
    CHECK(wait_intrq(2000 * MS));
    fdc_status();
    set_dma_addr(0x30000);
    begin_dma(false, 1);
    fdc_reg(MODE_SECTOR, 2);
    fdc_command(CMD_READ_SECTOR);
    CHECK(wait_intrq(2000 * MS));
    fdc_status();
    for (unsigned i = 0; i < 512; i += 11)
        CHECK_EQ(rd8(&m, 0x30000u + i, now), fx_byte(3, 2, i));
    teardown();
}

TEST(dma_write_sector_updates_the_disk)
{
    setup();
    restore();
    for (unsigned i = 0; i < 512; i++)
        wr8(&m, 0x40000u + i, (uint8_t)(i * 3u + 9u), now);
    set_dma_addr(0x40000);
    begin_dma(true, 1);
    fdc_reg(MODE_SECTOR, 5);
    fdc_command(CMD_WRITE_SECTOR);
    CHECK(wait_intrq(2000 * MS));
    uint8_t st = fdc_status();
    CHECK_EQ(st & 0x44u, 0u);
    set_dma_addr(0x50000);
    begin_dma(false, 1);
    fdc_reg(MODE_SECTOR, 5);
    fdc_command(CMD_READ_SECTOR);
    CHECK(wait_intrq(2000 * MS));
    fdc_status();
    for (unsigned i = 0; i < 512; i++)
        CHECK_EQ(rd8(&m, 0x50000u + i, now), (uint8_t)(i * 3u + 9u));
    teardown();
}

TEST(sector_count_zero_sets_dma_error_and_moves_nothing)
{
    setup();
    restore();
    set_dma_addr(0x10000);
    begin_dma(false, 0);
    fdc_reg(MODE_SECTOR, 1);
    fdc_command(CMD_READ_SECTOR);
    CHECK(wait_intrq(2000 * MS));
    fdc_status();
    CHECK_EQ(rl_st_dma_status(&m) & 1u, 0u);
    CHECK_EQ(rd8(&m, 0x10000, now), 0);
    teardown();
}

TEST(mode_direction_change_clears_the_error_and_fifo)
{
    setup();
    restore();
    begin_dma(false, 0);
    fdc_reg(MODE_SECTOR, 1);
    set_dma_addr(0x10000);
    fdc_command(CMD_READ_SECTOR);
    CHECK(wait_intrq(2000 * MS));
    fdc_status();
    CHECK_EQ(rl_st_dma_status(&m) & 1u, 0u);
    wr16(&m, DMA_MODE, MODE_COUNT | MODE_WRITE_BIT, now);
    CHECK_EQ(rl_st_dma_status(&m) & 1u, 1u);
    teardown();
}

TEST(no_disk_or_deselected_drive_gives_no_data)
{
    setup();
    wr8(&m, YM_SELECT, 14, now);
    wr8(&m, YM_DATA, 0xFF, now);
    set_dma_addr(0x10000);
    begin_dma(false, 1);
    fdc_reg(MODE_SECTOR, 1);
    fdc_command(CMD_READ_SECTOR);
    now += 500 * MS;
    rl_st_run(&m, now);
    CHECK_EQ(rd8(&m, 0x10000, now), 0);
    CHECK_EQ(rd8(&m, 0x10100, now), 0);
    teardown();
}

TEST(hdc_selected_accesses_read_ff_and_are_dropped)
{
    setup();
    wr16(&m, DMA_MODE, 0x88, now);
    wr16(&m, DMA_DATA, 0x12, now);
    CHECK_EQ(rd16(&m, DMA_DATA, now), 0xFFu);
    teardown();
}

TEST(intrq_raises_the_mfp_interrupt_through_gpip5)
{
    setup();
    wr8(&m, MFP_REG(RL_MFP_VR), 0x40, now);
    wr8(&m, MFP_REG(RL_MFP_AER), 0x00, now);
    wr8(&m, MFP_REG(RL_MFP_IERB), 0x80, now);
    wr8(&m, MFP_REG(RL_MFP_IMRB), 0x80, now);
    fdc_command(CMD_RESTORE | 3u);
    uint64_t end = now + 2000 * MS;
    bool seen = false;
    while (now < end) {
        rl_st_run(&m, now);
        if (rl_st_ipl(&m) == 6) {
            seen = true;
            break;
        }
        if (rl_st_ipl(&m) == 4)
            rl_st_iack(&m, 4, now);
        if (rl_st_ipl(&m) == 2)
            rl_st_iack(&m, 2, now);
        now = run_to_next(&m, now);
    }
    CHECK(seen);
    CHECK_EQ(rl_st_iack(&m, 6, now), 0x47u);
    teardown();
}
