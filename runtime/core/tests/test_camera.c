/**
 * @file test_camera.c
 * @brief The camera math of relift-made motion vectors (relift/upscale.h): the reprojection, the jitter taken off a
 * matrix, and one object's previous view-projection, against known answers.
 */
#include "runner.h"

#include <relift/jitter.h>
#include <relift/upscale.h>

#include <math.h>
#include <string.h>

/** @brief out = a * b, row major 4x4. */
static void mul(const float a[16], const float b[16], float out[16])
{
    float m[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            double v = 0.0;
            for (int k = 0; k < 4; k++)
                v += (double)a[r * 4 + k] * b[k * 4 + c];
            m[r * 4 + c] = (float)v;
        }
    memcpy(out, m, sizeof m);
}

/** @brief out = m * v, row major. */
static void apply(const float m[16], const float v[4], float out[4])
{
    for (int r = 0; r < 4; r++)
        out[r] = m[r * 4] * v[0] + m[r * 4 + 1] * v[1] + m[r * 4 + 2] * v[2] + m[r * 4 + 3] * v[3];
}

/** @brief An OpenGL perspective (clip y up, depth -1 to 1), vertical angle fovy, aspect, near n and far f. */
static void perspective(float fovy, float aspect, float n, float f, float p[16])
{
    float t = 1.0f / tanf(fovy * 0.5f);
    float m[16] = { t / aspect, 0, 0, 0, 0, t, 0, 0, 0, 0, (f + n) / (n - f), 2 * f * n / (n - f), 0, 0, -1, 0 };
    memcpy(p, m, sizeof m);
}

/** @brief A view that moves the world by (x, y, z). */
static void translation(float x, float y, float z, float v[16])
{
    float m[16] = { 1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z, 0, 0, 0, 1 };
    memcpy(v, m, sizeof m);
}

TEST(camera_reprojection_of_a_translation_is_that_translation)
{
    float id[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }, prev[16], out[16];
    translation(0.25f, -0.5f, 0.0f, prev);
    CHECK(rl_upscale_reprojection(id, prev, out));
    for (int i = 0; i < 16; i++)
        CHECK(fabsf(out[i] - prev[i]) < 1e-7f);
}

TEST(camera_reprojection_takes_a_point_to_where_it_was)
{
    float p[16], v0[16], v1[16], cur[16], prev[16], r[16];
    perspective(1.0f, 16.0f / 9.0f, 0.1f, 1000.0f, p);
    translation(0.0f, 0.0f, -5.0f, v0);
    translation(0.3f, 0.1f, -5.2f, v1);
    mul(p, v1, cur);
    mul(p, v0, prev);
    CHECK(rl_upscale_reprojection(cur, prev, r));
    const float points[3][4] = { { 0, 0, 0, 1 }, { 1, -2, 3, 1 }, { -4, 1, -20, 1 } };
    for (int i = 0; i < 3; i++) {
        float now[4], then[4], back[4];
        apply(cur, points[i], now);
        apply(prev, points[i], then);
        apply(r, now, back);
        for (int k = 0; k < 2; k++)
            CHECK(fabsf(back[k] / back[3] - then[k] / then[3]) < 1e-5f);
    }
}

TEST(camera_reprojection_refuses_a_singular_or_bad_camera)
{
    float zero[16] = { 0 }, id[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }, out[16];
    CHECK(!rl_upscale_reprojection(zero, id, out));
    for (int i = 0; i < 16; i++)
        CHECK(out[i] == id[i]);
    float bad[16];
    memcpy(bad, id, sizeof bad);
    bad[5] = NAN;
    CHECK(!rl_upscale_reprojection(id, bad, out));
}

