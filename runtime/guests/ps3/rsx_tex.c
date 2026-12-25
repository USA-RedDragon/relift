/**
 * @file rsx_tex.c
 * @brief RSX fragment texture units: register decoding, swizzled and linear layouts and texel conversion.
 *
 * Registers per unit u (NV40 3D class, PSL1GHT nv40.h and commands_impl.h, Mesa nv30/nv40): OFFSET 0x1A00 + 32u,
 * FORMAT 0x1A04 (location 1 local or 2 main in bits 0-1, cube map bit 2, no-border bit 3, dimension bits 4-7, format
 * byte bits 8-15 with LN 0x20 and UN 0x40, mipmap count bits 16-31), ADDRESS 0x1A08 (wrap s bits 0-3, anisotropy bias
 * 4-7, wrap t 8-11, unsigned remap bit 12, wrap r 16-19, gamma 20-23, signed 24-27, depth compare 28-31), CONTROL0
 * 0x1A0C (enable bit 31, min LOD 19-30, max LOD 7-18, max anisotropy 4-6), CONTROL1 0x1A10 (the remap), FILTER 0x1A14
 * (bias 0-12, convolution 13-15, min 16-23, mag 24-27, signed 28-31), IMAGE_RECT 0x1A18 (width << 16 | height),
 * BORDER_COLOR 0x1A1C and CONTROL3 0x1840 + 4u (pitch bits 0-19, depth bits 20-31).
 *
 * Swizzled textures interleave the bits of x and y from bit 0, x first, while both sides have bits left, then take the
 * rest of the longer side (the NV swizzle of power-of-two textures). Sixteen-bit texels are big-endian words and
 * A8R8G8B8 texels the bytes A, R, G, B; 5-bit and 6-bit fields widen by bit replication, which equals rounding
 * v / (2^n - 1) to 8 bits. B8 gives its byte to all four components (inferred from its single channel and the remap
 * selecting any component; unconfirmed on hardware). DXT textures are 4x4 blocks in row order without a pitch, LN or
 * not (inferred: block textures have no swizzled layout).
 */
#include "rsx_tex.h"

#include <stdarg.h>
#include <stdio.h>

static int fail(char *why, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static int fail(char *why, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, n, fmt, ap);
    va_end(ap);
    return -1;
}

static uint32_t bytes_per_texel(uint32_t format)
{
    switch (format) {
    case RL_PS3_TEX_B8: return 1;
    case RL_PS3_TEX_A1R5G5B5:
    case RL_PS3_TEX_A4R4G4B4:
    case RL_PS3_TEX_R5G6B5: return 2;
    case RL_PS3_TEX_A8R8G8B8: return 4;
    default: return 0;
    }
}

uint32_t rl_ps3_tex_block_bytes(uint32_t format)
{
    return format == RL_PS3_TEX_DXT1 ? 8u : format == RL_PS3_TEX_DXT23 || format == RL_PS3_TEX_DXT45 ? 16u : 0u;
}

static int pow2(uint32_t v) { return v && !(v & (v - 1)); }

static int wrap_of(uint32_t w, int nearest, uint32_t *out)
{
    if (w >= 1 && w <= 3) {
        *out = w;
        return 0;
    }
    if (w == 5 && nearest) {
        *out = RL_PS3_TEX_CLAMP_TO_EDGE;
        return 0;
    }
    return -1;
}

