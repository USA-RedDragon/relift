/**
 * @file render.c
 * @brief Sector-list tracks to flux cells, one revolution at a time. A
 * port of MAME's floppy_image_format_t level writers and
 * generate_track_from_levels (src/lib/formats/flopimg.cpp) and of the
 * Pasti track builders wd_generate_track_from_sectors_only and
 * wd_generate_track_from_sectors_and_track (src/lib/formats/pasti_dsk.cpp),
 * both BSD-3-Clause, Olivier Galibert; see NOTICE.
 */
#include "floppy.h"

#include <stdlib.h>
#include <string.h>

#define LV_0 (4u << 28)
#define LV_1 (5u << 28)
#define LV_MASK 0xF0000000u
#define LV_TIME 0x0FFFFFFFu

typedef struct {
    uint32_t *v;
    size_t n, cap;
    bool bad;
} levels;

static void bit_w(levels *b, bool bit, uint32_t size)
{
    if (b->n == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 4096;
        uint32_t *v = realloc(b->v, cap * sizeof *v);
        if (!v) {
            b->bad = true;
            return;
        }
        b->v = v;
        b->cap = cap;
    }
    b->v[b->n++] = (bit ? LV_1 : LV_0) | (size & LV_TIME);
}

static bool last_bit(const levels *b) { return b->n && (b->v[b->n - 1] & LV_MASK) == LV_1; }

static void raw_w(levels *b, int n, uint32_t val, uint32_t size)
{
    for (int i = n - 1; i >= 0; i--)
        bit_w(b, (val >> i) & 1, size);
}

static void mfm_w(levels *b, int n, uint32_t val, uint32_t size)
{
    bool prec = last_bit(b);
    for (int i = n - 1; i >= 0; i--) {
        bool bit = (val >> i) & 1;
        bit_w(b, !(prec || bit), size);
        bit_w(b, bit, size);
        prec = bit;
    }
}

static void fm_w(levels *b, int n, uint32_t val, uint32_t size)
{
    for (int i = n - 1; i >= 0; i--) {
        bit_w(b, true, size);
        bit_w(b, (val >> i) & 1, size);
    }
}

static void fm_mark(levels *b, uint8_t clock, uint8_t data, uint32_t size)
{
    for (int i = 7; i >= 0; i--) {
        bit_w(b, (clock >> i) & 1, size);
        bit_w(b, (data >> i) & 1, size);
    }
}

static void enc_w(levels *b, bool fm, uint8_t v, uint32_t size)
{
    if (fm)
        fm_w(b, 8, v, size);
    else
        mfm_w(b, 8, v, size);
}

static uint16_t crc_bytes(const uint8_t *data, size_t size, uint16_t crc1)
{
    uint32_t crc = crc1;
    for (size_t i = 0; i < size; i++) {
        crc = (crc << 8) ^ ((uint32_t)data[i] << 16);
        if (crc & 0x800000)
            crc ^= 0x881080;
        if (crc & 0x400000)
            crc ^= 0x440840;
        if (crc & 0x200000)
            crc ^= 0x220420;
        if (crc & 0x100000)
            crc ^= 0x110210;
        if (crc & 0x080000)
            crc ^= 0x088108;
        if (crc & 0x040000)
            crc ^= 0x044084;
        if (crc & 0x020000)
            crc ^= 0x022042;
        if (crc & 0x010000)
            crc ^= 0x011021;
    }
    return (uint16_t)crc;
}

static uint32_t hash32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

static uint8_t sector_byte(const rl_floppy_sector *s, uint64_t rev, uint64_t seed, unsigned idx, uint32_t i)
{
    unsigned copy = s->copies > 1 ? (unsigned)(rev % s->copies) : 0;
    uint8_t v = i < s->length ? s->data[(size_t)copy * s->length + i] : 0;
    if (s->fuzzy && i < s->length && s->fuzzy[i]) {
        uint32_t h = hash32((uint32_t)seed ^ hash32((uint32_t)(seed >> 32) ^ hash32((uint32_t)rev ^ hash32(idx * 0x10001u + i))));
        v = (uint8_t)((v & ~s->fuzzy[i]) | (h & s->fuzzy[i]));
    }
    return v;
}

