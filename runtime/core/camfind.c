/**
 * @file camfind.c
 * @brief Finding a game's scene camera (relift/camfind.h).
 */
#include <relift/camfind.h>
#include <relift/upscale.h>

#include <math.h>
#include <string.h>

void rl_camfind_row_major(const float m[16], uint32_t flags, float out[16])
{
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            out[r * 4 + c] = (flags & RL_CAMFIND_COLUMN_MAJOR) ? m[c * 4 + r] : m[r * 4 + c];
}

static double det3(const float *m, int a, int b, int c, int r0, int r1, int r2)
{
    return (double)m[r0 * 4 + a] * ((double)m[r1 * 4 + b] * m[r2 * 4 + c] - (double)m[r1 * 4 + c] * m[r2 * 4 + b]) -
           (double)m[r0 * 4 + b] * ((double)m[r1 * 4 + a] * m[r2 * 4 + c] - (double)m[r1 * 4 + c] * m[r2 * 4 + a]) +
           (double)m[r0 * 4 + c] * ((double)m[r1 * 4 + a] * m[r2 * 4 + b] - (double)m[r1 * 4 + b] * m[r2 * 4 + a]);
}

bool rl_camfind_perspective(const float m[16], uint32_t flags)
{
    float r[16];
    rl_camfind_row_major(m, flags, r);
    double scale = 0;
    for (int i = 0; i < 16; i++) {
        if (!isfinite(r[i]) || fabsf(r[i]) > 1e7f)
            return false;
        scale = fabs(r[i]) > scale ? fabs(r[i]) : scale;
    }
    if (scale < 1e-6)
        return false;
    double det = r[0] * det3(r, 1, 2, 3, 1, 2, 3) - r[1] * det3(r, 0, 2, 3, 1, 2, 3) +
                 r[2] * det3(r, 0, 1, 3, 1, 2, 3) - r[3] * det3(r, 0, 1, 2, 1, 2, 3);
    if (!isfinite(det))
        return false;
    /* Singular: the determinant against the product of the column lengths (scale free per column: a camera far from
     * the world's origin has a translation column thousands of times longer than the others, which a bound on the
     * largest element alone took for singular). The old bound on the largest element still accepts what it did. */
    double cols = 1;
    for (int c = 0; c < 4; c++)
        cols *= sqrt((double)r[c] * r[c] + (double)r[4 + c] * r[4 + c] + (double)r[8 + c] * r[8 + c] +
                     (double)r[12 + c] * r[12 + c]);
    if (fabs(det) < 1e-12 * scale * scale * scale * scale && fabs(det) < 1e-9 * cols)
        return false;
    /* An affine w row (0, 0, 0, 1) is no perspective: model matrices, orthographic cameras, UI transforms. The w row's
     * direction part is measured against the matrix and, for a camera far from the origin, against the row itself. */
    double w = fabs(r[12]) + fabs(r[13]) + fabs(r[14]);
    return w > 1e-4 * scale || w > 1e-4 * fabs(r[15]);
}

/**
 * @brief The depth of a W x H grid of depth samples at uv (0 to 1), read bilinearly between the sample centres (edges
 * clamped): exact on a flat surface, whose depth image values change linearly across the picture. NAN outside it.
 */
static float sample(const float *grid, double u, double v)
{
    if (u < 0 || v < 0 || u >= 1 || v >= 1)
        return NAN;
    double gx = u * RL_CAMFIND_W - 0.5, gy = v * RL_CAMFIND_H - 0.5;
    gx = gx < 0 ? 0 : gx > RL_CAMFIND_W - 1 ? RL_CAMFIND_W - 1 : gx;
    gy = gy < 0 ? 0 : gy > RL_CAMFIND_H - 1 ? RL_CAMFIND_H - 1 : gy;
    uint32_t x0 = (uint32_t)gx, y0 = (uint32_t)gy;
    uint32_t x1 = x0 + 1 < RL_CAMFIND_W ? x0 + 1 : x0, y1 = y0 + 1 < RL_CAMFIND_H ? y0 + 1 : y0;
    double fx = gx - x0, fy = gy - y0;
    double top = grid[y0 * RL_CAMFIND_W + x0] * (1 - fx) + grid[y0 * RL_CAMFIND_W + x1] * fx;
    double bottom = grid[y1 * RL_CAMFIND_W + x0] * (1 - fx) + grid[y1 * RL_CAMFIND_W + x1] * fx;
    return (float)(top * (1 - fy) + bottom * fy);
}

