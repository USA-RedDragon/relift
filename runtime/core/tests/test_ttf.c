/**
 * @file test_ttf.c
 * @brief The OpenType reader's CFF outlines, on a font the test builds: glyph 1 ('A') a square drawn through a
 * global subroutine, glyph 2 ('O') a circle of four cubic curves.
 */
#include "runner.h"

#include "ttf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct buf {
    uint8_t d[1024];
    size_t n;
} buf;

static void u8(buf *b, uint32_t v) { b->d[b->n++] = (uint8_t)v; }

static void be16(buf *b, uint32_t v)
{
    u8(b, v >> 8);
    u8(b, v);
}

static void be32(buf *b, uint32_t v)
{
    be16(b, v >> 16);
    be16(b, v & 0xffff);
}

static void put(buf *b, const buf *src)
{
    memcpy(b->d + b->n, src->d, src->n);
    b->n += src->n;
}

/** @brief A charstring or DICT number (the short forms -107..107 and the 28 form). */
static void num(buf *b, int v)
{
    if (v >= -107 && v <= 107) {
        u8(b, (uint32_t)(v + 139));
    } else {
        u8(b, 28);
        be16(b, (uint16_t)v);
    }
}

/** @brief An INDEX of n items with 1-byte offsets. */
static void index_of(buf *b, const buf *items, int n)
{
    be16(b, (uint32_t)n);
    if (!n)
        return;
    u8(b, 1);
    uint32_t at = 1;
    u8(b, at);
    for (int i = 0; i < n; i++)
        u8(b, at += (uint32_t)items[i].n);
    for (int i = 0; i < n; i++)
        put(b, &items[i]);
}

static void dict_int5(buf *b, int32_t v)
{
    u8(b, 29);
    be32(b, (uint32_t)v);
}

/** @brief The CFF table: name-keyed, one global subroutine (the square's sides), an empty Private DICT. */
static void make_cff(buf *cff)
{
    buf gsub = { .n = 0 }, glyphs[3], names = { .n = 0 }, top = { .n = 0 };
    memset(glyphs, 0, sizeof glyphs);
    num(&gsub, 400);
    u8(&gsub, 6); /* hlineto */
    num(&gsub, 400);
    u8(&gsub, 7); /* vlineto */
    num(&gsub, -400);
    u8(&gsub, 6);
    u8(&gsub, 11); /* return */
    u8(&glyphs[0], 14); /* .notdef: endchar */
    num(&glyphs[1], 600); /* the width operand */
    num(&glyphs[1], 100);
    num(&glyphs[1], 0);
    u8(&glyphs[1], 21); /* rmoveto */
    num(&glyphs[1], -107); /* global subroutine 0 (bias 107) */
    u8(&glyphs[1], 29);
    u8(&glyphs[1], 14);
    num(&glyphs[2], 500);
    num(&glyphs[2], 300);
    u8(&glyphs[2], 21);
    static const int arcs[16] = { 110, -90, 90, -110, -110, -90, -90, -110, -110, 90, -90, 110, 110, 90, 90, 110 };
    for (int i = 0; i < 16; i++)
        num(&glyphs[2], arcs[i]);
    u8(&glyphs[2], 30); /* vhcurveto */
    u8(&glyphs[2], 14);
    buf name = { .n = 0 };
    u8(&name, 'T');
    index_of(&names, &name, 1);
    buf charstrings = { .n = 0 }, gsubrs = { .n = 0 }, strings = { .n = 0 };
    index_of(&charstrings, glyphs, 3);
    index_of(&gsubrs, &gsub, 1);
    index_of(&strings, NULL, 0);
    /* the Top DICT: CharStrings (17) and Private (18, an empty DICT), offsets in fixed 5-byte form */
    buf dict = { .n = 0 };
    size_t top_size = 2 + 1 + 1 + 1 + (5 + 1) + (5 + 5 + 1);
    size_t cs_at = 4 + names.n + top_size + strings.n + gsubrs.n;
    size_t priv_at = cs_at + charstrings.n;
    dict_int5(&dict, (int32_t)cs_at);
    u8(&dict, 17);
    dict_int5(&dict, 0);
    dict_int5(&dict, (int32_t)priv_at);
    u8(&dict, 18);
    index_of(&top, &dict, 1);
    u8(cff, 1);
    u8(cff, 0);
    u8(cff, 4);
    u8(cff, 1);
    put(cff, &names);
    put(cff, &top);
    put(cff, &strings);
    put(cff, &gsubrs);
    put(cff, &charstrings);
}

