/**
 * @file gcr1541_test.c
 * @brief The 64H156 gate array on a synthetic GCR track: a 1541 sector
 * (sync, header block 8, gap, sync, data block 7) encoded with the GCR 4-to-5
 * table and laid out as flux cells, read back through the chip's SYNC, BYTE
 * and YB pins in every speed zone, the stepper phase sequence, the motor,
 * writing, write protect, the ATN acknowledge and next_event bounds.
 *
 * Expected values come from the hardware, not from the port: one bit is four
 * cells and a cell is 16 - DS ticks of the 16 MHz crystal (62.5 ns), so a bit
 * lasts (16 - DS) * 250 ns (3.25 us in zone 3) and a byte 26, 28, 30 and 32 us
 * in zones 3, 2, 1 and 0; the first GCR byte of a header block 8 is 0x52
 * (nybbles 0 and 8 give 01010 01001); ten one bits give SYNC, which ends at
 * the first zero bit, sampled six cells after the last flux against two for a
 * one. The GCR table, block layouts and checksums are the standard 1541 ones.
 * The cell-counter phase of the sampling is the port's (MAME's); so is its
 * one tick of jitter in BYTE READY when a flux lands on the tick the byte
 * would assert, which the period check allows.
 */
#include "gcr1541.h"
#include "runner.h"

#include <stdlib.h>
#include <string.h>

#define MAX_EVENTS 32768
#define MAX_BITS 8192

static const uint8_t gcr_table[16] = {0x0a, 0x0b, 0x12, 0x13, 0x0e, 0x0f, 0x16, 0x17,
                                      0x09, 0x19, 0x1a, 0x1b, 0x0d, 0x1d, 0x1e, 0x15};

typedef struct {
    uint8_t bits[MAX_BITS];
    unsigned count;
} bitstream;

typedef struct {
    uint64_t tick;
    unsigned value;
} event;

typedef struct {
    rl_floppy_image img;
    rl_floppy_drive drive;
    rl_gcr1541 g;
    event sync[MAX_EVENTS];
    unsigned sync_count;
    event byte[MAX_EVENTS];
    unsigned byte_count;
    uint8_t yb;
    uint8_t byte_yb[MAX_EVENTS];
    unsigned atn_count;
    bool atn_level;
} rig;

static void put_bit(bitstream *s, unsigned bit)
{
    if (s->count < MAX_BITS) {
        s->bits[s->count++] = (uint8_t)bit;
    }
}

static void put_byte(bitstream *s, uint8_t b)
{
    for (int i = 7; i >= 0; i--) {
        put_bit(s, (b >> i) & 1);
    }
}

static void put_gcr(bitstream *s, const uint8_t *plain, unsigned n)
{
    for (unsigned i = 0; i < n; i += 4) {
        uint64_t acc = 0;
        for (unsigned k = 0; k < 4; k++) {
            acc = (acc << 5) | gcr_table[plain[i + k] >> 4];
            acc = (acc << 5) | gcr_table[plain[i + k] & 15];
        }
        for (int b = 39; b >= 0; b--) {
            put_bit(s, (unsigned)((acc >> b) & 1));
        }
    }
}

static uint8_t bits_to_byte(const uint8_t *bits)
{
    uint8_t v = 0;
    for (unsigned i = 0; i < 8; i++) {
        v = (uint8_t)((v << 1) | bits[i]);
    }
    return v;
}

static uint8_t data_byte(unsigned i)
{
    return (uint8_t)(i * 7 + 3);
}

static void sector_stream(bitstream *s, uint8_t track, uint8_t sector, const uint8_t id[2])
{
    uint8_t header[8] = {0x08, (uint8_t)(sector ^ track ^ id[1] ^ id[0]), sector, track, id[1], id[0], 0x0f, 0x0f};
    uint8_t block[260];
    block[0] = 0x07;
    uint8_t sum = 0;
    for (unsigned i = 0; i < 256; i++) {
        block[1 + i] = data_byte(i);
        sum ^= data_byte(i);
    }
    block[257] = sum;
    block[258] = 0;
    block[259] = 0;
    s->count = 0;
    for (unsigned i = 0; i < 5; i++) {
        put_byte(s, 0xff);
    }
    put_gcr(s, header, 8);
    for (unsigned i = 0; i < 9; i++) {
        put_byte(s, 0x55);
    }
    for (unsigned i = 0; i < 5; i++) {
        put_byte(s, 0xff);
    }
    put_gcr(s, block, 260);
    for (unsigned i = 0; i < 8; i++) {
        put_byte(s, 0x55);
    }
}

