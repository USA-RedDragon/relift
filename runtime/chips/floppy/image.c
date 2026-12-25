/**
 * @file image.c
 * @brief RLFLOPPY files: load, save, dirty-track save states and freeing.
 */
#include "floppy.h"

#include <stdlib.h>
#include <string.h>

#define HEADER_LEN 32u
#define TRACK_ENTRY 32u
#define SECTOR_ENTRY 28u

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static bool in_range(size_t len, uint64_t off, uint64_t n) { return off <= len && n <= len - off; }

static void free_track_cells(rl_floppy_track *t)
{
    if (t->capacity)
        free(t->cells);
    t->cells = NULL;
    t->count = 0;
    t->capacity = 0;
}

void rl_floppy_image_free(rl_floppy_image *img)
{
    if (img->tracks) {
        size_t n = (size_t)img->cylinders * img->heads;
        for (size_t i = 0; i < n; i++)
            free_track_cells(&img->tracks[i]);
    }
    free(img->tracks);
    free(img->arena);
    memset(img, 0, sizeof *img);
}

rl_floppy_track *rl_floppy_image_track(rl_floppy_image *img, unsigned cylinder, unsigned head)
{
    if (!img || !img->tracks || cylinder >= img->cylinders || head >= img->heads)
        return NULL;
    return &img->tracks[(size_t)cylinder * img->heads + head];
}

static bool load_sectors(rl_floppy_track *t, const uint8_t *e, const uint8_t *b, size_t len, rl_floppy_sector *sec)
{
    uint32_t count = rd16(e + 2);
    uint32_t table = rd32(e + 8);
    if (!in_range(len, table, (uint64_t)count * SECTOR_ENTRY))
        return false;
    t->sec.encoding = e[1] ? RL_FLOPPY_MFM : RL_FLOPPY_FM;
    t->sec.cell = rd32(e + 4);
    if (!t->sec.cell)
        return false;
    t->sec.count = (uint16_t)count;
    t->sec.sectors = sec;
    uint32_t raw = rd32(e + 12);
    t->sec.raw_len = rd32(e + 16);
    t->sec.raw_sync = rd32(e + 20);
    if (raw) {
        if (!in_range(len, raw, t->sec.raw_len))
            return false;
        t->sec.raw = b + raw;
    }
    t->sec.gap4a = e[24];
    t->sec.gap1 = e[25];
    t->sec.gap2 = e[26];
    t->sec.gap3 = e[27];
    t->sec.filler = e[28];
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *s = b + table + (size_t)i * SECTOR_ENTRY;
        rl_floppy_sector *o = &sec[i];
        o->c = s[0];
        o->h = s[1];
        o->r = s[2];
        o->n = s[3];
        o->flags = s[4];
        o->copies = s[5] ? s[5] : 1;
        o->read_time = rd16(s + 6);
        o->position = (int32_t)rd32(s + 8);
        o->length = rd32(s + 12);
        uint32_t data = rd32(s + 16);
        uint32_t fuzzy = rd32(s + 20);
        o->st1 = s[24];
        o->st2 = s[25];
        if (!in_range(len, data, (uint64_t)o->length * o->copies))
            return false;
        o->data = b + data;
        o->fuzzy = NULL;
        if (fuzzy) {
            if (!in_range(len, fuzzy, o->length))
                return false;
            o->fuzzy = b + fuzzy;
        }
    }
    return true;
}

