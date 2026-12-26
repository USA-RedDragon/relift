/**
 * @file buram_test.c
 * @brief The back-up RAM format: the formatted image byte for byte, a write,
 * read, search, verify, list and delete round trip, the directory block
 * against bytes built by hand, a protected file recovering from a flipped
 * bit, and the full-RAM and missing-file errors.
 */
#include "buram.h"
#include "runner.h"

#include <string.h>

static uint8_t ram[SEGACD_BURAM_BYTES];

static const uint8_t dir1_block[64] = {
    0x4B, 0xA5, 0xE1, 0x03, 0x00, 0x00, 0x03, 0x03, 0x00, 0x00, 0x03, 0x03, 0x03, 0x00, 0x03, 0x03,
    0x03, 0x03, 0x00, 0x03, 0x00, 0x03, 0x00, 0x03, 0x55, 0x11, 0x56, 0x4E, 0x56, 0x11, 0x65, 0x24,
    0x4E, 0x11, 0x56, 0x7D, 0x33, 0x0C, 0x11, 0x03, 0x00, 0x03, 0x11, 0x03, 0x00, 0x6F, 0x56, 0x84,
    0x1D, 0x1D, 0x69, 0x05, 0xD2, 0x6C, 0x63, 0xE4, 0x47, 0xB7, 0x0C, 0x60, 0xF5, 0x74, 0x48, 0xA0,
};

static const uint8_t want_format[64] = {
    '_', '_', '_', '_', '_', '_', '_', '_', '_', '_', '_', 0x00, 0x00, 0x00, 0x00, 0x40,
    0x00, 0x7D, 0x00, 0x7D, 0x00, 0x7D, 0x00, 0x7D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    'S', 'E', 'G', 'A', '_', 'C', 'D', '_', 'R', 'O', 'M', 0x00, 0x01, 0x00, 0x00, 0x00,
    'R', 'A', 'M', '_', 'C', 'A', 'R', 'T', 'R', 'I', 'D', 'G', 'E', '_', '_', '_',
};

static void fresh(void)
{
    memset(ram, 0xA5, sizeof ram);
    segacd_buram_format(ram);
}

TEST(format_writes_the_format_block_byte_for_byte)
{
    memset(ram, 0xA5, sizeof ram);
    CHECK(!segacd_buram_formatted(ram));
    segacd_buram_format(ram);
    CHECK_EQ(memcmp(ram + SEGACD_BURAM_FORMAT, want_format, 64), 0);
    for (unsigned i = 0; i < SEGACD_BURAM_FORMAT; i++)
        CHECK_EQ(ram[i], 0);
    CHECK(segacd_buram_formatted(ram));
    CHECK_EQ(segacd_buram_free_blocks(ram), 125u);
    CHECK_EQ(segacd_buram_file_count(ram), 0u);
}

TEST(a_counter_with_a_differing_copy_reads_as_damaged)
{
    fresh();
    ram[SEGACD_BURAM_FORMAT + 0x11] ^= 0x40;
    CHECK(!segacd_buram_formatted(ram));
    CHECK_EQ(segacd_buram_free_blocks(ram), 0xFFFFu);
    CHECK_EQ(segacd_buram_file_count(ram), 0u);
}

TEST(a_write_read_search_verify_list_delete_round_trip)
{
    static const uint8_t *const n1 = (const uint8_t *)"TESTFILE_01";
    static const uint8_t *const n2 = (const uint8_t *)"TESTFILE_02";
    uint8_t d1[64], d2[128], back[128];
    segacd_buram_file f;
    segacd_buram_file list[4];
    uint16_t put;
    for (unsigned i = 0; i < 64; i++)
        d1[i] = (uint8_t)(0x40 + i);
    for (unsigned i = 0; i < 128; i++)
        d2[i] = (uint8_t)(0x90 ^ i);
    fresh();
    CHECK_EQ(segacd_buram_write(ram, n1, false, 1, d1), SEGACD_BURAM_OK);
    CHECK_EQ(memcmp(ram + SEGACD_BURAM_FORMAT - 0x40u, dir1_block, 64), 0);
    CHECK_EQ(segacd_buram_write(ram, n2, false, 2, d2), SEGACD_BURAM_OK);
    CHECK_EQ(segacd_buram_file_count(ram), 2u);
    CHECK_EQ(segacd_buram_free_blocks(ram), 121u);
    CHECK_EQ(memcmp(ram + 64, d1, 64), 0);
    CHECK_EQ(memcmp(ram + 128, d2, 128), 0);

    CHECK_EQ(segacd_buram_read(ram, n2, back, sizeof back, &f), SEGACD_BURAM_OK);
    CHECK_EQ(memcmp(back, d2, 128), 0);
    CHECK_EQ(f.blocks, 2u);
    CHECK_EQ(f.start, 2u);
    CHECK(!f.protect);
    CHECK_EQ(segacd_buram_read(ram, n2, back, 127, NULL), SEGACD_BURAM_TOO_SMALL);

    CHECK(segacd_buram_search(ram, n2, &f));
    CHECK_EQ(f.start, 2u);
    CHECK_EQ(f.blocks, 2u);
    CHECK_EQ(segacd_buram_verify(ram, n2, false, 2, d2), SEGACD_BURAM_OK);
    d2[0] = 0;
    CHECK_EQ(segacd_buram_verify(ram, n2, false, 2, d2), SEGACD_BURAM_MISMATCH);
    CHECK_EQ(segacd_buram_verify(ram, n2, true, 2, d2), SEGACD_BURAM_MISMATCH);
    CHECK_EQ(segacd_buram_verify(ram, n2, false, 1, d2), SEGACD_BURAM_MISMATCH);

    CHECK_EQ(segacd_buram_list(ram, (const uint8_t *)"*__________", 0, list, 4, &put), SEGACD_BURAM_OK);
    CHECK_EQ(put, 2u);
    CHECK_EQ(memcmp(list[0].name, n1, 11), 0);
    CHECK_EQ(list[0].start, 1u);
    CHECK_EQ(list[0].blocks, 1u);
    CHECK_EQ(memcmp(list[1].name, n2, 11), 0);
    CHECK_EQ(list[1].start, 2u);
    CHECK_EQ(list[1].blocks, 2u);
    CHECK_EQ(segacd_buram_list(ram, (const uint8_t *)"*__________", 1, list, 1, &put), SEGACD_BURAM_OK);
    CHECK_EQ(put, 1u);
    CHECK_EQ(memcmp(list[0].name, n2, 11), 0);
    CHECK_EQ(segacd_buram_list(ram, (const uint8_t *)"*__________", 0, list, 1, &put), SEGACD_BURAM_FULL);
    CHECK_EQ(put, 1u);
    CHECK_EQ(segacd_buram_list(ram, (const uint8_t *)"TESTFILE_02", 0, list, 4, &put), SEGACD_BURAM_OK);
    CHECK_EQ(put, 1u);

    CHECK_EQ(segacd_buram_delete(ram, n1), SEGACD_BURAM_OK);
    CHECK(!segacd_buram_search(ram, n1, NULL));
    CHECK_EQ(segacd_buram_file_count(ram), 1u);
    CHECK_EQ(segacd_buram_free_blocks(ram), 123u);
    CHECK(segacd_buram_search(ram, n2, &f));
    CHECK_EQ(f.start, 1u);
    d2[0] = (uint8_t)(0x90 ^ 0);
    CHECK_EQ(memcmp(ram + 64, d2, 128), 0);
}

