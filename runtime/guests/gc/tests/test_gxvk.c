/**
 * @file test_gxvk.c
 * @brief The GameCube renderer (gxvk.c) on a real Vulkan device (lavapipe when it is installed): hand-written
 * draws in rlfl_draw form, with the stand-in programs of tests/gxvk (gxvk_spv.h, one per EFB access), checked pixel
 * by pixel in the EFB and in the XFB frame. The pixel engine (z test, blending, culling) runs in gpus/flipper's
 * programs and is tested there; here the renderer's own parts: the EFB images, scissor, readback and the format's
 * decode, the copy's clears, pipelines, and the ordered access's barriers. RELIFT_GC_PE picks the access (run once
 * per access). Each test skips, saying so, when the machine has no Vulkan device.
 */
#include "runner.h"

#include "gc.h"
#include "gxvk.h"
#include "png.h"
#include "relift/post.h"
#include "relift/settings.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gxvk/gxvk_spv.h"

#define REGS_WORDS 0x1208u

/** @brief BP words: blend off, colour and alpha update on; z off; no culling. */
#define CM_WRITE 0x18u

typedef struct quad {
    float x0, y0, x1, y1, z;
    float rgba[4];
} quad;

typedef struct scene {
    rlfl_draw d;
    uint32_t regs[REGS_WORDS];
    float v[6 * RLFL_VERTEX_FLOATS];
    uint8_t tex[2 * 2 * 4];
} scene;

/** @brief How the renderer reaches the EFB (the stand-in fragment program differs). */
static uint32_t g_pe;

static rl_gxvk *up(void)
{
    setenv("VK_LOADER_DRIVERS_SELECT", "*lvp*", 0);
    rl_gxvk_require();
    rl_gxvk *g = rl_gxvk_create();
    if (!g)
        printf("    (no Vulkan device: skipped)\n");
    else
        g_pe = rl_gxvk_pe(g);
    return g;
}

static void vert(float *v, float x, float y, float z, float u, float t, const float *rgba)
{
    memset(v, 0, RLFL_VERTEX_FLOATS * sizeof *v);
    v[0] = x;
    v[1] = y;
    v[2] = z;
    memcpy(v + 6, rgba, 4 * sizeof *v);
    v[14] = u;
    v[15] = t;
}

/**
 * @brief A draw of a quad from clip (x0, y0) to (x1, y1) (y up) at depth z, texture coordinates 0..1 from the top
 * left, in two triangles that wind clockwise on the screen; a 2x2 texture red, green / blue, white.
 */
static void scene_init(scene *s, const quad *q)
{
    memset(s, 0, sizeof *s);
    static const uint8_t tex[16] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255 };
    memcpy(s->tex, tex, sizeof tex);
    float *v = s->v;
    const float *c = q->rgba;
    /* Top left, top right, bottom left; top right, bottom right, bottom left. */
    vert(v + 0 * RLFL_VERTEX_FLOATS, q->x0, q->y1, q->z, 0, 0, c);
    vert(v + 1 * RLFL_VERTEX_FLOATS, q->x1, q->y1, q->z, 1, 0, c);
    vert(v + 2 * RLFL_VERTEX_FLOATS, q->x0, q->y0, q->z, 0, 1, c);
    vert(v + 3 * RLFL_VERTEX_FLOATS, q->x1, q->y1, q->z, 1, 0, c);
    vert(v + 4 * RLFL_VERTEX_FLOATS, q->x1, q->y0, q->z, 1, 1, c);
    vert(v + 5 * RLFL_VERTEX_FLOATS, q->x0, q->y0, q->z, 0, 1, c);
    s->regs[0x1100 + 0x41] = CM_WRITE;
    s->regs[0x1200] = 0xFFFFFFFFu;
    rlfl_draw *d = &s->d;
    d->key = 0x6a7e57;
    d->vert = gxvk_test_vert;
    d->vert_words = sizeof gxvk_test_vert / 4;
    /* Under the interlock the EFB's read-modify-write sits inside it, as in the generated programs. */
    d->frag = g_pe == RLFL_PE_FETCH       ? gxvk_test_frag_fetch
              : g_pe == RLFL_PE_INTERLOCK ? gxvk_test_frag_interlock
                                          : gxvk_test_frag_image;
    d->frag_words = g_pe == RLFL_PE_FETCH       ? sizeof gxvk_test_frag_fetch / 4
                    : g_pe == RLFL_PE_INTERLOCK ? sizeof gxvk_test_frag_interlock / 4
                                                : sizeof gxvk_test_frag_image / 4;
    d->prim = RLFL_TRIANGLES;
    d->vertices = s->v;
    d->vertex_count = 6;
    d->regs = s->regs;
    d->regs_words = REGS_WORDS;
    d->maps[0] = (rlfl_map){ .used = 1, .id = 0x7e5, .width = 2, .height = 2, .rgba = s->tex };
    d->vp_x = 0;
    d->vp_y = 0;
    d->vp_w = RL_GXVK_EFB_W;
    d->vp_h = RL_GXVK_EFB_H;
    d->vp_far = 1;
    d->scissor[2] = RL_GXVK_EFB_W;
    d->scissor[3] = RL_GXVK_EFB_H;
}

static const quad FULL = { -1, -1, 1, 1, 0.5f, { 1, 1, 1, 1 } };