int rl_ps3_tex_read(const uint32_t *reg, uint32_t u, rl_ps3_tex *t, char *why, size_t n)
{
#define R(m) reg[((m) + 32u * u) / 4]
    uint32_t c0 = R(0x1A0Cu);
    if (!(c0 & 0x80000000u))
        return fail(why, n, "RSX texture unit %u is sampled but not enabled", u);
    uint32_t f = R(0x1A04u), a = R(0x1A08u), fl = R(0x1A14u), rect = R(0x1A18u), remap = R(0x1A10u);
    uint32_t c3 = reg[(0x1840u + 4u * u) / 4];
#undef R
    uint32_t loc = f & 3u, dims = (f >> 4) & 0xFu, byte = (f >> 8) & 0xFFu, mips = f >> 16;
    if (loc != 1 && loc != 2)
        return fail(why, n, "RSX texture unit %u: FORMAT 0x%08x names no location", u, f);
    if (f & 4u)
        return fail(why, n, "RSX texture unit %u: cube maps are not modelled", u);
    if (!(f & 8u))
        return fail(why, n, "RSX texture unit %u: border texels are not modelled", u);
    if (dims != 2)
        return fail(why, n, "RSX texture unit %u: %uD textures are not modelled (only 2D)", u, dims);
    if (byte & 0x40u)
        return fail(why, n, "RSX texture unit %u: unnormalized coordinates are not modelled", u);
    uint32_t format = byte & 0x1Fu, bpp = bytes_per_texel(format), block = rl_ps3_tex_block_bytes(format);
    if (!bpp && !block)
        return fail(why, n, "RSX texture unit %u: format 0x%02x is not modelled", u, byte);
    uint32_t w = rect >> 16, h = rect & 0xFFFFu;
    if (!w || !h)
        return fail(why, n, "RSX texture unit %u: a %ux%u texture", u, w, h);
    if (!mips)
        return fail(why, n, "RSX texture unit %u: a mipmap count of 0", u);
    if ((c3 >> 20) > 1)
        return fail(why, n, "RSX texture unit %u: a depth of %u (only 2D)", u, c3 >> 20);
    if ((c0 >> 4) & 7u)
        return fail(why, n, "RSX texture unit %u: anisotropic filtering (CONTROL0 0x%08x) is not modelled", u, c0);
    if (c0 & 0xFu)
        return fail(why, n, "RSX texture unit %u: CONTROL0 bits 0x%x (alpha kill) are not modelled", u, c0 & 0xFu);
    if (a & 0x1000u)
        return fail(why, n, "RSX texture unit %u: the unsigned remap (ADDRESS 0x%08x) is not modelled", u, a);
    if ((a >> 20) & 0xFFu)
        return fail(why, n, "RSX texture unit %u: gamma or signed components (ADDRESS 0x%08x) are not modelled", u, a);
    if (fl & 0x1FFFu)
        return fail(why, n, "RSX texture unit %u: an LOD bias (FILTER 0x%08x) is not modelled", u, fl);
    if (fl >> 28)
        return fail(why, n, "RSX texture unit %u: signed filtering (FILTER 0x%08x) is not modelled", u, fl);
    if (remap >> 16)
        return fail(why, n, "RSX texture unit %u: CONTROL1 0x%08x (remap order or high bits) is not modelled", u, remap);
    for (uint32_t s = 8; s < 16; s += 2)
        if (((remap >> s) & 3u) == 3u)
            return fail(why, n, "RSX texture unit %u: CONTROL1 0x%08x has remap type 3", u, remap);
    uint32_t min = (fl >> 16) & 0xFFu, mag = (fl >> 24) & 0xFu;
    if (min >= 3 && min <= 6) {
        if (mips > 1)
            return fail(why, n, "RSX texture unit %u: mipmapped textures (%u levels) are not modelled", u, mips);
        min = min == 3 || min == 5 ? RL_PS3_TEX_NEAREST : RL_PS3_TEX_LINEAR;
    }
    if (min < 1 || min > 2 || mag < 1 || mag > 2)
        return fail(why, n, "RSX texture unit %u: filters min %u mag %u (only nearest and linear)", u, min, mag);
    int nearest = min == RL_PS3_TEX_NEAREST && mag == RL_PS3_TEX_NEAREST;
    if (wrap_of(a & 0xFu, nearest, &t->wrap_s) != 0 || wrap_of((a >> 8) & 0xFu, nearest, &t->wrap_t) != 0)
        return fail(why, n, "RSX texture unit %u: wrap modes %u/%u (ADDRESS 0x%08x) are not modelled", u, a & 0xFu,
                    (a >> 8) & 0xFu, a);
    int linear = (byte & 0x20u) != 0;
    uint32_t pitch = c3 & 0xFFFFFu;
    if (!block) {
        if (!linear && (!pow2(w) || !pow2(h)))
            return fail(why, n, "RSX texture unit %u: a swizzled %ux%u texture (sides must be powers of two)", u, w, h);
        if (linear && pitch < w * bpp)
            return fail(why, n, "RSX texture unit %u: pitch %u for %u texels of %u bytes", u, pitch, w, bpp);
    }
    t->loc = loc - 1;
    t->offset = reg[(0x1A00u + 32u * u) / 4];
    t->format = format;
    t->linear = (uint32_t)linear;
    t->width = w;
    t->height = h;
    t->pitch = linear && !block ? pitch : 0;
    t->remap = remap;
    t->min = min;
    t->mag = mag;
    return 0;
}