static uint16_t sector_crc(const rl_floppy_sector *s, uint64_t rev, uint32_t size, bool fm, uint8_t mark)
{
    unsigned copy = s->copies > 1 ? (unsigned)(rev % s->copies) : 0;
    static const uint8_t sync[4] = {0xA1, 0xA1, 0xA1, 0};
    uint16_t crc = fm ? 0xFFFF : crc_bytes(sync, 3, 0xFFFF);
    crc = crc_bytes(&mark, 1, crc);
    uint32_t have = s->length < size ? s->length : size;
    crc = crc_bytes(s->data + (size_t)copy * s->length, have, crc);
    for (uint32_t i = have; i < size; i++) {
        static const uint8_t zero = 0;
        crc = crc_bytes(&zero, 1, crc);
    }
    if (s->flags & RL_FLOPPY_DATA_CRC)
        crc ^= 0x5A5A;
    return crc;
}

static uint32_t timed(uint32_t cell, uint16_t read_time)
{
    if (!read_time)
        return cell;
    uint64_t c = ((uint64_t)cell * read_time + 8192) / 16384;
    return c ? (uint32_t)c : 1;
}

static void sync_w(levels *b, bool fm, uint32_t size)
{
    for (int i = 0; i < (fm ? 6 : 12); i++)
        enc_w(b, fm, 0x00, size);
}

static void mark_w(levels *b, bool fm, uint8_t mark, uint32_t size)
{
    if (fm) {
        fm_mark(b, mark == 0xFC ? 0xD7 : 0xC7, mark, size);
        return;
    }
    uint16_t sync = mark == 0xFC ? 0x5224 : 0x4489;
    raw_w(b, 16, sync, size);
    raw_w(b, 16, sync, size);
    raw_w(b, 16, sync, size);
    mfm_w(b, 8, mark, size);
}

static void id_w(levels *b, const rl_floppy_sector *s, bool fm, uint32_t size)
{
    uint8_t id[5] = {0xFE, s->c, s->h, s->r, s->n};
    static const uint8_t sync[3] = {0xA1, 0xA1, 0xA1};
    uint16_t crc = crc_bytes(id, 5, fm ? 0xFFFF : crc_bytes(sync, 3, 0xFFFF));
    if (s->flags & RL_FLOPPY_ID_CRC)
        crc ^= 0x5A5A;
    mark_w(b, fm, 0xFE, size);
    for (int i = 1; i < 5; i++)
        enc_w(b, fm, id[i], size);
    enc_w(b, fm, (uint8_t)(crc >> 8), size);
    enc_w(b, fm, (uint8_t)crc, size);
}

static void data_w(levels *b, const rl_floppy_sector *s, unsigned idx, uint64_t rev, uint64_t seed, bool fm,
                   uint32_t size)
{
    uint8_t mark = (s->flags & RL_FLOPPY_DELETED) ? 0xF8 : 0xFB;
    uint32_t n = s->length;
    mark_w(b, fm, mark, size);
    for (uint32_t i = 0; i < n; i++)
        enc_w(b, fm, sector_byte(s, rev, seed, idx, i), size);
    uint16_t crc = sector_crc(s, rev, n, fm, mark);
    enc_w(b, fm, (uint8_t)(crc >> 8), size);
    enc_w(b, fm, (uint8_t)crc, size);
}

static uint64_t level_time(const levels *b)
{
    uint64_t t = 0;
    for (size_t i = 0; i < b->n; i++)
        t += b->v[i] & LV_TIME;
    return t;
}

static void fill_w(levels *b, bool fm, uint8_t v, unsigned n, uint32_t size)
{
    for (unsigned i = 0; i < n; i++)
        enc_w(b, fm, v, size);
}