TEST(gxvk_forced_msaa_resolves_only_forward_display_copies)
{
    setenv("RELIFT_GC_PE", "ordered", 0);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("picture.aa", "msaa4x"), RL_SETTING_OK);
    rl_gxvk *g = up();
    if (!g) {
        CHECK(getenv("RELIFT_TEST_GC_MSAA_REQUIRE") == NULL);
        t_skip("no usable GameCube Vulkan renderer");
        return;
    }
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    if (!rl_post_msaa_supported(4) && !getenv("RELIFT_TEST_GC_MSAA_REQUIRE")) {
        rl_gxvk_destroy(g);
        t_skip("no 4x attachmentless rasterization");
        return;
    }
    CHECK(rl_post_msaa_supported(4));
    uint8_t xfb[8];
    rl_gxvk_set_mem1(g, xfb, sizeof xfb, NULL);
    rl_gxvk_raw_capture(g, true);
    scene s;
    quad q = FULL;
    q.x1 = 0.5f / 320.0f;
    scene_init(&s, &q);
    memset(s.tex, 255, sizeof s.tex);
    rlfl_copy c = { .src = { 319, 30, 4, 1 }, .clear_color = 1, .clear_z = 1,
                    .stride = 8, .y_scale = 256, .filter = { 0, 64, 0 } };
    uint8_t pixels[16];
    uint32_t w, h;
    for (int pass = 0; pass < 5; pass++) {
        s.regs[0x1100] = pass == 1 ? 1u << 9 : 0;
        rl_gxvk_draw(g, &s.d);
        if (pass == 2) {
            rlfl_copy feedback = { .src = { 319, 30, 3, 1 }, .to_texture = 1 };
            rl_gxvk_copy(g, &feedback);
        }
        if (pass == 3) {
            uint8_t raw[4];
            CHECK(rl_gxvk_read_efb(g, 320, 30, 1, 1, raw, NULL));
            CHECK_EQ(raw[0], 0);
        }
        c.frame = pass + 1;
        rl_gxvk_copy(g, &c);
        CHECK_EQ(rl_gxvk_frame(g, pixels, sizeof pixels, &w, &h), c.frame);
        CHECK_EQ(pixels[0], 255);
        CHECK_EQ(pixels[4], pass == 0 || pass == 4 ? 128 : 0);
        CHECK_EQ(pixels[8], 0);
        CHECK_EQ(xfb[0], 235);
        CHECK_EQ(xfb[2], pass == 0 || pass == 4 ? 126 : 16);
        CHECK_EQ(xfb[4], 16);
    }
    rl_gxvk_destroy(g);
}

/** @brief The EFB pixel at x, y as 0xRRGGBBAA. */
static uint32_t px(rl_gxvk *g, uint32_t x, uint32_t y)
{
    uint8_t p[4] = { 0 };
    if (!rl_gxvk_read_efb(g, x, y, 1, 1, p, NULL))
        return 0xDEADBEEFu;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/** @brief Whether every channel of a and b (0xRRGGBBAA) is within tol. */
static bool near(uint32_t a, uint32_t b, int tol)
{
    for (int k = 0; k < 32; k += 8) {
        int x = (int)(a >> k & 0xFF), y = (int)(b >> k & 0xFF);
        if (x - y > tol || y - x > tol)
            return false;
    }
    return true;
}

typedef struct cpu_efb {
    rl_gxvk *g;
    uint32_t zcontrol;
} cpu_efb;

static uint32_t cpu_access(void *user, const rl_gc_efb *op)
{
    cpu_efb *cpu = user;
    return rl_gxvk_efb(cpu->g, cpu->zcontrol, op);
}

TEST(gxvk_cpu_peeks_drawn_words_and_pokes_before_copy)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    rl_gc *m = rl_gc_create();
    CHECK(m);
    cpu_efb cpu = { .g = g };
    rl_gc_set_efb(m, cpu_access, &cpu);
    static scene s;
    scene_init(&s, &FULL);
    rl_gxvk_draw(g, &s.d);
    uint32_t c = 0xC8000000u | (132u << 12) | (160u << 2), z = c | 0x400000u;
    rl_gc_write(m, 0xCC001008, 2, 6); /* actual alpha */
    CHECK_EQ(rl_gc_read(m, c, 4), 0xFFFF0000u);
    CHECK_EQ(rl_gc_read(m, z, 4), 0x7FFFFFu);
    rl_gc_write(m, 0xCC001000, 2, 0x1F); /* always, update */
    rl_gc_write(m, 0xCC001002, 2, CM_WRITE);
    rl_gc_write(m, 0xCC001006, 2, 0x700); /* always */
    rl_gc_write(m, c, 4, 0x44123456);
    rl_gc_write(m, z, 4, 0xAB987654u);
    rlfl_copy copy = { .src = { 160, 132, 2, 1 }, .frame = 1 };
    rl_gxvk_copy(g, &copy);
    uint8_t frame[8];
    uint32_t w, h;
    CHECK_EQ(rl_gxvk_frame(g, frame, sizeof frame, &w, &h), 1);
    CHECK_EQ(memcmp(frame, (uint8_t[]){ 0x12, 0x34, 0x56, 255, 255, 0, 0, 255 }, 8), 0);
    CHECK_EQ(rl_gc_read(m, c, 4), 0xFF123456u);
    CHECK_EQ(rl_gc_read(m, z, 4), 0x987654);
    CHECK_EQ(rl_gc_read(m, z + 4, 4), 0x7FFFFF);
    CHECK_EQ(rl_gc_read(m, 0xC8000A00u, 4), 0); /* x = 640 */
    CHECK_EQ(rl_gc_read(m, 0xC8210000u, 4), 0); /* y = 528 */
    CHECK_EQ(rl_gc_unmapped(m), 0);
    rl_gc_destroy(m);
    rl_gxvk_destroy(g);
}

