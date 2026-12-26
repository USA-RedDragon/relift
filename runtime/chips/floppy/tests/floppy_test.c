/**
 * @file floppy_test.c
 * @brief The floppy disk and drive: RLFLOPPY round trips, sector tracks
 * rendered to flux and decoded back (FM, MFM, mixed, IDs off the physical
 * track, CRC and mark flags, weak copies and fuzzy bits, overflow, blank
 * tracks), spindle and index timing, stepping, sides, writes, dirty-track
 * and drive save states, all on synthetic disks.
 */
#include "floppy.h"
#include "runner.h"

#include <stdlib.h>
#include <string.h>

#define MS 1000000ull

static uint8_t data_a[9][512];
static uint8_t weak_copies[3 * 256];
static uint8_t fuzzy_mask[256];
static rl_floppy_sector secs[32];

static void fill(void)
{
    for (unsigned s = 0; s < 9; s++)
        for (unsigned i = 0; i < 512; i++)
            data_a[s][i] = (uint8_t)(s * 31 + i * 7);
    for (unsigned c = 0; c < 3; c++)
        for (unsigned i = 0; i < 256; i++)
            weak_copies[c * 256 + i] = (uint8_t)(c * 0x40 + i);
    memset(fuzzy_mask, 0, sizeof fuzzy_mask);
    fuzzy_mask[10] = 0xFF;
    fuzzy_mask[11] = 0x0F;
}

static rl_floppy_sector sec(uint8_t c, uint8_t h, uint8_t r, uint8_t n, const uint8_t *data, uint32_t len)
{
    rl_floppy_sector s;
    memset(&s, 0, sizeof s);
    s.c = c;
    s.h = h;
    s.r = r;
    s.n = n;
    s.copies = 1;
    s.position = -1;
    s.length = len;
    s.data = data;
    return s;
}

static void sector_track(rl_floppy_track *t, rl_floppy_encoding enc, uint32_t cell, rl_floppy_sector *list,
                         uint16_t count)
{
    memset(t, 0, sizeof *t);
    t->kind = RL_FLOPPY_TRACK_SECTORS;
    t->sec.encoding = enc;
    t->sec.cell = cell;
    t->sec.gap4a = enc == RL_FLOPPY_MFM ? 80 : 40;
    t->sec.gap1 = enc == RL_FLOPPY_MFM ? 50 : 26;
    t->sec.gap2 = enc == RL_FLOPPY_MFM ? 22 : 11;
    t->sec.gap3 = enc == RL_FLOPPY_MFM ? 84 : 27;
    t->sec.filler = enc == RL_FLOPPY_MFM ? 0x4E : 0xFF;
    t->sec.count = count;
    t->sec.sectors = list;
}

static void image(rl_floppy_image *img, unsigned cyl, unsigned heads)
{
    memset(img, 0, sizeof *img);
    img->cylinders = (uint16_t)cyl;
    img->heads = (uint8_t)heads;
    img->form = RL_FLOPPY_FORM_3_5;
    img->rpm = 300;
    img->tracks = calloc((size_t)cyl * heads, sizeof *img->tracks);
}

static unsigned st_disk(rl_floppy_image *img)
{
    fill();
    image(img, 2, 2);
    for (unsigned i = 0; i < 9; i++)
        secs[i] = sec(0, 0, (uint8_t)(i + 1), 2, data_a[i], 512);
    sector_track(rl_floppy_image_track(img, 0, 0), RL_FLOPPY_MFM, 2000, secs, 9);
    return 9;
}

static unsigned decode(rl_floppy_track *t, rl_floppy_encoding enc, uint32_t cell, rl_floppy_sector *out,
                       uint8_t *buf)
{
    return rl_floppy_track_sectors(t, enc, cell, out, 32, buf, 32 * 1024);
}