TEST(a_protected_file_recovers_from_a_flipped_bit)
{
    static const uint8_t *const name = (const uint8_t *)"PROTECT_001";
    uint8_t data[64], back[64];
    segacd_buram_file f;
    for (unsigned i = 0; i < 64; i++)
        data[i] = (uint8_t)(0x11 * (i & 15u) + (i >> 4));
    fresh();
    CHECK_EQ(segacd_buram_write(ram, name, true, 2, data), SEGACD_BURAM_OK);
    CHECK(segacd_buram_search(ram, name, &f));
    CHECK(f.protect);
    CHECK_EQ(segacd_buram_verify(ram, name, true, 2, data), SEGACD_BURAM_OK);
    ram[(unsigned)f.start * 64u + 5u] ^= 0x10u;
    ram[((unsigned)f.start + 1u) * 64u + 40u] ^= 0x02u;
    memset(back, 0, sizeof back);
    CHECK_EQ(segacd_buram_read(ram, name, back, sizeof back, NULL), SEGACD_BURAM_OK);
    CHECK_EQ(memcmp(back, data, 64), 0);
    CHECK_EQ(segacd_buram_verify(ram, name, true, 2, data), SEGACD_BURAM_OK);
    for (unsigned i = 0; i < 24; i++)
        ram[(unsigned)f.start * 64u + i] ^= 0xFFu;
    CHECK_EQ(segacd_buram_read(ram, name, back, sizeof back, NULL), SEGACD_BURAM_CORRUPT);
}

TEST(a_full_image_and_a_missing_file_report_errors)
{
    static const uint8_t *const big = (const uint8_t *)"BIG_FILE___";
    static const uint8_t *const gone = (const uint8_t *)"NOT_THERE__";
    static uint8_t data[SEGACD_BURAM_BYTES];
    uint8_t back[64];
    fresh();
    CHECK_EQ(segacd_buram_write(ram, big, false, 126, data), SEGACD_BURAM_FULL);
    CHECK_EQ(segacd_buram_file_count(ram), 0u);
    CHECK_EQ(segacd_buram_write(ram, big, false, 125, data), SEGACD_BURAM_OK);
    CHECK_EQ(segacd_buram_free_blocks(ram), 0u);
    CHECK_EQ(segacd_buram_write(ram, gone, false, 1, data), SEGACD_BURAM_FULL);
    CHECK_EQ(segacd_buram_write(ram, big, false, 126, data), SEGACD_BURAM_FULL);
    CHECK_EQ(segacd_buram_read(ram, gone, back, sizeof back, NULL), SEGACD_BURAM_NOT_FOUND);
    CHECK_EQ(segacd_buram_delete(ram, gone), SEGACD_BURAM_NOT_FOUND);
    CHECK_EQ(segacd_buram_verify(ram, gone, false, 1, data), SEGACD_BURAM_NOT_FOUND);
    CHECK(!segacd_buram_search(ram, gone, NULL));
    memset(ram, 0, sizeof ram);
    CHECK_EQ(segacd_buram_read(ram, gone, back, sizeof back, NULL), SEGACD_BURAM_UNFORMATTED);
    CHECK_EQ(segacd_buram_write(ram, gone, false, 1, data), SEGACD_BURAM_UNFORMATTED);
}