bool rl_floppy_image_load(rl_floppy_image *img, const uint8_t *bytes, size_t len)
{
    memset(img, 0, sizeof *img);
    if (len < HEADER_LEN || memcmp(bytes, "RLFLOPPY", 8) || rd32(bytes + 8) != 1)
        return false;
    uint16_t cyl = rd16(bytes + 12);
    uint8_t heads = bytes[14];
    uint32_t table = rd32(bytes + 20);
    if (!cyl || cyl > RL_FLOPPY_MAX_CYLINDERS || heads < 1 || heads > RL_FLOPPY_MAX_HEADS || bytes[15] > 3)
        return false;
    size_t n = (size_t)cyl * heads;
    if (!in_range(len, table, n * TRACK_ENTRY))
        return false;
    size_t nsec = 0;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *e = bytes + table + i * TRACK_ENTRY;
        if (e[0] > 2)
            return false;
        if (e[0] == RL_FLOPPY_TRACK_SECTORS)
            nsec += rd16(e + 2);
    }
    size_t aligned = (len + 7) & ~(size_t)7;
    uint8_t *arena = malloc(aligned + nsec * sizeof(rl_floppy_sector) + 8);
    rl_floppy_track *tracks = calloc(n, sizeof *tracks);
    if (!arena || !tracks) {
        free(arena);
        free(tracks);
        return false;
    }
    memcpy(arena, bytes, len);
    rl_floppy_sector *sec = (rl_floppy_sector *)(void *)(arena + aligned);
    img->cylinders = cyl;
    img->heads = heads;
    img->form = (rl_floppy_form)bytes[15];
    img->write_protected = rd32(bytes + 16) & 1;
    img->rpm = rd16(bytes + 24) ? rd16(bytes + 24) : 300;
    img->tracks = tracks;
    img->arena = arena;
    img->arena_len = len;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *e = arena + table + i * TRACK_ENTRY;
        rl_floppy_track *t = &tracks[i];
        t->kind = (rl_floppy_track_kind)e[0];
        if (t->kind == RL_FLOPPY_TRACK_CELLS) {
            uint32_t off = rd32(e + 8);
            uint32_t cnt = rd32(e + 12);
            if (!in_range(len, off, (uint64_t)cnt * 4) || (off & 3)) {
                rl_floppy_image_free(img);
                return false;
            }
            uint32_t *cells = malloc((size_t)cnt * 4 + 4);
            if (!cells) {
                rl_floppy_image_free(img);
                return false;
            }
            uint32_t prev = 0;
            for (uint32_t k = 0; k < cnt; k++) {
                cells[k] = rd32(arena + off + (size_t)k * 4);
                uint32_t p = cells[k] & RL_FLOPPY_POS_MASK;
                if (p >= RL_FLOPPY_ROTATION || (k && p < prev)) {
                    free(cells);
                    rl_floppy_image_free(img);
                    return false;
                }
                prev = p;
            }
            t->cells = cells;
            t->count = cnt;
            t->capacity = cnt + 1;
            t->write_splice = rd32(e + 16);
        } else if (t->kind == RL_FLOPPY_TRACK_SECTORS) {
            if (!load_sectors(t, e, arena, len, sec)) {
                rl_floppy_image_free(img);
                return false;
            }
            sec += t->sec.count;
        }
    }
    return true;
}

static size_t track_payload(const rl_floppy_track *t)
{
    if (t->kind == RL_FLOPPY_TRACK_CELLS || (t->kind == RL_FLOPPY_TRACK_SECTORS && t->dirty))
        return (size_t)t->count * 4;
    if (t->kind != RL_FLOPPY_TRACK_SECTORS)
        return 0;
    size_t n = (size_t)t->sec.count * SECTOR_ENTRY + t->sec.raw_len;
    for (unsigned i = 0; i < t->sec.count; i++) {
        const rl_floppy_sector *s = &t->sec.sectors[i];
        n += (size_t)s->length * s->copies + (s->fuzzy ? s->length : 0);
    }
    return (n + 3) & ~(size_t)3;
}

size_t rl_floppy_image_size(const rl_floppy_image *img)
{
    size_t n = (size_t)img->cylinders * img->heads;
    size_t total = HEADER_LEN + n * TRACK_ENTRY;
    for (size_t i = 0; i < n; i++)
        total += track_payload(&img->tracks[i]);
    return total;
}

