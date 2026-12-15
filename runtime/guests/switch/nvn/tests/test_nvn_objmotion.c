/**
 * @file test_nvn_objmotion.c
 * @brief Per-object motion's CPU side (nvn_objmotion.c): the record span of an indexed draw, io::poscap's scratch
 * header, and the motion of a moving and of a still triangle from their capture records (objmotion.frag's math): a
 * triangle moved by a known number of pixels gets exactly that motion, and a still one gets what the camera's
 * reprojection gives (cammotion.comp's answer for the same point).
 */
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <relift/drawpair.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The error bounds below assume each product and sum is rounded on its own: an arm64 compiler would fuse them. */
#pragma STDC FP_CONTRACT OFF

TEST(objmotion_span_is_largest_index_plus_one_without_restart)
{
    const uint16_t i16[6] = { 3, 9, 4, 0xffff, 7, 2 };
    CHECK_EQ(nvn_objmotion_span((const uint8_t *)i16, 1, 6, true), 10u);
    CHECK_EQ(nvn_objmotion_span((const uint8_t *)i16, 1, 6, false), 0x10000u);
    const uint8_t i8[3] = { 5, 1, 2 };
    CHECK_EQ(nvn_objmotion_span(i8, 0, 3, true), 6u);
    const uint32_t i32[3] = { 70000, 1, 2 };
    CHECK_EQ(nvn_objmotion_span((const uint8_t *)i32, 2, 3, true), 70001u);
}

TEST(objmotion_header_matches_poscap_layout)
{
    uint8_t h[4096];
    memset(h, 0xab, sizeof h);
    nvn_objmotion_header(h, -12, 345);
    int32_t first;
    uint32_t per, remaps, cap;
    memcpy(&first, h + 64, 4);
    memcpy(&per, h + 68, 4);
    memcpy(&remaps, h + 72, 4);
    memcpy(&cap, h + 76, 4);
    CHECK_EQ(first, -12);
    CHECK_EQ(per, 345u);
    CHECK_EQ(remaps, 0u);
    CHECK_EQ(cap, 345u);
    CHECK_EQ(h[0], 0);
    CHECK_EQ(h[4095], 0);
}

/** @brief clip = m (row major) * p. */
static void project(const float m[16], const float p[4], float out[4])
{
    for (int r = 0; r < 4; r++)
        out[r] = m[4 * r] * p[0] + m[4 * r + 1] * p[1] + m[4 * r + 2] * p[2] + m[4 * r + 3] * p[3];
}

/** @brief A perspective camera at (cx, 0, 0) looking down -z. */
static void camera(float cx, float m[16])
{
    const float f = 1.5f, n = 0.1f, fa = 100.0f;
    memset(m, 0, 16 * sizeof *m);
    m[0] = f / (16.0f / 9.0f);
    m[3] = -m[0] * cx;
    m[5] = f;
    m[10] = fa / (n - fa);
    m[11] = fa * n / (n - fa);
    m[14] = -1.0f;
}

TEST(objmotion_moving_triangle_gets_its_displacement)
{
    /* the records the variant stores: the same camera, the triangle 0.25 to the right this frame */
    float cam[16];
    camera(0.0f, cam);
    const float tri[3][4] = { { -1, -1, -5, 1 }, { 1, -1, -5, 1 }, { 0, 1, -5, 1 } };
    const uint32_t w = 1280, h = 720;
    for (int v = 0; v < 3; v++) {
        float now_p[4] = { tri[v][0] + 0.25f, tri[v][1], tri[v][2], 1 }, a[4], b[4], mv[2];
        project(cam, now_p, a);
        project(cam, tri[v], b);
        CHECK(nvn_objmotion_pixel(a, b, w, h, false, mv));
        /* 0.25 world units at depth 5: 0.25 * m[0] / 5 in NDC, half a width per NDC unit, towards the frame before */
        float want = -0.25f * cam[0] / 5.0f * 0.5f * (float)w;
        CHECK(fabsf(mv[0] - want) < 1e-3f);
        CHECK(fabsf(mv[1]) < 1e-4f);
    }
}

