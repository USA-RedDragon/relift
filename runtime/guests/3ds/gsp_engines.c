/**
 * @file gsp_engines.c
 * @brief The GPU's memory-side engines on the host (3dbrew, GPU/External
 * Registers): the framebuffer and transfer pixel formats, the 8x8 tile order,
 * the display transfer (tiled to linear and back, format conversion, vertical
 * flip, 2x1 and 2x2 averaging), the texture copy with line gaps, the memory
 * fill and the LCD's column scan-out to screen rows.
 */
#include "gsp.h"

#include <string.h>

uint32_t ctr_px_bytes(uint32_t fmt)
{
    switch (fmt & 7u) {
    case CTR_PX_RGBA8:
        return 4;
    case CTR_PX_RGB8:
        return 3;
    default:
        return 2;
    }
}

static uint8_t wide5(uint32_t v) { return (uint8_t)(v << 3 | v >> 2); }
static uint8_t wide6(uint32_t v) { return (uint8_t)(v << 2 | v >> 4); }

void ctr_px_decode(uint32_t fmt, const uint8_t *p, uint8_t rgba[4])
{
    uint32_t h = (uint32_t)p[0] | (uint32_t)p[1] << 8;
    switch (fmt & 7u) {
    case CTR_PX_RGBA8:
        rgba[0] = p[3];
        rgba[1] = p[2];
        rgba[2] = p[1];
        rgba[3] = p[0];
        return;
    case CTR_PX_RGB8:
        rgba[0] = p[2];
        rgba[1] = p[1];
        rgba[2] = p[0];
        rgba[3] = 0xFF;
        return;
    case CTR_PX_RGB565:
        rgba[0] = wide5(h >> 11 & 0x1Fu);
        rgba[1] = wide6(h >> 5 & 0x3Fu);
        rgba[2] = wide5(h & 0x1Fu);
        rgba[3] = 0xFF;
        return;
    case CTR_PX_RGB5A1:
        rgba[0] = wide5(h >> 11 & 0x1Fu);
        rgba[1] = wide5(h >> 6 & 0x1Fu);
        rgba[2] = wide5(h >> 1 & 0x1Fu);
        rgba[3] = h & 1u ? 0xFF : 0;
        return;
    default:
        rgba[0] = (uint8_t)((h >> 12 & 0xFu) * 17u);
        rgba[1] = (uint8_t)((h >> 8 & 0xFu) * 17u);
        rgba[2] = (uint8_t)((h >> 4 & 0xFu) * 17u);
        rgba[3] = (uint8_t)((h & 0xFu) * 17u);
        return;
    }
}

