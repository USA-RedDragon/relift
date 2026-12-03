/**
 * @file sides.c
 * @brief The picture's sides (post.h rl_post_sides): what a game asked for, and the same look made on the CPU for
 * pictures that never reach the window presenter (headless window shots).
 *
 * The presenter (present.c) makes the out of focus sides from the picture with linear blits: halved four times, to a
 * sixteenth, then doubled twice back to a quarter, and that quarter stretched over the sides. rl_post_sides_apply
 * does the same steps with the same clamped bilinear sampling.
 */
#include <relift/post.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

/** @brief The last ask: the side's share of the width as float bits in the low word, the style above. */
static uint64_t g_sides;

void rl_post_sides(float x0, int style)
{
    if (!(x0 > 0.0f) || style <= RL_SIDES_OFF || style > RL_SIDES_BLACK)
        x0 = 0.0f, style = RL_SIDES_OFF;
    if (x0 > 0.5f)
        x0 = 0.5f;
    uint32_t bits;
    memcpy(&bits, &x0, sizeof bits);
    __atomic_store_n(&g_sides, (uint64_t)(uint32_t)style << 32 | bits, __ATOMIC_RELEASE);
}

int rl_post_sides_now(float *x0)
{
    uint64_t v = __atomic_load_n(&g_sides, __ATOMIC_ACQUIRE);
    uint32_t bits = (uint32_t)v;
    float f;
    memcpy(&f, &bits, sizeof f);
    int style = (int)(v >> 32);
    *x0 = style ? f : 0.0f;
    return style;
}

uint32_t rl_post_sides_width(float x0, uint32_t width)
{
    uint32_t s = (uint32_t)(x0 * (float)width + 0.5f);
    return s * 2 > width ? width / 2 : s;
}

/** @brief A w by h picture of float RGB. */
typedef struct pic {
    float *c;
    uint32_t w, h;
} pic;

static const float *at(const pic *p, int64_t x, int64_t y)
{
    x = x < 0 ? 0 : x >= p->w ? p->w - 1 : x;
    y = y < 0 ? 0 : y >= p->h ? p->h - 1 : y;
    return p->c + ((size_t)y * p->w + (size_t)x) * 3;
}

/** @brief Clamped bilinear sample of p at (u, v) in its pixels (pixel centres at .5). */
static void sample(const pic *p, float u, float v, float out[3])
{
    u -= 0.5f;
    v -= 0.5f;
    float fu = floorf(u), fv = floorf(v);
    int64_t x0 = (int64_t)fu, y0 = (int64_t)fv;
    float ax = u - fu, ay = v - fv;
    const float *a = at(p, x0, y0), *b = at(p, x0 + 1, y0), *c = at(p, x0, y0 + 1), *d = at(p, x0 + 1, y0 + 1);
    for (int k = 0; k < 3; k++)
        out[k] = (a[k] * (1 - ax) + b[k] * ax) * (1 - ay) + (c[k] * (1 - ax) + d[k] * ax) * ay;
}

/** @brief src stretched to w by h, as a linear blit of the whole image. */
static bool resample(const pic *src, pic *dst, uint32_t w, uint32_t h)
{
    dst->w = w;
    dst->h = h;
    dst->c = malloc((size_t)w * h * 3 * sizeof(float));
    if (!dst->c)
        return false;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            sample(src, ((float)x + 0.5f) * (float)src->w / (float)w, ((float)y + 0.5f) * (float)src->h / (float)h,
                   dst->c + ((size_t)y * w + x) * 3);
    return true;
}

static uint32_t half(uint32_t v, int n) { return v >> n ? v >> n : 1; }

void rl_post_sides_apply(uint8_t *px, uint32_t w, uint32_t h, size_t stride, bool bgra)
{
    float x0;
    int style = rl_post_sides_now(&x0);
    uint32_t sx = style ? rl_post_sides_width(x0, w) : 0;
    if (!sx || !w || !h)
        return;
    pic lv[5] = { { NULL, w, h } };
    if (style == RL_SIDES_BLUR) {
        lv[0].c = malloc((size_t)w * h * 3 * sizeof(float));
        if (!lv[0].c)
            return;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t *s = px + (size_t)y * stride + (size_t)x * 4;
                float *d = lv[0].c + ((size_t)y * w + x) * 3;
                d[0] = s[bgra ? 2 : 0];
                d[1] = s[1];
                d[2] = s[bgra ? 0 : 2];
            }
        bool ok = true;
        for (int i = 1; ok && i <= 4; i++)
            ok = resample(&lv[i - 1], &lv[i], half(w, i), half(h, i));
        for (int i = 3; ok && i >= 2; i--) {
            pic up;
            ok = resample(&lv[i + 1], &up, lv[i].w, lv[i].h);
            if (ok) {
                free(lv[i].c);
                lv[i] = up;
            }
        }
        if (!ok) {
            for (int i = 0; i < 5; i++)
                free(lv[i].c);
            return;
        }
    }
    const pic *q = &lv[2];
    uint32_t qw = rl_post_sides_width(x0, q->w);
    float qx = (float)(qw ? qw : 1);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t i = 0; i < 2 * sx; i++) {
            uint32_t x = i < sx ? i : w - 2 * sx + i;
            uint8_t *d = px + (size_t)y * stride + (size_t)x * 4;
            float c[3] = { 0, 0, 0 };
            if (style == RL_SIDES_BLUR) {
                float u = ((float)(i < sx ? i : i - sx) + 0.5f) * qx / (float)sx;
                if (i >= sx)
                    u += (float)q->w - qx;
                sample(q, u, ((float)y + 0.5f) * (float)q->h / (float)h, c);
            }
            for (int k = 0; k < 3; k++) {
                float v = c[k] + 0.5f;
                d[bgra ? 2 - k : k] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
        }
    for (int i = 0; i < 5; i++)
        free(lv[i].c);
}