/** @brief The lowest and highest of the frame before's four samples around uv (edges clamped); false outside it. */
static bool around(const float *grid, double u, double v, double *lo, double *hi)
{
    if (u < 0 || v < 0 || u >= 1 || v >= 1)
        return false;
    double gx = u * RL_CAMFIND_W - 0.5, gy = v * RL_CAMFIND_H - 0.5;
    gx = gx < 0 ? 0 : gx > RL_CAMFIND_W - 1 ? RL_CAMFIND_W - 1 : gx;
    gy = gy < 0 ? 0 : gy > RL_CAMFIND_H - 1 ? RL_CAMFIND_H - 1 : gy;
    uint32_t x0 = (uint32_t)gx, y0 = (uint32_t)gy;
    uint32_t x1 = x0 + 1 < RL_CAMFIND_W ? x0 + 1 : x0, y1 = y0 + 1 < RL_CAMFIND_H ? y0 + 1 : y0;
    float a = grid[y0 * RL_CAMFIND_W + x0], b = grid[y0 * RL_CAMFIND_W + x1], c = grid[y1 * RL_CAMFIND_W + x0],
          d = grid[y1 * RL_CAMFIND_W + x1];
    *lo = fminf(fminf(a, b), fminf(c, d));
    *hi = fmaxf(fmaxf(a, b), fmaxf(c, d));
    return true;
}

static double score(const float *cur, const float *prev, uint32_t flags, const float *cur_depth,
                    const float *prev_depth, float tol, bool range, uint32_t step)
{
    float rep[16];
    if (cur) {
        float c[16], p[16];
        rl_camfind_row_major(cur, flags, c);
        rl_camfind_row_major(prev, flags, p);
        if (!rl_upscale_reprojection(c, p, rep))
            return -1;
    } else {
        memset(rep, 0, sizeof rep);
        rep[0] = rep[5] = rep[10] = rep[15] = 1;
    }
    bool y_up = flags & RL_CAMFIND_Y_UP, m1 = flags & RL_CAMFIND_DEPTH_MINUS_ONE;
    uint32_t in = 0, good = 0;
    for (uint32_t i = 0; i < RL_CAMFIND_W * RL_CAMFIND_H; i += step) {
        uint32_t x = i % RL_CAMFIND_W, y = i / RL_CAMFIND_W;
        float d = cur_depth[i];
        if (!(d > 0.0f && d < 1.0f))
            continue;
        double u = (x + 0.5) / RL_CAMFIND_W, v = (y + 0.5) / RL_CAMFIND_H;
        double p[4] = { 2 * u - 1, y_up ? 1 - 2 * v : 2 * v - 1, m1 ? 2.0 * d - 1 : d, 1 };
        double q[4];
        for (int r = 0; r < 4; r++)
            q[r] = rep[r * 4] * p[0] + rep[r * 4 + 1] * p[1] + rep[r * 4 + 2] * p[2] + rep[r * 4 + 3] * p[3];
        if (!(q[3] > 1e-9))
            continue;
        double nx = q[0] / q[3], ny = q[1] / q[3], nz = q[2] / q[3];
        double pu = (nx + 1) / 2, pv = y_up ? (1 - ny) / 2 : (ny + 1) / 2;
        double want = m1 ? (nz + 1) / 2 : nz;
        if (range) {
            double lo, hi;
            if (!around(prev_depth, pu, pv, &lo, &hi))
                continue;
            in++;
            good += want >= lo - tol && want <= hi + tol;
            continue;
        }
        float before = sample(prev_depth, pu, pv);
        if (isnan(before))
            continue;
        in++;
        good += fabs(want - before) <= tol;
    }
    if (in < RL_CAMFIND_W * RL_CAMFIND_H / 4 / step)
        return -1;
    return (double)good / in;
}

double rl_camfind_score(const float *cur, const float *prev, uint32_t flags, const float *cur_depth,
                        const float *prev_depth, float tol)
{
    return score(cur, prev, flags, cur_depth, prev_depth, tol, false, 1);
}

double rl_camfind_score_sparse(const float *cur, const float *prev, uint32_t flags, const float *cur_depth,
                               const float *prev_depth, float tol)
{
    return score(cur, prev, flags, cur_depth, prev_depth, tol, false, 7);
}

/**
 * @brief The projection shape of m (row major): aspect (x focal over y focal), the image centre (x, y), the depth
 * row's direction part and its constant, all against the w row's length; false when the w row or a focal length is
 * zero or the view rows are not orthogonal.
 */
static bool kind_of(const float m[16], double out[5], double *focal_y)
{
    double w[3] = { m[12], m[13], m[14] };
    double g = sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
    if (!(g > 0))
        return false;
    double u[3] = { w[0] / g, w[1] / g, w[2] / g }, perp[2][3], focal[2], centre[2];
    for (int i = 0; i < 2; i++) {
        const float *r = m + 4 * i;
        double along = r[0] * u[0] + r[1] * u[1] + r[2] * u[2];
        for (int k = 0; k < 3; k++)
            perp[i][k] = r[k] - along * u[k];
        focal[i] = sqrt(perp[i][0] * perp[i][0] + perp[i][1] * perp[i][1] + perp[i][2] * perp[i][2]) / g;
        centre[i] = along / g;
    }
    if (!(focal[0] > 0 && focal[1] > 0))
        return false;
    double dot = perp[0][0] * perp[1][0] + perp[0][1] * perp[1][1] + perp[0][2] * perp[1][2];
    if (fabs(dot) > RL_CAMFIND_KIND_TOL * focal[0] * focal[1] * g * g)
        return false;
    double e = (m[8] * u[0] + m[9] * u[1] + m[10] * u[2]) / g;
    if (focal_y)
        *focal_y = focal[1];
    out[0] = focal[0] / focal[1];
    out[1] = centre[0];
    out[2] = centre[1];
    out[3] = e;
    out[4] = m[11] - e * m[15];
    return true;
}