TEST(objmotion_still_triangle_gets_camera_motion)
{
    /* a still triangle while the camera moves: its motion is where the frame before's camera saw the point */
    float now_cam[16], then_cam[16];
    camera(0.3f, now_cam);
    camera(0.0f, then_cam);
    const uint32_t w = 1280, h = 720;
    const float p[4] = { 0.5f, -0.2f, -4.0f, 1.0f };
    float a[4], b[4], mv[2];
    project(now_cam, p, a);
    project(then_cam, p, b);
    CHECK(nvn_objmotion_pixel(a, b, w, h, true, mv));
    /* cammotion.comp: pixel of the point now, and of the same point through the frame before's camera */
    float px_now = (a[0] / a[3] + 1) * 0.5f * w, py_now = (-a[1] / a[3] + 1) * 0.5f * h;
    float px_then = (b[0] / b[3] + 1) * 0.5f * w, py_then = (-b[1] / b[3] + 1) * 0.5f * h;
    CHECK(fabsf(mv[0] - (px_then - px_now)) < 1e-3f);
    CHECK(fabsf(mv[1] - (py_then - py_now)) < 1e-3f);
    CHECK(fabsf(mv[0]) > 1.0f);
}

TEST(objmotion_behind_the_camera_is_discarded)
{
    const float a[4] = { 0, 0, 0, 1 }, b[4] = { 0, 0, 0, -1 };
    float mv[2];
    CHECK(!nvn_objmotion_pixel(a, b, 100, 100, false, mv));
}


TEST(objmotion_block_change_needs_four_consecutive_rows)
{
    uint8_t a[256], b[256];
    memset(a, 0, sizeof a);
    memcpy(b, a, sizeof b);
    CHECK(!nvn_objmotion_block_changed(a, 256, b, 256));
    b[2 * 16 + 3] = 1; /* one row: time or wind */
    CHECK(!nvn_objmotion_block_changed(a, 256, b, 256));
    b[3 * 16] = 1, b[4 * 16 + 15] = 1; /* three rows in a row */
    CHECK(!nvn_objmotion_block_changed(a, 256, b, 256));
    b[9 * 16 + 1] = 1; /* a fourth row, not next to them */
    CHECK(!nvn_objmotion_block_changed(a, 256, b, 256));
    b[5 * 16 + 8] = 1; /* rows 2..5: a 4x4 matrix */
    CHECK(nvn_objmotion_block_changed(a, 256, b, 256));
    CHECK(nvn_objmotion_block_changed(a, 256, a, 240));
}

/** @brief One frame of draws: draw d's own bank (slot 3) is banks[d]; returns which draws moved, as bits. */
static uint32_t frame(uint8_t banks[][128], uint32_t n)
{
    uint32_t moved = 0;
    for (uint32_t d = 0; d < n; d++) {
        const uint8_t *bank[NVN_UBO_SLOTS] = { NULL };
        uint32_t len[NVN_UBO_SLOTS] = { 0 };
        bank[3] = banks[d];
        len[3] = 128;
        /* draws 1 and 2 share a key (the same mesh twice): told apart by their place in draw order */
        uint64_t key = d == 2 ? 0x1111 : 0x1000 + d;
        if (nvn_objmotion_moved_banks(key, bank, len, NULL, NULL))
            moved |= 1u << d;
    }
    nvn_objmotion_frame_end();
    return moved;
}

TEST(objmotion_captures_only_draws_whose_own_banks_changed_a_4x4_block)
{
    static uint8_t banks[4][128];
    memset(banks, 0, sizeof banks);
    /* the frame before every frame of the test starts clean */
    nvn_objmotion_frame_end();
    nvn_objmotion_frame_end();
    CHECK_EQ(frame(banks, 4), 0u); /* seen first: no move */
    CHECK_EQ(frame(banks, 4), 0u); /* nothing changed */
    banks[0][0x20] ^= 1;           /* draw 0: one row (a time value) */
    banks[1][0x40] ^= 1, banks[1][0x50] ^= 1, banks[1][0x60] ^= 1, banks[1][0x70] ^= 1; /* draw 1: a matrix */
    CHECK_EQ(frame(banks, 4), 1u << 1);
    CHECK_EQ(frame(banks, 4), 0u); /* held still again */
    for (uint32_t r = 0; r < 4; r++)
        banks[2][0x10 * r + 4] ^= 0x80; /* draw 2, the second draw with draw 1's key */
    CHECK_EQ(frame(banks, 4), 1u << 2);
}

/** @brief out = a * b, row major. */
static void mm(const float a[16], const float b[16], float out[16])
{
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            out[4 * r + c] = a[4 * r] * b[c] + a[4 * r + 1] * b[4 + c] + a[4 * r + 2] * b[8 + c] + a[4 * r + 3] * b[12 + c];
}

static void world(float x, float m[16])
{
    memset(m, 0, 16 * sizeof *m);
    m[0] = m[5] = m[10] = m[15] = 1;
    m[3] = x, m[7] = 0.5f, m[11] = -3 - x;
}

