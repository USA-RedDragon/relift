/**
 * @file test_camfind.c
 * @brief Finding the scene camera (relift/camfind.h): the perspective test, and the depth reprojection check that tells
 * the view-projection from a model's own transform and from a camera that did not move.
 */
#include "runner.h"

#include <relift/camfind.h>
#include <relift/upscale.h>

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/** @brief Row major OpenGL-style perspective (clip depth -1 to 1, y up), vertical field of view fov. */
static void perspective(float fov, float aspect, float n, float f, float m[16])
{
    memset(m, 0, 16 * sizeof *m);
    float t = 1.0f / tanf(fov / 2);
    m[0] = t / aspect;
    m[5] = t;
    m[10] = (f + n) / (n - f);
    m[11] = 2 * f * n / (n - f);
    m[14] = -1;
}

static void mul(const float a[16], const float b[16], float o[16])
{
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            float s = 0;
            for (int k = 0; k < 4; k++)
                s += a[r * 4 + k] * b[k * 4 + c];
            o[r * 4 + c] = s;
        }
}

static void translate(float x, float y, float z, float m[16])
{
    memset(m, 0, 16 * sizeof *m);
    m[0] = m[5] = m[10] = m[15] = 1;
    m[3] = x;
    m[7] = y;
    m[11] = z;
}

/**
 * @brief The depth samples of a camera at (cx, cy, 0) looking down -z at a tilted wall z = -6 - k x: depth image
 * values (0 to 1) of the projection p; also its view-projection into vp.
 */
static void slope_at(const float p[16], float ox, float oz, float cx, float cy, double k, bool zero_one, float *depth,
                     float vp[16])
{
    float v[16];
    translate(-cx - ox, -cy, -oz, v);
    mul(p, v, vp);
    float tx = 1.0f / p[0], ty = 1.0f / p[5];
    for (uint32_t y = 0; y < RL_CAMFIND_H; y++)
        for (uint32_t x = 0; x < RL_CAMFIND_W; x++) {
            double nx = 2 * (x + 0.5) / RL_CAMFIND_W - 1, ny = 1 - 2 * (y + 0.5) / RL_CAMFIND_H;
            double dx = nx * tx, dy = ny * ty, dz = -1;
            double t = (-6 - k * cx) / (dz + k * dx);
            double wx = cx + ox + t * dx, wy = cy + t * dy, wz = oz + t * dz;
            double c[4];
            for (int r = 0; r < 4; r++)
                c[r] = vp[r * 4] * wx + vp[r * 4 + 1] * wy + vp[r * 4 + 2] * wz + vp[r * 4 + 3];
            depth[y * RL_CAMFIND_W + x] = (float)(zero_one ? c[2] / c[3] : (c[2] / c[3] + 1) / 2);
        }
}

static void slope(const float p[16], float cx, float cy, double k, float *depth, float vp[16])
{
    slope_at(p, 0, 0, cx, cy, k, false, depth, vp);
}

/** @brief slope() at the gentle tilt most checks use. */
static void wall(const float p[16], float cx, float cy, float *depth, float vp[16]) { slope(p, cx, cy, 0.3, depth, vp); }

