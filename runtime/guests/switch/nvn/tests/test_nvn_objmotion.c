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

#include <math.h>
#include <string.h>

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