static void sectors_only(levels *b, const rl_floppy_sector_track *t, uint64_t rev, uint64_t seed, bool minimal,
                         bool *placed)
{
    bool fm = t->encoding == RL_FLOPPY_FM;
    uint32_t cell = t->cell;
    uint8_t filler = t->filler;
    *placed = false;
    if (!minimal) {
        fill_w(b, fm, filler, t->gap4a, cell);
        if (t->gap1) {
            sync_w(b, fm, cell);
            mark_w(b, fm, 0xFC, cell);
            fill_w(b, fm, filler, t->gap1, cell);
        }
    }
    for (unsigned i = 0; i < t->count && !b->bad; i++) {
        const rl_floppy_sector *s = &t->sectors[i];
        bool sfm = fm || (s->flags & RL_FLOPPY_SECTOR_FM);
        uint32_t size = timed(sfm && !fm ? cell * 2 : cell, s->read_time);
        if (s->position >= 0) {
            *placed = true;
            uint64_t target = (uint64_t)(uint32_t)s->position / 8;
            uint64_t per_byte = (uint64_t)cell * 16;
            uint64_t now = level_time(b) / per_byte;
            unsigned sync_len = sfm ? 6 : 12;
            while (now + sync_len < target && !b->bad) {
                enc_w(b, fm, filler, cell);
                now++;
            }
            while (now < target && !b->bad) {
                enc_w(b, fm, 0x00, cell);
                now++;
            }
        } else {
            sync_w(b, sfm, size);
        }
        if (s->flags & RL_FLOPPY_NO_IDAM)
            fill_w(b, sfm, filler, 7, size);
        else
            id_w(b, s, sfm, size);
        fill_w(b, sfm, filler, minimal ? (sfm ? 11u : 22u) : t->gap2, size);
        if (!(s->flags & RL_FLOPPY_NO_DAM)) {
            sync_w(b, sfm, size);
            data_w(b, s, i, rev, seed, sfm, size);
        }
        fill_w(b, sfm, filler, minimal ? 1u : t->gap3, size);
    }
}

typedef struct {
    int hstart, hend, dstart, dend;
    bool hsynced, dsynced;
} sect_info;

static uint16_t byte_to_mfm(uint8_t data, bool context)
{
    static const uint8_t expand[32] = {
        0xaa, 0xa9, 0xa4, 0xa5, 0x92, 0x91, 0x94, 0x95, 0x4a, 0x49, 0x44, 0x45, 0x52, 0x51, 0x54, 0x55,
        0x2a, 0x29, 0x24, 0x25, 0x12, 0x11, 0x14, 0x15, 0x4a, 0x49, 0x44, 0x45, 0x52, 0x51, 0x54, 0x55,
    };
    return (uint16_t)((expand[(data >> 4) | (context ? 16 : 0)] << 8) | expand[data & 0x1f]);
}

static void match_mfm_data(const uint8_t *td, int tsize, int tpos, const uint8_t *data, int size, uint8_t context,
                           int *bcount, int *tend, bool *synced)
{
    uint16_t shift = byte_to_mfm(context, true);
    int bc = 0, bc_phase = 0, bi = 0;
    uint8_t dbyte = 0;
    bool ds_phase = false;
    uint16_t inshift = byte_to_mfm(data[bi++], shift & 1);
    *synced = false;
    for (;;) {
        int bit = (inshift >> (15 - bc)) & 1;
        shift = (uint16_t)((shift << 1) | bit);
        if (ds_phase)
            dbyte = (uint8_t)((dbyte << 1) | bit);
        ds_phase = !ds_phase;
        bc++;
        if (shift == 0x4489 || shift == 0x5224) {
            bc_phase = 16 - bc;
            ds_phase = false;
        }
        if (!((bc_phase + bc) & 15)) {
            if (dbyte != td[tpos++]) {
                *bcount = bi - 1;
                *tend = tpos - 1;
                return;
            }
            if (tpos == tsize)
                tpos = 0;
            if (bi == size) {
                *bcount = bi;
                *tend = tpos;
                *synced = bc_phase == 0;
                return;
            }
        }
        if (bc == 16) {
            inshift = byte_to_mfm(data[bi++], shift & 1);
            bc = 0;
        }
    }
}