TEST(gxvk_cpu_pokes_use_the_pe_registers_and_current_format)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    rl_gc *m = rl_gc_create();
    CHECK(m);
    cpu_efb cpu = { .g = g, .zcontrol = 1 };
    rl_gc_set_efb(m, cpu_access, &cpu);
    uint32_t c = 0xC820F9FCu, z = c | 0x400000u; /* (639,527) */
    rl_gc_write(m, 0xCC001002, 2, CM_WRITE);
    rl_gc_write(m, 0xCC001006, 2, 0x700);
    rl_gc_write(m, 0xCC001008, 2, 6);
    rl_gc_write(m, c, 4, 0x40804020);
    CHECK_EQ(rl_gc_read(m, c, 4), 0x41824120);
    rl_gc_write(m, 0xCC001008, 2, 4);
    CHECK_EQ(rl_gc_read(m, c, 4), 0x00824120);
    rl_gc_write(m, 0xCC001008, 2, 5);
    CHECK_EQ(rl_gc_read(m, c, 4), 0xFF824120u);
    rl_gc_write(m, 0xCC001008, 2, 6);
    rl_gc_write(m, 0xCC001006, 2, 0x480); /* greater than 128 */
    rl_gc_write(m, c, 4, 0x80FFFF00u);
    CHECK_EQ(rl_gc_read(m, c, 4), 0x41824120);
    rl_gc_write(m, 0xCC001004, 2, 0x1C0); /* replace destination alpha */
    rl_gc_write(m, 0xCC001002, 2, 0x10); /* alpha only */
    rl_gc_write(m, c, 4, 0xFFFFFFFFu);
    CHECK_EQ(rl_gc_read(m, c, 4), 0xC3824120u);
    rl_gc_write(m, 0xCC001002, 2, 0x129); /* add, colour only */
    rl_gc_write(m, c, 4, 0xFF804000u);
    CHECK_EQ(rl_gc_read(m, c, 4), 0xC3FF8220u);
    rl_gc_write(m, 0xCC001002, 2, 0x600A); /* XOR */
    rl_gc_write(m, c, 4, 0xFFFF0000u);
    CHECK_EQ(rl_gc_read(m, c, 4), 0xC3008220u);
    CHECK_EQ(rl_gc_read(m, c - 4, 4), 0);
    rl_gc_write(m, 0xCC001000, 2, 0x10); /* Z update without comparison */
    rl_gc_write(m, z, 4, 0xAB123456u);
    rl_gc_write(m, 0xCC001000, 2, 0x13); /* less */
    rl_gc_write(m, z, 4, 0xFFFFFF);
    CHECK_EQ(rl_gc_read(m, z, 4), 0x123456);
    rl_gc_write(m, z, 4, 0x123450);
    rl_gc_write(m, 0xCC001000, 2, 0xF); /* updates disabled */
    rl_gc_write(m, z, 4, 0);
    CHECK_EQ(rl_gc_read(m, z, 4), 0x123450);
    cpu.zcontrol = 2; /* RGB565 / linear Z16 */
    rl_gc_write(m, 0xCC001002, 2, CM_WRITE);
    rl_gc_write(m, c, 4, 0xFF804020u);
    CHECK_EQ(rl_gc_read(m, c, 4), 0xFF844121u);
    rl_gc_write(m, 0xCC001000, 2, 0x1F);
    rl_gc_write(m, z, 4, 0x123450); /* Z16 is stored compressed at write time */
    CHECK_EQ(rl_gc_read(m, z, 4), 0x1234);
    for (unsigned mode = 1; mode <= 3; mode++) {
        cpu.zcontrol = 2 | mode << 3;
        rl_gc_write(m, z, 4, 0xFFFFFF); /* Z16 is stored compressed at write time */
        CHECK_EQ(rl_gc_read(m, z, 4), mode == 3 ? 0xCFFF : 0xFFFF);
    }
    rl_gc_destroy(m);
    rl_gxvk_destroy(g);
}

TEST(gxvk_feedback_updates_are_ordered_and_only_the_first_read_waits)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    rl_gxvk_stats before, after;
    rl_gxvk_get_stats(g, &before);
    const uint32_t words[] = { 73, 49, 0x87654321 };
    rl_gxvk_feedback_write(g, 2, words, 3);
    rl_gxvk_feedback_write(g, 3, words, 1);
    rl_gxvk_get_stats(g, &after);
    CHECK_EQ(after.submits, before.submits);
    CHECK_EQ(rl_gxvk_feedback_read(g, 2), 73);
    CHECK_EQ(rl_gxvk_feedback_read(g, 3), 73);
    CHECK_EQ(rl_gxvk_feedback_read(g, 4), 0x87654321);
    CHECK_EQ(rl_gxvk_feedback_read(g, 1), 0);
    rl_gxvk_get_stats(g, &after);
    CHECK_EQ(after.submits, before.submits + 1);
    rl_gxvk_destroy(g);
}