TEST(camera_unjitter_undoes_a_content_shift)
{
    float p[16], j[16];
    perspective(1.2f, 1.5f, 0.5f, 500.0f, p);
    memcpy(j, p, sizeof j);
    const float ndc[2] = { 0.01f, -0.004f };
    for (int c = 0; c < 4; c++) {
        j[c] += ndc[0] * p[12 + c];
        j[4 + c] += -ndc[1] * p[12 + c];
    }
    CHECK(fabsf(j[2] - (p[2] - ndc[0])) < 1e-7f);
    CHECK(fabsf(j[6] - (p[6] + ndc[1])) < 1e-7f);
    const float point[4] = { 1, 2, -10, 1 };
    float a[4], b[4];
    apply(p, point, a);
    apply(j, point, b);
    CHECK(fabsf(b[0] / b[3] - a[0] / a[3] - ndc[0]) < 1e-6f);
    CHECK(fabsf(b[1] / b[3] - a[1] / a[3] + ndc[1]) < 1e-6f);
    rl_upscale_unjitter(j, ndc, true);
    for (int i = 0; i < 16; i++)
        CHECK(fabsf(j[i] - p[i]) < 1e-6f);
    float k[16];
    memcpy(k, p, sizeof k);
    for (int c = 0; c < 4; c++)
        k[4 + c] += ndc[1] * p[12 + c];
    rl_upscale_unjitter(k, ndc, false);
    for (int c = 0; c < 4; c++)
        CHECK(fabsf(k[c] - (p[c] - ndc[0] * p[12 + c])) < 1e-6f && fabsf(k[4 + c] - p[4 + c]) < 1e-6f);
}

TEST(camera_object_previous_gives_the_object_its_own_motion)
{
    float p[16], v[16], vp[16];
    perspective(1.0f, 16.0f / 9.0f, 0.1f, 100.0f, p);
    translation(0.0f, -1.0f, -6.0f, v);
    mul(p, v, vp);
    const float model[12] = { 0, -1, 0, 0.5f, 1, 0, 0, 0.0f, 0, 0, 1, -0.25f };
    const float before[12] = { 1, 0, 0, 0.2f, 0, 1, 0, 0.1f, 0, 0, 1, -0.25f };
    float out[16];
    CHECK(rl_upscale_object_previous(vp, before, model, out));
    const float points[3][4] = { { 0, 0, 0, 1 }, { 0.5f, 1, -0.5f, 1 }, { -1, 0.25f, 2, 1 } };
    for (int i = 0; i < 3; i++) {
        float m4[16] = { 0 }, b4[16] = { 0 };
        memcpy(m4, model, sizeof model);
        memcpy(b4, before, sizeof before);
        m4[15] = b4[15] = 1.0f;
        float world[4], world_then[4], got[4], want[4];
        apply(m4, points[i], world);
        apply(out, world, got);
        apply(b4, points[i], world_then);
        apply(vp, world_then, want);
        for (int k = 0; k < 4; k++)
            CHECK(fabsf(got[k] - want[k]) < 1e-5f * (1.0f + fabsf(want[k])));
    }
    const float flat[12] = { 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0 };
    CHECK(!rl_upscale_object_previous(vp, before, flat, out));
    for (int i = 0; i < 16; i++)
        CHECK(out[i] == vp[i]);
}

TEST(camera_jitter_through_a_projection_moves_the_picture_by_its_pixels)
{
    float p[16];
    perspective(1.0f, 16.0f / 9.0f, 0.1f, 100.0f, p);
    const uint32_t w = 1920, h = 1080;
    float px[2];
    rl_jitter_pixels(5, 16, px);
    float ndc[2] = { 2.0f * px[0] / (float)w, 2.0f * px[1] / (float)h };
    float j[16];
    memcpy(j, p, sizeof j);
    rl_upscale_unjitter(j, (float[2]){ -ndc[0], -ndc[1] }, true);
    const float point[4] = { 0.7f, -0.3f, -4, 1 };
    float a[4], b[4];
    apply(p, point, a);
    apply(j, point, b);
    float dx = (b[0] / b[3] - a[0] / a[3]) * 0.5f * (float)w;
    float dy = -(b[1] / b[3] - a[1] / a[3]) * 0.5f * (float)h;
    CHECK(fabsf(dx - px[0]) < 1e-3f);
    CHECK(fabsf(dy - px[1]) < 1e-3f);
}