TEST(mfm_sector_track_renders_and_decodes_back)
{
    rl_floppy_image img;
    st_disk(&img);
    rl_floppy_sector out[32];
    static uint8_t buf[32 * 1024];
    unsigned n = decode(rl_floppy_image_track(&img, 0, 0), RL_FLOPPY_MFM, 2000, out, buf);
    CHECK_EQ(n, 9u);
    for (unsigned i = 0; i < n; i++) {
        CHECK_EQ(out[i].r, i + 1);
        CHECK_EQ(out[i].n, 2u);
        CHECK_EQ(out[i].flags, 0u);
        CHECK_EQ(out[i].length, 512u);
        CHECK(memcmp(out[i].data, data_a[i], 512) == 0);
    }
    rl_floppy_image_free(&img);
}

TEST(rendered_track_fits_one_revolution_in_order)
{
    rl_floppy_image img;
    st_disk(&img);
    uint32_t n;
    const uint32_t *c = rl_floppy_render(rl_floppy_image_track(&img, 0, 0), 0, 1, &n);
    CHECK(c != NULL);
    CHECK(n > 9 * 512 * 4);
    for (uint32_t i = 1; i < n; i++)
        CHECK((c[i] & RL_FLOPPY_POS_MASK) > (c[i - 1] & RL_FLOPPY_POS_MASK));
    CHECK((c[n - 1] & RL_FLOPPY_POS_MASK) < RL_FLOPPY_ROTATION);
    rl_floppy_image_free(&img);
}

TEST(fm_track_ids_off_the_physical_track_and_flags_survive)
{
    fill();
    rl_floppy_image img;
    image(&img, 1, 1);
    secs[0] = sec(17, 1, 5, 1, data_a[0], 256);
    secs[1] = sec(0, 0, 5, 1, data_a[1], 256);
    secs[1].flags = RL_FLOPPY_DATA_CRC;
    secs[2] = sec(0, 0, 6, 1, data_a[2], 256);
    secs[2].flags = RL_FLOPPY_DELETED;
    secs[3] = sec(0, 0, 7, 1, data_a[3], 256);
    secs[3].flags = RL_FLOPPY_ID_CRC;
    secs[4] = sec(0, 0, 8, 1, data_a[4], 256);
    secs[4].flags = RL_FLOPPY_NO_DAM;
    rl_floppy_track *t = rl_floppy_image_track(&img, 0, 0);
    sector_track(t, RL_FLOPPY_FM, 4000, secs, 5);
    rl_floppy_sector out[32];
    static uint8_t buf[32 * 1024];
    unsigned n = decode(t, RL_FLOPPY_FM, 4000, out, buf);
    CHECK_EQ(n, 5u);
    CHECK_EQ(out[0].c, 17u);
    CHECK_EQ(out[0].h, 1u);
    CHECK_EQ(out[0].flags, 0u);
    CHECK(memcmp(out[0].data, data_a[0], 256) == 0);
    CHECK_EQ(out[1].r, 5u);
    CHECK_EQ(out[1].flags, RL_FLOPPY_DATA_CRC);
    CHECK_EQ(out[2].flags, RL_FLOPPY_DELETED);
    CHECK_EQ(out[3].flags & RL_FLOPPY_ID_CRC, RL_FLOPPY_ID_CRC);
    CHECK_EQ(out[4].flags, RL_FLOPPY_NO_DAM);
    rl_floppy_image_free(&img);
}

TEST(stored_length_shorter_than_n_ends_the_field_early)
{
    fill();
    rl_floppy_image img;
    image(&img, 1, 1);
    secs[0] = sec(0, 0, 1, 2, data_a[0], 100);
    rl_floppy_track *t = rl_floppy_image_track(&img, 0, 0);
    sector_track(t, RL_FLOPPY_MFM, 2000, secs, 1);
    rl_floppy_sector out[32];
    static uint8_t buf[32 * 1024];
    CHECK_EQ(decode(t, RL_FLOPPY_MFM, 2000, out, buf), 1u);
    CHECK_EQ(out[0].length, 512u);
    CHECK_EQ(out[0].flags, RL_FLOPPY_DATA_CRC);
    CHECK(memcmp(out[0].data, data_a[0], 100) == 0);
    rl_floppy_image_free(&img);
}