TEST(gxvk_pe_metric_halfwords_are_low_first_read_only_and_reset_in_order)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    rl_gc_set_pe_feedback(m, rl_gxvk_pe_read, g);
    rlfl_sink sink;
    rl_gxvk_sink(g, &sink);
    const uint32_t pixels[] = { 0x12345678u, 3 };
    rl_gxvk_feedback_write(g, 4, pixels, 2);
    rl_gc_write(m, RL_GC_PE_PERF, 2, 77);
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_PERF, 2), 0x159Eu);
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_PERF + 2, 2), 0xC48Du);
    /* Copy clocks are a raw 32-bit value, not a pixel count divided by four. */
    const uint32_t clocks = 0xFEDCBA98u;
    rl_gxvk_feedback_write(g, 14, &clocks, 1);
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_PERF + 22, 2), 0xFEDCu);
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_PERF + 20, 2), 0xBA98u);
    sink.feedback(sink.user, 0x57, 0xAAA);
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_PERF + 22, 2), 0);
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_PERF + 20, 2), 0);
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_PERF + 2, 2), 0);
    CHECK_EQ(rl_gc_read(m, RL_GC_PE_PERF, 2), 0);
    rl_gc_destroy(m);
    rl_gxvk_destroy(g);
}

TEST(gxvk_draws_a_textured_quad_the_right_way_up)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    scene_init(&s, &FULL);
    rl_gxvk_draw(g, &s.d);
    /* Texel row 0 (red, green) is the EFB's top half: clip y up, EFB row 0 at the top. */
    CHECK_EQ(px(g, 160, 132), 0xFF0000FFu);
    CHECK_EQ(px(g, 480, 132), 0x00FF00FFu);
    CHECK_EQ(px(g, 160, 396), 0x0000FFFFu);
    CHECK_EQ(px(g, 480, 396), 0xFFFFFFFFu);
    CHECK_EQ(px(g, 0, 0), 0xFF0000FFu);
    CHECK_EQ(px(g, 639, 527), 0xFFFFFFFFu);
    rl_gxvk_stats st;
    rl_gxvk_get_stats(g, &st);
    CHECK_EQ(st.draws, 1);
    CHECK_EQ(st.dropped, 0);
    rl_gxvk_destroy(g);
}

/** @brief One visible triangle per pixel, then a different red blended over the previous triangle. The right
 * half of the EFB gets the same triangles in two explicit draws. */
static void large_draw(uint32_t count, uint32_t words, uint32_t expected_draws)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    scene_init(&s, &FULL);
    uint32_t *regs = calloc(REGS_WORDS + count * words, sizeof *regs);
    float *v = calloc(count * 3 * RLFL_VERTEX_FLOATS, sizeof *v);
    CHECK(regs && v);
    memcpy(regs, s.regs, sizeof s.regs);
    regs[0x1201] = words;
    for (uint32_t t = 0; t < count; t++) {
        /* Visit distinct tiles before returning to one, so ordered mode need not barrier per pixel. */
        uint32_t pixel = expected_draws > 1 && t == count - 1 ? t - 1 : t;
        float x = (float)(pixel % 40 * 8 + pixel / (40 * 64) % 8);
        float y = (float)(pixel / 40 % 64 * 8 + pixel / (40 * 64 * 8));
        regs[REGS_WORDS + t * words] = t == count - 1 ? 192 : 64;
        for (uint32_t i = 0; i < 3; i++) {
            float *p = v + (3 * t + i) * RLFL_VERTEX_FLOATS;
            vert(p, (x + (i == 1 ? 1.25f : 0)) / 320 - 1, 1 - (y + (i == 2 ? 1.25f : 0)) / 264, 0.5f, 0, 0,
                 FULL.rgba);
            p[30] = (float)t;
        }
    }
    s.d.vertices = v;
    s.d.vertex_count = count * 3;
    s.d.regs = regs;
    s.d.regs_words = REGS_WORDS + count * words;
    rl_gxvk_stats before, st;
    rl_gxvk_get_stats(g, &before);
    rl_gxvk_draw(g, &s.d);
    rl_gxvk_get_stats(g, &st);
    CHECK_EQ(st.dropped, 0);
    CHECK_EQ(st.draws, expected_draws);
    s.d.vp_x = 320;
    s.d.vertex_count -= 3;
    s.d.regs_words -= words;
    rl_gxvk_draw(g, &s.d);
    float *last = v + (count - 1) * 3 * RLFL_VERTEX_FLOATS;
    for (uint32_t i = 0; i < 3; i++)
        last[i * RLFL_VERTEX_FLOATS + 30] = 0;
    s.d.vertices = last;
    s.d.vertex_count = 3;
    regs[REGS_WORDS] = 192;
    s.d.regs_words = REGS_WORDS + words;
    rl_gxvk_draw(g, &s.d);
    rl_gxvk_get_stats(g, &st);
    CHECK_EQ(st.submits, before.submits);
    uint32_t p = count - expected_draws;
    uint32_t x = p % 40 * 8 + p / (40 * 64) % 8, y = p / 40 % 64 * 8 + p / (40 * 64 * 8);
    CHECK_EQ(px(g, x, y), px(g, x + 320, y));
    CHECK_EQ(px(g, x, y), expected_draws == 1 ? 0x600000FFu : 0x700000FFu);
    CHECK_EQ(px(g, 0, 0), 0x200000FFu);
    rl_gxvk_get_stats(g, &st);
    CHECK_EQ(st.dropped, 0);
    free(regs);
    free(v);
    rl_gxvk_destroy(g);
}