static uint64_t bit_ns(unsigned zone)
{
    return 250ull * (16 - zone);
}

static void on_sync(void *u, uint64_t t, bool level)
{
    rig *r = u;
    if (r->sync_count < MAX_EVENTS) {
        r->sync[r->sync_count].tick = t;
        r->sync[r->sync_count].value = level;
        r->sync_count++;
    }
}

static void on_byte(void *u, uint64_t t, bool level)
{
    rig *r = u;
    if (r->byte_count < MAX_EVENTS) {
        r->byte[r->byte_count].tick = t;
        r->byte[r->byte_count].value = level;
        r->byte_yb[r->byte_count] = r->yb;
        r->byte_count++;
    }
}

static void on_yb(void *u, uint64_t t, uint8_t v)
{
    (void)t;
    ((rig *)u)->yb = v;
}

static void on_atn(void *u, uint64_t t, bool level)
{
    (void)t;
    rig *r = u;
    r->atn_count++;
    r->atn_level = level;
}

static void rig_init(rig *r, const bitstream *s, unsigned zone, uint64_t first_ns)
{
    memset(r, 0, sizeof *r);
    r->img.cylinders = 84;
    r->img.heads = 1;
    r->img.form = RL_FLOPPY_FORM_5_25;
    r->img.rpm = 300;
    r->img.tracks = calloc(84, sizeof *r->img.tracks);
    if (s) {
        rl_floppy_track *t = rl_floppy_image_track(&r->img, 0, 0);
        unsigned n = 0;
        for (unsigned i = 0; i < s->count; i++) {
            n += s->bits[i];
        }
        t->cells = malloc((size_t)(n + 1) * sizeof *t->cells);
        t->kind = RL_FLOPPY_TRACK_CELLS;
        t->capacity = n + 1;
        t->count = 0;
        for (unsigned i = 0; i < s->count; i++) {
            if (s->bits[i]) {
                t->cells[t->count++] = RL_FLOPPY_MG_F | (uint32_t)(first_ns + i * bit_ns(zone));
            }
        }
    }
    rl_floppy_drive_init(&r->drive, &rl_gcr1541_drive_type, 1);
    rl_floppy_drive_insert(&r->drive, 0, &r->img);
    rl_gcr1541_pins pins = {.user = r, .atn = on_atn, .sync = on_sync, .byte = on_byte, .yb = on_yb};
    rl_gcr1541_init(&r->g, &r->drive, &pins, 0);
}

static void rig_free(rig *r)
{
    rl_floppy_drive_free(&r->drive);
    rl_floppy_image_free(&r->img);
}

static void start_read(rig *r, unsigned zone)
{
    rl_gcr1541_ds_w(&r->g, 0, zone);
    rl_gcr1541_soe_w(&r->g, 0, true);
    rl_gcr1541_mtr_w(&r->g, 0, true);
}

static void near(uint64_t got, uint64_t want, uint64_t slack, const char *what)
{
    uint64_t d = got > want ? got - want : want - got;
    if (d > slack) {
        t_note("%s: got %llu want %llu", what, (unsigned long long)got, (unsigned long long)want);
    }
    CHECK_EQ(d <= slack, 1);
}

#define FIRST_NS 1000u

TEST(drive_type_is_84_half_tracks_one_head_300_rpm)
{
    CHECK_EQ(rl_gcr1541_drive_type.max_cylinders, 84);
    CHECK_EQ(rl_gcr1541_drive_type.heads, 1);
    CHECK_EQ(rl_gcr1541_drive_type.rpm, 300);
    CHECK_EQ(rl_gcr1541_drive_type.form, RL_FLOPPY_FORM_5_25);
    CHECK(RL_FLOPPY_MAX_CYLINDERS >= 84);
}

TEST(header_block_first_gcr_byte_is_0x52)
{
    bitstream s;
    const uint8_t id[2] = {0x41, 0x42};
    sector_stream(&s, 18, 0, id);
    CHECK_EQ(bits_to_byte(s.bits + 40), 0x52);
}

