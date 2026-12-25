/**
 * @file upd765_mame_test.c
 * @brief The uPD765A against unmodified MAME: the scenario of
 * check/oracle/mame/upd765 run on MAME's ZX Spectrum +3 (uPD765A at 4 MHz,
 * 250 kbps, a single-sided 3" drive, non-DMA transfers polled by the CPU)
 * and here on rl_upd765 over the same disk, step by step: the bytes moved,
 * their FNV-1a hash and the result phase bytes must match what MAME gave.
 *
 * The disk is the oracle's EDSK image: five cylinders of nine 512-byte MFM
 * sectors, cylinder 3 holding in order IDs 1, 2 (deleted), 3, a second 1,
 * 4 (data CRC error) and 5 (no data mark). The sector without data mark is
 * last because MAME fills its missing data field with gap bytes of the same
 * length where this drive leaves it out, which would move every later
 * sector. Each step runs as the oracle's Z80 loop and Lua script do:
 * command bytes when RQM is set and DIO clear, the last one at the emulated
 * time MAME logged for it (measured from the same motor start), data bytes
 * moved while RQM and EXM are set, then the result bytes.
 *
 * The disk's rotational phase is not known in advance: the +3 ROM may have
 * run the motor before the scenario starts, and MAME resumes the rotation
 * where it stopped. Two cal steps measure it with READ ID: the oracle's Z80
 * counts its MSR polls (44 T-states each at the logged CPU clock) until the
 * result phase, which places MAME's result within a poll of the true time.
 * READ ID fixes the phase only up to the sector pitch, so each pass moves
 * the drive's start by the time difference at the first cal step plus the
 * difference in the sector it found times the pitch, until both agree; in
 * the compared pass every cal step must give MAME's sector within half a
 * millisecond of MAME, which also checks the rotation speed over the whole
 * scenario.
 *
 * MAME's EDSK loader renders a sector with a data CRC error as weak cells
 * from its 256th data byte, so where MAME reports DD the data bytes it moved
 * are random and only the count and the result bytes are compared.
 */
#include "runner.h"
#include "upd765.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int kind;
    unsigned ncmd;
    uint8_t cmd[9];
    int dkind;
    unsigned dlen;
    unsigned darg;
    unsigned dflip;
    const uint8_t *dbytes;
    const char *want;
    uint64_t at;
} oracle_step;

#include "upd765_mame_steps.h"

#define MS 1000000ull
#define CYLS 5
#define BUF_SIZE 0x3000

static uint8_t pat[10][512];
static rl_floppy_sector secs[CYLS][9];
static uint8_t buf[BUF_SIZE];

typedef struct {
    rl_upd765 *c;
    rl_floppy_drive d;
    rl_floppy_image img;
    uint64_t t;
} oracle;

static void fill_track(rl_floppy_track *t, rl_floppy_sector *s, unsigned count, uint8_t c)
{
    memset(t, 0, sizeof *t);
    t->kind = RL_FLOPPY_TRACK_SECTORS;
    t->sec.encoding = RL_FLOPPY_MFM;
    t->sec.cell = 2000;
    t->sec.gap4a = 80;
    t->sec.gap1 = 50;
    t->sec.gap2 = 22;
    t->sec.gap3 = 84;
    t->sec.filler = 0x4E;
    t->sec.count = (uint16_t)count;
    t->sec.sectors = s;
    for (unsigned i = 0; i < count; i++) {
        memset(&s[i], 0, sizeof s[i]);
        s[i].c = c;
        s[i].r = (uint8_t)(i + 1);
        s[i].n = 2;
        s[i].copies = 1;
        s[i].position = -1;
        s[i].length = 512;
        s[i].data = pat[i + 1];
    }
}