TEST(weak_copies_rotate_one_per_revolution)
{
    fill();
    rl_floppy_image img;
    image(&img, 1, 1);
    secs[0] = sec(0, 0, 1, 1, weak_copies, 256);
    secs[0].copies = 3;
    rl_floppy_track *t = rl_floppy_image_track(&img, 0, 0);
    sector_track(t, RL_FLOPPY_MFM, 2000, secs, 1);
    rl_floppy_sector out[32];
    static uint8_t buf[32 * 1024];
    for (unsigned rev = 0; rev < 6; rev++) {
        uint32_t n;
        CHECK(rl_floppy_render(t, rev, 7, &n) != NULL);
        CHECK_EQ(decode(t, RL_FLOPPY_MFM, 2000, out, buf), 1u);
        CHECK(memcmp(out[0].data, weak_copies + (rev % 3) * 256, 256) == 0);
    }
    rl_floppy_image_free(&img);
}

TEST(fuzzy_bits_change_between_revolutions_and_nothing_else_does)
{
    fill();
    rl_floppy_image img;
    image(&img, 1, 1);
    secs[0] = sec(0, 0, 1, 1, weak_copies, 256);
    secs[0].fuzzy = fuzzy_mask;
    rl_floppy_track *t = rl_floppy_image_track(&img, 0, 0);
    sector_track(t, RL_FLOPPY_MFM, 2000, secs, 1);
    rl_floppy_sector out[32];
    static uint8_t buf[32 * 1024];
    bool changed = false;
    uint8_t first10 = 0;
    for (unsigned rev = 0; rev < 8; rev++) {
        uint32_t n;
        rl_floppy_render(t, rev, 99, &n);
        CHECK_EQ(decode(t, RL_FLOPPY_MFM, 2000, out, buf), 1u);
        for (unsigned i = 0; i < 256; i++)
            if (i != 10 && i != 11)
                CHECK_EQ(out[0].data[i], weak_copies[i]);
        CHECK_EQ(out[0].data[11] & 0xF0, weak_copies[11] & 0xF0);
        if (rev == 0)
            first10 = out[0].data[10];
        else if (out[0].data[10] != first10)
            changed = true;
    }
    CHECK(changed);
    rl_floppy_image_free(&img);
}

TEST(overflowing_track_shrinks_cells_and_keeps_every_sector)
{
    fill();
    rl_floppy_image img;
    image(&img, 1, 1);
    for (unsigned i = 0; i < 11; i++)
        secs[i] = sec(0, 0, (uint8_t)(i + 1), 2, data_a[i % 9], 512);
    rl_floppy_track *t = rl_floppy_image_track(&img, 0, 0);
    sector_track(t, RL_FLOPPY_MFM, 2000, secs, 11);
    uint32_t n;
    const uint32_t *c = rl_floppy_render(t, 0, 1, &n);
    CHECK(c != NULL);
    CHECK((c[n - 1] & RL_FLOPPY_POS_MASK) < RL_FLOPPY_ROTATION);
    rl_floppy_sector out[32];
    static uint8_t buf[32 * 1024];
    uint32_t cell = (uint32_t)(2000ull * RL_FLOPPY_ROTATION / (RL_FLOPPY_ROTATION + 0));
    unsigned got = 0;
    for (uint32_t try_cell = 1700; try_cell <= cell && got != 11; try_cell += 10)
        got = decode(t, RL_FLOPPY_MFM, try_cell, out, buf);
    CHECK_EQ(got, 11u);
    rl_floppy_image_free(&img);
}

TEST(blank_formatted_track_has_flux_but_no_id_while_unformatted_has_none)
{
    rl_floppy_image img;
    image(&img, 2, 1);
    rl_floppy_track *blank = rl_floppy_image_track(&img, 0, 0);
    sector_track(blank, RL_FLOPPY_MFM, 2000, secs, 0);
    uint32_t n;
    CHECK(rl_floppy_render(blank, 0, 1, &n) != NULL);
    CHECK(n > 1000);
    rl_floppy_sector out[32];
    static uint8_t buf[1024];
    CHECK_EQ(decode(blank, RL_FLOPPY_MFM, 2000, out, buf), 0u);
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_35_dd, 1);
    rl_floppy_drive_insert(&d, 0, &img);
    rl_floppy_mon_w(&d, 0, true);
    CHECK(rl_floppy_next_transition(&d, 1000) != UINT64_MAX);
    rl_floppy_dir_w(&d, 0, true);
    rl_floppy_stp_w(&d, 0, true);
    rl_floppy_stp_w(&d, 1000, false);
    CHECK_EQ(rl_floppy_cylinder(&d), 1u);
    CHECK_EQ(rl_floppy_next_transition(&d, 2000), UINT64_MAX);
    rl_floppy_drive_free(&d);
    rl_floppy_image_free(&img);
}

