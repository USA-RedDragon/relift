/**
 * @file wd_mame_test.c
 * @brief Replays the MAME wd_fdc oracle (check/oracle/mame/wd) on
 * runtime/chips/wd and runtime/chips/floppy: for the FD1771, FD1793 and
 * MB8877 in FM and MFM and the WD1772 in MFM, every register access of the
 * scripts at MAME's times on the same synthetic disk (built here cell for
 * cell as gen_disk.py builds it). Each command must raise INTRQ in the poll
 * window MAME saw it in (to 1 ns, the rounding of relift's picosecond
 * INTRQ up to a whole nanosecond), move as many bytes, give bytes with the same
 * FNV-1a hash, and leave the status MAME read. Data bytes are taken on DRQ,
 * as a DMA chip does; each write track ends with a DRQ that MAME saw in one
 * poll with INTRQ, so it gave one byte less (6 such commands). MAME's
 * INTRQ is sampled from its saved state, which its controller brings up to
 * date only at the next register access, so after a command that read data
 * the window is two polls wide.
 */
#include "runner.h"
#include "wd.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t kind;
    uint8_t value;
    uint64_t t;
    uint64_t intrq;
    uint32_t arg;
    uint32_t woff;
    uint32_t nw;
    uint32_t drqs;
    uint32_t nr;
    uint32_t hash;
    uint32_t hash_short;
    uint32_t edge;
} wd_mame_step;

enum { DISK_MFM, DISK_FM };

typedef struct {
    const char *name;
    rl_wd_model model;
    uint32_t clock;
    int disk;
    int two_sided;
    int fm;
    uint64_t motor_t;
    const wd_mame_step *steps;
    unsigned count;
    const uint8_t *wdata;
} wd_mame_run;

#include "wd_mame_steps.h"

#define CYLS 40
#define MG_N 0x10000000u
#define MG_E 0x30000000u

typedef struct {
    bool mfm;
    uint8_t *cells;
    unsigned n, cap;
    int last;
    unsigned zone_a, zone_b;
} trk;

static void put_cell(trk *t, int c)
{
    if (t->n < t->cap)
        t->cells[t->n] = (uint8_t)c;
    t->n++;
}

static void raw(trk *t, uint8_t byte, int clock)
{
    for (int i = 7; i >= 0; i--) {
        int d = (byte >> i) & 1;
        int c;
        if (t->mfm)
            c = clock < 0 ? !(d || t->last) : (clock >> i) & 1;
        else
            c = clock < 0 ? 1 : (clock >> i) & 1;
        put_cell(t, c);
        put_cell(t, d);
        t->last = d;
    }
}

static void fill(trk *t, uint8_t b, unsigned n)
{
    while (n--)
        raw(t, b, -1);
}

static void mark(trk *t, int kind)
{
    if (t->mfm) {
        if (kind < 0) {
            for (int i = 0; i < 3; i++)
                raw(t, 0xC2, 0x14);
            raw(t, 0xFC, -1);
        } else {
            for (int i = 0; i < 3; i++)
                raw(t, 0xA1, 0x0A);
            raw(t, (uint8_t)kind, -1);
        }
    } else {
        if (kind < 0)
            raw(t, 0xFC, 0xD7);
        else
            raw(t, (uint8_t)kind, 0xC7);
    }
}