bool rl_camfind_projection(const float m[16], bool minus_one, bool inverted, float *near_plane, float *far_plane,
                           float *fov)
{
    double k[5], fy;
    if (!kind_of(m, k, &fy))
        return false;
    /* A rigid perspective has z/w = slope + intercept / distance. Remove the shared view translation
     * and scale; reject oblique depth planes for which a single near/far pair would be misleading. */
    double g = sqrt((double)m[12] * m[12] + (double)m[13] * m[13] + (double)m[14] * m[14]);
    for (int j = 0; j < 3; j++)
        if (fabs(m[8 + j] - k[3] * m[12 + j]) > 1e-6 * g)
            return false;
    double low = minus_one ? -1 : 0;
    if (k[3] == low || k[3] == 1)
        return false;
    float n = (float)((k[4] / g) / ((inverted ? 1 : low) - k[3]));
    float f = (float)((k[4] / g) / ((inverted ? low : 1) - k[3]));
    float angle = (float)(2 * atan(1 / fy));
    if (!(n > 0 && f > n && isfinite(f) && angle > 0 && angle < 3.14159265f))
        return false;
    *near_plane = n;
    *far_plane = f;
    *fov = angle;
    return true;
}

bool rl_camfind_accepts(double best, double still)
{
    if (!(still >= 0 && still <= 0.95))
        return false;
    if (1.0 - best <= 0.5 * (1.0 - still) && (best > 0.85 || (best > 0.6 && best - still >= 0.25)))
        return true;
    return best > 0.45 && best - still >= 0.35 && 1.0 - best <= 0.6 * (1.0 - still);
}

bool rl_camfind_fits_image(const float m[16], uint32_t flags, uint32_t w, uint32_t h)
{
    if (!w || !h || !rl_camfind_perspective(m, flags))
        return false;
    float a[16];
    rl_camfind_row_major(m, flags, a);
    double k[5];
    if (!kind_of(a, k, NULL))
        return false;
    /* A world-to-view matrix has unit axes: x and y focal lengths equal (ratio 1). A projection of a wide scene has
     * the ratio of its image, which a letterboxed scene rectangle does not show exactly: only the ratio 1 is refused. */
    bool square = fabs((double)h / (double)w - 1.0) < 0.05;
    return square || fabs(k[0] - 1.0) > 0.05;
}

const char *rl_camfind_kind_why(const float m[16], const float ref[16], uint32_t flags)
{
    if (!rl_camfind_perspective(m, flags) || !rl_camfind_perspective(ref, flags))
        return "not a finite perspective";
    float a[16], b[16];
    rl_camfind_row_major(m, flags, a);
    rl_camfind_row_major(ref, flags, b);
    double ka[5], kb[5];
    if (!kind_of(a, ka, NULL) || !kind_of(b, kb, NULL))
        return "not a rigid view";
    /* aspect, depth row: relative (the float matrix carries them to about 1e-7); the image centre: absolute, wide
     * enough for a temporal upscaler's sub-pixel jitter (under 1e-2 of the half-image at 200 pixels and over) */
    if (fabs(ka[0] - kb[0]) > RL_CAMFIND_KIND_TOL * kb[0])
        return "aspect";
    if (fabs(ka[1] - kb[1]) > 1e-2 || fabs(ka[2] - kb[2]) > 1e-2)
        return "image centre";
    for (int i = 3; i < 5; i++)
        if (fabs(ka[i] - kb[i]) > RL_CAMFIND_KIND_TOL * fmax(fabs(ka[i]), fabs(kb[i])))
            return "depth row";
    return NULL;
}

bool rl_camfind_same_kind(const float m[16], const float ref[16], uint32_t flags)
{
    return rl_camfind_kind_why(m, ref, flags) == NULL;
}

bool rl_camfind_holds(double held, double still)
{
    return held > RL_CAMFIND_HOLD_MIN && (still >= RL_CAMFIND_HOLD_STILL || held - still >= RL_CAMFIND_HOLD_MARGIN);
}

double rl_camfind_hold_score(const float *cur, const float *prev, uint32_t flags, const float *cur_depth,
                             const float *prev_depth, float tol)
{
    return score(cur, prev, flags, cur_depth, prev_depth, tol, true, 1);
}