/** @brief A camera at (cx, 0, 0) turned by angle a about y: every row of an MVP built on it changes with a. */
static void camera_turned(float cx, float a, float m[16])
{
    float c[16], r[16], x[16], t[16];
    camera(cx, c);
    memset(r, 0, sizeof r);
    r[0] = cosf(a), r[2] = sinf(a), r[5] = 1, r[8] = -sinf(a), r[10] = cosf(a), r[15] = 1;
    memset(x, 0, sizeof x);
    x[0] = 1, x[5] = cosf(a), x[6] = -sinf(a), x[9] = sinf(a), x[10] = cosf(a), x[15] = 1;
    mm(c, r, t);
    mm(t, x, m);
}

TEST(objmotion_camera_pan_alone_does_not_move_a_camera_composed_matrix)
{
    float cn[16], cp[16], w0[16], w1[16], a[16], b[16];
    camera_turned(0.4f, 0.2f, cn);
    camera_turned(0.0f, 0.0f, cp);
    world(1.0f, w0);
    world(1.2f, w1);
    /* MVP = camera * world: the pan changes every element, the object did not move */
    mm(cn, w0, a);
    mm(cp, w0, b);
    CHECK(nvn_objmotion_camera_explains(a, b, cn, cp));
    /* the object moved as well */
    mm(cn, w1, a);
    CHECK(!nvn_objmotion_camera_explains(a, b, cn, cp));
    /* the transposed layout: world * camera */
    mm(w0, cn, a);
    mm(w0, cp, b);
    CHECK(nvn_objmotion_camera_explains(a, b, cn, cp));
    /* a matrix that is not camera-composed and changed: not explained */
    CHECK(!nvn_objmotion_camera_explains(w1, w0, cn, cp));

    /* through the per-draw test: the bank holds the MVP at row 2; the camera pans */
    static uint8_t bank0[128], bank1[128];
    memset(bank0, 0, sizeof bank0);
    const uint8_t *bank[NVN_UBO_SLOTS] = { NULL };
    uint32_t len[NVN_UBO_SLOTS] = { 0 };
    len[3] = 128;
    nvn_objmotion_frame_end();
    nvn_objmotion_frame_end();
    mm(cp, w0, b);
    memcpy(bank0 + 32, b, 64);
    bank[3] = bank0;
    CHECK(!nvn_objmotion_moved_banks(0x77, bank, len, cp, cp));
    nvn_objmotion_frame_end();
    memcpy(bank1, bank0, sizeof bank1);
    mm(cn, w0, a);
    memcpy(bank1 + 32, a, 64);
    bank[3] = bank1;
    CHECK(!nvn_objmotion_moved_banks(0x77, bank, len, cn, cp));
    CHECK(nvn_objmotion_block_changed(bank0, 128, bank1, 128)); /* the pan changed a whole 4x4 */
    nvn_objmotion_frame_end();
    mm(cp, w1, b);
    memcpy(bank0 + 32, b, 64);
    bank[3] = bank0;
    CHECK(!nvn_objmotion_camera_explains(b, a, cp, cn));
    CHECK(memcmp(bank0, bank1, sizeof bank0));
    CHECK(nvn_objmotion_moved_banks(0x77, bank, len, cp, cn));
}
/* The motion field of a frame whose scene depth stays bound to its present is made after that present's
 * nvn_objmotion_frame_end (nvn_motion_present ends object motion, then the scene, which makes the field): the field
 * must still get that frame's captures and pairing, not the next frame's empty ones. */
TEST(objmotion_field_made_after_its_present_gets_that_frames_pairs)
{
    rl_drawkey a = { .vbuf = 0x1000, .program = 0xa, .count = 36 }, b = { .vbuf = 0x2000, .program = 0xb, .count = 6 };
    nvn_objmotion_frame_end();
    uint64_t g0 = nvn_objmotion_gen();
    CHECK_EQ(nvn_objmotion_file(&a), 0u);
    CHECK_EQ(nvn_objmotion_file(&b), 1u);
    nvn_objmotion_frame_end();
    uint64_t g1 = nvn_objmotion_gen();
    CHECK_EQ(g1, g0 + 1);
    CHECK_EQ(nvn_objmotion_file(&b), 0u);
    CHECK_EQ(nvn_objmotion_file(&a), 1u);
    nvn_objmotion_frame_end(); /* the present: the field for g1 comes after this */
    uint32_t s, sb, *before = NULL;
    CHECK_EQ(nvn_objmotion_field_pairs(g1, &s, &sb, &before), 2u);
    CHECK(before != NULL);
    if (before) {
        CHECK_EQ(before[0], 1u); /* b was the frame before's second draw */
        CHECK_EQ(before[1], 0u);
    }
    free(before);
    CHECK(s != sb);
    /* a field inside the open frame gets the open frame's captures so far */
    CHECK_EQ(nvn_objmotion_file(&a), 0u);
    before = NULL;
    CHECK_EQ(nvn_objmotion_field_pairs(nvn_objmotion_gen(), &s, &sb, &before), 1u);
    if (before)
        CHECK_EQ(before[0], 1u);
    free(before);
    /* frame g0 is still in the ring, but its pairing is against its own frame before, kept as it was */
    before = NULL;
    CHECK_EQ(nvn_objmotion_field_pairs(g0, &s, &sb, &before), 2u);
    free(before);
    nvn_objmotion_frame_end();
}
/* nvn_motion.c's order of one frame in Scarlet (W16b/W16c counters): the scene's draws, the scene ends at a colour
 * target change (its field due), the characters are drawn into another colour target over the same depth (captured),
 * then the present. The field must get every capture of the frame, whichever side of the scene's end it came. */