void ctr_px_encode(uint32_t fmt, const uint8_t rgba[4], uint8_t *p)
{
    uint32_t r = rgba[0], g = rgba[1], b = rgba[2], a = rgba[3], h;
    switch (fmt & 7u) {
    case CTR_PX_RGBA8:
        p[0] = (uint8_t)a;
        p[1] = (uint8_t)b;
        p[2] = (uint8_t)g;
        p[3] = (uint8_t)r;
        return;
    case CTR_PX_RGB8:
        p[0] = (uint8_t)b;
        p[1] = (uint8_t)g;
        p[2] = (uint8_t)r;
        return;
    case CTR_PX_RGB565:
        h = (r >> 3) << 11 | (g >> 2) << 5 | b >> 3;
        break;
    case CTR_PX_RGB5A1:
        h = (r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | a >> 7;
        break;
    default:
        h = (r >> 4) << 12 | (g >> 4) << 8 | (b >> 4) << 4 | a >> 4;
        break;
    }
    p[0] = (uint8_t)h;
    p[1] = (uint8_t)(h >> 8);
}

uint32_t ctr_tile_index(uint32_t x, uint32_t y, uint32_t width)
{
    uint32_t m = (x & 1u) | (y & 1u) << 1 | (x & 2u) << 1 | (y & 2u) << 2 | (x & 4u) << 2 | (y & 4u) << 3;
    return ((y >> 3) * (width >> 3) + (x >> 3)) * 64u + m;
}

/** @brief The index of pixel (x, y) of a w-wide image in its layout. */
static uint32_t at(uint32_t x, uint32_t y, uint32_t w, bool tiled) { return tiled ? ctr_tile_index(x, y, w) : y * w + x; }

bool ctr_display_transfer(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size, const ctr_xfer *x)
{
    uint32_t fin = x->flags >> 8 & 7u, fout = x->flags >> 12 & 7u, scale = x->flags >> 24 & 3u;
    uint32_t bin = ctr_px_bytes(fin), bout = ctr_px_bytes(fout);
    if ((uint64_t)x->in_w * x->in_h * bin > in_size || (uint64_t)x->out_w * x->out_h * bout > out_size)
        return false;
    bool tiled_out = (x->flags & (CTR_XF_OUT_TILED | CTR_XF_TILED_TILED)) != 0;
    bool tiled_in = !(x->flags & CTR_XF_OUT_TILED);
    uint32_t sx = scale == CTR_XF_SCALE_NO ? 1u : 2u, sy = scale == CTR_XF_SCALE_XY ? 2u : 1u;
    for (uint32_t oy = 0; oy < x->out_h; oy++) {
        uint32_t ty = x->flags & CTR_XF_FLIP_V ? x->out_h - 1u - oy : oy;
        for (uint32_t ox = 0; ox < x->out_w; ox++) {
            if ((uint64_t)(ox + 1u) * sx > x->in_w || (uint64_t)(oy + 1u) * sy > x->in_h)
                continue;
            uint32_t sum[4] = { 0, 0, 0, 0 };
            for (uint32_t dy = 0; dy < sy; dy++)
                for (uint32_t dx = 0; dx < sx; dx++) {
                    uint8_t c[4];
                    ctr_px_decode(fin, in + (size_t)bin * at(ox * sx + dx, oy * sy + dy, x->in_w, tiled_in), c);
                    for (int k = 0; k < 4; k++)
                        sum[k] += c[k];
                }
            uint32_t n = sx * sy;
            uint8_t c[4];
            for (int k = 0; k < 4; k++)
                c[k] = (uint8_t)((sum[k] + n / 2u) / n);
            ctr_px_encode(fout, c, out + (size_t)bout * at(ox, ty, x->out_w, tiled_out));
        }
    }
    return true;
}

bool ctr_texture_copy(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size, uint32_t size, uint32_t in_line,
                      uint32_t out_line)
{
    uint64_t iw = (in_line & 0xFFFFu) * 16ull, ig = (in_line >> 16) * 16ull;
    uint64_t ow = (out_line & 0xFFFFu) * 16ull, og = (out_line >> 16) * 16ull;
    if (!iw) {
        iw = size;
        ig = 0;
    }
    if (!ow) {
        ow = size;
        og = 0;
    }
    uint64_t ip = 0, op = 0, il = 0, ol = 0;
    for (uint64_t done = 0; done < size;) {
        uint64_t n = size - done;
        n = n < iw - il ? n : iw - il;
        n = n < ow - ol ? n : ow - ol;
        if (ip + n > in_size || op + n > out_size)
            return false;
        memmove(out + op, in + ip, n);
        done += n;
        ip += n;
        op += n;
        il += n;
        ol += n;
        if (il == iw) {
            ip += ig;
            il = 0;
        }
        if (ol == ow) {
            op += og;
            ol = 0;
        }
    }
    return true;
}

void ctr_memory_fill(uint8_t *p, uint32_t size, uint32_t value, uint32_t width)
{
    uint32_t n = width == 2 ? 4u : (width & 1u) ? 3u : 2u;
    uint8_t v[4] = { (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24) };
    for (uint32_t i = 0; i < size; i++)
        p[i] = v[i % n];
}

void ctr_fb_to_rgb(uint32_t fmt, const uint8_t *fb, uint32_t stride, uint32_t w, uint32_t h, uint8_t *rgb)
{
    uint32_t bpp = ctr_px_bytes(fmt);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t c[4];
            ctr_px_decode(fmt, fb + (size_t)x * stride + (size_t)(h - 1u - y) * bpp, c);
            memcpy(rgb + 3u * ((size_t)y * w + x), c, 3);
        }
}
