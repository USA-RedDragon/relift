/**
 * @file floppy_test.c
 * @brief VL1772 sector reads through the SAM's own ports on a synthetic
 * MGT-layout disk (10 sectors of 512 bytes per track, MFM, sectors 1-10):
 * drive 1 side 2 through ports 228-231 and drive 2 side 1 through ports
 * 240-243.
 */
#include <stdlib.h>
#include <string.h>

#include "runner.h"
#include "sam.h"

static rl_floppy_image img[2];
static rl_floppy_sector secs[2][4][10];
static uint8_t data[2][4][10][512];

static void make_disk(unsigned d)
{
    rl_floppy_image *im = &img[d];
    memset(im, 0, sizeof *im);
    im->cylinders = 2;
    im->heads = 2;
    im->form = RL_FLOPPY_FORM_3_5;
    im->rpm = 300;
    im->tracks = calloc(4, sizeof *im->tracks);
    for (unsigned t = 0; t < 4; t++) {
        rl_floppy_track *tr = &im->tracks[t];
        tr->kind = RL_FLOPPY_TRACK_SECTORS;
        tr->sec.encoding = RL_FLOPPY_MFM;
        tr->sec.cell = 2000;
        tr->sec.gap4a = 80;
        tr->sec.gap1 = 50;
        tr->sec.gap2 = 22;
        tr->sec.gap3 = 24;
        tr->sec.filler = 0x4E;
        tr->sec.count = 10;
        tr->sec.sectors = secs[d][t];
        for (unsigned i = 0; i < 10; i++) {
            rl_floppy_sector *s = &secs[d][t][i];
            memset(s, 0, sizeof *s);
            s->c = (uint8_t)(t / 2);
            s->h = (uint8_t)(t % 2);
            s->r = (uint8_t)(i + 1);
            s->n = 2;
            s->copies = 1;
            s->position = -1;
            s->length = 512;
            s->data = data[d][t][i];
            for (unsigned b = 0; b < 512; b++)
                data[d][t][i][b] = (uint8_t)(d * 101 + t * 53 + i * 17 + b * 5 + 3);
        }
    }
}

static uint64_t wait_idle(rl_sam *m, uint16_t base, uint64_t t, uint64_t limit)
{
    while (t < limit && (rl_sam_in(m, base, t) & 0x01))
        t = rl_sam_next_event(m, t);
    return t;
}

static unsigned read_sector(rl_sam *m, uint16_t base, uint8_t sector, uint8_t *out, uint64_t *now)
{
    uint64_t t = *now;
    rl_sam_out(m, (uint16_t)(base + 2), sector, t);
    t += 50;
    if (rl_sam_in(m, (uint16_t)(base + 2), t) != sector)
        return 0;
    rl_sam_out(m, base, 0x80, t);
    unsigned got = 0;
    uint64_t end = t + 3u * RL_SAM_CPU_HZ;
    while (t < end && got < 520) {
        t = rl_sam_next_event(m, t);
        uint8_t st = rl_sam_in(m, base, t);
        if (st & 0x02)
            out[got++] = rl_sam_in(m, (uint16_t)(base + 3), t);
        else if (!(st & 0x01))
            break;
    }
    *now = wait_idle(m, base, t, end);
    return got;
}

TEST(vl1772_read_sector_drive1_side2)
{
    make_disk(0);
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    rl_sam_insert_disk(&m, 0, &img[0], 0);
    uint64_t t = 100;
    rl_sam_out(&m, 0x00E0, 0x00, t);
    t = wait_idle(&m, 0x00E0, t + 100, t + 5u * RL_SAM_CPU_HZ);
    CHECK_EQ(rl_sam_in(&m, 0x00E0, t) & 0x04, 0x04);
    CHECK_EQ(rl_sam_in(&m, 0x00E1, t), 0);
    static uint8_t buf[600];
    unsigned got = read_sector(&m, 0x00E4, 7, buf, &t);
    CHECK_EQ(got, 512u);
    CHECK(memcmp(buf, data[0][1][6], 512) == 0);
    CHECK_EQ(rl_sam_in(&m, 0x00E4, t) & 0x1D, 0);
    got = read_sector(&m, 0x00E0, 3, buf, &t);
    CHECK_EQ(got, 512u);
    CHECK(memcmp(buf, data[0][0][2], 512) == 0);
    rl_sam_out(&m, 0x00E3, 1, t);
    rl_sam_out(&m, 0x00E0, 0x10, t + 10);
    t = wait_idle(&m, 0x00E0, t + 100, t + 5u * RL_SAM_CPU_HZ);
    CHECK_EQ(rl_sam_in(&m, 0x00E1, t), 1);
    got = read_sector(&m, 0x00E4, 10, buf, &t);
    CHECK_EQ(got, 512u);
    CHECK(memcmp(buf, data[0][3][9], 512) == 0);
    rl_sam_free(&m);
    free(img[0].tracks);
}

TEST(vl1772_drive2_ports_are_separate)
{
    make_disk(0);
    make_disk(1);
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    rl_sam_insert_disk(&m, 1, &img[1], 0);
    uint64_t t = 100;
    rl_sam_out(&m, 0x00E2, 0x33, t);
    rl_sam_out(&m, 0x00F2, 0x44, t);
    t += 100;
    CHECK_EQ(rl_sam_in(&m, 0x00E2, t), 0x33);
    CHECK_EQ(rl_sam_in(&m, 0x00F2, t), 0x44);
    static uint8_t buf[600];
    unsigned got = read_sector(&m, 0x00F0, 2, buf, &t);
    CHECK_EQ(got, 512u);
    CHECK(memcmp(buf, data[1][0][1], 512) == 0);
    CHECK_EQ(rl_sam_in(&m, 0x00E0, t) & 0x01, 0);
    rl_sam_free(&m);
    free(img[0].tracks);
    free(img[1].tracks);
}