static void match_raw_data(const uint8_t *td, int tsize, int tpos, const uint8_t *data, int size, int *bcount,
                           int *tend)
{
    *tend = tpos;
    for (*bcount = 0; *bcount != size; (*bcount)++) {
        if (data[*bcount] != td[*tend])
            return;
        (*tend)++;
        if (*tend == tsize)
            *tend = 0;
    }
}

static void map_sectors(const uint8_t *td, int tsize, const uint8_t (*ids)[6], const uint8_t *const *datas, int count,
                        sect_info *si)
{
    for (int i = 0; i < count; i++) {
        si[i].hstart = si[i].hend = si[i].dstart = si[i].dend = -1;
        si[i].hsynced = si[i].dsynced = false;
    }
    for (int i = 0; i != tsize; i++) {
        if (!(td[i] == 0xa1 && td[(i + 1) % tsize] == 0xa1 && (td[(i + 2) % tsize] == 0xfe || td[(i + 2) % tsize] == 0xff)))
            continue;
        uint8_t hbyte = td[(i + 2) % tsize];
        int hpos = (i + 3) % tsize;
        bool synced = false;
        int bcount = 0, tend = 0, best_bcount = 0, best_j = 0, j;
        for (j = 0; j != count; j++) {
            match_mfm_data(td, tsize, hpos, ids[j], 6, hbyte, &bcount, &tend, &synced);
            if (bcount > best_bcount) {
                best_bcount = bcount;
                best_j = j;
            }
            if (bcount == 6)
                break;
            match_raw_data(td, tsize, hpos, ids[j], 6, &bcount, &tend);
            if (bcount > best_bcount) {
                best_bcount = bcount;
                best_j = j;
            }
            if (bcount == 6) {
                synced = true;
                break;
            }
        }
        j = best_j;
        if (best_bcount < 4)
            continue;
        si[j].hstart = hpos - 4;
        si[j].hend = tend + (6 - bcount);
        si[j].hsynced = synced;
        int dpos = -1;
        if (datas[j])
            for (int k = 35; k < 45; k++) {
                if (td[(hpos + k) % tsize] == 0xa1 && td[(hpos + k + 1) % tsize] == 0xa1 && td[(hpos + k + 2) % tsize] >= 0xfa &&
                    td[(hpos + k + 2) % tsize] <= 0xfd) {
                    dpos = (hpos + k + 3) % tsize;
                    break;
                }
            }
        if (dpos == -1)
            continue;
        int bcount2, tend2;
        uint8_t dhbyte = td[(dpos + tsize - 1) % tsize];
        int ssize = 128 << (ids[j][3] & 3);
        match_mfm_data(td, tsize, dpos, datas[j], ssize, dhbyte, &bcount, &tend, &synced);
        if (bcount < ssize) {
            match_raw_data(td, tsize, dpos, datas[j], ssize, &bcount2, &tend2);
            if (bcount2 > bcount) {
                bcount = bcount2;
                tend = tend2;
                if (bcount == ssize)
                    synced = true;
            }
        }
        uint16_t crc = crc_bytes(datas[j], (size_t)ssize, crc_bytes(td + ((dpos + tsize - 1) % tsize), 1, 0xcdb4));
        if (synced && td[tend] == (crc >> 8) && td[(tend + 1) % tsize] == (crc & 0xff)) {
            tend = (tend + 2) % tsize;
            bcount += 2;
        }
        si[j].dstart = dpos - 4;
        si[j].dend = tend + (ssize + 2 - bcount);
        si[j].dsynced = synced;
    }
}

static void unsynced_gap(levels *b, const uint8_t *td, int tstart, int tend, uint32_t cell)
{
    for (int i = tstart; i != tend;) {
        uint8_t v = td[i];
        int j;
        for (j = i + 1; j != tend && td[j] == v; j++) {
        }
        int size = j - i;
        if (size < 4) {
            mfm_w(b, 8, v, cell);
            i++;
            continue;
        }
        if (v == 0xff || v == 0x00)
            v = 0;
        else if (v == 0x4e || v == 0x21 || v == 0x9c || v == 0x42 || v == 0x39 || v == 0x84 || v == 0x72 || v == 0x09 ||
                 v == 0xe4 || v == 0x12 || v == 0xc9 || v == 0x24 || v == 0x93 || v == 0x48 || v == 0x27 || v == 0x90)
            v = 0x4e;
        if ((v == 0 || v == 0x4e) && j != tend)
            size++;
        for (j = 0; j != size; j++)
            mfm_w(b, 8, v, cell);
        i += size;
    }
}

