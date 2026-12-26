/**
 * @file buram.c
 * @brief The Mega-CD internal back-up RAM data format over a caller-owned
 * 8 KiB image: format, free and file counts, search, read, write (plain or
 * protected), delete, directory listing and verify. See buram.h for the
 * layout. There is no BIOS code here: this is the on-chip file format, so
 * save images stay compatible and can be imported and exported.
 *
 * The error-correcting block code (two interleaved Reed-Solomon codes over
 * 6-bit and 8-bit symbols and a CRC-16 CCITT over 32 bytes, which protect
 * every directory entry and every file written in protected mode) and the
 * directory, counter and format layouts are ported from superctr/buram
 * (https://github.com/superctr/buram, buram.c), which carries this notice:
 *
 * Copyright (c) 2022 Ian Karlsson
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
#include "buram.h"

#include <stdbool.h>
#include <string.h>

typedef struct rs_code {
    uint8_t nn;
    uint8_t index_of[256];
    uint8_t alpha_to[256];
    const uint8_t *polygen;
} rs_code;

typedef struct codec_tables {
    rs_code rs8, rs6;
    uint16_t crc[256];
} codec_tables;

static void rs_init(rs_code *rs, uint8_t poly, uint8_t bits, const uint8_t *polygen)
{
    rs->polygen = polygen;
    rs->nn = (uint8_t)((1u << bits) - 1u);
    rs->index_of[0] = 0;
    rs->alpha_to[0] = 0;
    unsigned sr = 1;
    for (unsigned i = 1; i <= rs->nn; i++) {
        rs->index_of[sr] = (uint8_t)i;
        rs->alpha_to[i] = (uint8_t)sr;
        sr <<= 1;
        if (sr & (1u << bits))
            sr ^= poly;
        sr &= rs->nn;
    }
}

static const codec_tables *codec(void)
{
    static const uint8_t poly8[12] = {87, 166, 113, 75, 198, 25, 167, 114, 76, 199, 26, 1};
    static const uint8_t poly6[12] = {20, 58, 56, 18, 26, 6, 59, 57, 19, 27, 7, 1};
    static codec_tables k;
    static bool ready;
    if (!ready) {
        rs_init(&k.rs8, 0x1D, 8, poly8);
        rs_init(&k.rs6, 3, 6, poly6);
        for (unsigned i = 0; i < 256; i++) {
            uint16_t d = (uint16_t)(i << 8);
            for (unsigned j = 0; j < 8; j++)
                d = (uint16_t)((d << 1) ^ ((d & 0x8000u) ? 0x1021u : 0u));
            k.crc[i] = d;
        }
        ready = true;
    }
    return &k;
}

static uint8_t rs_add_mod(const rs_code *rs, unsigned i, unsigned d)
{
    d += rs->polygen[i];
    while (d >= rs->nn)
        d -= rs->nn;
    return rs->alpha_to[d + 1u];
}

static void rs_encode(const rs_code *rs, uint8_t *data)
{
    data[6] = data[7] = 0;
    for (unsigned i = 0; i < 6; i++) {
        uint8_t d = data[i];
        if (d) {
            unsigned l = rs->index_of[d] - 1u;
            data[6] ^= rs_add_mod(rs, i, l);
            data[7] ^= rs_add_mod(rs, i + 6u, l);
        }
    }
}

static unsigned rs_decode(const rs_code *rs, uint8_t *data)
{
    uint8_t mask = 0, loc = 0;
    for (unsigned i = 0; i < 8; i++) {
        unsigned d = data[i];
        mask ^= (uint8_t)d;
        if (d) {
            d = rs->index_of[d] + 6u - i;
            while (d >= rs->nn)
                d -= rs->nn;
            loc ^= rs->alpha_to[d + 1u];
        }
    }
    if (!mask)
        return 0;
    unsigned d = rs->nn + rs->index_of[loc] - rs->index_of[mask];
    while (d >= rs->nn)
        d -= rs->nn;
    if (d < 8) {
        data[7 - d] ^= mask;
        return 2;
    }
    return 4;
}

static uint16_t crc16(const uint8_t *msg)
{
    const codec_tables *k = codec();
    uint16_t d = 0;
    for (unsigned i = 0; i < 32; i++)
        d = (uint16_t)((d << 8) ^ k->crc[msg[i] ^ (d >> 8)]);
    return d;
}

static void interleave_data(const uint8_t *in, uint8_t *out)
{
    for (unsigned i = 0; i < 12; i++) {
        uint16_t sr = *in++;
        *out++ = (uint8_t)sr;
        sr = (uint16_t)(sr << 8 | *in++);
        *out++ = (uint8_t)(sr >> 2);
        sr = (uint16_t)(sr << 8 | *in++);
        *out++ = (uint8_t)(sr >> 4);
        *out++ = (uint8_t)(sr << 2);
    }
}

static void deinterleave_data(const uint8_t *in, uint8_t *out)
{
    for (unsigned i = 0; i < 12; i++) {
        uint16_t sr = *in++;
        sr = (uint16_t)(sr << 6);
        sr = (uint16_t)((sr & 0xFF00u) | *in++);
        *out++ = (uint8_t)(sr >> 6);
        sr = (uint16_t)(sr << 6);
        sr = (uint16_t)((sr & 0xFF00u) | *in++);
        *out++ = (uint8_t)(sr >> 4);
        sr = (uint16_t)(sr << 6);
        sr = (uint16_t)((sr & 0xFF00u) | *in++);
        *out++ = (uint8_t)(sr >> 2);
    }
}

static const uint8_t last_data_byte[8] = {0x2d, 0x2e, 0x2f, 0x08, 0x11, 0x1a, 0x23, 0x2c};

static void interleave_rs6(unsigned block, const uint8_t *in, uint8_t *out)
{
    for (unsigned i = 0; i < 5; i++)
        out[block + i * 9u] = (uint8_t)(in[i] << 2);
    out[last_data_byte[block]] = (uint8_t)(in[5] << 2);
    out[0x30 + block] = (uint8_t)(in[6] << 2);
    out[0x38 + block] = (uint8_t)(in[7] << 2);
}

static void deinterleave_rs6(unsigned block, const uint8_t *in, uint8_t *out)
{
    for (unsigned i = 0; i < 5; i++)
        out[i] = in[block + i * 9u] >> 2;
    out[5] = in[last_data_byte[block]] >> 2;
    out[6] = in[0x30 + block] >> 2;
    out[7] = in[0x38 + block] >> 2;
}

static void interleave_rs8(unsigned block, const uint8_t *in, uint8_t *out)
{
    for (unsigned i = 0; i < 8; i++) {
        uint8_t t = in[i];
        for (unsigned j = 0; j < 8; j++) {
            out[block + j * 8u] = (uint8_t)((out[block + j * 8u] << 1) | (t >> 7));
            t = (uint8_t)(t << 1);
        }
    }
}

static void deinterleave_rs8(unsigned block, const uint8_t *in, uint8_t *out)
{
    for (unsigned i = 0; i < 8; i++) {
        uint8_t t = in[block + i * 8u];
        for (unsigned j = 0; j < 8; j++) {
            out[j] = (uint8_t)((out[j] << 1) | (t >> 7));
            t = (uint8_t)(t << 1);
        }
    }
}

static void block_encode(uint8_t buf[36], uint8_t out[64])
{
    const codec_tables *k = codec();
    uint8_t blk[8];
    uint16_t crc = crc16(buf + 2);
    buf[0] = (uint8_t)(crc >> 8);
    buf[1] = (uint8_t)crc;
    buf[34] = (uint8_t)~buf[0];
    buf[35] = (uint8_t)~buf[1];
    memset(out, 0, 64);
    interleave_data(buf, out);
    for (unsigned b = 0; b < 8; b++) {
        deinterleave_rs6(b, out, blk);
        rs_encode(&k->rs6, blk);
        interleave_rs6(b, blk, out);
    }
    for (unsigned b = 0; b < 8; b++) {
        deinterleave_rs8(b, out, blk);
        rs_encode(&k->rs8, blk);
        interleave_rs8(b, blk, out);
    }
}

static unsigned block_decode(const uint8_t raw[64], uint8_t buf[36])
{
    const codec_tables *k = codec();
    uint8_t in[64], blk[8];
    unsigned flags = 0;
    memcpy(in, raw, 64);
    for (unsigned b = 0; b < 8; b++) {
        deinterleave_rs8(b, in, blk);
        flags |= rs_decode(&k->rs8, blk);
        interleave_rs8(b, blk, in);
    }
    for (unsigned b = 0; b < 8; b++) {
        deinterleave_rs6(b, in, blk);
        flags |= rs_decode(&k->rs6, blk);
        interleave_rs6(b, blk, in);
    }
    deinterleave_data(in, buf);
    uint16_t crc = crc16(buf + 2);
    uint16_t c1 = (uint16_t)(buf[0] << 8 | buf[1]);
    uint16_t c2 = (uint16_t)~(buf[34] << 8 | buf[35]);
    if (crc != c1 && crc != c2)
        flags |= 8;
    return flags;
}

static unsigned block_get(const uint8_t *ram, uint32_t addr, uint8_t *out, uint32_t n)
{
    uint8_t buf[36];
    uint32_t base = addr & ~0x3Fu;
    unsigned f = block_decode(ram + base, buf);
    memcpy(out, buf + 2 + ((addr ^ base) >> 1), n);
    return f;
}

static void block_put(uint8_t *ram, uint32_t addr, const uint8_t *data, uint32_t n)
{
    uint8_t buf[36];
    uint32_t base = addr & ~0x3Fu;
    if (n < 32)
        (void)block_decode(ram + base, buf);
    memcpy(buf + 2 + ((addr ^ base) >> 1), data, n);
    block_encode(buf, ram + base);
}

static int16_t repeat_code(const uint8_t *p, int count)
{
    uint16_t v[8];
    for (int i = 0; i < count; i++)
        v[i] = (uint16_t)(p[2 * i] << 8 | p[2 * i + 1]);
    for (int i = 0; i < count / 2; i++) {
        int same = 0;
        for (int j = i + 1; j < count; j++)
            same += v[i] == v[j];
        if (same > count / 2)
            return (int16_t)v[i];
    }
    return -1;
}

static void put_repeat(uint8_t *p, int count, uint16_t v)
{
    while (count--) {
        *p++ = (uint8_t)(v >> 8);
        *p++ = (uint8_t)v;
    }
}

uint16_t segacd_buram_free_blocks(const uint8_t *ram)
{
    return (uint16_t)repeat_code(ram + SEGACD_BURAM_FORMAT + 0x10u, 4);
}

uint16_t segacd_buram_file_count(const uint8_t *ram)
{
    return (uint16_t)repeat_code(ram + SEGACD_BURAM_FORMAT + 0x18u, 4);
}

static const uint8_t volume_name[11] = {'_', '_', '_', '_', '_', '_', '_', '_', '_', '_', '_'};
static const uint8_t format_id[32] = {'S', 'E', 'G', 'A', '_', 'C', 'D', '_', 'R', 'O', 'M', 0x00, 0x01, 0x00, 0x00, 0x00,
                                      'R', 'A', 'M', '_', 'C', 'A', 'R', 'T', 'R', 'I', 'D', 'G', 'E', '_', '_', '_'};

void segacd_buram_format(uint8_t *ram)
{
    static const uint8_t mid[5] = {0x00, 0x00, 0x00, 0x00, 0x40};
    uint8_t *top = ram + SEGACD_BURAM_FORMAT;
    memset(ram, 0, SEGACD_BURAM_BYTES);
    memcpy(top, volume_name, 11);
    memcpy(top + 0x0B, mid, 5);
    put_repeat(top + 0x10, 4, (uint16_t)(SEGACD_BURAM_BLOCKS - 3u));
    put_repeat(top + 0x18, 4, 0);
    memcpy(top + 0x20, format_id, 32);
}

bool segacd_buram_formatted(const uint8_t *ram)
{
    return !memcmp(ram + SEGACD_BURAM_FORMAT + 0x20u, format_id, 11) && repeat_code(ram + SEGACD_BURAM_FORMAT + 0x10u, 4) >= 0 &&
           repeat_code(ram + SEGACD_BURAM_FORMAT + 0x18u, 4) >= 0;
}

typedef struct entry {
    segacd_buram_file file;
    uint32_t pos;
} entry;

static void desc_read(const uint8_t *p, segacd_buram_file *f)
{
    memcpy(f->name, p, 11);
    f->protect = p[11] != 0;
    f->start = (uint16_t)(p[12] << 8 | p[13]);
    f->blocks = (uint16_t)(p[14] << 8 | p[15]);
}

static void desc_write(const segacd_buram_file *f, uint8_t *p)
{
    memcpy(p, f->name, 11);
    p[11] = f->protect ? 0xFFu : 0x00u;
    p[12] = (uint8_t)(f->start >> 8);
    p[13] = (uint8_t)f->start;
    p[14] = (uint8_t)(f->blocks >> 8);
    p[15] = (uint8_t)f->blocks;
}

static uint32_t file_bytes(const segacd_buram_file *f) { return (uint32_t)f->blocks * (f->protect ? 32u : 64u); }

static bool find(const uint8_t *ram, const uint8_t name[11], entry *out)
{
    int16_t n = repeat_code(ram + SEGACD_BURAM_FORMAT + 0x18u, 4);
    uint32_t pos = SEGACD_BURAM_FORMAT - 0x20u;
    for (; n > 0 && pos >= 0x40u; n--, pos -= 0x20u) {
        uint8_t d[16];
        (void)block_get(ram, pos, d, 16);
        if (!memcmp(d, name, 11)) {
            desc_read(d, &out->file);
            out->pos = pos;
            return true;
        }
    }
    return false;
}

static bool extent_ok(const segacd_buram_file *f)
{
    return f->start >= 1u && (uint32_t)f->start + f->blocks <= SEGACD_BURAM_BLOCKS - 2u;
}

static void counters(uint8_t *ram, bool del, uint16_t blocks)
{
    int16_t files = repeat_code(ram + SEGACD_BURAM_FORMAT + 0x18u, 4);
    int16_t avail = repeat_code(ram + SEGACD_BURAM_FORMAT + 0x10u, 4);
    if (del) {
        files--;
        if (files & 1)
            avail++;
        avail = (int16_t)(avail + blocks);
    } else {
        if (files & 1)
            avail--;
        files++;
        avail = (int16_t)(avail - blocks);
    }
    put_repeat(ram + SEGACD_BURAM_FORMAT + 0x10u, 4, (uint16_t)avail);
    put_repeat(ram + SEGACD_BURAM_FORMAT + 0x18u, 4, (uint16_t)files);
}

static void remove_entry(uint8_t *ram, const entry *e)
{
    int16_t n = repeat_code(ram + SEGACD_BURAM_FORMAT + 0x18u, 4);
    uint32_t pos = e->pos;
    int16_t left = (int16_t)(n - (int16_t)((SEGACD_BURAM_FORMAT - 0x20u - pos) / 0x20u));
    uint16_t shift = e->file.blocks;
    while (left > 1) {
        uint8_t d[16];
        segacd_buram_file g;
        (void)block_get(ram, pos - 0x20u, d, 16);
        desc_read(d, &g);
        g.start = (uint16_t)(g.start - shift);
        desc_write(&g, d);
        block_put(ram, pos, d, 16);
        memmove(ram + (uint32_t)g.start * 64u, ram + (uint32_t)(g.start + shift) * 64u, (size_t)g.blocks * 64u);
        pos -= 0x20u;
        left--;
    }
    counters(ram, true, shift);
}

bool segacd_buram_search(const uint8_t *ram, const uint8_t name[11], segacd_buram_file *out)
{
    entry e;
    if (!segacd_buram_formatted(ram) || !find(ram, name, &e))
        return false;
    if (out)
        *out = e.file;
    return true;
}

segacd_buram_status segacd_buram_read(const uint8_t *ram, const uint8_t name[11], uint8_t *out, size_t cap, segacd_buram_file *info)
{
    entry e;
    if (!segacd_buram_formatted(ram))
        return SEGACD_BURAM_UNFORMATTED;
    if (!find(ram, name, &e))
        return SEGACD_BURAM_NOT_FOUND;
    if (!extent_ok(&e.file))
        return SEGACD_BURAM_CORRUPT;
    if (info)
        *info = e.file;
    if (cap < file_bytes(&e.file))
        return SEGACD_BURAM_TOO_SMALL;
    unsigned bad = 0;
    for (uint32_t i = 0; i < e.file.blocks; i++) {
        uint32_t at = ((uint32_t)e.file.start + i) * 64u;
        if (e.file.protect)
            bad |= block_get(ram, at, out + i * 32u, 32) & 12u;
        else
            memcpy(out + i * 64u, ram + at, 64);
    }
    return bad ? SEGACD_BURAM_CORRUPT : SEGACD_BURAM_OK;
}

segacd_buram_status segacd_buram_write(uint8_t *ram, const uint8_t name[11], bool protect, uint16_t blocks, const uint8_t *data)
{
    segacd_buram_file f;
    entry old;
    if (!segacd_buram_formatted(ram))
        return SEGACD_BURAM_UNFORMATTED;
    memcpy(f.name, name, 11);
    f.protect = protect;
    f.blocks = blocks;
    int16_t avail = repeat_code(ram + SEGACD_BURAM_FORMAT + 0x10u, 4);
    if (find(ram, name, &old)) {
        if (!extent_ok(&old.file))
            return SEGACD_BURAM_CORRUPT;
        if (avail + old.file.blocks < (int32_t)blocks)
            return SEGACD_BURAM_FULL;
        remove_entry(ram, &old);
    } else if (avail < (int32_t)blocks) {
        return SEGACD_BURAM_FULL;
    }
    int16_t n = repeat_code(ram + SEGACD_BURAM_FORMAT + 0x18u, 4);
    uint32_t pos = SEGACD_BURAM_FORMAT - 0x20u - (uint32_t)n * 0x20u;
    f.start = 1;
    if (n) {
        uint8_t d[16];
        segacd_buram_file last;
        (void)block_get(ram, pos + 0x20u, d, 16);
        desc_read(d, &last);
        f.start = (uint16_t)(last.start + last.blocks);
    }
    uint8_t d[16];
    desc_write(&f, d);
    block_put(ram, pos, d, 16);
    if (protect)
        for (uint32_t i = 0; i < f.blocks; i++)
            block_put(ram, ((uint32_t)f.start + i) * 64u, data + i * 32u, 32);
    else
        memcpy(ram + (uint32_t)f.start * 64u, data, (size_t)f.blocks * 64u);
    counters(ram, false, f.blocks);
    return SEGACD_BURAM_OK;
}

segacd_buram_status segacd_buram_delete(uint8_t *ram, const uint8_t name[11])
{
    entry e;
    if (!segacd_buram_formatted(ram))
        return SEGACD_BURAM_UNFORMATTED;
    if (!find(ram, name, &e))
        return SEGACD_BURAM_NOT_FOUND;
    if (!extent_ok(&e.file))
        return SEGACD_BURAM_CORRUPT;
    remove_entry(ram, &e);
    return SEGACD_BURAM_OK;
}

segacd_buram_status segacd_buram_list(const uint8_t *ram, const uint8_t pattern[11], uint16_t skip, segacd_buram_file *out, uint16_t room,
                                      uint16_t *written)
{
    uint16_t put = 0;
    bool more = false;
    if (written)
        *written = 0;
    if (!segacd_buram_formatted(ram))
        return SEGACD_BURAM_UNFORMATTED;
    int16_t n = repeat_code(ram + SEGACD_BURAM_FORMAT + 0x18u, 4);
    for (uint32_t pos = SEGACD_BURAM_FORMAT - 0x20u; n > 0 && pos >= 0x40u; n--, pos -= 0x20u) {
        uint8_t d[16];
        (void)block_get(ram, pos, d, 16);
        unsigned k = 0;
        while (k < 11 && pattern[k] != '*' && pattern[k] == d[k])
            k++;
        if (k < 11 && pattern[k] != '*')
            continue;
        if (skip) {
            skip--;
        } else if (put < room) {
            desc_read(d, &out[put++]);
        } else {
            more = true;
        }
    }
    if (written)
        *written = put;
    return more ? SEGACD_BURAM_FULL : SEGACD_BURAM_OK;
}

segacd_buram_status segacd_buram_verify(const uint8_t *ram, const uint8_t name[11], bool protect, uint16_t blocks, const uint8_t *data)
{
    entry e;
    if (!segacd_buram_formatted(ram))
        return SEGACD_BURAM_UNFORMATTED;
    if (!find(ram, name, &e))
        return SEGACD_BURAM_NOT_FOUND;
    if (!extent_ok(&e.file))
        return SEGACD_BURAM_CORRUPT;
    if (protect != e.file.protect || blocks != e.file.blocks)
        return SEGACD_BURAM_MISMATCH;
    uint32_t n = protect ? 32u : 64u;
    for (uint32_t i = 0; i < blocks; i++) {
        uint8_t blk[64];
        uint32_t at = ((uint32_t)e.file.start + i) * 64u;
        if (protect)
            (void)block_get(ram, at, blk, 32);
        else
            memcpy(blk, ram + at, 64);
        if (memcmp(blk, data + i * n, n))
            return SEGACD_BURAM_MISMATCH;
    }
    return SEGACD_BURAM_OK;
}