TEST(file_round_trip_keeps_sectors_flags_and_st_bytes)
{
    rl_floppy_image img;
    st_disk(&img);
    secs[3].flags = RL_FLOPPY_DELETED;
    secs[3].st1 = 0x20;
    secs[3].st2 = 0x40;
    secs[4].copies = 1;
    secs[5].read_time = 16000;
    secs[6].position = 3000;
    img.write_protected = true;
    size_t len = rl_floppy_image_size(&img);
    uint8_t *bytes = malloc(len);
    CHECK_EQ(rl_floppy_image_save(&img, bytes, len), len);
    CHECK_EQ(rl_floppy_image_save(&img, bytes, len - 1), (size_t)0);
    rl_floppy_image back;
    CHECK(rl_floppy_image_load(&back, bytes, len));
    CHECK_EQ(back.cylinders, 2u);
    CHECK_EQ(back.heads, 2u);
    CHECK_EQ(back.rpm, 300u);
    CHECK(back.write_protected);
    rl_floppy_track *t = rl_floppy_image_track(&back, 0, 0);
    CHECK_EQ(t->kind, RL_FLOPPY_TRACK_SECTORS);
    CHECK_EQ(t->sec.count, 9u);
    CHECK_EQ(t->sec.cell, 2000u);
    CHECK_EQ(t->sec.sectors[3].st1, 0x20u);
    CHECK_EQ(t->sec.sectors[3].st2, 0x40u);
    CHECK_EQ(t->sec.sectors[3].flags, RL_FLOPPY_DELETED);
    CHECK_EQ(t->sec.sectors[5].read_time, 16000u);
    CHECK_EQ(t->sec.sectors[6].position, 3000);
    CHECK(memcmp(t->sec.sectors[8].data, data_a[8], 512) == 0);
    CHECK_EQ(rl_floppy_image_track(&back, 1, 1)->kind, RL_FLOPPY_TRACK_NONE);
    size_t len2 = rl_floppy_image_size(&back);
    uint8_t *bytes2 = malloc(len2);
    CHECK_EQ(rl_floppy_image_save(&back, bytes2, len2), len);
    CHECK(memcmp(bytes, bytes2, len) == 0);
    free(bytes);
    free(bytes2);
    rl_floppy_image_free(&back);
    rl_floppy_image_free(&img);
}

TEST(load_rejects_bad_files)
{
    rl_floppy_image img;
    st_disk(&img);
    size_t len = rl_floppy_image_size(&img);
    uint8_t *bytes = malloc(len);
    rl_floppy_image_save(&img, bytes, len);
    rl_floppy_image back;
    CHECK(!rl_floppy_image_load(&back, bytes, 20));
    CHECK(!rl_floppy_image_load(&back, bytes, len - 10));
    bytes[0] = 'X';
    CHECK(!rl_floppy_image_load(&back, bytes, len));
    bytes[0] = 'R';
    bytes[8] = 2;
    CHECK(!rl_floppy_image_load(&back, bytes, len));
    bytes[8] = 1;
    bytes[12] = 0;
    CHECK(!rl_floppy_image_load(&back, bytes, len));
    free(bytes);
    rl_floppy_image_free(&img);
}