static void synced_gap(levels *b, const uint8_t *td, int tstart, int tend, uint32_t cell)
{
    for (int i = tstart; i != tend; i++) {
        uint8_t v = td[i];
        bool last_is_sync = b->n && (b->v[b->n - 1] & 0x1f) == 10;
        if ((v == 0x14 || v == 0xa1 || v == 0xc2) && i + 2 < tend && td[i + 1] == 0xa1 && td[i + 2] == 0xa1) {
            raw_w(b, 16, 0x4489, cell);
            raw_w(b, 16, 0x4489, cell);
            raw_w(b, 16, 0x4489, cell);
            i += 2;
        } else if (b->n && i != tend - 1 &&
                   (((v == 0x14 || v == 0xc2) && last_is_sync) || (v == 0xa1 && !last_is_sync)))
            raw_w(b, 16, 0x4489, cell);
        else if (i != tend - 1 && (v == 0x14 || v == 0xc2))
            raw_w(b, 16, 0x5224, cell);
        else
            mfm_w(b, 8, v, cell);
    }
}

static void gap_w(levels *b, const uint8_t *td, int tstart, int tend, bool synced, uint32_t cs, uint32_t ce)
{
    size_t spos = b->n;
    if (!synced) {
        int sync = -1;
        for (int i = tstart; sync == -1 && i != tend; i++)
            if (td[i] == 0x14 || td[i] == 0xa1 || td[i] == 0xc2)
                sync = i;
        if (sync == -1)
            sync = tend;
        unsynced_gap(b, td, tstart, sync, cs);
        tstart = sync;
    }
    if (tstart != tend)
        synced_gap(b, td, tstart, tend, cs);
    if (ce != cs && b->n > spos) {
        int64_t total = 0, cur = 0;
        for (size_t i = spos; i != b->n; i++)
            total += b->v[i] & LV_TIME;
        for (size_t i = spos; i != b->n; i++) {
            cur += b->v[i] & LV_TIME;
            b->v[i] = (b->v[i] & LV_MASK) | (uint32_t)(cur * ((int64_t)ce - (int64_t)cs) / total + cs);
        }
    }
}