TEST(gxvk_splits_at_vertex_and_register_limits)
{
    large_draw(21845, 22, 1);
    large_draw(21846, 22, 2);
    /* Two colour channels and eight texgens: 106 words per triangle. */
    large_draw(((8u << 20) / 4 - REGS_WORDS) / 106 + 1, 106, 2);
}

TEST(gxvk_feeds_the_register_buffer_and_vertex_colour_to_the_programs)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    quad q = FULL;
    q.rgba[0] = 0.0f; /* vertex colour cyan */
    scene_init(&s, &q);
    s.regs[0x1200] = 0x8080FFFFu; /* konst: half red, half green, full blue */
    rl_gxvk_draw(g, &s.d);
    /* White texel x cyan x konst: red 0, green ~128, blue 255. */
    CHECK(near(px(g, 480, 396), 0x0080FFFFu, 1));
    /* Red texel x cyan: black. */
    CHECK(near(px(g, 160, 132), 0x000000FFu, 1));
    rl_gxvk_destroy(g);
}

TEST(gxvk_clips_to_the_scissor_box)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    scene_init(&s, &FULL);
    s.d.scissor[0] = 400;
    s.d.scissor[1] = 300;
    s.d.scissor[2] = 500;
    s.d.scissor[3] = 350;
    rl_gxvk_draw(g, &s.d);
    CHECK_EQ(px(g, 400, 300), 0xFFFFFFFFu);
    CHECK_EQ(px(g, 499, 349), 0xFFFFFFFFu);
    /* Untouched pixels: zero words, read as RGB8 with alpha 255. */
    CHECK_EQ(px(g, 399, 300), 0xFFu);
    CHECK_EQ(px(g, 500, 349), 0xFFu);
    CHECK_EQ(px(g, 450, 350), 0xFFu);
    rl_gxvk_destroy(g);
}

TEST(gxvk_builds_one_pipeline_per_key_and_uploads_a_texture_once)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    scene_init(&s, &FULL);
    rl_gxvk_draw(g, &s.d);
    rl_gxvk_draw(g, &s.d);
    /* BP state is the program's business: the same key, the same pipeline. */
    s.regs[0x1100 + 0x40] = 1 | 7u << 1 | 1u << 4;
    rl_gxvk_draw(g, &s.d);
    s.d.key++;
    rl_gxvk_draw(g, &s.d);
    rl_gxvk_stats st;
    rl_gxvk_get_stats(g, &st);
    CHECK_EQ(st.draws, 4);
    CHECK_EQ(st.pipelines, 2);
    CHECK_EQ(st.textures, 1);
    rl_gxvk_destroy(g);
}

TEST(gxvk_draw_arena_grows_without_submitting_and_recycles_after_readback)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    scene_init(&s, &FULL);
    s.d.scissor[3] = 1;
    for (unsigned frame = 0; frame < 2; frame++) {
        rl_gxvk_stats before, after;
        rl_gxvk_get_stats(g, &before);
        /* Exceed both the old 8 MiB register buffer and 1024 descriptor sets.
         * Keep the first and last pixels alive across every block switch. */
        for (unsigned i = 0; i < 1100; i++) {
            s.d.scissor[0] = i ? 2 : 1;
            s.d.scissor[2] = s.d.scissor[0] + 1;
            s.regs[0x1000] = i;
            s.regs[0x1200] = (i == 0) != (frame == 0) ? 0x00FFFFFFu : 0xFFFFFFFFu;
            rl_gxvk_draw(g, &s.d);
        }
        rl_gxvk_get_stats(g, &after);
        CHECK_EQ(after.draws, before.draws + 1100);
        CHECK_EQ(after.submits, before.submits);
        CHECK(near(px(g, 1, 0), frame ? 0x000000FFu : 0xFF0000FFu, 1));
        CHECK(near(px(g, 2, 0), frame ? 0xFF0000FFu : 0x000000FFu, 1));
        rl_gxvk_get_stats(g, &after);
        CHECK_EQ(after.submits, before.submits + 2);
    }
    rl_gxvk_destroy(g);
}