TEST(index_every_revolution_and_ready_after_spin_up)
{
    rl_floppy_image img;
    st_disk(&img);
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_35_dd, 1);
    CHECK(rl_floppy_wpt_r(&d, 0));
    rl_floppy_drive_insert(&d, 0, &img);
    CHECK(!rl_floppy_wpt_r(&d, 0));
    CHECK_EQ(rl_floppy_next_index(&d, 0), UINT64_MAX);
    rl_floppy_mon_w(&d, 10 * MS, true);
    CHECK_EQ(rl_floppy_next_index(&d, 10 * MS), 10 * MS);
    CHECK_EQ(rl_floppy_next_index(&d, 10 * MS + 1), 210 * MS);
    CHECK(rl_floppy_idx_r(&d, 11 * MS));
    CHECK(!rl_floppy_idx_r(&d, 20 * MS));
    CHECK(!rl_floppy_ready_r(&d, 209 * MS));
    CHECK(rl_floppy_ready_r(&d, 211 * MS));
    CHECK(!rl_floppy_ready_r(&d, 5 * MS));
    rl_floppy_mon_w(&d, 500 * MS, false);
    CHECK(!rl_floppy_ready_r(&d, 501 * MS));
    CHECK_EQ(rl_floppy_next_transition(&d, 501 * MS), UINT64_MAX);
    rl_floppy_drive_eject(&d, 600 * MS);
    CHECK(rl_floppy_wpt_r(&d, 600 * MS));
    rl_floppy_drive_free(&d);
    rl_floppy_image_free(&img);
}

TEST(transitions_are_pure_queries_spaced_by_mfm_cells)
{
    rl_floppy_image img;
    st_disk(&img);
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_35_dd, 1);
    rl_floppy_drive_insert(&d, 0, &img);
    rl_floppy_mon_w(&d, 0, true);
    uint64_t t = 50 * MS;
    uint64_t a = rl_floppy_next_transition(&d, t);
    uint64_t later = rl_floppy_next_transition(&d, 150 * MS);
    CHECK_EQ(rl_floppy_next_transition(&d, t), a);
    CHECK(later > 150 * MS);
    for (int i = 0; i < 1000; i++) {
        uint64_t b = rl_floppy_next_transition(&d, a);
        uint64_t gap = b - a;
        CHECK(gap >= 3990 && gap <= 8010);
        a = b;
    }
    rl_floppy_drive_free(&d);
    rl_floppy_image_free(&img);
}

TEST(step_on_falling_edge_clamped_and_one_sided_stays_on_side_zero)
{
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_3_ss40, 1);
    CHECK(rl_floppy_trk00_r(&d, 0));
    rl_floppy_dir_w(&d, 0, false);
    rl_floppy_stp_w(&d, 1, true);
    rl_floppy_stp_w(&d, 2, false);
    CHECK_EQ(rl_floppy_cylinder(&d), 0u);
    rl_floppy_dir_w(&d, 3, true);
    for (unsigned i = 0; i < 50; i++) {
        rl_floppy_stp_w(&d, 10 + 2 * i, true);
        CHECK_EQ(rl_floppy_cylinder(&d), i < 41 ? i : 41u);
        rl_floppy_stp_w(&d, 11 + 2 * i, false);
    }
    CHECK_EQ(rl_floppy_cylinder(&d), 41u);
    CHECK(!rl_floppy_trk00_r(&d, 200));
    rl_floppy_ss_w(&d, 300, 1);
    CHECK_EQ(d.side, 0u);
    rl_floppy_drive_free(&d);
}

TEST(rpm_switch_keeps_phase_and_changes_revolution_time)
{
    rl_floppy_image img;
    st_disk(&img);
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_35_hd_3mode, 1);
    rl_floppy_drive_insert(&d, 0, &img);
    rl_floppy_mon_w(&d, 0, true);
    rl_floppy_rpm_w(&d, 100 * MS, 360);
    CHECK_EQ(d.rpm, 360u);
    uint64_t next = rl_floppy_next_index(&d, 100 * MS + 1);
    CHECK(next >= 100 * MS + 83 * MS && next <= 100 * MS + 84 * MS);
    CHECK_EQ(rl_floppy_next_index(&d, next + 1) - next, 60000000000ull / 360);
    rl_floppy_rpm_w(&d, next + 1, 330);
    CHECK_EQ(d.rpm, 360u);
    rl_floppy_drive_free(&d);
    rl_floppy_image_free(&img);
}