static uint16_t crc16(const uint8_t *p, unsigned n, uint16_t crc)
{
    for (unsigned i = 0; i < n; i++) {
        crc ^= (uint16_t)(p[i] << 8);
        for (int b = 0; b < 8; b++)
            crc = (uint16_t)(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
    }
    return crc;
}

static uint16_t crc_start(const trk *t, uint8_t m)
{
    uint8_t pre[4] = {0xA1, 0xA1, 0xA1, m};
    return t->mfm ? crc16(pre, 4, 0xFFFF) : crc16(pre + 3, 1, 0xFFFF);
}

static void pattern(uint8_t *d, unsigned c, unsigned r, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        d[i] = (uint8_t)(c * 59 + r * 37 + i * 13 + 1);
}

enum { F_DEL = 1, F_IDCRC = 2, F_DCRC = 4, F_NODAM = 8, F_WEAK = 16 };

static void sector(trk *t, unsigned c, unsigned r, unsigned n, unsigned dam, unsigned flags, unsigned idc)
{
    unsigned sync = t->mfm ? 12 : 6, g2 = t->mfm ? 22 : 11, g3 = t->mfm ? 54 : 27;
    uint8_t gap = t->mfm ? 0x4E : 0xFF;
    fill(t, 0x00, sync);
    mark(t, 0xFE);
    uint8_t id[6] = {(uint8_t)idc, 0, (uint8_t)r, (uint8_t)n, 0, 0};
    uint16_t crc = crc16(id, 4, crc_start(t, 0xFE));
    if (flags & F_IDCRC)
        crc ^= 0x5A5A;
    id[4] = (uint8_t)(crc >> 8);
    id[5] = (uint8_t)crc;
    for (int i = 0; i < 6; i++)
        raw(t, id[i], -1);
    fill(t, gap, g2);
    if (!(flags & F_NODAM)) {
        static uint8_t data[1024 + 2];
        unsigned len = 128u << n;
        pattern(data, c, r, len);
        fill(t, 0x00, sync);
        mark(t, (int)dam);
        unsigned start = t->n;
        crc = crc16(data, len, crc_start(t, (uint8_t)dam));
        if (flags & F_DCRC)
            crc ^= 0x1234;
        data[len] = (uint8_t)(crc >> 8);
        data[len + 1] = (uint8_t)crc;
        for (unsigned i = 0; i < len + 2; i++)
            raw(t, data[i], -1);
        if (flags & F_WEAK) {
            t->zone_a = start + (t->mfm ? 100 : 60) * 16;
            t->zone_b = start + (t->mfm ? 140 : 90) * 16;
        }
    }
    fill(t, gap, g3);
}

static void build_track(trk *t, bool mfm, unsigned c)
{
    t->mfm = mfm;
    t->n = 0;
    t->last = 0;
    t->zone_a = t->zone_b = 0;
    if (mfm) {
        fill(t, 0x4E, 80);
        fill(t, 0x00, 12);
        mark(t, -1);
        fill(t, 0x4E, 50);
        if (c == 2) {
            sector(t, c, 1, 0, 0xFB, 0, c);
            sector(t, c, 2, 1, 0xFB, 0, c);
            sector(t, c, 3, 3, 0xFB, 0, c);
            sector(t, c, 4, 2, 0xF8, 0, c);
            sector(t, c, 5, 2, 0xFB, F_DCRC, c);
            sector(t, c, 6, 2, 0xFB, F_IDCRC, c);
            sector(t, c, 7, 2, 0xFB, F_NODAM, c);
            sector(t, c, 8, 2, 0xFB, 0, 0x22);
            sector(t, c, 9, 1, 0xFB, 0, c);
        } else {
            for (unsigned r = 1; r < 10; r++)
                sector(t, c, r, 2, 0xFB, c == 3 && r == 5 ? F_WEAK : 0, c);
        }
    } else {
        fill(t, 0xFF, 40);
        fill(t, 0x00, 6);
        mark(t, -1);
        fill(t, 0xFF, 26);
        if (c == 2) {
            sector(t, c, 1, 0, 0xFB, 0, c);
            sector(t, c, 2, 1, 0xF8, 0, c);
            sector(t, c, 3, 1, 0xFA, 0, c);
            sector(t, c, 4, 1, 0xF9, 0, c);
            sector(t, c, 5, 1, 0xFB, F_DCRC, c);
            sector(t, c, 6, 1, 0xFB, F_IDCRC, c);
            sector(t, c, 7, 1, 0xFB, F_NODAM, c);
            sector(t, c, 8, 1, 0xFB, 0, 0x22);
        } else {
            for (unsigned r = 1; r < 9; r++)
                sector(t, c, r, 1, 0xFB, c == 3 && r == 5 ? F_WEAK : 0, c);
        }
    }
    unsigned total = mfm ? 100000 : 50000;
    while (t->n < total)
        raw(t, mfm ? 0x4E : 0xFF, -1);
}

static void make_disk(rl_floppy_image *img, bool mfm)
{
    memset(img, 0, sizeof *img);
    img->cylinders = CYLS;
    img->heads = 1;
    img->form = RL_FLOPPY_FORM_5_25;
    img->rpm = 300;
    img->tracks = calloc(CYLS, sizeof *img->tracks);
    trk t = {0};
    t.cap = 100016;
    t.cells = malloc(t.cap);
    unsigned total = mfm ? 100000 : 50000, unit = RL_FLOPPY_ROTATION / total;
    for (unsigned c = 0; c < CYLS; c++) {
        build_track(&t, mfm, c);
        uint32_t *out = malloc((total + 4) * sizeof *out);
        unsigned k = 0;
        for (unsigned i = 0; i < total;) {
            if (t.zone_b && i == t.zone_a) {
                out[k++] = MG_N | (i * unit);
                out[k++] = MG_E | (t.zone_b * unit - 1);
                i = t.zone_b;
                continue;
            }
            if (t.cells[i])
                out[k++] = i * unit + unit / 2 + 62;
            i++;
        }
        rl_floppy_track *tr = &img->tracks[c];
        tr->kind = RL_FLOPPY_TRACK_CELLS;
        tr->cells = out;
        tr->count = k;
        tr->capacity = total + 4;
    }
    free(t.cells);
}

static uint64_t last_drq;

static uint64_t serve(rl_wd *w, uint64_t from, uint64_t until, const uint8_t *wd, uint32_t nw, uint32_t *served,
                      uint32_t *nread, uint32_t *hash)
{
    uint64_t u = from;
    for (;;) {
        uint64_t n = rl_wd_next_event(w, u);
        if (n == UINT64_MAX || n > until)
            return until;
        if (rl_wd_drq(w, n)) {
            last_drq = n;
            if (*served < nw) {
                rl_wd_write(w, n, RL_WD_DATA, wd[*served]);
            } else if (nw) {
                rl_wd_write(w, n, RL_WD_DATA, 0);
            } else {
                uint8_t v = rl_wd_read(w, n, RL_WD_DATA);
                *hash = (*hash ^ v) * 0x01000193u;
                (*nread)++;
            }
            (*served)++;
        }
        u = n;
    }
}

static uint64_t intrq_at;
static bool intrq_level;

static void on_intrq(void *user, uint64_t ns, bool level)
{
    (void)user;
    if (level && !intrq_level && !intrq_at)
        intrq_at = ns;
    intrq_level = level;
}

static unsigned boundary;

static uint64_t tolerance(rl_wd_model m)
{
    (void)m;
    return 1;
}

static void replay(const wd_mame_run *run)
{
    rl_floppy_image img;
    make_disk(&img, run->disk == DISK_MFM);
    rl_floppy_drive d;
    rl_floppy_drive_init(&d, run->two_sided ? &rl_floppy_525_ds40 : &rl_floppy_525_ss40, 1);
    rl_floppy_drive_set_timing(&d, 0, 200000002980ull, 200000000u);
    rl_wd *w = rl_wd_new(run->model, run->clock, 1);
    rl_wd_callbacks(w, NULL, on_intrq, NULL);
    rl_wd_reset(w, 0);
    rl_floppy_drive_insert(&d, 0, &img);
    rl_wd_set_single_density(w, 0, run->fm);
    if (run->model == RL_WD_FD1771)
        rl_wd_set_ready_line(w, 0, false);
    rl_wd_set_drive(w, run->motor_t, &d);
    if (run->model != RL_WD_WD1772)
        rl_floppy_mon_w(&d, run->motor_t, true);
    bool skip = false;
    for (unsigned i = 0; i < run->count; i++) {
        const wd_mame_step *s = &run->steps[i];
        if (s->kind == 1) {
            rl_wd_write(w, s->t, s->arg, s->value);
        } else if (s->kind == 2) {
            uint8_t v = rl_wd_read(w, s->t, s->arg);
            if (!skip && v != s->value) {
                fprintf(stderr, "%s step %u: register %u at %llu read %02X, MAME %02X\n", run->name, i, s->arg,
                        (unsigned long long)s->t, v, s->value);
                CHECK(v == s->value);
            }
        } else {
            uint64_t end = i + 1 < run->count ? run->steps[i + 1].t : s->t + 3000000000ull;
            intrq_at = 0;
            rl_wd_write(w, s->t, RL_WD_COMMAND, s->value);
            uint32_t served = 0, nread = 0, hash = 0x811C9DC5u;
            serve(w, s->t, end, run->wdata + s->woff, s->nw, &served, &nread, &hash);
            rl_wd_run(w, end);
            skip = s->kind == 3;
            if (skip)
                continue;
            if (s->intrq) {
                uint64_t window = s->nr ? 2 * (uint64_t)s->arg : s->arg;
                uint64_t lo = s->intrq - window + 1 - tolerance(run->model), hi = s->intrq + tolerance(run->model);
                if (intrq_at < lo || intrq_at > hi)
                    fprintf(stderr, "%s cmd %02X at %llu: INTRQ %llu, MAME saw it by %llu\n", run->name, s->value,
                            (unsigned long long)s->t, (unsigned long long)intrq_at, (unsigned long long)s->intrq);
                CHECK(intrq_at >= lo && intrq_at <= hi);
            }
            bool same = served == s->drqs && nread == s->nr && hash == s->hash;
            bool edge = s->edge || (intrq_at && intrq_at >= last_drq && intrq_at - last_drq < s->arg);
            bool last_byte = edge && (s->nr ? nread + 1 == s->nr && hash == s->hash_short && served + 1 == s->drqs
                                            : served == s->drqs + 1 || served + 1 == s->drqs);
            if (!same)
                fprintf(stderr, "%s cmd %02X at %llu: %u DRQs %u reads hash %08X, MAME %u %u %08X%s\n", run->name,
                        s->value, (unsigned long long)s->t, served, nread, hash, s->drqs, s->nr, s->hash,
                        last_byte ? " (last DRQ and INTRQ within one poll: counted as the known boundary case)" : "");
            if (last_byte)
                boundary++;
            CHECK(same || last_byte);
        }
    }
    rl_wd_free(w);
    rl_floppy_drive_free(&d);
    for (unsigned c = 0; c < CYLS; c++)
        free(img.tracks[c].cells);
    free(img.tracks);
}

TEST(wd_matches_mame_wd_fdc_on_every_command_of_the_oracle_scripts)
{
    for (unsigned i = 0; i < sizeof wd_mame_runs / sizeof wd_mame_runs[0]; i++)
        replay(&wd_mame_runs[i]);
    CHECK(boundary == 6);
}