/** @brief An 'OTTO' font of 1000 units per em around make_cff, 'A' glyph 1 and 'O' glyph 2. */
static size_t make_font(uint8_t *out)
{
    buf t[6];
    memset(t, 0, sizeof t);
    static const char tags[6][5] = { "CFF ", "cmap", "head", "hhea", "hmtx", "maxp" };
    buf *cff = &t[0], *cmap = &t[1], *head = &t[2], *hhea = &t[3], *hmtx = &t[4], *maxp = &t[5];
    make_cff(cff);
    be16(cmap, 0);
    be16(cmap, 1);
    be16(cmap, 3);
    be16(cmap, 1);
    be32(cmap, 12);
    be16(cmap, 4);
    be16(cmap, 40);
    be16(cmap, 0);
    be16(cmap, 6);
    be16(cmap, 4);
    be16(cmap, 1);
    be16(cmap, 2);
    be16(cmap, 'A');
    be16(cmap, 'O');
    be16(cmap, 0xffff);
    be16(cmap, 0);
    be16(cmap, 'A');
    be16(cmap, 'O');
    be16(cmap, 0xffff);
    be16(cmap, (uint16_t)(1 - 'A'));
    be16(cmap, (uint16_t)(2 - 'O'));
    be16(cmap, 1);
    be16(cmap, 0);
    be16(cmap, 0);
    be16(cmap, 0);
    be32(head, 0x10000);
    be32(head, 0);
    be32(head, 0);
    be32(head, 0x5f0f3cf5);
    be16(head, 0);
    be16(head, 1000);
    head->n += 16;
    be16(head, 100);
    be16(head, 0);
    be16(head, 500);
    be16(head, 500);
    be16(head, 0);
    be16(head, 8);
    be16(head, 2);
    be16(head, 0);
    be16(head, 0);
    be32(hhea, 0x10000);
    be16(hhea, 800);
    be16(hhea, (uint16_t)-200);
    hhea->n = 34;
    be16(hhea, 3);
    for (int i = 0; i < 3; i++) {
        be16(hmtx, i ? 600 : 500);
        be16(hmtx, 100);
    }
    be32(maxp, 0x5000);
    be16(maxp, 3);
    size_t at = 12 + 6 * 16;
    memset(out, 0, 4096);
    buf dir = { .n = 0 };
    be32(&dir, 0x4f54544f);
    be16(&dir, 6);
    be16(&dir, 64);
    be16(&dir, 2);
    be16(&dir, 32);
    for (int i = 0; i < 6; i++) {
        memcpy(dir.d + dir.n, tags[i], 4);
        dir.n += 4;
        be32(&dir, 0);
        be32(&dir, (uint32_t)at);
        be32(&dir, (uint32_t)t[i].n);
        memcpy(out + at, t[i].d, t[i].n);
        at += (t[i].n + 3) & ~(size_t)3;
    }
    memcpy(out, dir.d, dir.n);
    return at;
}

static uint8_t g_font[4096];

TEST(ttf_cff_square_through_a_subroutine_has_exact_coverage)
{
    size_t n = make_font(g_font);
    rl_ttf f;
    CHECK(rl_ttf_init(&f, g_font, n));
    CHECK_EQ(rl_ttf_glyph(&f, 'A'), 1);
    CHECK_EQ(rl_ttf_glyph(&f, 'O'), 2);
    CHECK(rl_ttf_advance(&f, 1, 100) > 59.9f && rl_ttf_advance(&f, 1, 100) < 60.1f);
    rl_ttf_bitmap b;
    CHECK(rl_ttf_render(&f, 1, 100, 0, &b));
    CHECK_EQ(b.x, 10);
    CHECK_EQ(b.y, -40);
    uint32_t full = 0, empty = 0;
    for (uint32_t y = 0; y < b.h; y++)
        for (uint32_t x = 0; x < b.w; x++) {
            uint8_t v = b.px[y * b.w + x];
            full += v == 255;
            empty += v == 0;
        }
    CHECK_EQ(full, 40u * 40u);
    CHECK_EQ(full + empty, b.w * b.h);
    free(b.px);
    /* .notdef has no outline */
    CHECK(!rl_ttf_render(&f, 0, 100, 0, &b));
}

TEST(ttf_cff_circle_of_curves_covers_its_area)
{
    size_t n = make_font(g_font);
    rl_ttf f;
    CHECK(rl_ttf_init(&f, g_font, n));
    rl_ttf_bitmap b;
    CHECK(rl_ttf_render(&f, 2, 100, 0, &b));
    double area = 0;
    for (uint32_t i = 0; i < b.w * b.h; i++)
        area += b.px[i] / 255.0;
    /* radius 20 pixels; four 0.55-handle cubics hold 0.03% less than the circle, the flattening under 0.5% */
    double want = M_PI * 20 * 20;
    CHECK(fabs(area - want) < want * 0.01);
    /* the middle is solid and the corners of the box are empty */
    CHECK_EQ(b.px[(b.h / 2) * b.w + b.w / 2], 255);
    CHECK_EQ(b.px[0], 0);
    free(b.px);
}

TEST(ttf_reads_no_otto_font_without_a_cff_table)
{
    size_t n = make_font(g_font);
    memcpy(g_font + 12, "XXXX", 4);
    rl_ttf f;
    CHECK(!rl_ttf_init(&f, g_font, n));
}