static unsigned write_bytes(rl_floppy_drive *d, uint64_t at, const uint8_t *bytes, unsigned n, uint32_t cell_ns)
{
    bool prev = false;
    uint64_t t = at;
    for (unsigned k = 0; k < n; k++)
        for (int i = 7; i >= 0; i--) {
            bool bit = (bytes[k] >> i) & 1;
            bool clk = !(prev || bit);
            if (clk)
                rl_floppy_write_flux(d, t + cell_ns / 2);
            t += cell_ns;
            if (bit)
                rl_floppy_write_flux(d, t + cell_ns / 2);
            t += cell_ns;
            prev = bit;
        }
    return (unsigned)(t - at);
}

TEST(written_track_becomes_cells_and_decodes)
{
    rl_floppy_image img;
    st_disk(&img);
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_35_dd, 3);
    rl_floppy_drive_insert(&d, 0, &img);
    rl_floppy_mon_w(&d, 0, true);
    uint64_t start = 400 * MS;
    rl_floppy_write_start(&d, start);
    static uint8_t trk[6250];
    memset(trk, 0x4E, sizeof trk);
    unsigned at = 80;
    memset(trk + at, 0, 12);
    at += 12;
    unsigned mark_at = at;
    at += 3;
    trk[at++] = 0xFE;
    trk[at++] = 0;
    trk[at++] = 0;
    trk[at++] = 1;
    trk[at++] = 0;
    trk[at++] = 0x00;
    trk[at++] = 0x00;
    (void)mark_at;
    uint64_t t = start;
    t += write_bytes(&d, t, trk, 92, 2000);
    for (int k = 0; k < 3; k++) {
        static const uint16_t sync = 0x4489;
        for (int i = 15; i >= 0; i--) {
            if ((sync >> i) & 1)
                rl_floppy_write_flux(&d, t + 1000);
            t += 2000;
        }
    }
    t += write_bytes(&d, t, trk + 95, 6100, 2000);
    rl_floppy_write_end(&d, t);
    rl_floppy_track *tr = rl_floppy_image_track(&img, 0, 0);
    CHECK_EQ(tr->kind, RL_FLOPPY_TRACK_CELLS);
    CHECK(tr->dirty);
    rl_floppy_sector out[32];
    static uint8_t buf[32 * 1024];
    unsigned n = decode(tr, RL_FLOPPY_MFM, 2000, out, buf);
    CHECK_EQ(n, 1u);
    CHECK_EQ(out[0].r, 1u);
    CHECK_EQ(out[0].flags & RL_FLOPPY_ID_CRC, RL_FLOPPY_ID_CRC);
    rl_floppy_drive_free(&d);
    rl_floppy_image_free(&img);
}

TEST(replayed_write_flux_replaces_later_buffered_ones)
{
    rl_floppy_image img;
    st_disk(&img);
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_35_dd, 3);
    rl_floppy_drive_insert(&d, 0, &img);
    rl_floppy_mon_w(&d, 0, true);
    rl_floppy_write_start(&d, 50 * MS);
    for (uint64_t k = 0; k < 100; k++)
        rl_floppy_write_flux(&d, 50 * MS + 4000 * k);
    CHECK_EQ(d.write_count, 100u);
    rl_floppy_write_flux(&d, 50 * MS + 4000 * 40);
    CHECK_EQ(d.write_count, 41u);
    rl_floppy_write_end(&d, 50 * MS + 4000 * 41);
    rl_floppy_drive_free(&d);
    rl_floppy_image_free(&img);
}

TEST(write_protected_disk_is_not_changed)
{
    rl_floppy_image img;
    st_disk(&img);
    img.write_protected = true;
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_35_dd, 3);
    rl_floppy_drive_insert(&d, 0, &img);
    rl_floppy_mon_w(&d, 0, true);
    rl_floppy_write_start(&d, 50 * MS);
    rl_floppy_write_flux(&d, 50 * MS + 1000);
    rl_floppy_write_end(&d, 60 * MS);
    CHECK_EQ(rl_floppy_image_track(&img, 0, 0)->kind, RL_FLOPPY_TRACK_SECTORS);
    CHECK(!rl_floppy_image_track(&img, 0, 0)->dirty);
    rl_floppy_drive_free(&d);
    rl_floppy_image_free(&img);
}