static void build(oracle *o, bool protect)
{
    for (unsigned r = 0; r < 10; r++)
        for (unsigned i = 0; i < 512; i++)
            pat[r][i] = (uint8_t)(r * 37 + i * 13 + 1);
    memset(&o->img, 0, sizeof o->img);
    o->img.cylinders = CYLS;
    o->img.heads = 1;
    o->img.form = RL_FLOPPY_FORM_3;
    o->img.rpm = 300;
    o->img.write_protected = protect;
    o->img.tracks = calloc(CYLS, sizeof(rl_floppy_track));
    for (unsigned c = 0; c < CYLS; c++)
        fill_track(&o->img.tracks[c], secs[c], c == 3 ? 6 : 9, (uint8_t)c);
    rl_floppy_sector *s = secs[3];
    s[1].flags = RL_FLOPPY_DELETED;
    s[3].r = 1;
    s[3].data = pat[6];
    s[4].r = 4;
    s[4].data = pat[4];
    s[4].flags = RL_FLOPPY_DATA_CRC;
    s[5].r = 5;
    s[5].data = pat[5];
    s[5].flags = RL_FLOPPY_NO_DAM;
    rl_floppy_drive_init(&o->d, &rl_floppy_3_ss40, 1);
    rl_floppy_drive_insert(&o->d, 0, &o->img);
    o->c = rl_upd765_new(RL_UPD765A, 4000000);
    rl_upd765_set_drive(o->c, 0, 0, &o->d);
    rl_upd765_set_rate(o->c, 0, 250);
    rl_upd765_reset(o->c, 0);
    o->t = 0;
    memset(buf, 0, sizeof buf);
}

static void done(oracle *o)
{
    rl_upd765_free(o->c);
    rl_floppy_drive_free(&o->d);
    rl_floppy_image_free(&o->img);
}

static void advance(oracle *o)
{
    uint64_t n = rl_upd765_next_event(o->c, o->t);
    o->t = (n != UINT64_MAX && n > o->t) ? n : o->t + 1000;
}

static bool put(oracle *o, const uint8_t *b, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        uint64_t limit = o->t + 100 * MS;
        while ((rl_upd765_msr_r(o->c, o->t) & 0xC0) != 0x80) {
            if (o->t > limit)
                return false;
            advance(o);
        }
        rl_upd765_fifo_w(o->c, o->t, b[i]);
    }
    return true;
}

static bool put_at(oracle *o, const uint8_t *b, unsigned n, uint64_t at)
{
    if (n > 1 && !put(o, b, n - 1))
        return false;
    uint64_t limit = o->t + 100 * MS;
    while ((rl_upd765_msr_r(o->c, o->t) & 0xC0) != 0x80) {
        if (o->t > limit)
            return false;
        advance(o);
    }
    if (at > o->t)
        o->t = at;
    rl_upd765_fifo_w(o->c, o->t, b[n - 1]);
    return true;
}

static unsigned results(oracle *o, uint8_t *r)
{
    unsigned n = 0;
    uint64_t limit = o->t + 12000 * MS;
    for (;;) {
        uint8_t m = rl_upd765_msr_r(o->c, o->t);
        if ((m & 0xC0) == 0xC0 && n < 16)
            r[n++] = rl_upd765_fifo_r(o->c, o->t);
        else if (m == 0x80 || o->t > limit)
            return n;
        else
            advance(o);
    }
}

static unsigned sis(oracle *o, uint8_t *r)
{
    static const uint8_t cmd[1] = {0x08};
    put(o, cmd, 1);
    return results(o, r);
}

static uint32_t fnv(const uint8_t *b, size_t n)
{
    uint32_t h = 0x811C9DC5u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x01000193u;
    return h;
}

static unsigned make_data(const oracle_step *s, uint8_t *out)
{
    unsigned n = s->dlen;
    switch (s->dkind) {
    case 1:
        for (unsigned i = 0; i < n; i++)
            out[i] = (uint8_t)(i * 3 + 0x55);
        break;
    case 2:
    case 3:
        memcpy(out, pat[s->darg], n);
        if (s->dkind == 3)
            out[s->dflip] ^= 0xFF;
        break;
    case 4:
        memcpy(out, s->dbytes, n);
        break;
    default:
        n = 0;
    }
    return n;
}

