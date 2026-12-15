/*
 * gx_texture: lesson 8's first frame (gpus/flipper/src/testdata/lesson08-frame1.fifo) through the real path, the
 * front end's generated programs (rlfl.h) drawn by the runtime's Vulkan renderer (gxvk.h), over a main memory whose
 * texture is chosen here, and the pixels of the cube's face checked.
 *
 *   gx_texture <stream>
 *
 * The face is textured through a Q = 0 texture matrix (the matrix's third row gives q = 0 for every vertex), which the
 * hardware answers by halving s and t and clamping them to -1..1 per vertex, then using them undivided (Dolphin's
 * VertexShaderGen / PixelShaderGen special case, seen on the console with this very example). So the face shows the
 * texture's quadrants mirrored left to right on this face: the face's top left shows the texture's top right.
 *
 * The check: the lit, blended face is rendered over four flat textures (red, green, blue, white) and then over one
 * texture whose four quadrants are those colours. At a sample point in each quadrant of the face the quadrant texture's
 * pixel must equal, to the bit, the flat texture's pixel of that quadrant's colour at the same point. A face that
 * does not sample the texture (no texture lookup, or a coordinate lost to a division by zero) fails: every point then
 * has one colour.
 *
 * Exit 0 when every check holds, 77 when the machine has no Vulkan device.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gxvk.h"
#include "rlfl.h"

#define MEM1_SIZE (24u << 20)
#define TEX_ADDR (0xE86u << 5)

static int fails;

#define CHECK(c)                                                                                                     \
    do {                                                                                                             \
        if (!(c)) {                                                                                                  \
            fprintf(stderr, "gx_texture: check failed: %s (line %d)\n", #c, __LINE__);                               \
            fails++;                                                                                                 \
        }                                                                                                            \
    } while (0)

static const uint16_t COL[4] = { 0xF800, 0x07E0, 0x001F, 0xFFFF }; /* RGB565 red, green, blue, white */

/** @brief The 128x128 RGB565 texture in main memory: quadrant q of each tile from `quad` (0..3 colours), or flat colour `flat`. */
static void texture(uint8_t *mem, int flat)
{
    for (unsigned t = 0; t < 32 * 32; t++) {
        unsigned tx = t % 32, ty = t / 32;
        uint16_t c = flat >= 0 ? COL[flat] : COL[(ty >= 16) * 2 + (tx >= 16)];
        for (unsigned k = 0; k < 16; k++) {
            uint8_t *p = mem + TEX_ADDR + 32 * t + 2 * k;
            p[0] = (uint8_t)(c >> 8);
            p[1] = (uint8_t)c;
        }
    }
}

/** @brief Run the generated draw over two adjacent CPU pokes. LESS passes only the first pixel; blending
 * (zero, one) must then keep its poked colour while the fragment replaces the poked depth. */
static void draw_over_pokes(void *user, const rlfl_draw *draw)
{
    rl_gxvk *vk = user;
    rlfl_draw d = *draw;
    uint32_t *regs = malloc(d.regs_words * sizeof *regs);
    CHECK(regs != NULL);
    if (!regs)
        return;
    memcpy(regs, d.regs, d.regs_words * sizeof *regs);
    d.regs = regs;
    regs[0x1140] = 0x13; /* Z test LESS, update */
    regs[0x1141] = 0x29; /* blend zero, one; colour update */
    regs[0x1143] = 0; /* RGB8_Z24 */
    d.scissor[0] = 250;
    d.scissor[1] = 190;
    d.scissor[2] = 252;
    d.scissor[3] = 191;
    rl_gxvk_draw(vk, &d);
    free(regs);
}

static uint32_t cpu_access(void *user, const rl_gc_efb *op) { return rl_gxvk_efb(user, 0, op); }

