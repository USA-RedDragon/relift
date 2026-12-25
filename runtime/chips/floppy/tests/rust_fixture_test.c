/**
 * @file rust_fixture_test.c
 * @brief The RLFLOPPY file core/diskimg's tracks module writes (fixture.rlfloppy,
 * embedded as fixture_bytes.h) loads here with every field as the Rust test
 * built it, and saves back to the same bytes.
 */
#include "floppy.h"
#include "runner.h"

#include "fixture_bytes.h"

#include <stdlib.h>
#include <string.h>

static uint8_t pattern(unsigned t, unsigned s, unsigned copy, unsigned i)
{
    return (uint8_t)(t * 97 + s * 31 + copy * 0x40 + i * 7);
}

static bool pattern_is(const uint8_t *p, unsigned t, unsigned s, unsigned copy, unsigned len)
{
    for (unsigned i = 0; i < len; i++)
        if (p[i] != pattern(t, s, copy, i))
            return false;
    return true;
}

TEST(rust_fixture_loads_every_field)
{
    rl_floppy_image img;
    CHECK(rl_floppy_image_load(&img, rust_fixture, sizeof rust_fixture));
    CHECK_EQ(img.cylinders, 2u);
    CHECK_EQ(img.heads, 2u);
    CHECK_EQ(img.form, RL_FLOPPY_FORM_5_25);
    CHECK_EQ(img.rpm, 360u);
    CHECK(img.write_protected);

    rl_floppy_track *t = rl_floppy_image_track(&img, 0, 0);
    CHECK_EQ(t->kind, RL_FLOPPY_TRACK_SECTORS);
    CHECK_EQ(t->sec.encoding, RL_FLOPPY_MFM);
    CHECK_EQ(t->sec.cell, 1200u);
    CHECK_EQ(t->sec.gap4a, 80u);
    CHECK_EQ(t->sec.gap1, 50u);
    CHECK_EQ(t->sec.gap2, 22u);
    CHECK_EQ(t->sec.gap3, 84u);
    CHECK_EQ(t->sec.filler, 0x4Eu);
    CHECK_EQ(t->sec.count, 3u);
    CHECK(t->sec.raw == NULL);
    const rl_floppy_sector *s = t->sec.sectors;
    CHECK_EQ(s[0].c, 0u);
    CHECK_EQ(s[0].h, 0u);
    CHECK_EQ(s[0].r, 1u);
    CHECK_EQ(s[0].n, 1u);
    CHECK_EQ(s[0].flags, 0u);
    CHECK_EQ(s[0].copies, 1u);
    CHECK_EQ(s[0].read_time, 0u);
    CHECK_EQ(s[0].position, -1);
    CHECK_EQ(s[0].length, 256u);
    CHECK(pattern_is(s[0].data, 0, 0, 0, 256));
    CHECK(s[0].fuzzy == NULL);
    CHECK_EQ(s[0].st1, 0u);
    CHECK_EQ(s[0].st2, 0u);
    CHECK_EQ(s[1].r, 2u);
    CHECK_EQ(s[1].n, 0u);
    CHECK_EQ(s[1].flags, RL_FLOPPY_DATA_CRC | RL_FLOPPY_DELETED);
    CHECK_EQ(s[1].copies, 3u);
    CHECK_EQ(s[1].read_time, 16400u);
    CHECK_EQ(s[1].position, 1234);
    CHECK_EQ(s[1].length, 128u);
    for (unsigned c = 0; c < 3; c++)
        CHECK(pattern_is(s[1].data + c * 128, 0, 1, c, 128));
    CHECK(s[1].fuzzy != NULL);
    for (unsigned i = 0; i < 128; i++)
        CHECK_EQ(s[1].fuzzy[i], (uint8_t)(i * 13));
    CHECK_EQ(s[1].st1, 0x20u);
    CHECK_EQ(s[1].st2, 0x20u);
    CHECK_EQ(s[2].c, 40u);
    CHECK_EQ(s[2].h, 1u);
    CHECK_EQ(s[2].r, 0xF0u);
    CHECK_EQ(s[2].n, 6u);
    CHECK_EQ(s[2].flags, RL_FLOPPY_NO_DAM);
    CHECK_EQ(s[2].copies, 1u);
    CHECK_EQ(s[2].length, 0u);

    t = rl_floppy_image_track(&img, 0, 1);
    CHECK_EQ(t->kind, RL_FLOPPY_TRACK_SECTORS);
    CHECK_EQ(t->sec.encoding, RL_FLOPPY_FM);
    CHECK_EQ(t->sec.cell, 4000u);
    CHECK_EQ(t->sec.gap4a, 40u);
    CHECK_EQ(t->sec.gap1, 26u);
    CHECK_EQ(t->sec.gap2, 11u);
    CHECK_EQ(t->sec.gap3, 27u);
    CHECK_EQ(t->sec.filler, 0xFFu);
    CHECK_EQ(t->sec.count, 1u);
    CHECK(t->sec.raw != NULL);
    CHECK_EQ(t->sec.raw_len, 300u);
    CHECK_EQ(t->sec.raw_sync, 7u);
    for (unsigned i = 0; i < 300; i++)
        CHECK_EQ(t->sec.raw[i], (uint8_t)(i * 5 + 3));
    s = t->sec.sectors;
    CHECK_EQ(s[0].h, 1u);
    CHECK_EQ(s[0].flags, RL_FLOPPY_ID_CRC);
    CHECK_EQ(s[0].length, 125u);
    CHECK(pattern_is(s[0].data, 1, 0, 0, 125));

    t = rl_floppy_image_track(&img, 1, 0);
    CHECK_EQ(t->kind, RL_FLOPPY_TRACK_CELLS);
    CHECK_EQ(t->count, 5u);
    CHECK_EQ(t->write_splice, 4242u);
    CHECK_EQ(t->cells[0], 100u);
    CHECK_EQ(t->cells[1], 2100u);
    CHECK_EQ(t->cells[2], RL_FLOPPY_MG_N | 5000u);
    CHECK_EQ(t->cells[3], RL_FLOPPY_MG_E | 9000u);
    CHECK_EQ(t->cells[4], 199999999u);

    CHECK_EQ(rl_floppy_image_track(&img, 1, 1)->kind, RL_FLOPPY_TRACK_NONE);
    rl_floppy_image_free(&img);
}

TEST(rust_fixture_saves_back_byte_for_byte)
{
    rl_floppy_image img;
    CHECK(rl_floppy_image_load(&img, rust_fixture, sizeof rust_fixture));
    size_t n = rl_floppy_image_size(&img);
    CHECK_EQ(n, sizeof rust_fixture);
    uint8_t *out = malloc(n);
    CHECK(out != NULL);
    CHECK_EQ(rl_floppy_image_save(&img, out, n), n);
    bool same = memcmp(out, rust_fixture, n) == 0;
    free(out);
    rl_floppy_image_free(&img);
    CHECK(same);
}