TEST(dirty_tracks_and_drive_state_restore)
{
    rl_floppy_image img;
    st_disk(&img);
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_35_dd, 3);
    rl_floppy_drive_insert(&d, 0, &img);
    rl_floppy_mon_w(&d, 0, true);
    rl_floppy_write_start(&d, 50 * MS);
    for (uint64_t k = 0; k < 1000; k++)
        rl_floppy_write_flux(&d, 50 * MS + 4000 * k);
    rl_floppy_write_end(&d, 50 * MS + 4000 * 1000);
    rl_floppy_dir_w(&d, 60 * MS, true);
    rl_floppy_stp_w(&d, 60 * MS, true);
    rl_floppy_stp_w(&d, 61 * MS, false);
    size_t dl = rl_floppy_image_dirty_size(&img);
    uint8_t *dirty = malloc(dl);
    CHECK_EQ(rl_floppy_image_dirty_save(&img, dirty, dl), dl);
    uint8_t state[128];
    CHECK(rl_floppy_drive_state_size() <= sizeof state);
    rl_floppy_drive_state_save(&d, state);
    uint64_t want = rl_floppy_next_index(&d, 70 * MS);
    rl_floppy_image fresh;
    st_disk(&fresh);
    CHECK(rl_floppy_image_dirty_load(&fresh, dirty, dl));
    rl_floppy_track *a = rl_floppy_image_track(&img, 0, 0);
    rl_floppy_track *b = rl_floppy_image_track(&fresh, 0, 0);
    CHECK_EQ(b->kind, RL_FLOPPY_TRACK_CELLS);
    CHECK_EQ(a->count, b->count);
    CHECK(memcmp(a->cells, b->cells, a->count * sizeof *a->cells) == 0);
    rl_floppy_drive e;
    rl_floppy_drive_init(&e, &rl_floppy_35_dd, 0);
    rl_floppy_drive_insert(&e, 0, &fresh);
    CHECK(rl_floppy_drive_state_load(&e, state, rl_floppy_drive_state_size()));
    CHECK_EQ(rl_floppy_cylinder(&e), 1u);
    CHECK(e.motor);
    CHECK_EQ(rl_floppy_next_index(&e, 70 * MS), want);
    CHECK(!rl_floppy_drive_state_load(&e, state, 10));
    free(dirty);
    rl_floppy_drive_free(&d);
    rl_floppy_drive_free(&e);
    rl_floppy_image_free(&fresh);
    rl_floppy_image_free(&img);
}

TEST(weak_zone_gives_different_flux_each_revolution)
{
    rl_floppy_image img;
    image(&img, 1, 1);
    rl_floppy_track *t = rl_floppy_image_track(&img, 0, 0);
    t->kind = RL_FLOPPY_TRACK_CELLS;
    t->cells = malloc(4 * sizeof *t->cells);
    t->capacity = 4;
    t->count = 3;
    t->cells[0] = RL_FLOPPY_MG_F | 1000;
    t->cells[1] = RL_FLOPPY_MG_N | 10000000;
    t->cells[2] = RL_FLOPPY_MG_E | 20000000;
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_35_dd, 5);
    rl_floppy_drive_insert(&d, 0, &img);
    rl_floppy_mon_w(&d, 0, true);
    uint64_t r0 = rl_floppy_next_transition(&d, 11 * MS);
    uint64_t r1 = rl_floppy_next_transition(&d, 211 * MS);
    CHECK(r0 > 11 * MS && r0 < 20 * MS);
    CHECK(r1 > 211 * MS && r1 < 220 * MS);
    CHECK(r1 - 200 * MS != r0);
    CHECK_EQ(rl_floppy_next_transition(&d, 11 * MS), r0);
    rl_floppy_drive_free(&d);
    rl_floppy_image_free(&img);
}

