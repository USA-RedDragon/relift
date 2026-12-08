/**
 * @file test_camfind.c
 * @brief Finding the scene camera (relift/camfind.h): the perspective test, and the depth reprojection check that tells
 * the view-projection from a model's own transform and from a camera that did not move.
 */
#include "runner.h"

#include <relift/camfind.h>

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
