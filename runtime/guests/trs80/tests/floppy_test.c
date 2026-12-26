/**
 * @file floppy_test.c
 * @brief Floppy reads through the machine's own ports on a synthetic disk:
 * a Model III FD1793 MFM read sector polled through F0-F3 and through the
 * F4 wait, ending in INTRQ as an NMI read back on E4, and a Model I
 * FD1771 FM read through 37EC-37EF with INTRQ in the 37E0 latch.
 */
#include <stdlib.h>
#include <string.h>

#include "runner.h"
#include "trs80.h"

#define MS 1000000ull

static rl_floppy_image img;
static rl_floppy_sector secs[2][18];
static uint8_t data[2][18][256];

static void make_track(unsigned cyl, rl_floppy_encoding enc, unsigned count, uint8_t n)
{
    rl_floppy_track *t = &img.tracks[cyl];
    memset(t, 0, sizeof *t);
    t->kind = RL_FLOPPY_TRACK_SECTORS;
    t->sec.encoding = enc;
    t->sec.cell = enc == RL_FLOPPY_MFM ? 2000 : 4000;
    t->sec.gap4a = enc == RL_FLOPPY_MFM ? 80 : 40;
    t->sec.gap1 = enc == RL_FLOPPY_MFM ? 50 : 26;
    t->sec.gap2 = enc == RL_FLOPPY_MFM ? 22 : 11;
    t->sec.gap3 = enc == RL_FLOPPY_MFM ? 24 : 12;
    t->sec.filler = enc == RL_FLOPPY_MFM ? 0x4E : 0xFF;
    t->sec.count = (uint16_t)count;
    t->sec.sectors = secs[cyl];
    for (unsigned i = 0; i < count; i++) {
        rl_floppy_sector *s = &secs[cyl][i];
        memset(s, 0, sizeof *s);
        s->c = (uint8_t)cyl;
        s->r = (uint8_t)i;
        s->n = n;
        s->copies = 1;
        s->position = -1;
        s->length = 128u << n;
        s->data = data[cyl][i];
        for (unsigned b = 0; b < s->length; b++)
            data[cyl][i][b] = (uint8_t)(cyl * 71 + i * 29 + b * 3 + 1);
    }
}

static void make_disk(rl_floppy_encoding enc, unsigned count, uint8_t n)
{
    memset(&img, 0, sizeof img);
    img.cylinders = 2;
    img.heads = 1;
    img.form = RL_FLOPPY_FORM_5_25;
    img.rpm = 300;
    img.tracks = calloc(2, sizeof *img.tracks);
    make_track(0, enc, count, n);
    make_track(1, enc, count, n);
}