uint64_t rl_ps3_tex_span(const rl_ps3_tex *t)
{
    uint32_t block = rl_ps3_tex_block_bytes(t->format);
    if (block)
        return (uint64_t)((t->width + 3) / 4) * ((t->height + 3) / 4) * block;
    uint32_t bpp = bytes_per_texel(t->format);
    if (t->linear)
        return (uint64_t)t->pitch * (t->height - 1) + (uint64_t)bpp * t->width;
    return (uint64_t)bpp * t->width * t->height;
}

uint32_t rl_ps3_tex_swizzle(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    uint32_t off = 0, bit = 0;
    for (uint32_t m = 1; m < w || m < h; m <<= 1) {
        if (m < w) {
            off |= (x & m ? 1u : 0u) << bit;
            bit++;
        }
        if (m < h) {
            off |= (y & m ? 1u : 0u) << bit;
            bit++;
        }
    }
    return off;
}

static uint8_t widen(uint32_t v, uint32_t bits) { return (uint8_t)(v << (8 - bits) | v >> (2 * bits - 8)); }

void rl_ps3_tex_to_rgba(const rl_ps3_tex *t, const uint8_t *src, uint8_t *out)
{
    uint32_t bpp = bytes_per_texel(t->format);
    for (uint32_t y = 0; y < t->height; y++)
        for (uint32_t x = 0; x < t->width; x++) {
            size_t at = t->linear ? (size_t)y * t->pitch + (size_t)bpp * x
                                  : (size_t)bpp * rl_ps3_tex_swizzle(x, y, t->width, t->height);
            const uint8_t *p = src + at;
            uint8_t *o = out + ((size_t)y * t->width + x) * 4u;
            uint32_t v = bpp == 2 ? (uint32_t)p[0] << 8 | p[1] : 0;
            switch (t->format) {
            case RL_PS3_TEX_B8: o[0] = o[1] = o[2] = o[3] = p[0]; break;
            case RL_PS3_TEX_A1R5G5B5:
                o[0] = widen((v >> 10) & 0x1Fu, 5);
                o[1] = widen((v >> 5) & 0x1Fu, 5);
                o[2] = widen(v & 0x1Fu, 5);
                o[3] = v & 0x8000u ? 0xFFu : 0u;
                break;
            case RL_PS3_TEX_A4R4G4B4:
                o[0] = (uint8_t)(((v >> 8) & 0xFu) * 17u);
                o[1] = (uint8_t)(((v >> 4) & 0xFu) * 17u);
                o[2] = (uint8_t)((v & 0xFu) * 17u);
                o[3] = (uint8_t)((v >> 12) * 17u);
                break;
            case RL_PS3_TEX_R5G6B5:
                o[0] = widen(v >> 11, 5);
                o[1] = widen((v >> 5) & 0x3Fu, 6);
                o[2] = widen(v & 0x1Fu, 5);
                o[3] = 0xFFu;
                break;
            default:
                o[0] = p[1];
                o[1] = p[2];
                o[2] = p[3];
                o[3] = p[0];
                break;
            }
        }
}

uint32_t rl_ps3_tex_remap(uint32_t remap, uint32_t c)
{
    static const uint8_t type_shift[4] = {10, 12, 14, 8}, sel_shift[4] = {2, 4, 6, 0}, rgba_of[4] = {3, 0, 1, 2};
    uint32_t type = (remap >> type_shift[c]) & 3u;
    if (type == 0)
        return 4;
    if (type == 1)
        return 5;
    return rgba_of[(remap >> sel_shift[c]) & 3u];
}