TEST(gxvk_reuses_the_last_draws_registers_and_uploads_changed_ones)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    quad q = FULL;
    q.rgba[0] = 0.0f; /* vertex colour cyan */
    scene_init(&s, &q);
    s.regs[0x1200] = 0x8080FFFFu;
    rl_gxvk_draw(g, &s.d);
    /* Matrix memory was consumed by CPU vertex setup. Neither edge of that
     * range is live in the GPU draw, but the first XF register still is. */
    s.regs[0] = 1;
    s.regs[0xfff] = 2;
    rl_gxvk_draw(g, &s.d);
    rl_gxvk_stats st;
    rl_gxvk_get_stats(g, &st);
    CHECK_EQ(st.regs_uploads, 1);
    /* One word changed (the konst's green): uploaded, and the draw uses it. */
    s.regs[0x1200] = 0x8000FFFFu;
    rl_gxvk_draw(g, &s.d);
    rl_gxvk_get_stats(g, &st);
    CHECK_EQ(st.regs_uploads, 2);
    CHECK_EQ(st.draws, 3);
    s.regs[0x1000] = 3;
    rl_gxvk_draw(g, &s.d);
    rl_gxvk_get_stats(g, &st);
    CHECK_EQ(st.regs_uploads, 3);
    CHECK(near(px(g, 480, 396), 0x0000FFFFu, 1));
    rl_gxvk_destroy(g);
}

TEST(gxvk_copies_to_the_xfb_clears_the_rectangle_and_dumps_the_frame)
{
    char dir[512];
    snprintf(dir, sizeof dir, "%s/rl_gxvk_XXXXXX", t_tmpdir());
    CHECK(mkdtemp(dir) != NULL);
    char env[600];
    snprintf(env, sizeof env, "%s:1,3", dir);
    setenv("RELIFT_GC_DUMP", env, 1);
    rl_gxvk *g = up();
    if (!g) {
        rmdir(dir);
        return;
    }
    static scene s;
    scene_init(&s, &FULL);
    rl_gxvk_draw(g, &s.d);
    rlfl_copy c = { .src = { 0, 0, 640, 480 },
                    .clear_color = 1,
                    .clear_alpha = 1,
                    .clear_z = 1,
                    .clear_rgba = 0x112233FFu,
                    .clear_zvalue = 0x800000,
                    .frame = 1 };
    rl_gxvk_copy(g, &c);
    static uint8_t f[640 * 480 * 4];
    uint32_t w = 0, h = 0;
    CHECK_EQ(rl_gxvk_frame(g, f, sizeof f, &w, &h), 1);
    CHECK_EQ(w, 640);
    CHECK_EQ(h, 480);
    CHECK_EQ(f[(100 * 640 + 100) * 4 + 0], 255); /* red, top left */
    CHECK_EQ(f[(100 * 640 + 100) * 4 + 1], 0);
    CHECK_EQ(f[(400 * 640 + 600) * 4 + 2], 255); /* white, bottom right */
    CHECK_EQ(f[(400 * 640 + 600) * 4 + 1], 255);
    /* The copied rectangle is cleared; the rows under it are not. */
    CHECK_EQ(px(g, 100, 100), 0x112233FFu);
    CHECK_EQ(px(g, 600, 479), 0x112233FFu);
    CHECK_EQ(px(g, 600, 480), 0xFFFFFFFFu);
    uint8_t p[4];
    float z = 0;
    CHECK(rl_gxvk_read_efb(g, 10, 10, 1, 1, p, &z));
    CHECK(z > 0.49f && z < 0.51f);

    /* Frame 1 was asked for, frame 2 was not. */
    c.frame = 2;
    rl_gxvk_copy(g, &c);
    char path[600];
    snprintf(path, sizeof path, "%s/gc-frame-2.png", dir);
    CHECK(access(path, F_OK) != 0);
    snprintf(path, sizeof path, "%s/gc-frame-1.png", dir);
    FILE *fp = fopen(path, "rb");
    CHECK(fp != NULL);
    static uint8_t png[2 << 20];
    size_t n = fread(png, 1, sizeof png, fp);
    fclose(fp);
    uint32_t pw = 0, ph = 0;
    uint8_t *img = rl_png_read_rgba(png, n, &pw, &ph);
    CHECK(img != NULL);
    CHECK_EQ(pw, 640);
    CHECK_EQ(ph, 480);
    CHECK_EQ(img[(100 * 640 + 100) * 4 + 0], 255);
    CHECK_EQ(img[(400 * 640 + 600) * 4 + 2], 255);
    CHECK_EQ(img[(400 * 640 + 100) * 4 + 2], 255); /* blue, bottom left */
    CHECK_EQ(img[(400 * 640 + 100) * 4 + 0], 0);
    free(img);
    unlink(path);
    rmdir(dir);
    rl_gxvk_destroy(g);
}

static void check_scanout_frame(rl_gxvk *g, uint64_t field, uint32_t height, const uint8_t *expected)
{
    uint8_t pixels[2 * 4 * 4] = { 0 };
    uint32_t w = 0, h = 0;
    CHECK_EQ(rl_gxvk_frame(g, pixels, sizeof pixels, &w, &h), field);
    CHECK_EQ(w, 2);
    CHECK_EQ(h, height);
    CHECK(memcmp(pixels, expected, 2 * height * 4) == 0);
}

static void check_scanout_dump(const char *dir, uint64_t field, uint32_t height, const uint8_t *expected)
{
    char path[600];
    snprintf(path, sizeof path, "%s/gc-frame-%u.png", dir, (unsigned)field);
    FILE *fp = fopen(path, "rb");
    CHECK(fp != NULL);
    uint8_t png[512];
    size_t n = fread(png, 1, sizeof png, fp);
    fclose(fp);
    uint32_t w = 0, h = 0;
    uint8_t *pixels = rl_png_read_rgba(png, n, &w, &h);
    CHECK(pixels != NULL);
    CHECK_EQ(w, 2);
    CHECK_EQ(h, height);
    CHECK(memcmp(pixels, expected, 2 * height * 4) == 0);
    free(pixels);
}