size_t rl_floppy_image_save(const rl_floppy_image *img, uint8_t *out, size_t len)
{
    size_t need = rl_floppy_image_size(img);
    if (len < need)
        return 0;
    memset(out, 0, need);
    memcpy(out, "RLFLOPPY", 8);
    wr32(out + 8, 1);
    wr16(out + 12, img->cylinders);
    out[14] = img->heads;
    out[15] = (uint8_t)img->form;
    wr32(out + 16, img->write_protected ? 1u : 0u);
    wr32(out + 20, HEADER_LEN);
    wr16(out + 24, img->rpm);
    size_t n = (size_t)img->cylinders * img->heads;
    size_t at = HEADER_LEN + n * TRACK_ENTRY;
    for (size_t i = 0; i < n; i++) {
        const rl_floppy_track *t = &img->tracks[i];
        uint8_t *e = out + HEADER_LEN + i * TRACK_ENTRY;
        bool cells = t->kind == RL_FLOPPY_TRACK_CELLS || (t->kind == RL_FLOPPY_TRACK_SECTORS && t->dirty);
        if (cells) {
            e[0] = RL_FLOPPY_TRACK_CELLS;
            wr32(e + 8, (uint32_t)at);
            wr32(e + 12, t->count);
            wr32(e + 16, t->write_splice);
            for (uint32_t k = 0; k < t->count; k++, at += 4)
                wr32(out + at, t->cells[k]);
            continue;
        }
        if (t->kind != RL_FLOPPY_TRACK_SECTORS)
            continue;
        const rl_floppy_sector_track *s = &t->sec;
        e[0] = RL_FLOPPY_TRACK_SECTORS;
        e[1] = s->encoding == RL_FLOPPY_MFM;
        wr16(e + 2, s->count);
        wr32(e + 4, s->cell);
        wr32(e + 8, (uint32_t)at);
        e[24] = (uint8_t)s->gap4a;
        e[25] = (uint8_t)s->gap1;
        e[26] = (uint8_t)s->gap2;
        e[27] = (uint8_t)s->gap3;
        e[28] = s->filler;
        size_t table = at;
        at += (size_t)s->count * SECTOR_ENTRY;
        if (s->raw) {
            wr32(e + 12, (uint32_t)at);
            wr32(e + 16, s->raw_len);
            wr32(e + 20, s->raw_sync);
            memcpy(out + at, s->raw, s->raw_len);
            at += s->raw_len;
        }
        for (unsigned k = 0; k < s->count; k++) {
            const rl_floppy_sector *x = &s->sectors[k];
            uint8_t *se = out + table + (size_t)k * SECTOR_ENTRY;
            se[0] = x->c;
            se[1] = x->h;
            se[2] = x->r;
            se[3] = x->n;
            se[4] = x->flags;
            se[5] = x->copies;
            wr16(se + 6, x->read_time);
            wr32(se + 8, (uint32_t)x->position);
            wr32(se + 12, x->length);
            se[24] = x->st1;
            se[25] = x->st2;
            size_t dl = (size_t)x->length * x->copies;
            wr32(se + 16, (uint32_t)at);
            memcpy(out + at, x->data, dl);
            at += dl;
            if (x->fuzzy) {
                wr32(se + 20, (uint32_t)at);
                memcpy(out + at, x->fuzzy, x->length);
                at += x->length;
            }
        }
        at = (at + 3) & ~(size_t)3;
    }
    return need;
}

static bool written(const rl_floppy_track *t)
{
    return t->dirty && (t->kind == RL_FLOPPY_TRACK_CELLS || t->kind == RL_FLOPPY_TRACK_SECTORS);
}

size_t rl_floppy_image_dirty_size(const rl_floppy_image *img)
{
    size_t total = 4;
    size_t n = (size_t)img->cylinders * img->heads;
    for (size_t i = 0; i < n; i++)
        if (written(&img->tracks[i]))
            total += 12 + (size_t)img->tracks[i].count * 4;
    return total;
}

size_t rl_floppy_image_dirty_save(const rl_floppy_image *img, uint8_t *out, size_t len)
{
    size_t need = rl_floppy_image_dirty_size(img);
    if (len < need)
        return 0;
    size_t n = (size_t)img->cylinders * img->heads;
    uint32_t tracks = 0;
    size_t at = 4;
    for (size_t i = 0; i < n; i++) {
        const rl_floppy_track *t = &img->tracks[i];
        if (!written(t))
            continue;
        tracks++;
        wr32(out + at, (uint32_t)i);
        wr32(out + at + 4, t->write_splice);
        wr32(out + at + 8, t->count);
        at += 12;
        for (uint32_t k = 0; k < t->count; k++, at += 4)
            wr32(out + at, t->cells[k]);
    }
    wr32(out, tracks);
    return need;
}

bool rl_floppy_image_dirty_load(rl_floppy_image *img, const uint8_t *in, size_t len)
{
    if (len < 4)
        return false;
    uint32_t tracks = rd32(in);
    size_t n = (size_t)img->cylinders * img->heads;
    size_t at = 4;
    for (uint32_t k = 0; k < tracks; k++) {
        if (!in_range(len, at, 12))
            return false;
        uint32_t idx = rd32(in + at);
        uint32_t splice = rd32(in + at + 4);
        uint32_t cnt = rd32(in + at + 8);
        at += 12;
        if (idx >= n || !in_range(len, at, (uint64_t)cnt * 4))
            return false;
        rl_floppy_track *t = &img->tracks[idx];
        uint32_t *cells = malloc((size_t)cnt * 4 + 4);
        if (!cells)
            return false;
        for (uint32_t c = 0; c < cnt; c++)
            cells[c] = rd32(in + at + (size_t)c * 4);
        at += (size_t)cnt * 4;
        free_track_cells(t);
        t->kind = RL_FLOPPY_TRACK_CELLS;
        t->cells = cells;
        t->count = cnt;
        t->capacity = cnt + 1;
        t->write_splice = splice;
        t->dirty = true;
        t->render_valid = false;
    }
    return true;
}