static bool sectors_and_track(levels *b, const rl_floppy_sector_track *t, uint64_t rev, uint64_t seed)
{
    int tsize = (int)t->raw_len;
    const uint8_t *td = t->raw;
    int count = t->count;
    if (count > 256 || tsize <= 0)
        return false;
    uint8_t ids[256][6];
    const uint8_t *datas[256];
    uint8_t *buf[256];
    sect_info si[256];
    memset(buf, 0, sizeof buf);
    bool ok = true;
    for (int i = 0; i < count; i++) {
        const rl_floppy_sector *s = &t->sectors[i];
        uint8_t id[5] = {0xFE, s->c, s->h, s->r, s->n};
        static const uint8_t sync[3] = {0xA1, 0xA1, 0xA1};
        uint16_t crc = crc_bytes(id, 5, crc_bytes(sync, 3, 0xFFFF));
        if (s->flags & RL_FLOPPY_ID_CRC)
            crc ^= 0x5A5A;
        ids[i][0] = s->c;
        ids[i][1] = s->h;
        ids[i][2] = s->r;
        ids[i][3] = s->n;
        ids[i][4] = (uint8_t)(crc >> 8);
        ids[i][5] = (uint8_t)crc;
        datas[i] = NULL;
        if (!(s->flags & RL_FLOPPY_NO_DAM)) {
            uint32_t ss = 128u << (s->n & 3);
            buf[i] = malloc(ss);
            if (!buf[i]) {
                ok = false;
                break;
            }
            for (uint32_t k = 0; k < ss; k++)
                buf[i][k] = sector_byte(s, rev, seed, (unsigned)i, k);
            datas[i] = buf[i];
        }
    }
    if (ok) {
        map_sectors(td, tsize, (const uint8_t(*)[6])ids, datas, count, si);
        if (count && si[count - 1].dend != -1 && si[count - 1].dend < si[count - 1].hstart)
            ok = false;
    }
    if (ok && count) {
        for (int i = 0; i < count; i++)
            if (si[i].hstart < 0)
                ok = false;
    }
    if (ok && count) {
        uint32_t cell = timed(t->cell, t->sectors[0].read_time);
        gap_w(b, td, 0, si[0].hstart, false, cell, cell);
        for (int i = 0; i != count && ok; i++) {
            sect_info *s = &si[i];
            const rl_floppy_sector *sec = &t->sectors[i];
            if (i + 1 != count && s->dstart != -1 && si[i + 1].hstart < s->dend) {
                ok = false;
                break;
            }
            uint32_t ncell = timed(t->cell, t->sectors[i + 1 != count ? i + 1 : 0].read_time);
            raw_w(b, 16, 0x4489, cell);
            raw_w(b, 16, 0x4489, cell);
            raw_w(b, 16, 0x4489, cell);
            mfm_w(b, 8, td[s->hstart + 3], cell);
            for (int k = 0; k != 6; k++)
                mfm_w(b, 8, ids[i][k], cell);
            int next = i == count - 1 ? tsize : si[i + 1].hstart;
            if (s->dstart == -1) {
                gap_w(b, td, s->hend, next, s->hsynced, cell, ncell);
            } else {
                gap_w(b, td, s->hend, s->dstart, s->hsynced, cell, cell);
                raw_w(b, 16, 0x4489, cell);
                raw_w(b, 16, 0x4489, cell);
                raw_w(b, 16, 0x4489, cell);
                uint8_t mark = td[s->dstart + 3];
                mfm_w(b, 8, mark, cell);
                uint32_t ss = 128u << (sec->n & 3);
                for (uint32_t k = 0; k < ss; k++)
                    mfm_w(b, 8, buf[i][k], cell);
                static const uint8_t sync[3] = {0xA1, 0xA1, 0xA1};
                uint16_t crc = crc_bytes(buf[i], ss, crc_bytes(&mark, 1, crc_bytes(sync, 3, 0xFFFF)));
                if (sec->flags & RL_FLOPPY_DATA_CRC)
                    crc ^= 0x5A5A;
                mfm_w(b, 8, crc >> 8, cell);
                mfm_w(b, 8, crc & 0xff, cell);
                gap_w(b, td, s->dend, next, s->dsynced, cell, ncell);
            }
            cell = ncell;
        }
    } else if (ok) {
        gap_w(b, td, 0, tsize, false, t->cell, t->cell);
    }
    for (int i = 0; i < count; i++)
        free(buf[i]);
    return ok && !b->bad;
}

static bool to_cells(rl_floppy_track *t, const levels *b, uint64_t total)
{
    size_t ones = 0;
    for (size_t i = 0; i < b->n; i++)
        if ((b->v[i] & LV_MASK) == LV_1)
            ones++;
    if (t->capacity < ones + 1) {
        uint32_t *c = realloc(t->capacity ? t->cells : NULL, (ones + 1) * sizeof *c);
        if (!c)
            return false;
        t->cells = c;
        t->capacity = (uint32_t)(ones + 1);
    }
    uint64_t at = 0;
    uint32_t n = 0;
    for (size_t i = 0; i < b->n; i++) {
        uint32_t time = b->v[i] & LV_TIME;
        if ((b->v[i] & LV_MASK) == LV_1) {
            uint64_t pos = (uint64_t)RL_FLOPPY_ROTATION * (at + (time >> 1)) / total;
            if (pos >= RL_FLOPPY_ROTATION)
                break;
            t->cells[n++] = RL_FLOPPY_MG_F | (uint32_t)pos;
        }
        at += time;
    }
    t->count = n;
    t->write_splice = 0;
    return true;
}