TEST(camfind_tells_a_perspective_from_affine_and_bad_blocks)
{
    float p[16], vp[16], m[16];
    perspective(1.0f, 16.0f / 9, 0.1f, 100, p);
    float cols[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            cols[c * 4 + r] = p[r * 4 + c];
    CHECK(rl_camfind_perspective(p, 0));
    CHECK(rl_camfind_perspective(cols, RL_CAMFIND_COLUMN_MAJOR));
    /* Read in the other layout it is often still a perspective: the reprojection check decides the layout. */
    translate(1, 2, 3, m);
    CHECK(!rl_camfind_perspective(m, 0));
    memset(vp, 0, sizeof vp);
    CHECK(!rl_camfind_perspective(vp, 0));
    vp[0] = NAN;
    CHECK(!rl_camfind_perspective(vp, 0));
}

TEST(camfind_reprojection_picks_the_view_projection)
{
    static float d0[RL_CAMFIND_W * RL_CAMFIND_H], d1[RL_CAMFIND_W * RL_CAMFIND_H];
    float p[16], vp0[16], vp1[16];
    perspective(1.0f, 16.0f / 9, 0.1f, 100, p);
    wall(p, 0.0f, 0.0f, d0, vp0);
    wall(p, 0.4f, 0.1f, d1, vp1);
    const uint32_t f = RL_CAMFIND_Y_UP | RL_CAMFIND_DEPTH_MINUS_ONE;
    const float tol = 2e-5f;
    double right = rl_camfind_score(vp1, vp0, f, d1, d0, tol);
    double still = rl_camfind_score(NULL, NULL, f, d1, d0, tol);
    /* A model's own transform: the view-projection times a model that moved with the camera (a held object). */
    float m0[16], m1[16], mvp0[16], mvp1[16];
    translate(0, 0, -2, m0);
    translate(0.4f, 0.1f, -2, m1);
    mul(vp0, m0, mvp0);
    mul(vp1, m1, mvp1);
    double model = rl_camfind_score(mvp1, mvp0, f, d1, d0, tol);
    double wrong_conv = rl_camfind_score(vp1, vp0, RL_CAMFIND_Y_UP, d1, d0, tol);
    printf("    camfind 64x36 wall, camera moved: view-projection %.3f, still camera %.3f, a model's transform %.3f, "
           "depth 0..1 read %.3f\n", right, still, model, wrong_conv);
    CHECK(right > 0.95);
    CHECK(still < 0.5);
    CHECK(model < 0.5);
    CHECK(wrong_conv < right - 0.2);
    double transposed = rl_camfind_score(vp1, vp0, f | RL_CAMFIND_COLUMN_MAJOR, d1, d0, tol);
    CHECK(transposed < 0.5);
    /* A camera that did not move: every candidate scores the same as a still camera. */
    double same = rl_camfind_score(vp0, vp0, f, d0, d0, tol);
    CHECK(same > 0.99 && rl_camfind_score(NULL, NULL, f, d0, d0, tol) > 0.99);
}

TEST(camfind_holds_a_small_move_over_a_steep_surface)
{
    /* A camera moving a fraction of a sample over a surface whose depth changes fast across the samples (a floor seen
     * at a low angle): a point that lands between samples matches their depths read bilinearly, though it equals neither. */
    static float d0[RL_CAMFIND_W * RL_CAMFIND_H], d1[RL_CAMFIND_W * RL_CAMFIND_H];
    float p[16], vp0[16], vp1[16];
    perspective(1.0f, 16.0f / 9, 0.1f, 100, p);
    slope(p, 0.0f, 0.0f, 1.5, d0, vp0);
    slope(p, 0.03f, 0.0f, 1.5, d1, vp1);
    const uint32_t f = RL_CAMFIND_Y_UP | RL_CAMFIND_DEPTH_MINUS_ONE;
    double right = rl_camfind_score(vp1, vp0, f, d1, d0, 2e-5f);
    double still = rl_camfind_score(NULL, NULL, f, d1, d0, 2e-5f);
    printf("    camfind steep surface, camera moved 0.03: view-projection %.3f, still camera %.3f\n", right, still);
    CHECK(right > 0.95);
    CHECK(1 - right <= 0.5 * (1 - still));
}
TEST(camfind_takes_a_view_projection_far_from_the_origin)
{
    /* Pokemon Scarlet's scene view-projection as its vertex bank 2 holds it (column major, a frame of the overworld):
     * the camera is about 2,700 units from the world's origin, so the translation column is thousands of times longer
     * than the others. A singularity bound on the largest element alone took it for singular. */
    static const float scarlet[16] = { -1.19104f,  -0.10277f, 0.00002f,  -0.43622f, -0.0f,      2.34416f,
                                       0.00001f,   -0.0995f,  -0.58095f, 0.21069f,  -0.00005f,  0.89432f,
                                       -199.86775f, 148.33514f, 0.17697f, 2681.9312f };
    CHECK(rl_camfind_perspective(scarlet, RL_CAMFIND_COLUMN_MAJOR));
    /* An affine matrix far from the origin is still no perspective. */
    float m[16];
    translate(-2000, 150, 2700, m);
    CHECK(!rl_camfind_perspective(m, 0));
}

TEST(camfind_holds_reversed_depth_far_from_the_origin)
{
    /* A reversed, infinite projection (depth = near / distance: 1 near, 0 far, clip depth 0 to 1, Scarlet's) and a
     * camera 2,600 units from the origin: the view-projection is found and a still camera is not. */
    static float d0[RL_CAMFIND_W * RL_CAMFIND_H], d1[RL_CAMFIND_W * RL_CAMFIND_H];
    float p[16], vp0[16], vp1[16];
    perspective(1.0f, 16.0f / 9, 0.32f, 1000, p);
    p[10] = 0;
    p[11] = 0.32f;
    CHECK(rl_camfind_perspective(p, 0));
    slope_at(p, -1000, 2400, 0.0f, 0.0f, 0.3, true, d0, vp0);
    slope_at(p, -1000, 2400, 0.4f, 0.1f, 0.3, true, d1, vp1);
    CHECK(rl_camfind_perspective(vp0, 0));
    const uint32_t f = RL_CAMFIND_Y_UP;
    double right = rl_camfind_score(vp1, vp0, f, d1, d0, 2e-5f);
    double still = rl_camfind_score(NULL, NULL, f, d1, d0, 2e-5f);
    double minus_one = rl_camfind_score(vp1, vp0, f | RL_CAMFIND_DEPTH_MINUS_ONE, d1, d0, 2e-5f);
    printf("    camfind reversed depth far from the origin: view-projection %.3f, still camera %.3f, -1..1 read %.3f\n",
           right, still, minus_one);
    CHECK(right > 0.95);
    CHECK(still < 0.5);
    CHECK(minus_one < right);
}

/**
 * @brief Depth samples of a camera at (cx, 0, 0) looking down -z (projection p, reversed infinite: clip depth 0 to 1)
 * at a row of upright cylinders of radius r spaced 2r apart along x, standing before a wall at z = -12; also the
 * view-projection into vp. A bumpy surface: its depth curves between the samples.
 */
static void bumps(const float p[16], float cx, float r, float *depth, float vp[16])
{
    float v[16];
    translate(-cx, 0, 0, v);
    mul(p, v, vp);
    float tx = 1.0f / p[0], ty = 1.0f / p[5];
    for (uint32_t y = 0; y < RL_CAMFIND_H; y++)
        for (uint32_t x = 0; x < RL_CAMFIND_W; x++) {
            double nx = 2 * (x + 0.5) / RL_CAMFIND_W - 1, ny = 1 - 2 * (y + 0.5) / RL_CAMFIND_H;
            double dx = nx * tx, dy = ny * ty, dz = -1;
            double t = 12; /* the wall */
            for (int k = -12; k <= 12; k++) {
                /* cylinder axis along y through (k * 2r, -6): solve |(cx + t dx - ax, t dz + 6)| = r */
                double ax = k * 2.0 * r, ox = cx - ax, oz = 6;
                double a = dx * dx + dz * dz, b = 2 * (ox * dx + oz * dz), c = ox * ox + oz * oz - (double)r * r;
                double disc = b * b - 4 * a * c;
                if (disc < 0)
                    continue;
                double h = (-b - sqrt(disc)) / (2 * a);
                if (h > 0 && h < t)
                    t = h;
            }
            double wx = cx + t * dx, wy = t * dy, wz = t * dz;
            double c[4];
            for (int i = 0; i < 4; i++)
                c[i] = vp[i * 4] * wx + vp[i * 4 + 1] * wy + vp[i * 4 + 2] * wz + vp[i * 4 + 3];
            depth[y * RL_CAMFIND_W + x] = (float)(c[2] / c[3]);
        }
}

TEST(camfind_a_found_camera_holds_through_a_fast_pan_over_bumps)
{
    /* Pokemon Scarlet's full-speed pan: every sample lands a fraction of a spacing from the frame before's, over
     * terrain whose depth curves between samples. Read bilinearly within the tolerance only about half the samples
     * match (the camera was dropped at 0.47-0.58); within the range of the four samples around each landing point
     * the camera holds, a still camera does not beat it, and a wrong move does not hold. */
    static float d0[RL_CAMFIND_W * RL_CAMFIND_H], d1[RL_CAMFIND_W * RL_CAMFIND_H];
    float p[16], vp0[16], vp1[16], wrong0[16], wrong1[16];
    perspective(1.0f, 16.0f / 9, 0.32f, 1000, p);
    p[10] = 0;
    p[11] = 0.32f;
    bumps(p, 0.0f, 1.5f, d0, vp0);
    bumps(p, 0.25f, 1.5f, d1, vp1);
    const uint32_t f = RL_CAMFIND_Y_UP;
    double bilinear = rl_camfind_score(vp1, vp0, f, d1, d0, 2e-5f);
    double hold = rl_camfind_hold_score(vp1, vp0, f, d1, d0, 2e-5f);
    double still = rl_camfind_hold_score(NULL, NULL, f, d1, d0, 2e-5f);
    /* a wrong candidate: the camera moving the other way, four times as far */
    float v[16];
    translate(0, 0, 0, v);
    mul(p, v, wrong0);
    translate(0.28f, 0, 0, v);
    mul(p, v, wrong1);
    double wrong = rl_camfind_hold_score(wrong1, wrong0, f, d1, d0, 2e-5f);
    printf("    camfind bumps, camera panned 0.25 (about 1.4 samples): bilinear %.3f, within range %.3f, still camera %.3f, wrong move %.3f\n",
           bilinear, hold, still, wrong);
    CHECK(hold > 0.9);
    CHECK(rl_camfind_holds(hold, still));
    CHECK(bilinear < 0.6);
    CHECK(hold > bilinear);
    CHECK(wrong < 0.6);
}

TEST(camfind_a_held_camera_is_dropped_after_a_cut)
{
    /* The game cuts to another camera: the held bank keeps its last matrices (or moves the wrong way) while the
     * picture changes. Neither holds against a still camera; a still picture keeps it. */
    static float d0[RL_CAMFIND_W * RL_CAMFIND_H], d1[RL_CAMFIND_W * RL_CAMFIND_H];
    float p[16], vp0[16], vp1[16];
    perspective(1.0f, 16.0f / 9, 0.32f, 1000, p);
    p[10] = 0;
    p[11] = 0.32f;
    const uint32_t f = RL_CAMFIND_Y_UP;
    bumps(p, 0.0f, 1.5f, d0, vp0);
    bumps(p, 0.25f, 1.5f, d1, vp1);
    double still = rl_camfind_hold_score(NULL, NULL, f, d1, d0, 2e-5f);
    CHECK(rl_camfind_holds(rl_camfind_hold_score(vp1, vp0, f, d1, d0, 2e-5f), still));
    /* the new camera sees other terrain (thinner bumps): the old bank did not change (it scores as still) */
    static float d2[RL_CAMFIND_W * RL_CAMFIND_H];
    float vp2[16];
    bumps(p, 1.1f, 0.9f, d2, vp2);
    double cut_still = rl_camfind_hold_score(NULL, NULL, f, d2, d1, 2e-5f);
    double frozen = rl_camfind_hold_score(vp1, vp1, f, d2, d1, 2e-5f);
    /* or the old bank keeps panning slowly the way it did */
    float vp3[16], v[16];
    translate(-0.14f, 0, 0, v);
    mul(p, v, vp3);
    double stale = rl_camfind_hold_score(vp3, vp1, f, d2, d1, 2e-5f);
    printf("    camfind cut: still camera %.3f, frozen camera %.3f, stale pan %.3f (hold over %.2f, %.2f above still "
           "unless still %.2f)\n", cut_still, frozen, stale, RL_CAMFIND_HOLD_MIN, RL_CAMFIND_HOLD_MARGIN,
           RL_CAMFIND_HOLD_STILL);
    CHECK(!rl_camfind_holds(frozen, cut_still));
    CHECK(!rl_camfind_holds(stale, cut_still));
    /* a still picture: the camera keeps */
    CHECK(rl_camfind_holds(rl_camfind_hold_score(vp1, vp1, f, d1, d1, 2e-5f),
                           rl_camfind_hold_score(NULL, NULL, f, d1, d1, 2e-5f)));
}

#include "camfind_walk.h"

static void walk_m(const uint32_t w[16], float m[16]) { memcpy(m, w, 64); }

TEST(camfind_a_found_camera_holds_while_its_slot_carries_the_same_kind)
{
    /* Pokemon Scarlet's walk (camfind_walk.h): the frames the whole-frame depth score dropped the camera on still
     * carry the camera it was found as, and so does the battle intro's zoom. */
    const uint32_t f = RL_CAMFIND_Y_UP | RL_CAMFIND_COLUMN_MAJOR;
    float ref[16], m[16];
    walk_m(w7_481, ref);
    const uint32_t *held[] = { w7_1458, w7_1487, w8_1689, w10_1621, w7_1807 };
    for (int i = 0; i < 5; i++) {
        walk_m(held[i], m);
        CHECK(rl_camfind_same_kind(m, ref, f));
    }
    /* a cut: another kind written into the slot. A model's own matrix (recorded in W8, an affine world transform) */
    static const uint32_t model[16] = { 0x3f33e629, 0xb7e28a3b, 0x3e0be8f0, 0x00000000, 0x380f6090, 0x3f374491,
                                        0xb80ff0c7, 0x00000000, 0xbe0be8f0, 0x3828a8a9, 0x3f33e629, 0x00000000,
                                        0xc4844173, 0xc3110bb9, 0x44cb6d40, 0x3f800000 };
    walk_m(model, m);
    CHECK(!rl_camfind_same_kind(m, ref, f));
    /* another projection: a 4:3 aspect (the x row scaled) */
    walk_m(w7_1458, m);
    for (int c = 0; c < 4; c++)
        m[c * 4] *= 0.75f;
    CHECK(!rl_camfind_same_kind(m, ref, f));
    /* another depth range: the depth row's constant changed (a near plane 4 times as far) */
    walk_m(w7_1458, m);
    m[14] *= 4;
    CHECK(!rl_camfind_same_kind(m, ref, f));
    /* the camera stored in the other layout, and a non-finite write */
    float t[16];
    walk_m(w7_1458, m);
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            t[r * 4 + c] = m[c * 4 + r];
    CHECK(!rl_camfind_same_kind(t, ref, f));
    m[5] = NAN;
    CHECK(!rl_camfind_same_kind(m, ref, f));
}

TEST(camfind_names_why_a_slot_is_not_the_camera_it_was_found_as)
{
    const uint32_t f = RL_CAMFIND_Y_UP | RL_CAMFIND_COLUMN_MAJOR;
    float ref[16], m[16];
    walk_m(w7_481, ref);
    walk_m(w7_1458, m);
    CHECK(rl_camfind_kind_why(m, ref, f) == NULL);
    for (int c = 0; c < 4; c++)
        m[c * 4] *= 0.75f;
    CHECK(!strcmp(rl_camfind_kind_why(m, ref, f), "aspect"));
    walk_m(w7_1458, m);
    m[14] *= 4;
    const char *why = rl_camfind_kind_why(m, ref, f);
    CHECK(why && (!strcmp(why, "depth row") || !strcmp(why, "image centre")));
    m[5] = NAN;
    CHECK(!strcmp(rl_camfind_kind_why(m, ref, f), "not a finite perspective"));
    CHECK(rl_camfind_same_kind(ref, ref, f) == (rl_camfind_kind_why(ref, ref, f) == NULL));
}

TEST(camfind_a_view_matrix_with_unit_axes_is_no_camera_of_a_wide_scene)
{
    /* Scarlet P10: bank 2 +0x1e0 scored 1.000 on depth, but is a world-to-view matrix (unit x and y axes, depth row
     * w - z = 6000), not the projection of the 1280x576 scene it was found in. */
    static const uint32_t view[16] = { 0x3e66ce26, 0x3f6086d4, 0xbed93410, 0xc4b6203e, 0x3e0eca97, 0xbf746ece,
                                       0xbe866058, 0xc4151b6d, 0x3eef0974, 0xbdcbc8a2, 0xbf60f32e, 0xc52435d5,
                                       0xbeef0974, 0x3dcbc8a2, 0x3f60f32e, 0x4606cebe };
    float m[16];
    memcpy(m, view, 64);
    CHECK(!rl_camfind_fits_image(m, 0, 1280, 576));
    CHECK(!rl_camfind_fits_image(m, 0, 1280, 720));
    /* a 16:9 projection fits; scaling the x row to 9/16 of y's is what a projection does */
    static const float proj[16] = { 0.5625f, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1.002f, -0.2f, 0, 0, 1, 0 };
    CHECK(rl_camfind_fits_image(proj, 0, 1280, 720));
    /* letterboxed rectangle (1280x576 of a 16:9 projection) still fits */
    CHECK(rl_camfind_fits_image(proj, 0, 1280, 576));
    CHECK(rl_camfind_fits_image(proj, 0, 1024, 1024));
}

TEST(camfind_accepts_a_right_camera_in_a_busy_field_but_not_a_still_one)
{
    /* Scarlet P14-P16 field checks: the projection scores 0.50 to 0.75 against 0.06 to 0.10 for a still camera */
    CHECK(rl_camfind_accepts(0.536, 0.104));
    CHECK(rl_camfind_accepts(0.488, 0.063));
    CHECK(rl_camfind_accepts(0.9, 0.5));
    /* nothing moved: a still camera scores as well as the candidate */
    CHECK(!rl_camfind_accepts(0.45, 0.40));
    CHECK(!rl_camfind_accepts(0.82, 0.81));
    CHECK(!rl_camfind_accepts(0.317, 0.044));
    CHECK(!rl_camfind_accepts(0.7, -1));
}

/** @brief clip = M * p for a row major M. */
static void clip_of(const float m[16], const float p[4], double out[4])
{
    for (int r = 0; r < 4; r++)
        out[r] = (double)m[r * 4] * p[0] + (double)m[r * 4 + 1] * p[1] + (double)m[r * 4 + 2] * p[2] +
                 (double)m[r * 4 + 3] * p[3];
}

TEST(camfind_jitter_moves_the_found_projection_by_the_offset_in_its_own_layout)
{
    /* A reversed-depth perspective, y up, stored column major (Scarlet's bank 2 +0x0 kind). */
    const float rm[16] = { 1.2f, 0, 0.1f, 0, 0, 2.1f, -0.05f, 0, 0, 0, 0, 0.1f, 0, 0, -1, 0 };
    float cm[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            cm[c * 4 + r] = rm[r * 4 + c];
    const uint32_t flags = RL_CAMFIND_COLUMN_MAJOR | RL_CAMFIND_Y_UP;
    const float ndc[2] = { 0.25f / 640.0f, -0.375f / 360.0f };
    float j[16];
    memcpy(j, cm, sizeof j);
    rl_camfind_jitter(j, flags, ndc);
    float a[16], b[16];
    rl_camfind_row_major(cm, flags, a);
    rl_camfind_row_major(j, flags, b);
    const float pts[3][4] = { { 1, 2, -5, 1 }, { -3, 0.5f, -40, 1 }, { 0.2f, -0.1f, -0.7f, 1 } };
    for (int i = 0; i < 3; i++) {
        double c0[4], c1[4];
        clip_of(a, pts[i], c0);
        clip_of(b, pts[i], c1);
        /* Content moves right by ndc x and down by ndc y: clip y up, so the y row moves by minus. */
        CHECK(fabs(c1[0] / c1[3] - (c0[0] / c0[3] + ndc[0])) < 1e-6);
        CHECK(fabs(c1[1] / c1[3] - (c0[1] / c0[3] - ndc[1])) < 1e-6);
        CHECK(c1[2] == c0[2] && c1[3] == c0[3]);
    }
    /* Taking the jitter off (the motion side) gives back the matrix the camera search reads. */
    rl_upscale_unjitter(b, ndc, true);
    for (int i = 0; i < 16; i++)
        CHECK(fabsf(b[i] - a[i]) < 1e-6f);
    /* Row major, y down: x and y both move with the content. */
    memcpy(j, rm, sizeof j);
    rl_camfind_jitter(j, 0, ndc);
    double c0[4], c1[4];
    clip_of(rm, pts[0], c0);
    clip_of(j, pts[0], c1);
    CHECK(fabs(c1[0] / c1[3] - (c0[0] / c0[3] + ndc[0])) < 1e-6);
    CHECK(fabs(c1[1] / c1[3] - (c0[1] / c0[3] + ndc[1])) < 1e-6);
}