TEST(model3_fd1793_read_sector_through_ports_and_nmi)
{
    make_disk(RL_FLOPPY_MFM, 18, 1);
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL3, NULL, 0, NULL, 0, 0xC000));
    rl_trs80_insert_disk(&m, 0, &img, 0);
    rl_trs80_out(&m, 0xE4, RL_TRS80_NMI_FDC, 10);
    rl_trs80_out(&m, 0xF4, 0x81, 20);
    uint64_t t = rl_trs80_cycle_at(&m, 400 * MS);
    rl_trs80_out(&m, 0xF4, 0x81, t);
    rl_trs80_out(&m, 0xF0, 0x00, t);
    uint64_t limit = t + rl_trs80_cycle_at(&m, 500 * MS);
    while (t < limit && !(rl_trs80_pending(&m, t) & RL_TRS80_PEND_NMI))
        t = rl_trs80_next_event(&m, t);
    CHECK_EQ(rl_trs80_in(&m, 0xE4, t), 0x7F);
    CHECK_EQ(rl_trs80_in(&m, 0xF1, t), 0);
    rl_trs80_out(&m, 0xF4, 0x81, t);
    rl_trs80_out(&m, 0xF2, 5, t);
    t += 100;
    CHECK_EQ(rl_trs80_in(&m, 0xF2, t), 5);
    rl_trs80_out(&m, 0xF0, 0x80, t);
    CHECK_EQ(rl_trs80_in(&m, 0xF0, t + 100) & 0x01, 0x01);
    static uint8_t buf[300];
    unsigned got = 0;
    uint64_t end = t + rl_trs80_cycle_at(&m, 1000 * MS);
    while (t < end && got < 256) {
        t = rl_trs80_next_event(&m, t);
        if (rl_trs80_in(&m, 0xF0, t) & 0x02)
            buf[got++] = rl_trs80_in(&m, 0xF3, t);
    }
    CHECK_EQ(got, 256u);
    CHECK(memcmp(buf, data[0][5], 256) == 0);
    while (t < end && !(rl_trs80_pending(&m, t) & RL_TRS80_PEND_NMI))
        t = rl_trs80_next_event(&m, t);
    CHECK_EQ(rl_trs80_pending(&m, t), RL_TRS80_PEND_NMI);
    CHECK_EQ(rl_trs80_in(&m, 0xF0, t) & 0x1D, 0);
    CHECK_EQ(rl_trs80_in(&m, 0xE4, t), 0x7F);
    CHECK_EQ(rl_trs80_pending(&m, t), 0);
    CHECK_EQ(rl_trs80_in(&m, 0xE4, t + 1), 0xFF);

    rl_trs80_out(&m, 0xF2, 6, t);
    t += 100;
    rl_trs80_out(&m, 0xF0, 0x80, t);
    rl_trs80_take_stall(&m);
    got = 0;
    uint64_t stalled = 0;
    end = t + rl_trs80_cycle_at(&m, 1000 * MS);
    while (t < end && !(rl_trs80_in(&m, 0xF0, t) & 0x02))
        t = rl_trs80_next_event(&m, t);
    while (t < end && got < 256) {
        rl_trs80_out(&m, 0xF4, 0xC1, t);
        buf[got++] = rl_trs80_in(&m, 0xF3, t);
        uint64_t s = rl_trs80_take_stall(&m);
        stalled += s;
        t += s + 12;
    }
    CHECK_EQ(got, 256u);
    CHECK(memcmp(buf, data[0][6], 256) == 0);
    CHECK(stalled > 1000u);

    while (t < end && (rl_trs80_in(&m, 0xF0, t) & 0x01))
        t = rl_trs80_next_event(&m, t);
    rl_trs80_out(&m, 0xF2, 6, t);
    rl_trs80_out(&m, 0xF0, 0x80, t + 100);
    uint64_t set = t + 200;
    rl_trs80_out(&m, 0xF4, 0xC1, set);
    t = rl_trs80_cycle_at(&m, rl_trs80_ns(&m, set) + 500000);
    rl_trs80_in(&m, 0xF3, t);
    uint64_t waited = rl_trs80_take_stall(&m);
    uint64_t held = rl_trs80_ns(&m, t + waited) - rl_trs80_ns(&m, set);
    CHECK(held >= 1024000u && held < 1024500u);
    rl_trs80_free(&m);
    rl_floppy_image_free(&img);
}

TEST(model1_fd1771_fm_read_through_memory_map)
{
    make_disk(RL_FLOPPY_FM, 10, 1);
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL1, NULL, 0, NULL, 0, 0x4000));
    rl_trs80_insert_disk(&m, 0, &img, 0);
    rl_trs80_write(&m, 0x37E1, 0x01, 10);
    uint64_t t = rl_trs80_cycle_at(&m, 400 * MS);
    rl_trs80_write(&m, 0x37E1, 0x01, t);
    rl_trs80_read(&m, 0x37E0, t);
    rl_trs80_write(&m, 0x37EC, 0x00, t);
    uint64_t end = t + rl_trs80_cycle_at(&m, 500 * MS);
    while (t < end && !(rl_trs80_peek(&m, 0x37E0) & RL_TRS80_M1_IRQ_FDC))
        t = rl_trs80_next_event(&m, t);
    CHECK_EQ(rl_trs80_read(&m, 0x37E0, t) & RL_TRS80_M1_IRQ_FDC, RL_TRS80_M1_IRQ_FDC);
    CHECK_EQ(rl_trs80_read(&m, 0x37ED, t), 0);
    rl_trs80_write(&m, 0x37E1, 0x01, t);
    rl_trs80_write(&m, 0x37EE, 3, t);
    t += 100;
    CHECK_EQ(rl_trs80_read(&m, 0x37EE, t), 3);
    rl_trs80_write(&m, 0x37EC, 0x88, t);
    static uint8_t buf[300];
    unsigned got = 0;
    end = t + rl_trs80_cycle_at(&m, 1000 * MS);
    while (t < end && got < 256) {
        t = rl_trs80_next_event(&m, t);
        if (rl_trs80_read(&m, 0x37EC, t) & 0x02)
            buf[got++] = rl_trs80_read(&m, 0x37EF, t);
    }
    CHECK_EQ(got, 256u);
    CHECK(memcmp(buf, data[0][3], 256) == 0);
    while (t < end && !(rl_trs80_peek(&m, 0x37E0) & RL_TRS80_M1_IRQ_FDC))
        t = rl_trs80_next_event(&m, t);
    CHECK_EQ(rl_trs80_pending(&m, t) & RL_TRS80_PEND_INT, RL_TRS80_PEND_INT);
    CHECK_EQ(rl_trs80_read(&m, 0x37EC, t) & 0x1D, 0);
    rl_trs80_free(&m);
    rl_floppy_image_free(&img);
}