TEST(sync_goes_low_after_ten_ones_and_clears_on_the_first_zero)
{
    for (unsigned zone = 0; zone < 4; zone++) {
        bitstream s;
        const uint8_t id[2] = {0x41, 0x42};
        sector_stream(&s, 18, 0, id);
        static rig r;
        rig_init(&r, &s, zone, FIRST_NS);
        start_read(&r, zone);
        rl_gcr1541_run(&r.g, 4000);
        CHECK(r.sync_count >= 2);
        CHECK_EQ(r.sync[0].value, 0);
        CHECK_EQ(r.sync[1].value, 1);
        uint64_t cell = 16 - zone;
        uint64_t flux10 = (FIRST_NS + 9 * bit_ns(zone)) * 2 / 125;
        uint64_t flux40 = (FIRST_NS + 39 * bit_ns(zone)) * 2 / 125;
        near(r.sync[0].tick, flux10 + 2 * cell, 3, "sync low");
        near(r.sync[1].tick, flux40 + 6 * cell, 3, "sync high");
        CHECK_EQ(rl_gcr1541_sync_r(&r.g, 4000), 1);
        rig_free(&r);
    }
}

static void expected_bytes(uint8_t *out, unsigned *n)
{
    bitstream s;
    const uint8_t id[2] = {0x41, 0x42};
    sector_stream(&s, 18, 0, id);
    unsigned count = 0;
    for (unsigned b = 40; b + 8 <= 40 + 80 + 72; b += 8) {
        out[count++] = bits_to_byte(s.bits + b);
    }
    for (unsigned b = 40 + 80 + 72 + 40; b + 8 <= 40 + 80 + 72 + 40 + 2600; b += 8) {
        out[count++] = bits_to_byte(s.bits + b);
    }
    *n = count;
}

TEST(byte_ready_pulses_once_per_byte_with_the_gcr_values_in_every_zone)
{
    static uint8_t want[512];
    unsigned nwant;
    expected_bytes(want, &nwant);
    CHECK_EQ(nwant, 10u + 9u + 325u);
    for (unsigned zone = 0; zone < 4; zone++) {
        bitstream s;
        const uint8_t id[2] = {0x41, 0x42};
        sector_stream(&s, 18, 0, id);
        static rig r;
        rig_init(&r, &s, zone, FIRST_NS);
        start_read(&r, zone);
        uint64_t period = 32 * (16 - zone);
        CHECK_EQ(period * 1000 / 16, (26 + 2 * (3 - zone)) * 1000ull);
        rl_gcr1541_run(&r.g, (FIRST_NS + s.count * bit_ns(zone)) * 2 / 125 + 2000);
        unsigned first_rise = 0;
        while (first_rise < r.sync_count && !(r.sync[first_rise].value && first_rise)) {
            first_rise++;
        }
        CHECK(first_rise < r.sync_count);
        uint64_t after = r.sync[first_rise].tick;
        unsigned k = 0;
        uint64_t prev = 0;
        unsigned idx = 0;
        for (unsigned i = 0; i < r.byte_count && idx < nwant; i++) {
            if (r.byte[i].value || r.byte[i].tick <= after) {
                continue;
            }
            if (idx == 19 && r.byte_yb[i] == 0xff) {
                continue;
            }
            CHECK_EQ(r.byte_yb[i], want[idx]);
            if (k) {
                bool across_sync = idx == 19;
                if (!across_sync) {
                    CHECK(r.byte[i].tick - prev + 1 >= period);
                    CHECK(r.byte[i].tick - prev <= period + 1);
                }
            }
            prev = r.byte[i].tick;
            k++;
            idx++;
        }
        CHECK_EQ(idx, nwant);
        CHECK_EQ(want[0], 0x52);
        rig_free(&r);
    }
}

static void phase_to(rig *r, unsigned phase, uint64_t *t)
{
    *t += 1000;
    rl_gcr1541_stp_w(&r->g, *t, phase);
}

TEST(phases_0_1_2_3_step_out_four_half_tracks_and_back)
{
    static rig r;
    rig_init(&r, NULL, 3, 0);
    uint64_t t = 100;
    rl_gcr1541_mtr_w(&r.g, t, true);
    CHECK_EQ(rl_floppy_cylinder(&r.drive), 0u);
    const unsigned up[4] = {1, 2, 3, 0};
    for (unsigned i = 0; i < 4; i++) {
        phase_to(&r, up[i], &t);
        CHECK_EQ(rl_floppy_cylinder(&r.drive), i + 1);
    }
    const unsigned down[4] = {3, 2, 1, 0};
    for (unsigned i = 0; i < 4; i++) {
        phase_to(&r, down[i], &t);
        CHECK_EQ(rl_floppy_cylinder(&r.drive), 3 - i);
    }
    phase_to(&r, 2, &t);
    CHECK_EQ(rl_floppy_cylinder(&r.drive), 0u);
    phase_to(&r, 0, &t);
    CHECK_EQ(rl_floppy_cylinder(&r.drive), 0u);
    phase_to(&r, 3, &t);
    CHECK_EQ(rl_floppy_cylinder(&r.drive), 0u);
    phase_to(&r, 1, &t);
    CHECK_EQ(rl_floppy_cylinder(&r.drive), 1u);
    phase_to(&r, 3, &t);
    CHECK_EQ(rl_floppy_cylinder(&r.drive), 1u);
    rig_free(&r);
}

