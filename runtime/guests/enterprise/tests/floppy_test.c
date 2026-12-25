/**
 * @file floppy_test.c
 * @brief EXDOS: WD1770 sector reads through ports 10-13 with the drive,
 * side and density latch on port 18 and its INTRQ, DRQ and disk change
 * status, on a synthetic 720K-layout disk (MFM, 9 sectors of 512 bytes per
 * track, sectors 1-9).
 */
#include <stdlib.h>
#include <string.h>

#include "ep.h"
#include "runner.h"

#define CYLS 2u
#define HEADS 2u
#define SECS 9u

static rl_floppy_image img;
static rl_floppy_sector secs[CYLS * HEADS][SECS];
static uint8_t data[CYLS * HEADS][SECS][512];

static void make_disk(void)
{
    memset(&img, 0, sizeof img);
    img.cylinders = CYLS;
    img.heads = HEADS;
    img.form = RL_FLOPPY_FORM_3_5;
    img.rpm = 300;
    img.tracks = calloc(CYLS * HEADS, sizeof *img.tracks);
    for (unsigned t = 0; t < CYLS * HEADS; t++) {
        rl_floppy_track *tr = &img.tracks[t];
        tr->kind = RL_FLOPPY_TRACK_SECTORS;
        tr->sec.encoding = RL_FLOPPY_MFM;
        tr->sec.cell = 2000;
        tr->sec.gap4a = 80;
        tr->sec.gap1 = 50;
        tr->sec.gap2 = 22;
        tr->sec.gap3 = 84;
        tr->sec.filler = 0x4E;
        tr->sec.count = SECS;
        tr->sec.sectors = secs[t];
        for (unsigned i = 0; i < SECS; i++) {
            rl_floppy_sector *s = &secs[t][i];
            memset(s, 0, sizeof *s);
            s->c = (uint8_t)(t / HEADS);
            s->h = (uint8_t)(t % HEADS);
            s->r = (uint8_t)(i + 1);
            s->n = 2;
            s->copies = 1;
            s->position = -1;
            s->length = 512;
            s->data = data[t][i];
            for (unsigned b = 0; b < 512; b++)
                data[t][i][b] = (uint8_t)(t * 71 + i * 29 + b * 3 + 1);
        }
    }
}

static uint64_t wait_idle(rl_ep *m, uint64_t t, uint64_t limit)
{
    while (t < limit && (rl_ep_in(m, 0x0010, t) & 0x01))
        t = rl_ep_next_event(m, t);
    return t;
}

static unsigned read_sector(rl_ep *m, uint8_t sector, uint8_t *out, uint64_t *now, bool *saw_intrq)
{
    uint64_t t = *now;
    rl_ep_out(m, 0x0012, sector, t);
    t += 50;
    if (rl_ep_in(m, 0x0012, t) != sector)
        return 0;
    rl_ep_out(m, 0x0010, 0x80, t);
    unsigned got = 0;
    uint64_t end = t + 3u * RL_EP_CPU_HZ;
    while (t < end && got < 520) {
        t = rl_ep_next_event(m, t);
        uint8_t st = rl_ep_in(m, 0x0018, t);
        if (st & 0x80)
            out[got++] = rl_ep_in(m, 0x0013, t);
        else if (st & 0x02)
            break;
    }
    *saw_intrq = (rl_ep_in(m, 0x0018, t) & 0x02) != 0;
    *now = wait_idle(m, t, end);
    return got;
}

TEST(exdos_read_sectors_side_and_track)
{
    make_disk();
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_128, NULL, 0, 0));
    rl_ep_insert_disk(&m, 0, &img, 0);
    uint64_t t = 100;
    CHECK_EQ(rl_ep_in(&m, 0x0018, t) & 0x40, 0x40);
    rl_ep_out(&m, 0x0018, 0x01, t);
    CHECK_EQ(rl_ep_in(&m, 0x0018, t) & 0x40, 0x00);
    rl_ep_out(&m, 0x0018, 0x41, t);
    CHECK_EQ(rl_ep_in(&m, 0x0018, t) & 0x40, 0x40);
    rl_ep_out(&m, 0x0010, 0x00, t);
    t = wait_idle(&m, t + 100, t + 5u * RL_EP_CPU_HZ);
    CHECK_EQ(rl_ep_in(&m, 0x0010, t) & 0x04, 0x04);
    CHECK_EQ(rl_ep_in(&m, 0x0011, t), 0);
    static uint8_t buf[600];
    bool intrq = false;
    unsigned got = read_sector(&m, 4, buf, &t, &intrq);
    CHECK_EQ(got, 512u);
    CHECK(intrq);
    CHECK(memcmp(buf, data[0][3], 512) == 0);
    CHECK_EQ(rl_ep_in(&m, 0x0010, t) & 0x1D, 0);
    rl_ep_out(&m, 0x0018, 0x11, t);
    got = read_sector(&m, 9, buf, &t, &intrq);
    CHECK_EQ(got, 512u);
    CHECK(memcmp(buf, data[1][8], 512) == 0);
    rl_ep_out(&m, 0x0013, 1, t);
    rl_ep_out(&m, 0x0010, 0x10, t + 10);
    t = wait_idle(&m, t + 100, t + 5u * RL_EP_CPU_HZ);
    CHECK_EQ(rl_ep_in(&m, 0x0011, t), 1);
    got = read_sector(&m, 1, buf, &t, &intrq);
    CHECK_EQ(got, 512u);
    CHECK(memcmp(buf, data[3][0], 512) == 0);
    rl_ep_out(&m, 0x0018, 0x01, t);
    got = read_sector(&m, 2, buf, &t, &intrq);
    CHECK_EQ(got, 512u);
    CHECK(memcmp(buf, data[2][1], 512) == 0);
    rl_ep_free(&m);
    free(img.tracks);
}

TEST(exdos_no_drive_and_registers)
{
    make_disk();
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_128, NULL, 0, 0));
    rl_ep_insert_disk(&m, 1, &img, 0);
    uint64_t t = 100;
    rl_ep_out(&m, 0x0012, 0x33, t);
    rl_ep_out(&m, 0x0011, 0x05, t);
    t += 100;
    CHECK_EQ(rl_ep_in(&m, 0x0012, t), 0x33);
    CHECK_EQ(rl_ep_in(&m, 0x0011, t), 0x05);
    CHECK_EQ(rl_ep_in(&m, 0x001C, t) & 0x40, 0x40);
    rl_ep_out(&m, 0x0018, 0x02, t);
    CHECK_EQ(rl_ep_in(&m, 0x0018, t) & 0x40, 0x00);
    CHECK_EQ(m.selected, 1);
    rl_ep_out(&m, 0x0018, 0x00, t);
    CHECK_EQ(m.selected, -1);
    static uint8_t buf[600];
    bool intrq = false;
    rl_ep_out(&m, 0x0018, 0x02, t);
    rl_ep_out(&m, 0x0011, 0x00, t);
    unsigned got = read_sector(&m, 5, buf, &t, &intrq);
    CHECK_EQ(got, 512u);
    CHECK(memcmp(buf, data[0][4], 512) == 0);
    rl_ep_free(&m);
    free(img.tracks);
}