static void check_scanout_dumps(const char *dir, unsigned expected)
{
    DIR *d = opendir(dir);
    CHECK(d != NULL);
    unsigned count = 0;
    for (struct dirent *e; (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            count++;
    closedir(d);
    CHECK_EQ(count, expected);
}

TEST(gxvk_scanout_delivers_fields_independently_of_dump_selection)
{
    char dir[512], env[600];
    snprintf(dir, sizeof dir, "%s/rl_gxvk_scanout_XXXXXX", t_tmpdir());
    CHECK(mkdtemp(dir) != NULL);
    snprintf(env, sizeof env, "%s:10,11,13,14", dir);
    CHECK_EQ(setenv("RELIFT_GC_DUMP", env, 1), 0);
    rl_gxvk *g = up();
    CHECK_EQ(unsetenv("RELIFT_GC_DUMP"), 0);
    if (!g) {
        rmdir(dir);
        return;
    }

    /* Two distinct YUYV fields with padding between rows. */
    uint8_t ram[32] = {
        [4] = 16, 128, 32, 128, [12] = 48, 128, 64, 128,
        [20] = 16, 128, 32, 168, [28] = 96, 128, 112, 128,
    };
    static const uint8_t even[] = { 0, 0, 0, 255, 18, 18, 18, 255,
                                    37, 37, 37, 255, 55, 55, 55, 255 };
    static const uint8_t woven[] = { 0, 0, 0, 255, 18, 18, 18, 255,
                                     63, 0, 0, 255, 82, 0, 18, 255,
                                     37, 37, 37, 255, 55, 55, 55, 255,
                                     93, 93, 93, 255, 111, 111, 111, 255 };
    rl_gxvk_set_mem1(g, ram, sizeof ram, NULL);

    rl_gxvk_scanout(g, 10, 4, 0, 2, 2, 8);
    check_scanout_frame(g, 10, 2, even);
    check_scanout_dump(dir, 10, 2, even);
    check_scanout_dumps(dir, 1);

    rl_gxvk_scanout(g, 11, 4, 20, 2, 2, 8);
    check_scanout_frame(g, 11, 4, woven);
    check_scanout_dump(dir, 11, 4, woven);
    check_scanout_dumps(dir, 2);

    /* A valid but unselected field is delivered without a dump. */
    rl_gxvk_scanout(g, 12, 4, 0, 2, 2, 8);
    check_scanout_frame(g, 12, 2, even);
    check_scanout_dumps(dir, 2);

    /* A selected field with an invalid odd address is not delivered or dumped. */
    rl_gxvk_scanout(g, 13, 4, 28, 2, 2, 8);
    check_scanout_frame(g, 12, 2, even);
    check_scanout_dumps(dir, 2);

    rl_gxvk_raw_capture(g, true);
    rl_gxvk_scanout(g, 14, 4, 20, 2, 2, 8);
    check_scanout_frame(g, 12, 2, even);
    check_scanout_dumps(dir, 2);

    char path[600];
    snprintf(path, sizeof path, "%s/gc-frame-10.png", dir);
    CHECK_EQ(unlink(path), 0);
    snprintf(path, sizeof path, "%s/gc-frame-11.png", dir);
    CHECK_EQ(unlink(path), 0);
    CHECK_EQ(rmdir(dir), 0);
    rl_gxvk_destroy(g);
}

TEST(gxvk_resolves_three_programmable_samples_on_a_diagonal)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    scene_init(&s, &FULL);
    memset(s.tex, 255, sizeof s.tex);
    s.d.vp_w = s.d.vp_h = 16;
    s.d.vertex_count = 3;
    s.regs[0x1100] = 1u << 9;
    s.regs[0x1143] = 2;
    rlfl_copy c = { .to_texture = 1, .src = { 0, 0, 16, 16 }, .clear_color = 1, .pixel_format = 2, .gen_mode = 512 };
    /* At (7,8) the diagonal x+y=16 accepts (2,2) in twelfths but rejects (9,9).
     * The stand-in has no parity mask: use the same pattern at all four parities. */
    for (int i = 0; i < 2; i++) {
        rl_gxvk_copy(g, &c);
        for (int j = 1; j <= 4; j++)
            s.regs[0x1100 + j] = i ? 0x999922 : 0x992222;
        rl_gxvk_draw(g, &s.d);
        CHECK_EQ(px(g, 7, 8), i ? 0x555555FFu : 0xAAAAAAFFu);
        CHECK_EQ(px(g, 6, 8), 0xFFFFFFFFu);
        CHECK_EQ(px(g, 8, 8), 0x000000FFu);
    }
    rl_gxvk_stats stats;
    rl_gxvk_get_stats(g, &stats);
    CHECK_EQ(stats.dropped, 0);
    rl_gxvk_destroy(g);
}

TEST(gxvk_rgb565_clear_and_format_switch_preserve_packed_words)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    rlfl_copy c = { .to_texture = 1, .src = { 8, 8, 4, 4 }, .clear_color = 1, .clear_rgba = 0x123456FFu };
    rl_gxvk_copy(g, &c);
    c.pixel_format = 2;
    c.clear_rgba = 0xC865354Du;
    c.clear_z = 1;
    c.clear_zvalue = 0x123456;
    rl_gxvk_copy(g, &c);
    uint8_t p[4];
    float z = 0;
    CHECK(rl_gxvk_read_efb(g, 9, 9, 1, 1, p, &z));
    CHECK(z == (float)0x123412 / 16777215.0f);
    CHECK_EQ(px(g, 9, 9), 0xCE6531FFu);
    c.clear_z = c.clear_color = 0;
    c.clear_alpha = 1;
    rl_gxvk_copy(g, &c);
    CHECK_EQ(px(g, 9, 9), 0xCE6531FFu);
    c.clear_alpha = 0;
    c.pixel_format = 1;
    rl_gxvk_copy(g, &c);
    CHECK_EQ(px(g, 9, 9), 0x10B2B29Au);
    rl_gxvk_destroy(g);
}