TEST(phase_changes_with_the_motor_off_apply_when_it_turns_on)
{
    static rig r;
    rig_init(&r, NULL, 3, 0);
    rl_gcr1541_stp_w(&r.g, 10, 1);
    CHECK_EQ(rl_floppy_cylinder(&r.drive), 0u);
    rl_gcr1541_mtr_w(&r.g, 20, true);
    CHECK_EQ(rl_floppy_cylinder(&r.drive), 1u);
    rig_free(&r);
}

TEST(motor_off_stops_byte_ready_and_releases_the_pins)
{
    bitstream s;
    const uint8_t id[2] = {0x41, 0x42};
    sector_stream(&s, 18, 0, id);
    static rig r;
    rig_init(&r, &s, 3, FIRST_NS);
    start_read(&r, 3);
    rl_gcr1541_run(&r.g, 20000);
    CHECK(r.byte_count > 10);
    rl_gcr1541_mtr_w(&r.g, 20000, false);
    CHECK(!r.drive.motor);
    CHECK_EQ(rl_gcr1541_byte_r(&r.g, 20000), 1);
    CHECK_EQ(rl_gcr1541_sync_r(&r.g, 20000), 1);
    unsigned seen = r.byte_count;
    rl_gcr1541_run(&r.g, 120000);
    CHECK_EQ(r.byte_count, seen);
    CHECK_EQ(rl_gcr1541_next_event(&r.g, 120000), UINT64_MAX);
    rig_free(&r);
}

TEST(write_mode_turns_yb_bytes_into_flux_that_decodes_to_the_same_bytes)
{
    static rig r;
    rig_init(&r, NULL, 3, 0);
    rl_gcr1541_ds_w(&r.g, 0, 3);
    rl_gcr1541_soe_w(&r.g, 0, true);
    rl_gcr1541_mtr_w(&r.g, 0, true);
    rl_gcr1541_oe_w(&r.g, 100, false);
    static const uint8_t pattern[8] = {0x52, 0x54, 0x55, 0x2a, 0x4b, 0x25, 0x6a, 0x35};
    unsigned next = 0;
    bool was_low = false;
    rl_gcr1541_yb_w(&r.g, 100, 0xff);
    for (uint64_t t = 101; t < 101 + 40 * 416; t++) {
        bool low = !rl_gcr1541_byte_r(&r.g, t);
        if (low && !was_low) {
            rl_gcr1541_yb_w(&r.g, t, next < 6 ? 0xff : pattern[(next - 6) % 8]);
            next++;
        }
        was_low = low;
    }
    uint64_t end = 101 + 40 * 416;
    rl_gcr1541_oe_w(&r.g, end, true);
    rl_floppy_track *tr = rl_floppy_image_track(&r.img, 0, 0);
    CHECK_EQ(tr->kind, RL_FLOPPY_TRACK_CELLS);
    CHECK(tr->count > 40);
    uint64_t base = tr->cells[0] & RL_FLOPPY_POS_MASK;
    static uint8_t bits[MAX_BITS];
    memset(bits, 0, sizeof bits);
    unsigned last = 0;
    for (uint32_t i = 0; i < tr->count; i++) {
        uint64_t rel = (tr->cells[i] & RL_FLOPPY_POS_MASK) - base;
        uint64_t slot = (rel + 1625) / 3250;
        uint64_t off = rel > slot * 3250 ? rel - slot * 3250 : slot * 3250 - rel;
        CHECK(off <= 125);
        CHECK(slot < MAX_BITS);
        bits[slot] = 1;
        last = (unsigned)slot;
    }
    bool found = false;
    for (unsigned a = 0; a + 64 <= last && !found; a++) {
        for (unsigned start = 0; start < 8 && !found; start++) {
            bool ok = true;
            for (unsigned k = 0; k < 8 && ok; k++) {
                ok = bits_to_byte(bits + a + k * 8) == pattern[(start + k) % 8];
            }
            found = ok;
        }
    }
    CHECK(found);
    uint64_t rev = 200000000ull * 2 / 125;
    rl_gcr1541_run(&r.g, rev - 1000);
    unsigned from = r.byte_count;
    unsigned sync_from = r.sync_count;
    rl_gcr1541_run(&r.g, rev + 20000);
    unsigned rise = sync_from;
    while (rise < r.sync_count && !(r.sync[rise].value && r.sync[rise].tick > rev)) {
        rise++;
    }
    CHECK(rise < r.sync_count);
    unsigned idx = 0;
    for (unsigned i = from; i < r.byte_count && idx < 8; i++) {
        if (!r.byte[i].value && r.byte[i].tick > r.sync[rise].tick) {
            CHECK_EQ(r.byte_yb[i], pattern[idx]);
            idx++;
        }
    }
    CHECK_EQ(idx, 8u);
    rig_free(&r);
}

