/**
 * @file test_gxvk.c
 * @brief The GameCube renderer (gxvk.c) on a real Vulkan device (lavapipe when it is installed): hand-written
 * draws in rlfl_draw form, with the pass-through programs of tests/gxvk (gxvk_spv.h), checked pixel by pixel in the
 * EFB and in the XFB frame. Each test skips, saying so, when the machine has no Vulkan device.
 */
#include "runner.h"

#include "gxvk.h"
#include "png.h"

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

static rl_gxvk *up(void)
{
    setenv("VK_LOADER_DRIVERS_SELECT", "*lvp*", 0);
    rl_gxvk_require();
    rl_gxvk *g = rl_gxvk_create();
    if (!g)
        printf("    (no Vulkan device: skipped)\n");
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
    d->frag = gxvk_test_frag;
    d->frag_words = sizeof gxvk_test_frag / 4;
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

TEST(gxvk_keeps_the_nearer_quad_with_z_less_and_update)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene a, b;
    quad qa = { -1, -1, 1, 1, 0.25f, { 1, 1, 1, 1 } };
    quad qb = { -1, -1, 1, 1, 0.75f, { 0, 0, 0, 1 } };
    scene_init(&a, &qa);
    scene_init(&b, &qb);
    /* The EFB starts at depth 0: a quad tested LEQUAL is not drawn. */
    a.regs[0x1100 + 0x40] = 1 | 3u << 1 | 1u << 4; /* enable, LEQUAL, update */
    rl_gxvk_draw(g, &a.d);
    uint8_t p0[4];
    CHECK(rl_gxvk_read_efb(g, 480, 396, 1, 1, p0, NULL));
    CHECK_EQ(p0[0], 0);
    a.regs[0x1100 + 0x40] = 1 | 7u << 1 | 1u << 4; /* enable, ALWAYS, update */
    b.regs[0x1100 + 0x40] = 1 | 1u << 1 | 1u << 4; /* enable, LESS, update */
    rl_gxvk_draw(g, &a.d);
    rl_gxvk_draw(g, &b.d);
    uint8_t p[4];
    float z = 0;
    CHECK(rl_gxvk_read_efb(g, 480, 396, 1, 1, p, &z));
    CHECK_EQ(p[0], 255); /* the near white quad stayed */
    CHECK(z > 0.249f && z < 0.251f);
    /* Without update the far black quad passes GREATER and is drawn, but writes no depth. */
    b.regs[0x1100 + 0x40] = 1 | 4u << 1;
    rl_gxvk_draw(g, &b.d);
    CHECK(rl_gxvk_read_efb(g, 480, 396, 1, 1, p, &z));
    CHECK_EQ(p[0], 0);
    CHECK(z > 0.249f && z < 0.251f);
    /* z off: a far white quad is drawn whatever the depth, and the depth stays. */
    qa.z = 0.9f;
    scene_init(&a, &qa);
    rl_gxvk_draw(g, &a.d);
    CHECK(rl_gxvk_read_efb(g, 480, 396, 1, 1, p, &z));
    CHECK_EQ(p[0], 255);
    CHECK(z > 0.249f && z < 0.251f);
    rl_gxvk_destroy(g);
}

TEST(gxvk_blends_by_source_alpha_and_subtracts)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    quad q = FULL;
    scene_init(&s, &q);
    rl_gxvk_draw(g, &s.d); /* white at the bottom right */
    q.rgba[0] = q.rgba[1] = q.rgba[2] = 0.0f;
    q.rgba[3] = 0.5f;
    scene_init(&s, &q);
    /* blend on, colour update, src SRCALPHA (4), dst INVSRCALPHA (5) */
    s.regs[0x1100 + 0x41] = 1 | 1u << 3 | 5u << 5 | 4u << 8;
    rl_gxvk_draw(g, &s.d);
    CHECK(near(px(g, 480, 396) | 0xFF, 0x808080FFu, 1));
    /* subtract: dst - src, factors ignored: 128 - 64 */
    q.rgba[0] = q.rgba[1] = q.rgba[2] = 0.25f;
    q.rgba[3] = 1.0f;
    scene_init(&s, &q);
    s.regs[0x1100 + 0x41] = 1 | 1u << 3 | 1u << 11;
    rl_gxvk_draw(g, &s.d);
    CHECK(near(px(g, 480, 396) | 0xFF, 0x404040FFu, 1));
    rl_gxvk_destroy(g);
}

TEST(gxvk_culls_by_gen_mode_with_clockwise_front_faces)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    scene_init(&s, &FULL);
    s.regs[0x1100 + 0x00] = 3u << 14; /* cull all */
    rl_gxvk_draw(g, &s.d);
    CHECK_EQ(px(g, 480, 396), 0x00000000u);
    s.regs[0x1100 + 0x00] = 2u << 14; /* cull front: the quad winds clockwise, so it goes */
    rl_gxvk_draw(g, &s.d);
    CHECK_EQ(px(g, 480, 396), 0x00000000u);
    s.regs[0x1100 + 0x00] = 1u << 14; /* cull back: it stays */
    rl_gxvk_draw(g, &s.d);
    CHECK_EQ(px(g, 480, 396), 0xFFFFFFFFu);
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
    CHECK_EQ(px(g, 399, 300), 0u);
    CHECK_EQ(px(g, 500, 349), 0u);
    CHECK_EQ(px(g, 450, 350), 0u);
    rl_gxvk_destroy(g);
}

TEST(gxvk_builds_one_pipeline_per_key_and_state_and_uploads_a_texture_once)
{
    rl_gxvk *g = up();
    if (!g)
        return;
    static scene s;
    scene_init(&s, &FULL);
    rl_gxvk_draw(g, &s.d);
    rl_gxvk_draw(g, &s.d);
    s.regs[0x1100 + 0x40] = 1 | 7u << 1 | 1u << 4;
    rl_gxvk_draw(g, &s.d);
    rl_gxvk_stats st;
    rl_gxvk_get_stats(g, &st);
    CHECK_EQ(st.draws, 3);
    CHECK_EQ(st.pipelines, 2);
    CHECK_EQ(st.textures, 1);
    rl_gxvk_destroy(g);
}

TEST(gxvk_copies_to_the_xfb_clears_the_rectangle_and_dumps_the_frame)
{
    char dir[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/rl_gxvk_XXXXXX", tmp && *tmp ? tmp : ".");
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