static unsigned transfer(oracle *o, bool write)
{
    unsigned n = 0;
    uint64_t limit = o->t + 12000 * MS;
    for (;;) {
        uint8_t m = rl_upd765_msr_r(o->c, o->t);
        if (!(m & 0x80)) {
            if (o->t > limit)
                return n;
            advance(o);
            continue;
        }
        if (!(m & 0x20))
            return n;
        if (write)
            rl_upd765_fifo_w(o->c, o->t, n < BUF_SIZE ? buf[n] : 0);
        else {
            uint8_t v = rl_upd765_fifo_r(o->c, o->t);
            if (n < BUF_SIZE)
                buf[n] = v;
        }
        n++;
    }
}

static void format_line(char *out, size_t cap, unsigned n, uint32_t h, const uint8_t *r, unsigned nr)
{
    int k = snprintf(out, cap, "n=%u h=%08X r=", n, h);
    for (unsigned i = 0; i < nr && (size_t)k + 4 < cap; i++)
        k += snprintf(out + k, cap - (size_t)k, i ? " %02X" : "%02X", r[i]);
}

static uint64_t mame_ready_ns(const oracle_step *s, unsigned n, uint32_t clock)
{
    uint64_t tstates = 20u + 44u * (uint64_t)n + 16u - 44u - 22u;
    return s->at + tstates * 1000000000u / clock;
}

static bool weak_data(const uint8_t *r, unsigned nr)
{
    return nr == 7 && (r[1] & 0x20) && (r[2] & 0x20);
}

typedef struct {
    int64_t dt;
    int dr;
} cal_point;

static unsigned run_steps(const oracle_step *steps, unsigned count, uint64_t spin, bool protect, cal_point *cal,
                          unsigned *ncal, bool verbose)
{
    oracle o;
    build(&o, protect);
    o.t = spin;
    *ncal = 0;
    rl_floppy_mon_w(&o.d, o.t, true);
    rl_upd765_run(o.c, o.t);
    unsigned bad = 0;
    for (unsigned i = 0; i < count; i++) {
        const oracle_step *s = &steps[i];
        uint8_t r[16];
        unsigned nr = 0, n = 0;
        uint32_t h = 0;
        uint64_t late = o.t > s->at ? o.t - s->at : 0;
        if (s->kind == 0) {
            if (s->at > o.t)
                o.t = s->at;
            for (unsigned g = 0; g < 9 && sis(&o, r) != 1; g++) {
            }
        } else if (s->kind == 1) {
            put_at(&o, s->cmd, s->ncmd, s->at);
        } else if (s->kind == 2) {
            static const uint8_t sense[1] = {0x08};
            put_at(&o, sense, 1, s->at);
            nr = results(&o, r);
        } else if (s->kind == 3) {
            put_at(&o, s->cmd, s->ncmd, s->at);
            nr = results(&o, r);
        } else if (s->kind == 7) {
            put_at(&o, s->cmd, s->ncmd, s->at);
            uint64_t limit = o.t + 1000 * MS;
            while ((rl_upd765_msr_r(o.c, o.t) & 0xC0) != 0xC0 && o.t < limit)
                advance(&o);
            unsigned mn = 0, mclock = 0, mr[7] = {0};
            int got = sscanf(s->want, "n=%u h=%X r=%X %X %X %X %X %X %X", &mn, &mclock, &mr[0], &mr[1], &mr[2], &mr[3],
                             &mr[4], &mr[5], &mr[6]);
            uint64_t ready = o.t;
            nr = results(&o, r);
            if (got == 9 && mclock && nr == 7 && *ncal < 4) {
                cal[*ncal].dt = (int64_t)ready - (int64_t)mame_ready_ns(s, mn, mclock);
                cal[*ncal].dr = (int)mr[5] - (int)r[5];
                (*ncal)++;
            }
            n = mn;
            h = mclock;
        } else if (s->kind == 4) {
            put_at(&o, s->cmd, s->ncmd, s->at);
            uint64_t limit = o.t + 2000 * MS;
            for (unsigned k = i + 1; k < count; k++)
                if (steps[k].at) {
                    if (steps[k].at < limit)
                        limit = steps[k].at;
                    break;
                }
            while ((rl_upd765_msr_r(o.c, o.t) & 0x1F) && o.t < limit)
                advance(&o);
            nr = sis(&o, r);
        } else {
            bool write = s->kind == 6;
            uint8_t data[BUF_SIZE];
            unsigned dn = write ? make_data(s, data) : 0;
            if (write)
                memcpy(buf, data, dn);
            put_at(&o, s->cmd, s->ncmd, s->at);
            n = transfer(&o, write);
            h = write ? fnv(data, dn) : fnv(buf, n < BUF_SIZE ? n : BUF_SIZE);
            nr = results(&o, r);
        }
        if (s->want) {
            char got[128], want[128];
            snprintf(want, sizeof want, "%s", s->want);
            if (weak_data(r, nr)) {
                char *hp = strstr(want, " h=");
                if (hp)
                    memcpy(hp + 3, "--------", 8);
                h = 0;
            }
            format_line(got, sizeof got, n, h, r, nr);
            if (weak_data(r, nr)) {
                char *hp = strstr(got, " h=");
                if (hp)
                    memcpy(hp + 3, "--------", 8);
            }
            if (strcmp(got, want) != 0) {
                if (verbose)
                    printf("    step %u: MAME %s\n    step %u: ours %s, started %llu ns after MAME\n", i, s->want, i, got,
                       (unsigned long long)late);
                bad++;
            }
        }
    }
    done(&o);
    return bad;
}