TEST(gxvk_clears_rgba6_words_by_the_copys_masks)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    scene_init(&s, &FULL);
    s.regs[0x1100 + 0x43] = 1; /* RGBA6_Z24 */
    rl_gxvk_draw(g, &s.d);
    /* Clear alpha only (to 0x40) in a 4x4 rectangle, no XFB copy (to a texture): six bits a channel, A lowest. The
     * stand-in wrote the red texel's RGB8 word 0xFF0000 there, read as RGBA6 fields R 63, G 48, B 0, A 0; the clear
     * keeps the colour bits and sets A to 0x40 >> 2 = 16, read back (16 << 2) | (16 >> 4) = 0x41. */
    rlfl_copy c = { .to_texture = 1, .src = { 8, 8, 4, 4 }, .clear_alpha = 1, .clear_rgba = 0x00000040u,
                    .pixel_format = 1 };
    rl_gxvk_stats before, after;
    rl_gxvk_get_stats(g, &before);
    CHECK(rl_gxvk_sync(g));
    CHECK(rl_gxvk_sync(g)); /* No new work between adjacent tokens. */
    rl_gxvk_get_stats(g, &after);
    CHECK_EQ(after.submits, before.submits + 1);
    rl_gxvk_copy(g, &c);
    CHECK_EQ(px(g, 9, 9), 0xFFC30041u);
    CHECK_EQ(px(g, 12, 9), 0xFFC30000u);
    /* Clear colour only to (0x80, 0x40, 0x20): alpha stays. */
    c.clear_alpha = 0;
    c.clear_color = 1;
    c.clear_rgba = 0x804020FFu;
    rl_gxvk_copy(g, &c);
    CHECK_EQ(px(g, 9, 9), 0x82412041u);
    /* Depth only. */
    c.clear_color = 0;
    c.clear_z = 1;
    c.clear_zvalue = 0x123456;
    rl_gxvk_copy(g, &c);
    uint8_t p[4];
    float z = 0;
    CHECK(rl_gxvk_read_efb(g, 9, 9, 1, 1, p, &z));
    CHECK(z == (float)0x123456 / 16777215.0f);
    CHECK_EQ(p[0], 0x82);
    rl_gxvk_destroy(g);
}

TEST(gxvk_orders_overlapping_triangles_with_barriers)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    scene_init(&s, &FULL);
    /* Two triangles sharing the diagonal: under the ordered access the second waits for the first. The others
     * order in hardware and count no barriers. */
    rl_gxvk_draw(g, &s.d);
    rl_gxvk_stats st;
    rl_gxvk_get_stats(g, &st);
    CHECK_EQ(st.barriers, rl_gxvk_pe(g) == RLFL_PE_ORDERED ? 1u : 0u);
    CHECK_EQ(px(g, 160, 132), 0xFF0000FFu);
    CHECK_EQ(px(g, 480, 396), 0xFFFFFFFFu);
    rl_gxvk_destroy(g);
}

TEST(gxvk_orders_triangles_by_their_pixels_through_the_viewport)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    scene_init(&s, &FULL);
    /* Three small triangles in clip space under the whole-EFB viewport: the first and the third cover pixel (100,
     * 100), the second (500, 400), so under the ordered access only the third waits. */
    static const float at[3][2] = { { 100, 100 }, { 500, 400 }, { 100, 100 } };
    float v[9 * RLFL_VERTEX_FLOATS];
    for (uint32_t t = 0; t < 3; t++)
        for (uint32_t i = 0; i < 3; i++) {
            float x = at[t][0] + (i == 1 ? 2.0f : 0.0f), y = at[t][1] + (i == 2 ? 2.0f : 0.0f);
            vert(v + (3 * t + i) * RLFL_VERTEX_FLOATS, x / 320 - 1, 1 - y / 264, 0.5f, 0, 0, FULL.rgba);
        }
    s.d.vertices = v;
    s.d.vertex_count = 9;
    rl_gxvk_draw(g, &s.d);
    rl_gxvk_stats st;
    rl_gxvk_get_stats(g, &st);
    CHECK_EQ(st.barriers, rl_gxvk_pe(g) == RLFL_PE_ORDERED ? 1u : 0u);
    /* Drawn: untouched pixels read 0xFF. */
    CHECK(px(g, 100, 100) != 0xFFu);
    CHECK(px(g, 500, 400) != 0xFFu);
    rl_gxvk_destroy(g);
}