static void check_pokes(const uint8_t *stream, size_t n, uint8_t *mem)
{
    rl_gxvk *vk = rl_gxvk_create();
    rl_gc *m = rl_gc_create_on(mem);
    CHECK(vk && m);
    if (vk && m) {
        rl_gc_set_efb(m, cpu_access, vk);
        rl_gc_write(m, 0xCC001000, 2, 0x1F);
        rl_gc_write(m, 0xCC001002, 2, 8);
        rl_gc_write(m, 0xCC001006, 2, 0x700);
        rl_gc_write(m, 0xCC001008, 2, 6);
        uint32_t c = 0xC8000000u | 190u << 12 | 250u << 2, z = c | 0x400000u;
        CHECK(rl_gc_read(m, c, 4) == 0xFF000000u);
        rl_gc_write(m, c, 4, 0xFF123456u);
        rl_gc_write(m, c + 4, 4, 0xFFABCDEFu);
        rl_gc_write(m, z, 4, 0xFFFFFF);
        rl_gc_write(m, z + 4, 4, 0);
        rlfl_sink sink = { .user = vk, .draw = draw_over_pokes };
        rlfl *g = rlfl_new(mem, MEM1_SIZE, &sink);
        CHECK(g && rlfl_set_pe(g, rl_gxvk_pe(vk)) == 0);
        CHECK(rlfl_write(g, stream, n) == 0);
        uint32_t drawn = rl_gc_read(m, z, 4);
        CHECK(drawn > 0 && drawn < 0xFFFFFF);
        CHECK(rl_gc_read(m, c, 4) == 0xFF123456u);
        CHECK(rl_gc_read(m, c + 4, 4) == 0xFFABCDEFu);
        CHECK(rl_gc_read(m, z + 4, 4) == 0);
        rlfl_free(g);
    }
    if (m)
        rl_gc_destroy(m);
    rl_gxvk_destroy(vk);
}

/** @brief The frame of the stream's last XFB copy, 640x480 RGBA8, over memory `mem`. False without one. */
static bool render(const uint8_t *stream, size_t n, uint8_t *mem, uint8_t *out)
{
    rl_gxvk *vk = rl_gxvk_create();
    if (!vk)
        return false;
    rlfl_sink sink;
    rl_gxvk_sink(vk, &sink);
    rlfl *g = rlfl_new(mem, MEM1_SIZE, &sink);
    CHECK(g != NULL);
    for (size_t at = 0; g && at < n; at += 32) {
        size_t k = n - at < 32 ? n - at : 32;
        if (rlfl_write(g, stream + at, k) != 0) {
            fprintf(stderr, "gx_texture: %s\n", rlfl_error(g));
            fails++;
        }
    }
    uint32_t w = 0, h = 0;
    uint64_t frame = rl_gxvk_frame(vk, out, 640u * 528u * 4u, &w, &h);
    CHECK(frame == 2 && w == 640 && h == 480);
    rlfl_free(g);
    rl_gxvk_destroy(vk);
    return true;
}