static bool weak(const rl_floppy_sector_track *s)
{
    for (unsigned i = 0; i < s->count; i++)
        if (s->sectors[i].copies > 1 || s->sectors[i].fuzzy)
            return true;
    return false;
}

const uint32_t *rl_floppy_render(rl_floppy_track *t, uint64_t rev, uint64_t seed, uint32_t *count)
{
    *count = 0;
    if (t->kind == RL_FLOPPY_TRACK_CELLS) {
        *count = t->count;
        return t->cells;
    }
    if (t->kind != RL_FLOPPY_TRACK_SECTORS)
        return NULL;
    if (t->render_valid && (t->render_rev == rev || !weak(&t->sec))) {
        *count = t->count;
        return t->cells;
    }
    levels b = {0};
    bool ok = false;
    uint64_t total = 0;
    if (t->sec.raw && t->sec.encoding == RL_FLOPPY_MFM) {
        ok = sectors_and_track(&b, &t->sec, rev, seed);
        total = level_time(&b);
    }
    if (!ok) {
        bool placed;
        b.n = 0;
        b.bad = false;
        sectors_only(&b, &t->sec, rev, seed, false, &placed);
        total = level_time(&b);
        if (!placed && total > RL_FLOPPY_ROTATION) {
            b.n = 0;
            sectors_only(&b, &t->sec, rev, seed, true, &placed);
            total = level_time(&b);
        }
        bool fm = t->sec.encoding == RL_FLOPPY_FM;
        while (!b.bad && level_time(&b) + (uint64_t)t->sec.cell * 16 <= RL_FLOPPY_ROTATION)
            enc_w(&b, fm, t->sec.filler, t->sec.cell);
        total = placed && level_time(&b) > RL_FLOPPY_ROTATION ? RL_FLOPPY_ROTATION : level_time(&b);
        if (total < RL_FLOPPY_ROTATION && placed)
            total = RL_FLOPPY_ROTATION;
        ok = !b.bad;
    }
    if (ok && total)
        ok = to_cells(t, &b, total);
    free(b.v);
    if (!ok)
        return NULL;
    t->render_valid = true;
    t->render_rev = rev;
    *count = t->count;
    return t->cells;
}

static uint32_t bits_from_cells(const uint32_t *c, uint32_t n, uint32_t cell, uint8_t *bits, uint32_t max)
{
    uint32_t nb = 0;
    uint32_t prev = 0;
    for (uint32_t i = 0; i < n && nb < max; i++) {
        if ((c[i] & RL_FLOPPY_MG_MASK) != RL_FLOPPY_MG_F)
            continue;
        uint32_t pos = c[i] & RL_FLOPPY_POS_MASK;
        uint32_t cells = (pos - prev + cell / 2) / cell;
        if (!cells)
            cells = 1;
        for (uint32_t k = 1; k < cells && nb < max; k++)
            bits[nb++] = 0;
        if (nb < max)
            bits[nb++] = 1;
        prev = pos;
    }
    return nb;
}

static uint16_t window16(const uint8_t *bits, uint32_t nb, uint32_t at)
{
    uint16_t v = 0;
    for (uint32_t i = 0; i < 16; i++)
        v = (uint16_t)((v << 1) | (at + i < nb ? bits[at + i] : 0));
    return v;
}

static uint8_t data_byte(const uint8_t *bits, uint32_t nb, uint32_t at)
{
    uint8_t v = 0;
    for (uint32_t i = 0; i < 8; i++)
        v = (uint8_t)((v << 1) | (at + 2 * i + 1 < nb ? bits[at + 2 * i + 1] : 0));
    return v;
}