TEST(upd765a_matches_mame_on_the_plus3_scenario)
{
    const unsigned count = sizeof main_steps / sizeof main_steps[0];
    const int64_t rev = 200 * (int64_t)MS;
    const int64_t pitch = (12 + 3 + 5 + 2 + 22 + 12 + 4 + 512 + 2 + 84) * 16 * 2000;
    cal_point cal[4];
    unsigned ncal = 0, bad = 0;
    int64_t lead = 0;
    for (int pass = 0; pass < 4; pass++) {
        run_steps(main_steps, count, main_steps_motor_ns - (uint64_t)lead, false, cal, &ncal, false);
        if (ncal == 0 || (cal[0].dr == 0 && cal[0].dt < 500000 && cal[0].dt > -500000))
            break;
        lead = (((lead + cal[0].dt + cal[0].dr * pitch) % rev) + rev) % rev;
    }
    bad = run_steps(main_steps, count, main_steps_motor_ns - (uint64_t)lead, false, cal, &ncal, true);
    CHECK_EQ(ncal, 2u);
    int64_t worst = 0;
    int wrong_id = 0;
    for (unsigned i = 0; i < ncal; i++) {
        int64_t e = cal[i].dt < 0 ? -cal[i].dt : cal[i].dt;
        if (e > worst)
            worst = e;
        if (cal[i].dr)
            wrong_id++;
    }
    unsigned compared = 0;
    for (unsigned i = 0; i < count; i++)
        compared += main_steps[i].want != NULL;
    printf("    %u of %u steps equal to MAME; phase lead %lld ns, cal error %lld ns at worst over %u points, %d with "
           "another ID\n",
           compared - bad, compared, (long long)lead, (long long)worst, ncal, wrong_id);
    CHECK_EQ(wrong_id, 0);
    CHECK(worst < 500000);
    CHECK_EQ(bad, 0u);
}

TEST(upd765a_matches_mame_writing_a_protected_disk)
{
    cal_point cal[4];
    unsigned ncal = 0;
    CHECK_EQ(run_steps(wp_steps, sizeof wp_steps / sizeof wp_steps[0], wp_steps_motor_ns, true, cal, &ncal, true), 0u);
}