static uint32_t px(const uint8_t *f, unsigned x, unsigned y)
{
    const uint8_t *p = f + ((size_t)y * 640 + x) * 4;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/** @brief A list containing a masked clear, several copies, then a draw sampling the overwritten texture. */
static void bp(uint8_t **p, uint8_t reg, uint32_t value)
{
    *(*p)++ = 0x61;
    *(*p)++ = reg;
    *(*p)++ = (uint8_t)(value >> 16);
    *(*p)++ = (uint8_t)(value >> 8);
    *(*p)++ = (uint8_t)value;
}

static void copy_list(uint8_t *mem, const uint8_t *stream, size_t n, const uint8_t *red)
{
    rl_gxvk *vk = rl_gxvk_create();
    CHECK(vk != NULL);
    if (!vk)
        return;
    rlfl_sink sink;
    rl_gxvk_sink(vk, &sink);
    rl_gxvk_set_mem1(vk, mem, MEM1_SIZE, NULL);
    rl_gxvk_raw_capture(vk, true);
    rlfl *g = rlfl_new(mem, MEM1_SIZE, &sink);
    texture(mem, 2);
    /* Populate the last-map cache first with blue. */
    CHECK(rlfl_write(g, stream, n) == 0);
    uint8_t *list = mem + 0x400000, *p = list;
    bp(&p, 0x40, 16);
    bp(&p, 0x41, 8);
    bp(&p, 0x43, 0);
    bp(&p, 0x49, 8 | (12 << 10));
    bp(&p, 0x4a, 127 | (127 << 10));
    bp(&p, 0x4d, 0);
    bp(&p, 0x4f, 0xffff);
    bp(&p, 0x50, 0);
    bp(&p, 0x51, 0x123456);
    bp(&p, 0x52, 1 << 11);
    bp(&p, 0x53, 32 << 12 | 32 << 18);
    bp(&p, 0x54, 0);
    bp(&p, 0x4a, 7 | (7 << 10));
    bp(&p, 0x4d, 5);
    uint8_t *out = mem + 0x300000;
    memset(out - 1, 0xa5, 1025);
    bp(&p, 0x4b, 0x300000 >> 5);
    bp(&p, 0x52, 6 << 4);
    bp(&p, 0x4b, 0x300140 >> 5);
    bp(&p, 0x52, (1 << 4) | (3 << 15));
    bp(&p, 0x43, 3);
    bp(&p, 0x4b, 0x300280 >> 5);
    bp(&p, 0x52, 6 << 4);
    bp(&p, 0x43, 0);
    bp(&p, 0x4a, 127 | (127 << 10));
    bp(&p, 0x4b, TEX_ADDR >> 5);
    bp(&p, 0x4d, 32);
    bp(&p, 0x4f, 0xff00);
    bp(&p, 0x52, (4 << 4) | (1 << 11));
    memcpy(p, stream, n);
    size_t len = (size_t)(p - list) + n;
    uint8_t call[] = { 0x40, 0, 0x40, 0, 0, 0, (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len };
    CHECK(rlfl_write(g, call, sizeof call) == 0);
    CHECK(out[-1] == 0xa5 && out[128] == 0xa5 && out[159] == 0xa5 && out[288] == 0xa5);
    for (unsigned row = 0; row < 2; row++) {
        uint8_t *q = out + 160 * row;
        CHECK(q[0] == 255 && q[1] == 255 && q[32] == 0 && q[33] == 0 && q[127] == 0);
        /* Dolphin SW TextureEncoder RGB8_to_I truncates after the 8-bit shift. */
        CHECK(q[320] == 81 && q[351] == 81 && q[352] == 0xa5);
        CHECK(q[640] == 255 && q[641] == 0x12 && q[672] == 0x34 && q[673] == 0x56);
    }
    CHECK(mem[TEX_ADDR] == 0xf8 && mem[TEX_ADDR + 1] == 0 && mem[TEX_ADDR + 32766] == 0xf8);
    static uint8_t frame[640 * 528 * 4];
    uint32_t w, h;
    CHECK(rl_gxvk_frame(vk, frame, sizeof frame, &w, &h) != 0);
    CHECK(px(frame, 250, 190) == px(red, 250, 190));
    rlfl_free(g);
    rl_gxvk_destroy(vk);
    /* The list overwrote the texture: restore the quad texture the later checks use. */
    texture(mem, -1);
}

/** @brief Insert register writes immediately before lesson 8's quad draw. */
static void variant(const uint8_t *stream, size_t n, uint8_t *mem, uint8_t *out, unsigned gens,
                    const uint32_t *bp, size_t count)
{
    static uint8_t buf[1 << 20];
    const size_t draw = 2017;
    if (n < draw + 3 || memcmp(stream + draw, "\x80\x00\x18", 3) || n + 9 + count * 5 > sizeof buf) {
        CHECK(false);
        return;
    }
    memcpy(buf, stream, draw);
    uint8_t *p = buf + draw;
    const uint8_t xf[] = { 0x10, 0, 0, 0x10, 0x3f, 0, 0, 0, (uint8_t)gens };
    memcpy(p, xf, sizeof xf);
    p += sizeof xf;
    for (size_t i = 0; i < count; i++) {
        *p++ = 0x61;
        for (int shift = 24; shift >= 0; shift -= 8)
            *p++ = (uint8_t)(bp[i] >> shift);
    }
    memcpy(p, stream + draw, n - draw);
    CHECK(render(buf, (size_t)(p - buf) + n - draw, mem, out));
}

/** @brief Map 3 with a missing selector reads coordinate 0, or black without texgens. */
static void selectors(const uint8_t *stream, size_t n, uint8_t *mem)
{
    static uint8_t ref[640 * 528 * 4], got[640 * 528 * 4];
    uint32_t bp[] = { 0x83000095, 0x87000000, 0x8b41fc7f, 0x97000e86, 0xc008fff8, 0xc108fff0,
                      0x41000018, 0x00000011, 0x28000043 };
    const size_t count = sizeof bp / sizeof *bp;
    variant(stream, n, mem, ref, 1, bp, count);
    CHECK(px(ref, 250, 190) != px(ref, 360, 290));
    bp[8] |= 7 << 3;
    variant(stream, n, mem, got, 1, bp, count);
    CHECK(!memcmp(ref, got, 640 * 480 * 4));
    bp[7] = 0x10;
    variant(stream, n, mem, got, 0, bp, count);
    CHECK((px(got, 250, 190) >> 8) == 0);
    CHECK((px(got, 360, 290) >> 8) == 0);
}

/** @brief An indirect-only RGBA8 map. GX reads S,T,U from A,B,G, not R,G,B. */
static void offsets(uint8_t *mem, uint8_t s, uint8_t t, uint8_t u)
{
    for (unsigned tile = 0; tile < 32 * 32; tile++) {
        uint8_t *p = mem + 0x40000 + tile * 64;
        for (unsigned k = 0; k < 32; k += 2) {
            p[k] = s;
            p[k + 1] = 0x17;
            p[k + 32] = u;
            p[k + 33] = t;
        }
    }
}

/** @brief Dolphin SW Tev.cpp:272-328: the format chooses which bits supply bump alpha. */
static void bumps(const uint8_t *stream, size_t n, uint8_t *mem)
{
    static uint8_t got[640 * 528 * 4];
    const uint8_t stu[] = { 0xba, 0x95, 0x6d };
    const unsigned shifts[] = { 0, 5, 4, 3 };
    offsets(mem, stu[0], stu[1], stu[2]);
    uint32_t bp[] = { 0x83000000, 0x87000000, 0x8b61fc7f, 0x97002000, 0xc008fffa, 0xc108fff0,
                      0x41000018, 0x43000000, 0x00010011, 0x2700003b, 0x25000000, 0, 0 };
    for (unsigned fmt = 0; fmt < 4; fmt++) {
        unsigned lane = fmt % 3;
        unsigned bump = (stu[lane] << shifts[fmt]) & 0xf8;
        for (unsigned norm = 0; norm < 2; norm++) {
            bp[11] = 0x28000000 | ((5 + norm) << 7);
            bp[12] = 0x10000000 | ((lane + 1) << 7) | (fmt << 2);
            variant(stream, n, mem, got, 1, bp, sizeof bp / sizeof *bp);
            unsigned want = norm ? (bump | (bump >> 5)) : bump;
            CHECK((px(got, 250, 190) >> 8) == want * 0x010101);
        }
    }
    /* Stage 3 uses SS1's high byte. Vary S by tile and halve each axis separately. */
    for (unsigned tile = 0; tile < 32 * 32; tile++) {
        unsigned value = (tile % 32 >= 16 ? 128 : 0) + (tile / 32 >= 16 ? 64 : 0);
        for (unsigned k = 0; k < 32; k += 2)
            mem[0x40000 + tile * 64 + k] = (uint8_t)value;
    }
    bp[8] = 0x00040011;
    bp[9] = 0x27000000 | (0x3b << 18);
    bp[11] = 0x28000280;
    bp[12] = 0x10000083;
    for (unsigned scale = 0; scale < 4; scale++) {
        bp[10] = 0x26000000 | ((scale & 1) << 8) | ((scale >> 1) << 12);
        variant(stream, n, mem, got, 1, bp, sizeof bp / sizeof *bp);
        unsigned want = (scale & 1 ? 0 : 128) + (scale & 2 ? 0 : 64);
        CHECK((px(got, 250, 290) >> 8) == want * 0x010101);
    }
    bp[8] = 0x00040010;
    variant(stream, n, mem, got, 0, bp, sizeof bp / sizeof *bp);
    CHECK((px(got, 250, 190) >> 8) == 0);
}

/** @brief First stage only computes a signed offset. The second adds the original UV. */
static void warp(const uint8_t *stream, size_t n, uint8_t *mem)
{
    static uint8_t got[640 * 528 * 4];
    /* Matrix A=1/2, exponent 18: (S - 128) texels. Wrap to zero on both axes. */
    uint32_t bp[] = { 0x83000000, 0x87000000, 0x8b61fc7f, 0x97002000, 0xc208fff8, 0xc308fff0,
                      0x41000018, 0x43000000, 0x00010411, 0x2700003b, 0x25000000, 0x28040380,
                      0x06800200, 0x07000000, 0x08400000, 0x1006c210, 0x11124000, 0x80000000, 0x84000000 };
    const size_t count = sizeof bp / sizeof *bp;
    offsets(mem, 64, 0, 0);
    variant(stream, n, mem, got, 1, bp, count);
    CHECK(px(got, 250, 190) >> 8 == 0xff0000);
    CHECK(px(got, 250, 290) >> 8 == 0x0000ff);
    offsets(mem, 192, 0, 0);
    variant(stream, n, mem, got, 1, bp, count);
    CHECK(px(got, 360, 190) >> 8 == 0x00ff00);
    CHECK(px(got, 360, 290) >> 8 == 0xffffff);
    bp[15] = 0x1006c000;
    variant(stream, n, mem, got, 1, bp, count);
    CHECK(px(got, 360, 190) >> 8 == 0xff0000);
    CHECK(px(got, 250, 290) >> 8 == 0xffffff);

    /* For packed formats choose S so (high bits + 1) times the matrix is exactly 64. */
    for (unsigned fmt = 1; fmt <= 3; fmt++) {
        offsets(mem, (uint8_t)(128 - (1 << (2 + fmt))), 0, 0);
        bp[12] = 0x06000200 | (((19 + fmt) & 3) << 22);
        bp[13] = 0x07000000 | ((((19 + fmt) >> 2) & 3) << 22);
        bp[15] = 0x1006c210 | (fmt << 2);
        bp[16] = 0x1116c000;
        variant(stream, n, mem, got, 1, bp, count);
        CHECK(px(got, 360, 190) >> 8 == 0x00ff00);
    }
    /* Dynamic S and T matrices: the selected component scales both original axes by 1. */
    bp[12] = 0x06800000;
    bp[13] = 0x07000000;
    bp[16] = 0x1116c000;
    for (unsigned mode = 1; mode <= 2; mode++) {
        offsets(mem, mode == 1 ? 128 : 0, mode == 2 ? 128 : 0, 0);
        bp[15] = 0x1006c200 | (mode << 11);
        variant(stream, n, mem, got, 1, bp, count);
        CHECK(px(got, 250, 290) >> 8 == 0xffffff);
        CHECK(px(got, 360, 190) >> 8 == 0xff0000);
    }
    /* Signed columns produce (S - U, T - S). Reversing both differences must clamp to red. */
    bp[12] = 0x06800200 | (0x600 << 11);
    bp[13] = 0x07000000 | (0x200 << 11);
    bp[14] = 0x08c00600;
    bp[15] = 0x1006c200;
    offsets(mem, 96, 160, 32);
    variant(stream, n, mem, got, 1, bp, count);
    CHECK(px(got, 360, 190) >> 8 == 0xffffff);
    offsets(mem, 96, 32, 160);
    variant(stream, n, mem, got, 1, bp, count);
    CHECK(px(got, 360, 190) >> 8 == 0xff0000);
    /* Wrap to zero: modified steps vanish, unmodified steps plus bias select the green mip. */
    bp[15] = 0x10000000;
    bp[17] = 0x8000fe20;
    bp[18] = 0x84001000;
    for (unsigned i = 0; i < 64 * 64; i++) {
        mem[TEX_ADDR + 32768 + i * 2] = 0x07;
        mem[TEX_ADDR + 32769 + i * 2] = 0xe0;
    }
    for (unsigned original = 0; original <= 1; original++) {
        bp[16] = 0x1106c000 | (original << 19);
        variant(stream, n, mem, got, 1, bp, count);
        CHECK(px(got, 360, 190) >> 8 == (original ? 0x00ff00 : 0xff0000));
    }
}

/* Each token must observe exactly the copy preceding it, not the next one
 * in the same write. The first copy clears red for the second to read. */
static unsigned tokens;

static void see_copy(void *user, uint16_t token, uint32_t interrupt)
{
    uint32_t w = 0, h = 0;
    uint8_t pixel[4] = { 0 };
    uint64_t frame = rl_gxvk_frame(user, pixel, sizeof pixel, &w, &h);
    tokens++;
    CHECK(frame == tokens && w == 1 && h == 1);
    CHECK(token == 0xBEEF && interrupt == (tokens == 2));
    CHECK(pixel[0] == (tokens == 2 ? 255 : 0));
}

static void copy_order(uint8_t *mem)
{
    rl_gxvk *vk = rl_gxvk_create();
    CHECK(vk != NULL);
    if (!vk)
        return;
    rlfl_sink sink;
    rl_gxvk_sink(vk, &sink);
    sink.token = see_copy;
    rlfl *g = rlfl_new(mem, MEM1_SIZE, &sink);
    const uint8_t stream[] = {
        0x61, 0x41, 0, 0, 8, 0x61, 0x4F, 0, 0, 255,
        0x61, 0x52, 0, 0x48, 0, 0x61, 0x47, 0, 0xBE, 0xEF,
        0x61, 0x52, 0, 0x40, 0, 0x61, 0x48, 0, 0xBE, 0xEF,
    };
    CHECK(g && rlfl_write(g, stream, sizeof stream) == 0);
    CHECK(tokens == 2);
    rlfl_free(g);
    rl_gxvk_destroy(vk);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: gx_texture <stream>\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 2;
    }
    static uint8_t stream[1 << 20];
    size_t n = fread(stream, 1, sizeof stream, f);
    fclose(f);
    setenv("VK_LOADER_DRIVERS_SELECT", "*lvp*", 0);
    rl_gxvk_require();
    uint8_t *mem = calloc(1, MEM1_SIZE);
    static uint8_t flat[4][640 * 528 * 4], quad[640 * 528 * 4];
    if (!mem)
        return 2;
    for (int c = 0; c < 4; c++) {
        texture(mem, c);
        if (!render(stream, n, mem, flat[c])) {
            printf("gx_texture: no Vulkan device, skipped\n");
            return 77;
        }
    }
    texture(mem, -1);
    CHECK(render(stream, n, mem, quad));
    /* The face (x 223..415, y 143..337 of the 640x480 frame); the quadrant edges are at x 274 and y 240. */
    static const unsigned X[2] = { 250, 360 }, Y[2] = { 190, 290 };
    for (int qy = 0; qy < 2; qy++)
        for (int qx = 0; qx < 2; qx++) {
            int colour = qy * 2 + (1 - qx); /* mirrored: see above */
            uint32_t want = px(flat[colour], X[qx], Y[qy]), got = px(quad, X[qx], Y[qy]);
            printf("quadrant %d at (%u, %u): quad texture %08x, flat texture %08x\n", colour, X[qx], Y[qy], got, want);
            CHECK(got == want);
            /* The four flat textures must give four different pixels here, or the equality says nothing. */
            for (int i = 0; i < 4; i++)
                for (int j = 0; j < i; j++)
                    CHECK(px(flat[i], X[qx], Y[qy]) != px(flat[j], X[qx], Y[qy]));
        }
    /* Off the face the frame is the clear colour. */
    CHECK(px(quad, 20, 20) == px(flat[0], 20, 20));
    copy_list(mem, stream, n, flat[0]);
    /* Display copy from a solid red 16x2 EFB into padded XFB rows, doubling vertically. */
    rl_gxvk *display = rl_gxvk_create();
    if (display) {
        rl_gxvk_set_mem1(display, mem, MEM1_SIZE, NULL);
        rlfl_copy c = { .src = { 0, 0, 16, 2 }, .to_texture = 1, .clear_color = 1, .clear_rgba = 0xff0000ff };
        rl_gxvk_copy(display, &c);
        c = (rlfl_copy){ .src = { 0, 0, 16, 2 }, .stride = 64, .y_scale = 128, .invert = 1, .filter = { 0, 64, 0 } };
        memset(mem, 0xa5, 256);
        rl_gxvk_copy(display, &c);
        CHECK(mem[0] == 82 && mem[1] == 90 && mem[2] == 82 && mem[3] == 240);
        CHECK(mem[32] == 0xa5 && mem[128] == 82 && mem[192] == 0xa5);
        rl_gxvk_destroy(display);
    } else {
        CHECK(display != NULL);
    }
    selectors(stream, n, mem);
    bumps(stream, n, mem);
    warp(stream, n, mem);
    check_pokes(stream, n, mem);
    copy_order(mem);
    free(mem);
    if (fails)
        fprintf(stderr, "gx_texture: %d checks failed\n", fails);
    else
        printf("gx_texture: ok\n");
    return fails ? 1 : 0;
}