static uint16_t crc_step(uint16_t crc, uint8_t b)
{
    crc ^= (uint16_t)(b << 8);
    for (int i = 0; i < 8; i++)
        crc = (uint16_t)(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
    return crc;
}

static bool find_mark(const uint8_t *bits, uint32_t nb, bool fm, uint32_t *at, uint8_t *mark, uint32_t limit)
{
    for (uint32_t i = *at; i + 16 <= nb && i < limit; i++) {
        if (fm) {
            uint16_t w = window16(bits, nb, i);
            uint8_t clock = 0, data = 0;
            for (int k = 0; k < 8; k++) {
                clock = (uint8_t)((clock << 1) | ((w >> (15 - 2 * k)) & 1));
                data = (uint8_t)((data << 1) | ((w >> (14 - 2 * k)) & 1));
            }
            if (clock == 0xC7 && (data == 0xFE || data == 0xFB || data == 0xF8 || data == 0xF9 || data == 0xFA)) {
                *mark = data;
                *at = i + 16;
                return true;
            }
        } else if (window16(bits, nb, i) == 0x4489 && window16(bits, nb, i + 16) == 0x4489 &&
                   window16(bits, nb, i + 32) == 0x4489) {
            *mark = data_byte(bits, nb, i + 48);
            *at = i + 64;
            return true;
        }
    }
    return false;
}

unsigned rl_floppy_track_sectors(rl_floppy_track *t, rl_floppy_encoding enc, uint32_t cell, rl_floppy_sector *out,
                                 unsigned max, uint8_t *buf, size_t buf_len)
{
    uint32_t n;
    const uint32_t *c = rl_floppy_render(t, t->render_valid ? t->render_rev : 0, 0, &n);
    if (!c || !n || !cell)
        return 0;
    uint32_t cap = RL_FLOPPY_ROTATION / cell + 64;
    uint8_t *bits = malloc(cap);
    if (!bits)
        return 0;
    uint32_t nb = bits_from_cells(c, n, cell, bits, cap);
    bool fm = enc == RL_FLOPPY_FM;
    static const uint8_t sync[3] = {0xA1, 0xA1, 0xA1};
    unsigned count = 0;
    size_t used = 0;
    uint32_t at = 0;
    uint8_t mark;
    while (count < max && find_mark(bits, nb, fm, &at, &mark, nb)) {
        if (mark != 0xFE)
            continue;
        uint8_t id[4];
        uint16_t crc = 0xFFFF;
        if (!fm)
            for (int k = 0; k < 3; k++)
                crc = crc_step(crc, sync[k]);
        crc = crc_step(crc, 0xFE);
        for (int k = 0; k < 4; k++) {
            id[k] = data_byte(bits, nb, at + 16u * (uint32_t)k);
            crc = crc_step(crc, id[k]);
        }
        uint16_t got = (uint16_t)(data_byte(bits, nb, at + 64) << 8 | data_byte(bits, nb, at + 80));
        rl_floppy_sector *s = &out[count];
        memset(s, 0, sizeof *s);
        s->c = id[0];
        s->h = id[1];
        s->r = id[2];
        s->n = id[3];
        s->copies = 1;
        s->position = -1;
        if (got != crc)
            s->flags |= RL_FLOPPY_ID_CRC;
        at += 96;
        uint32_t look = at + (fm ? 30u : 43u) * 16u;
        uint32_t dat = at;
        uint8_t dmark;
        if (!find_mark(bits, nb, fm, &dat, &dmark, look) || dmark == 0xFE) {
            s->flags |= RL_FLOPPY_NO_DAM;
            count++;
            continue;
        }
        uint32_t size = 128u << (s->n & 7);
        if (used + size > buf_len)
            break;
        if (dmark == 0xF8 || dmark == 0xF9)
            s->flags |= RL_FLOPPY_DELETED;
        crc = 0xFFFF;
        if (!fm)
            for (int k = 0; k < 3; k++)
                crc = crc_step(crc, sync[k]);
        crc = crc_step(crc, dmark);
        for (uint32_t k = 0; k < size; k++) {
            buf[used + k] = data_byte(bits, nb, dat + 16 * k);
            crc = crc_step(crc, buf[used + k]);
        }
        got = (uint16_t)(data_byte(bits, nb, dat + 16 * size) << 8 | data_byte(bits, nb, dat + 16 * size + 16));
        if (got != crc)
            s->flags |= RL_FLOPPY_DATA_CRC;
        s->data = buf + used;
        s->length = size;
        used += size;
        at = dat + 16 * (size + 2);
        count++;
    }
    free(bits);
    return count;
}