static uint32_t field_at(uint64_t gen)
{
    uint32_t s, sb, *before = NULL, n = nvn_objmotion_field_pairs(gen, &s, &sb, &before);
    free(before);
    return n;
}

TEST(objmotion_captures_after_the_colour_target_change_still_get_paired)
{
    rl_drawkey ground = { .vbuf = 0x3000, .program = 0xc, .count = 300 };
    rl_drawkey player = { .vbuf = 0x4000, .program = 0xd, .count = 900 };
    uint32_t got = 0;
    for (int fr = 0; fr < 2; fr++) {
        uint64_t gen = nvn_objmotion_gen();
        CHECK_EQ(nvn_objmotion_file(&ground), 0u);
        /* end_scene: the field is due; made now only when not deferred (the camera-only path) */
        bool made = false;
        if (!nvn_objmotion_field_defer(gen)) {
            got = field_at(gen);
            made = true;
        }
        CHECK_EQ(nvn_objmotion_file(&player), 1u); /* the characters, after the colour target changed */
        /* nvn_motion_present: object motion's frame ends, then the deferred field is made */
        nvn_objmotion_frame_end();
        uint64_t due = ~0ull;
        if (nvn_objmotion_field_due(&due)) {
            CHECK_EQ(due, gen);
            CHECK(!made);
            got = field_at(due);
        }
        CHECK(!nvn_objmotion_field_due(&due)); /* once */
    }
    /* the second frame's field pairs both draws, the player included */
    CHECK_EQ(got, 2u);
    uint32_t s, sb, *before = NULL;
    CHECK_EQ(nvn_objmotion_field_pairs(nvn_objmotion_gen() - 1, &s, &sb, &before), 2u);
    if (before) {
        CHECK_EQ(before[0], 0u);
        CHECK_EQ(before[1], 1u);
    }
    free(before);
    nvn_objmotion_frame_end();
}

/* A block holding the found camera transposed times an unchanged matrix (cam^T K: the layout W14's bank 5 row 8
 * kept, K equal to 1e-11 each frame) is camera motion; the same block with K changed is not. */
TEST(objmotion_camera_explains_a_block_with_the_camera_transposed)
{
    float cn[16], cp[16], k[16], k2[16], tn[16], tp[16], x[16], y[16], z[16];
    camera_turned(0.0f, 0.10f, cn);
    camera_turned(0.5f, 0.12f, cp);
    world(3.0f, k);
    world(3.5f, k2);
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            tn[4 * r + c] = cn[4 * c + r];
            tp[4 * r + c] = cp[4 * c + r];
        }
    mm(tn, k, x);
    mm(tp, k, y);
    mm(tp, k2, z);
    CHECK(nvn_objmotion_camera_explains(x, y, cn, cp));
    CHECK(!nvn_objmotion_camera_explains(x, z, cn, cp));
}
/* A world matrix with a large translation (W14: ~2700) whose rotation changed by 1e-2 under a moving camera is an
 * object move, not camera motion: the translation's size must not hide the rotation terms. */
TEST(objmotion_large_translation_does_not_hide_a_rotation_change)
{
    float cn[16], cp[16], k[16], k2[16], x[16], y[16], z[16];
    camera_turned(0.0f, 0.10f, cn);
    camera_turned(0.5f, 0.12f, cp);
    world(2700.0f, k);
    memcpy(k2, k, sizeof k2);
    k2[0] = cosf(1e-2f), k2[2] = sinf(1e-2f), k2[8] = -sinf(1e-2f), k2[10] = cosf(1e-2f);
    mm(cn, k, x);
    mm(cp, k, y);
    mm(cp, k2, z);
    CHECK(nvn_objmotion_camera_explains(x, y, cn, cp));
    CHECK(!nvn_objmotion_camera_explains(x, z, cn, cp));
}