TEST(write_protected_disk_takes_no_flux)
{
    static rig r;
    rig_init(&r, NULL, 3, 0);
    r.img.write_protected = true;
    rl_gcr1541_soe_w(&r.g, 0, true);
    rl_gcr1541_mtr_w(&r.g, 0, true);
    rl_gcr1541_oe_w(&r.g, 100, false);
    rl_gcr1541_yb_w(&r.g, 100, 0xff);
    rl_gcr1541_run(&r.g, 100000);
    rl_gcr1541_oe_w(&r.g, 100000, true);
    rl_floppy_track *tr = rl_floppy_image_track(&r.img, 0, 0);
    CHECK_EQ(tr->count, 0u);
    rig_free(&r);
}

TEST(write_protect_reads_back_the_disk_state)
{
    static rig r;
    rig_init(&r, NULL, 3, 0);
    CHECK_EQ(rl_gcr1541_wps_r(&r.g, 10), 0);
    r.img.write_protected = true;
    CHECK_EQ(rl_gcr1541_wps_r(&r.g, 10), 1);
    rl_floppy_drive_eject(&r.drive, 20);
    CHECK_EQ(rl_gcr1541_wps_r(&r.g, 30), 1);
    rig_free(&r);
}

TEST(atn_is_attention_input_xor_acknowledge)
{
    static rig r;
    rig_init(&r, NULL, 3, 0);
    CHECK_EQ(rl_gcr1541_atn_r(&r.g), 0);
    rl_gcr1541_atni_w(&r.g, 10, true);
    CHECK_EQ(rl_gcr1541_atn_r(&r.g), 1);
    CHECK_EQ(r.atn_level, 1);
    rl_gcr1541_atna_w(&r.g, 20, true);
    CHECK_EQ(rl_gcr1541_atn_r(&r.g), 0);
    CHECK_EQ(r.atn_level, 0);
    rl_gcr1541_atni_w(&r.g, 30, false);
    CHECK_EQ(rl_gcr1541_atn_r(&r.g), 1);
    rl_gcr1541_atna_w(&r.g, 40, false);
    CHECK_EQ(rl_gcr1541_atn_r(&r.g), 0);
    CHECK_EQ(r.atn_count, 4u);
    rig_free(&r);
}

TEST(next_event_is_never_after_the_next_sync_or_byte_change)
{
    bitstream s;
    const uint8_t id[2] = {0x41, 0x42};
    sector_stream(&s, 18, 0, id);
    static rig r;
    rig_init(&r, &s, 3, FIRST_NS);
    start_read(&r, 3);
    uint64_t t = 1;
    for (unsigned i = 0; i < 400; i++) {
        uint64_t e = rl_gcr1541_next_event(&r.g, t);
        CHECK(e > t);
        unsigned before = r.sync_count + r.byte_count;
        rl_gcr1541_run(&r.g, e - 1);
        CHECK_EQ(r.sync_count + r.byte_count, before);
        t = e;
    }
    CHECK(r.byte_count > 20);
    rig_free(&r);
}

TEST(disabling_the_gate_array_stops_reading_and_enabling_restarts_it)
{
    bitstream s;
    const uint8_t id[2] = {0x41, 0x42};
    sector_stream(&s, 18, 0, id);
    static rig r;
    rig_init(&r, &s, 3, FIRST_NS);
    start_read(&r, 3);
    rl_gcr1541_run(&r.g, 20000);
    rl_gcr1541_disable_w(&r.g, 20000, false);
    unsigned seen = r.byte_count;
    rl_gcr1541_run(&r.g, 60000);
    CHECK_EQ(r.byte_count, seen);
    CHECK_EQ(rl_gcr1541_byte_r(&r.g, 60000), 1);
    rl_gcr1541_disable_w(&r.g, 60000, true);
    rl_gcr1541_run(&r.g, 80000);
    CHECK(r.byte_count > seen);
    rig_free(&r);
}
