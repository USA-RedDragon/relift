/**
 * @file ngpsave.c
 * @brief The Neo Geo Pocket save file (ngpsave.h) on the core's atomic file
 * save.
 */
#include "ngpsave.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"

static const uint8_t magic[8] = {'R', 'L', 'N', 'G', 'P', 'S', 'V', '1'};

static void put32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint8_t chip_byte(const ngp_flash *f, uint32_t i)
{
    return f->overlay && i < 4 ? f->saved[i] : f->rom[i];
}

size_t rl_ngp_save_size(const rl_ngp *h)
{
    size_t n = 0;
    for (unsigned c = 0; c < 2; c++)
        for (unsigned b = 0; b < h->m.flash[c].count; b++)
            if (h->m.flash[c].blocks[b].dirty)
                n += 2u + h->m.flash[c].blocks[b].length;
    return n ? RL_NGP_SAVE_HEADER + n : 0;
}

size_t rl_ngp_save_encode(const rl_ngp *h, uint8_t *out, size_t cap)
{
    size_t total = rl_ngp_save_size(h);
    if (!total || total > cap)
        return 0;
    memcpy(out, magic, sizeof magic);
    put32(out + 8, h->m.flash[0].size);
    put32(out + 12, h->m.flash[1].size);
    size_t at = RL_NGP_SAVE_HEADER;
    for (unsigned c = 0; c < 2; c++) {
        const ngp_flash *f = &h->m.flash[c];
        for (unsigned b = 0; b < f->count; b++) {
            const ngp_flash_sector *s = &f->blocks[b];
            if (!s->dirty)
                continue;
            out[at++] = (uint8_t)c;
            out[at++] = (uint8_t)b;
            for (uint32_t i = 0; i < s->length; i++)
                out[at++] = chip_byte(f, s->offset + i);
        }
    }
    return at;
}

int rl_ngp_save_apply(rl_ngp *h, const uint8_t *data, size_t len)
{
    if (len < RL_NGP_SAVE_HEADER || memcmp(data, magic, sizeof magic) != 0 ||
        get32(data + 8) != h->m.flash[0].size || get32(data + 12) != h->m.flash[1].size)
        return -1;
    size_t at = RL_NGP_SAVE_HEADER;
    while (at < len) {
        if (len - at < 2u || data[at] > 1u)
            return -1;
        const ngp_flash *f = &h->m.flash[data[at]];
        if (data[at + 1u] >= f->count || !f->rom)
            return -1;
        uint32_t n = f->blocks[data[at + 1u]].length;
        if (len - at - 2u < n)
            return -1;
        at += 2u + n;
    }
    for (at = RL_NGP_SAVE_HEADER; at < len;) {
        ngp_flash *f = &h->m.flash[data[at]];
        ngp_flash_sector *s = &f->blocks[data[at + 1u]];
        memcpy(f->rom + s->offset, data + at + 2u, s->length);
        s->dirty = true;
        f->modified = true;
        at += 2u + s->length;
    }
    return 0;
}

static uint64_t changes(const rl_ngp *h)
{
    uint64_t n = 0;
    for (unsigned c = 0; c < 2; c++) {
        const ngp_flash *f = &h->m.flash[c];
        n = n * 1000003u + f->programs;
        n = n * 1000003u + f->erases;
        for (unsigned b = 0; b < f->count; b++)
            n = n * 3u + (f->blocks[b].dirty ? 1u : 0u) + (f->blocks[b].writable ? 0u : 7u);
    }
    return n;
}

int rl_ngp_save_load(rl_ngp *h, const char *path)
{
    FILE *f = rl_file_save_open(path);
    if (!f)
        return 1;
    size_t cap = 0x400000u + 0x1000u, n = 0;
    uint8_t *buf = malloc(cap);
    if (buf)
        n = fread(buf, 1, cap, f);
    bool bad = !buf || ferror(f) || n == cap;
    fclose(f);
    int r = bad ? -1 : rl_ngp_save_apply(h, buf, n);
    free(buf);
    if (r == 0)
        h->saved_changes = changes(h);
    return r;
}

int rl_ngp_save_store(rl_ngp *h, const char *path)
{
    uint64_t now = changes(h);
    if (now == h->saved_changes)
        return 1;
    size_t total = rl_ngp_save_size(h);
    if (!total) {
        h->saved_changes = now;
        return 1;
    }
    uint8_t *buf = malloc(total);
    if (!buf)
        return -1;
    size_t n = rl_ngp_save_encode(h, buf, total);
    rl_file_save_result r = n ? rl_file_save_write(path, buf, n) : RL_FILE_SAVE_FAILED;
    free(buf);
    if (!rl_file_save_complete(r))
        return -1;
    h->saved_changes = now;
    return 0;
}