TEST(ps_queries_equal_ns_queries_without_exact_timing)
{
    rl_floppy_image img;
    st_disk(&img);
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_35_dd, 1);
    rl_floppy_drive_insert(&d, 0, &img);
    rl_floppy_mon_w(&d, 0, true);
    uint64_t t = 50 * MS + 123;
    for (int i = 0; i < 2000; i++) {
        uint64_t e = rl_floppy_next_transition(&d, t);
        CHECK_EQ(rl_floppy_next_transition_ps(&d, t * 1000), e * 1000);
        CHECK_EQ(rl_floppy_next_transition_ps(&d, t * 1000 + 999), e * 1000);
        t = e;
    }
    CHECK_EQ(rl_floppy_next_index_ps(&d, 70 * MS * 1000 + 1), rl_floppy_next_index(&d, 70 * MS + 1) * 1000);
    CHECK_EQ(rl_floppy_next_index_ps(&d, 200 * MS * 1000), 200 * MS * 1000);
    rl_floppy_drive_free(&d);
    rl_floppy_image_free(&img);
}

TEST(exact_timing_spaces_positions_by_span_and_revolutions_by_rev_ps)
{
    rl_floppy_image img;
    st_disk(&img);
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_35_dd, 1);
    rl_floppy_drive_insert(&d, 0, &img);
    rl_floppy_mon_w(&d, 0, true);
    rl_floppy_drive_set_timing(&d, 0, 200000002980ull, 200000000u);
    CHECK_EQ(rl_floppy_next_index_ps(&d, 1), 200000002980ull);
    CHECK_EQ(rl_floppy_next_index_ps(&d, 200000002981ull), 400000005960ull);
    CHECK_EQ(rl_floppy_next_index(&d, 1), 200000003ull);
    uint64_t a = rl_floppy_next_transition_ps(&d, 50 * MS * 1000);
    CHECK_EQ(a % 1000, 0u);
    uint64_t b = rl_floppy_next_transition_ps(&d, 50 * MS * 1000 + 200000002980ull);
    CHECK_EQ(b % 1000, 980u);
    CHECK_EQ(b - a, 200000002980ull);
    uint64_t q = 50 * MS + 200000002ull;
    CHECK_EQ(rl_floppy_next_transition(&d, q), (rl_floppy_next_transition_ps(&d, q * 1000) + 999) / 1000);
    uint8_t state[128];
    rl_floppy_drive_state_save(&d, state);
    rl_floppy_drive e;
    rl_floppy_drive_init(&e, &rl_floppy_35_dd, 1);
    rl_floppy_drive_insert(&e, 0, &img);
    CHECK(rl_floppy_drive_state_load(&e, state, rl_floppy_drive_state_size()));
    CHECK_EQ(rl_floppy_next_transition_ps(&e, 50 * MS * 1000 + 200000002980ull), b);
    rl_floppy_rpm_w(&d, 300 * MS, 300);
    CHECK_EQ(rl_floppy_next_index_ps(&d, 1), 200000002980ull);
    rl_floppy_drive_free(&d);
    rl_floppy_drive_free(&e);
    rl_floppy_image_free(&img);
}

TEST(exact_timing_writes_flux_at_the_nearest_position)
{
    rl_floppy_image img;
    st_disk(&img);
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, &rl_floppy_35_dd, 1);
    rl_floppy_drive_insert(&d, 0, &img);
    rl_floppy_mon_w(&d, 0, true);
    rl_floppy_drive_set_timing(&d, 0, 200000002980ull, 200000000u);
    uint64_t base = 200000002980ull;
    rl_floppy_write_start(&d, 200000003ull + 10 * MS);
    rl_floppy_write_flux_ps(&d, base + 20 * MS * 1000 + 400);
    rl_floppy_write_flux_ps(&d, base + 20 * MS * 1000 + 4600);
    rl_floppy_write_end(&d, 200000003ull + 30 * MS);
    rl_floppy_track *t = rl_floppy_image_track(&img, 0, 0);
    CHECK_EQ(t->kind, RL_FLOPPY_TRACK_CELLS);
    bool first = false, second = false;
    for (uint32_t i = 0; i < t->count; i++) {
        uint32_t pos = t->cells[i] & RL_FLOPPY_POS_MASK;
        if (pos == 20 * MS)
            first = true;
        if (pos == 20 * MS + 5)
            second = true;
        CHECK(!(pos > 10 * MS && pos < 30 * MS && pos != 20 * MS && pos != 20 * MS + 5));
    }
    CHECK(first);
    CHECK(second);
    rl_floppy_drive_free(&d);
    rl_floppy_image_free(&img);
}
