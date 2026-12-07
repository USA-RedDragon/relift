/**
 * @file surface.c
 * @brief Latte (R7xx) surface layout: the padded size, alignment and tile
 * mode of a GX2 surface level, and the byte offset of a pixel in a tiled
 * surface. The rules are AMD's address library for the R600 family (MIT,
 * Copyright 2014 Advanced Micro Devices; as kept in decaf-emu's
 * libraries/addrlib), written again in C for the one configuration the Wii U
 * has: GB_TILING_CONFIG 0x44902 (2 pipes, 4 banks, 256-byte pipe interleave,
 * 2 KiB rows, 256-byte bank swaps, 2 KiB sample split) and chip family R7xx.
 */
#include "gx2.h"

#include <string.h>

/* GB_TILING_CONFIG 0x44902, decoded. */
enum { PIPES = 2, BANKS = 4, GROUP_BYTES = 256, ROW_BYTES = 2048, SWAP_BYTES = 256, SPLIT_BYTES = 2048 };

enum {
    TM_LINEAR_GENERAL = 0,
    TM_LINEAR_ALIGNED = 1,
    TM_1D_THIN1 = 2,
    TM_1D_THICK = 3,
    TM_2D_THIN1 = 4,
    TM_2D_THIN2 = 5,
    TM_2D_THIN4 = 6,
    TM_2D_THICK = 7,
    TM_2B_THIN1 = 8,
    TM_2B_THIN2 = 9,
    TM_2B_THIN4 = 10,
    TM_2B_THICK = 11,
    TM_3D_THIN1 = 12,
    TM_3D_THICK = 13,
    TM_3B_THIN1 = 14,
    TM_3B_THICK = 15,
};

static uint32_t umax(uint32_t a, uint32_t b) { return a > b ? a : b; }
static uint32_t umin(uint32_t a, uint32_t b) { return a < b ? a : b; }
static int is_pow2(uint32_t v) { return v && !(v & (v - 1)); }
static uint32_t next_pow2(uint32_t v)
{
    uint32_t p = 1;
    while (p < v)
        p <<= 1;
    return p;
}
static uint32_t align_pow2(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }
static uint32_t log2u(uint32_t v)
{
    uint32_t n = 0;
    while (v > 1) {
        v >>= 1;
        n++;
    }
    return n;
}

static uint32_t thickness(uint32_t tm)
{
    switch (tm) {
    case TM_1D_THICK:
    case TM_2D_THICK:
    case TM_2B_THICK:
    case TM_3D_THICK:
    case TM_3B_THICK:
        return 4;
    default:
        return 1;
    }
}

static int thick_macro(uint32_t tm) { return tm == TM_2D_THICK || tm == TM_2B_THICK || tm == TM_3D_THICK || tm == TM_3B_THICK; }

static int bank_swapped(uint32_t tm)
{
    return tm == TM_2B_THIN1 || tm == TM_2B_THIN2 || tm == TM_2B_THIN4 || tm == TM_2B_THICK || tm == TM_3B_THIN1 ||
           tm == TM_3B_THICK;
}

static uint32_t aspect_ratio(uint32_t tm)
{
    switch (tm) {
    case TM_2D_THIN2:
    case TM_2B_THIN2:
        return 2;
    case TM_2D_THIN4:
    case TM_2B_THIN4:
        return 4;
    default:
        return 1;
    }
}

static uint32_t non_bank_swapped(uint32_t tm)
{
    switch (tm) {
    case TM_2B_THIN1:
        return TM_2D_THIN1;
    case TM_2B_THIN2:
        return TM_2D_THIN2;
    case TM_2B_THIN4:
        return TM_2D_THIN4;
    case TM_2B_THICK:
        return TM_2D_THICK;
    case TM_3B_THIN1:
        return TM_3D_THIN1;
    case TM_3B_THICK:
        return TM_3D_THICK;
    default:
        return tm;
    }
}

static uint32_t rotation(uint32_t tm)
{
    switch (tm) {
    case TM_2D_THIN1:
    case TM_2D_THIN2:
    case TM_2D_THIN4:
    case TM_2D_THICK:
    case TM_2B_THIN1:
    case TM_2B_THIN2:
    case TM_2B_THIN4:
    case TM_2B_THICK:
        return PIPES * ((BANKS >> 1) - 1);
    case TM_3D_THIN1:
    case TM_3D_THICK:
    case TM_3B_THIN1:
    case TM_3B_THICK:
        return PIPES >= 4 ? (PIPES >> 1) - 1 : 1;
    default:
        return 0;
    }
}

static uint32_t tile_slices(uint32_t tm, uint32_t bpp, uint32_t samples)
{
    uint32_t bytes_per_sample = bpp * 64 / 8, slices = 1;
    if (thickness(tm) > 1)
        samples = 4;
    if (bytes_per_sample) {
        uint32_t per_tile = SPLIT_BYTES / bytes_per_sample;
        if (per_tile)
            slices = umax(1, samples / per_tile);
    }
    return slices;
}

static uint32_t degrade_thick(uint32_t tm, uint32_t samples, uint32_t slices, int depth)
{
    switch (tm) {
    case TM_1D_THICK:
        if (samples > 1 || depth)
            tm = TM_1D_THIN1;
        if (samples == 2 || samples == 4)
            tm = TM_2D_THICK;
        break;
    case TM_2D_THIN2:
        if (2 * GROUP_BYTES > SPLIT_BYTES)
            tm = TM_2D_THIN1;
        break;
    case TM_2D_THIN4:
        if (4 * GROUP_BYTES > SPLIT_BYTES)
            tm = TM_2D_THIN2;
        break;
    case TM_2D_THICK:
        if (samples > 1 || slices > 1 || depth)
            tm = TM_2D_THIN1;
        break;
    case TM_2B_THIN2:
        if (2 * GROUP_BYTES > SPLIT_BYTES)
            tm = TM_2B_THIN1;
        break;
    case TM_2B_THIN4:
        if (4 * GROUP_BYTES > SPLIT_BYTES)
            tm = TM_2B_THIN2;
        break;
    case TM_2B_THICK:
        if (samples > 1 || slices > 1 || depth)
            tm = TM_2B_THIN1;
        break;
    case TM_3D_THICK:
        if (samples > 1 || slices > 1 || depth)
            tm = TM_3D_THIN1;
        break;
    case TM_3B_THICK:
        if (samples > 1 || slices > 1 || depth)
            tm = TM_3B_THIN1;
        break;
    default:
        break;
    }
    return tm;
}

/** @brief The tile mode after the degrades that apply at every level. */
static uint32_t level_head(uint32_t tm, uint32_t bpp, uint32_t samples, int depth)
{
    tm = degrade_thick(tm, samples, tile_slices(tm, bpp, samples), depth);
    if (rotation(tm) % PIPES == 0) {
        if (tm == TM_3D_THIN1)
            tm = TM_2D_THIN1;
        else if (tm == TM_3D_THICK)
            tm = TM_2D_THICK;
        else if (tm == TM_3B_THIN1)
            tm = TM_2B_THIN1;
        else if (tm == TM_3B_THICK)
            tm = TM_2B_THICK;
    }
    return tm;
}

/** @brief The tile mode a mip level really uses: thick modes degrade, small levels drop from 2D/3D to 1D. */
static uint32_t level_tile_mode(uint32_t tm, uint32_t bpp, uint32_t level, uint32_t w, uint32_t h, uint32_t slices,
                                uint32_t samples, int depth)
{
    tm = level_head(tm, bpp, samples, depth);
    if (level == 0)
        return tm;
    if (bpp == 96 || bpp == 48 || bpp == 24)
        bpp /= 3;
    w = next_pow2(w);
    h = next_pow2(h);
    slices = next_pow2(slices);
    tm = non_bank_swapped(tm);
    uint32_t thick = thickness(tm);
    uint32_t micro_bytes = samples * bpp * thick * 64 / 8;
    uint32_t width_align = micro_bytes <= GROUP_BYTES ? GROUP_BYTES / micro_bytes : 1;
    uint32_t mw = 8 * BANKS, mh = 8 * PIPES;
    switch (tm) {
    case TM_2D_THIN1:
    case TM_3D_THIN1:
        if (w < width_align * mw || h < mh)
            tm = TM_1D_THIN1;
        break;
    case TM_2D_THIN2:
        mw >>= 1;
        mh *= 2;
        if (w < width_align * mw || h < mh)
            tm = TM_1D_THIN1;
        break;
    case TM_2D_THIN4:
        mw >>= 2;
        mh *= 4;
        if (w < width_align * mw || h < mh)
            tm = TM_1D_THIN1;
        break;
    case TM_2D_THICK:
    case TM_3D_THICK:
        if (w < width_align * mw || h < mh)
            tm = TM_1D_THICK;
        break;
    default:
        break;
    }
    if (tm == TM_1D_THICK && slices < 4)
        tm = TM_1D_THIN1;
    else if (tm == TM_2D_THICK && slices < 4)
        tm = TM_2D_THIN1;
    else if (tm == TM_3D_THICK && slices < 4)
        tm = TM_3D_THIN1;
    return level_head(tm, bpp, samples, depth);
}

static void pad(uint32_t tm, int cube, uint32_t pad_dims, uint32_t *pitch, uint32_t pitch_align, uint32_t *height,
                uint32_t height_align, uint32_t *slices, uint32_t slice_align)
{
    if (pad_dims == 0)
        pad_dims = 3;
    if (is_pow2(pitch_align))
        *pitch = align_pow2(*pitch, pitch_align);
    else
        *pitch = (*pitch + pitch_align - 1) / pitch_align * pitch_align;
    if (pad_dims > 1)
        *height = align_pow2(*height, height_align);
    if (pad_dims > 2 || thickness(tm) > 1) {
        if (cube)
            *slices = next_pow2(*slices);
        if (thickness(tm) > 1)
            *slices = align_pow2(*slices, slice_align);
    }
}

static void macro_alignments(uint32_t tm, uint32_t bpp, uint32_t samples, uint32_t *base_align, uint32_t *pitch_align,
                             uint32_t *height_align, uint32_t *mw, uint32_t *mh)
{
    uint32_t aspect = aspect_ratio(tm), thick = thickness(tm);
    if (bpp == 96 || bpp == 48 || bpp == 24)
        bpp /= 3;
    if (bpp == 3)
        bpp = 1;
    uint32_t w = 8 * BANKS / aspect, h = aspect * 8 * PIPES;
    uint32_t pa = umax(w, w * (GROUP_BYTES / bpp / (8 * thick) / samples));
    uint32_t macro_bytes = samples * (bpp * h * w) / 8;
    uint32_t ba = thick == 1 ? umax(macro_bytes, (samples * h * bpp * pa) / 8) : umax(GROUP_BYTES, (4 * h * bpp * pa) / 8);
    uint32_t micro_bytes = thick * samples * bpp * 64 / 8;
    uint32_t per_micro = micro_bytes >= SPLIT_BYTES ? micro_bytes / SPLIT_BYTES : 1;
    *base_align = ba / per_micro;
    *pitch_align = pa;
    *height_align = h;
    *mw = w;
    *mh = h;
}

static uint32_t bank_swapped_width(uint32_t tm, uint32_t bpp, uint32_t samples, uint32_t pitch)
{
    uint32_t bytes_per_sample = 8 * bpp, slices_per_tile = 1;
    if (SPLIT_BYTES / bytes_per_sample)
        slices_per_tile = umax(1, samples / (SPLIT_BYTES / bytes_per_sample));
    if (thick_macro(tm))
        samples = 4;
    if (!bank_swapped(tm))
        return 0;
    uint32_t bytes_per_tile_slice = samples * bytes_per_sample / slices_per_tile;
    uint32_t factor = aspect_ratio(tm);
    uint32_t swap_tiles = umax(1, (SWAP_BYTES >> 1) / bpp);
    uint32_t swap_width = swap_tiles * 8 * BANKS;
    uint32_t height_bytes = samples * factor * PIPES * bpp / slices_per_tile;
    uint32_t swap_max = PIPES * BANKS * ROW_BYTES / height_bytes;
    uint32_t swap_min = GROUP_BYTES * 8 * BANKS / bytes_per_tile_slice;
    uint32_t w = umin(swap_max, umax(swap_min, swap_width));
    while (w >= 2 * pitch)
        w >>= 1;
    return w;
}

static void info_linear(const rl_wiiu_surf_in *in, rl_wiiu_surf_info *o, uint32_t tm)
{
    uint32_t pitch = in->width, height = in->height, slices = in->slices, thick = thickness(tm);
    if (tm == TM_LINEAR_ALIGNED) {
        o->base_align = GROUP_BYTES;
        o->pitch_align = umax(64, 8 * GROUP_BYTES / in->bpp);
    } else {
        o->base_align = 1;
        o->pitch_align = in->bpp != 1 ? 1 : 8;
    }
    o->height_align = 1;
    if (in->level) {
        pitch = next_pow2(pitch);
        height = next_pow2(height);
        if (!in->cube)
            slices = next_pow2(slices);
    }
    pad(tm, in->cube, in->cube && in->level == 0 ? 2 : 0, &pitch, o->pitch_align, &height, o->height_align, &slices,
        thick);
    o->pitch = pitch;
    o->height = height;
    o->depth = slices;
    o->size = (uint64_t)height * pitch * ((slices * in->samples) / thick) * in->bpp * in->samples / 8;
    o->depth_align = thick;
    o->tile_mode = tm;
}

static void info_micro(const rl_wiiu_surf_in *in, rl_wiiu_surf_info *o, uint32_t tm)
{
    uint32_t pitch = in->width, height = in->height, slices = in->slices, bpp = in->bpp;
    if (in->level) {
        pitch = next_pow2(pitch);
        height = next_pow2(height);
        if (!in->cube)
            slices = next_pow2(slices);
        if (tm == TM_1D_THICK && slices < 4)
            tm = TM_1D_THIN1;
    }
    uint32_t thick = thickness(tm), b = bpp;
    if (b == 96 || b == 48 || b == 24)
        b /= 3;
    o->base_align = GROUP_BYTES;
    o->pitch_align = umax(8, GROUP_BYTES / b / in->samples / thick);
    o->height_align = 8;
    pad(tm, in->cube, in->cube && in->level == 0 ? 2 : 0, &pitch, o->pitch_align, &height, o->height_align, &slices,
        thick);
    o->pitch = pitch;
    o->height = height;
    o->depth = slices;
    o->size = (uint64_t)height * pitch * slices * bpp * in->samples / 8;
    o->tile_mode = tm;
    o->depth_align = thick;
}

static void info_macro(const rl_wiiu_surf_in *in, rl_wiiu_surf_info *o, uint32_t tm, uint32_t base_tm)
{
    uint32_t pitch = in->width, height = in->height, slices = in->slices, bpp = in->bpp, samples = in->samples;
    uint32_t mw, mh, pitch_align;
    if (in->level) {
        pitch = next_pow2(pitch);
        height = next_pow2(height);
        if (!in->cube)
            slices = next_pow2(slices);
        if (tm == TM_2D_THICK && slices < 4)
            tm = TM_2D_THIN1;
    }
    if (tm != base_tm && in->level && thick_macro(base_tm) && !thick_macro(tm)) {
        macro_alignments(base_tm, bpp, samples, &o->base_align, &o->pitch_align, &o->height_align, &mw, &mh);
        uint32_t f = umax(1, (GROUP_BYTES >> 3) / bpp);
        if (pitch < o->pitch_align * f || height < o->height_align) {
            info_micro(in, o, TM_1D_THIN1);
            return;
        }
    }
    macro_alignments(tm, bpp, samples, &o->base_align, &pitch_align, &o->height_align, &mw, &mh);
    pitch_align = umax(pitch_align, bank_swapped_width(tm, bpp, samples, pitch));
    /* The dual pitch alignment applies to the R6xx family only; this is R7xx. */
    pad(tm, in->cube, in->cube && in->level == 0 ? 2 : 0, &pitch, pitch_align, &height, o->height_align, &slices,
        thickness(tm));
    o->pitch = pitch;
    o->height = height;
    o->depth = slices;
    o->size = (uint64_t)height * pitch * slices * bpp * samples / 8;
    o->tile_mode = tm;
    o->pitch_align = pitch_align;
    o->depth_align = thickness(tm);
}

int rl_wiiu_surface_info(const rl_wiiu_surf_in *in, rl_wiiu_surf_info *o)
{
    memset(o, 0, sizeof *o);
    if (!in->bpp || in->bpp > 128 || !in->samples)
        return -1;
    uint32_t tm = level_tile_mode(in->tile_mode, in->bpp, in->level, in->width, in->height, in->slices, in->samples,
                                  in->depth);
    switch (tm) {
    case TM_LINEAR_GENERAL:
    case TM_LINEAR_ALIGNED:
        info_linear(in, o, tm);
        break;
    case TM_1D_THIN1:
    case TM_1D_THICK:
        info_micro(in, o, tm);
        break;
    default:
        if (tm > TM_3B_THICK)
            return -1;
        info_macro(in, o, tm, in->tile_mode);
        break;
    }
    o->bpp = in->bpp;
    return 0;
}

/** @brief The index of a pixel within its 8x8 micro tile (displayable layout for colour, non-displayable for depth). */
static uint32_t pixel_index(uint32_t x, uint32_t y, uint32_t z, uint32_t bpp, uint32_t tm, int depth)
{
    uint32_t x0 = x & 1, x1 = (x >> 1) & 1, x2 = (x >> 2) & 1, y0 = y & 1, y1 = (y >> 1) & 1, y2 = (y >> 2) & 1;
    uint32_t b[8] = {0};
    if (depth) {
        uint32_t v[6] = {x0, y0, x1, y1, x2, y2};
        memcpy(b, v, sizeof v);
    } else {
        switch (bpp) {
        case 8: {
            uint32_t v[6] = {x0, x1, x2, y1, y0, y2};
            memcpy(b, v, sizeof v);
            break;
        }
        case 16: {
            uint32_t v[6] = {x0, x1, x2, y0, y1, y2};
            memcpy(b, v, sizeof v);
            break;
        }
        case 64: {
            uint32_t v[6] = {x0, y0, x1, x2, y1, y2};
            memcpy(b, v, sizeof v);
            break;
        }
        case 128: {
            uint32_t v[6] = {y0, x0, x1, x2, y1, y2};
            memcpy(b, v, sizeof v);
            break;
        }
        default: {
            uint32_t v[6] = {x0, x1, y0, x2, y1, y2};
            memcpy(b, v, sizeof v);
            break;
        }
        }
    }
    if (thickness(tm) > 1) {
        b[6] = z & 1;
        b[7] = (z >> 1) & 1;
    }
    uint32_t n = 0;
    for (int i = 0; i < 8; i++)
        n |= b[i] << i;
    return n;
}

static uint32_t pipe_of(uint32_t x, uint32_t y)
{
    /* Two pipes. */
    return ((y >> 3) ^ (x >> 3)) & 1;
}

static uint32_t bank_of(uint32_t x, uint32_t y)
{
    /* Four banks, no optimal bank swap. */
    uint32_t ty = y / PIPES;
    uint32_t b0 = ((ty >> 4) ^ (x >> 3)) & 1;
    uint32_t b1 = ((ty >> 3) ^ (x >> 4)) & 1;
    return b0 | b1 << 1;
}

uint64_t rl_wiiu_surface_addr(uint32_t x, uint32_t y, uint32_t slice, uint32_t sample, const rl_wiiu_surf_info *s,
                              uint32_t samples, int depth, uint32_t pipe_swizzle, uint32_t bank_swizzle)
{
    uint32_t tm = s->tile_mode, bpp = s->bpp, pitch = s->pitch, height = s->height;
    if (tm == TM_LINEAR_GENERAL || tm == TM_LINEAR_ALIGNED) {
        uint64_t row = (uint64_t)pitch * bpp / 8, sl = row * height;
        return sl * slice + row * y + (uint64_t)x * bpp / 8;
    }
    if (tm == TM_1D_THIN1 || tm == TM_1D_THICK) {
        uint64_t thick = thickness(tm);
        uint64_t micro_bytes = 64 * thick * bpp / 8;
        uint64_t micro_off = micro_bytes * (x / 8 + (uint64_t)(y / 8) * (pitch / 8));
        uint64_t slice_bytes = (uint64_t)pitch * height * thick * bpp / 8;
        uint64_t pix = pixel_index(x, y, slice, bpp, tm, depth) * (uint64_t)bpp / 8;
        return pix + micro_off + slice_bytes * (slice / thick);
    }
    uint64_t group_bits = log2u(GROUP_BYTES), pipe_bits = log2u(PIPES), bank_bits = log2u(BANKS);
    uint64_t thick = thickness(tm);
    uint64_t micro_bits = 64 * thick * bpp * samples;
    uint64_t pix = pixel_index(x, y, slice, bpp, tm, depth);
    uint64_t sample_off, pixel_off;
    if (depth) {
        sample_off = (uint64_t)bpp * sample;
        pixel_off = (uint64_t)samples * bpp * pix;
    } else {
        sample_off = sample * (micro_bits / samples);
        pixel_off = (uint64_t)bpp * pix;
    }
    uint64_t elem = pixel_off + sample_off;
    uint64_t bytes_per_sample = micro_bits / 8 / samples, splits = 1, sample_slice = 0;
    if (samples > 1 && micro_bits / 8 > SPLIT_BYTES) {
        uint64_t per_slice = SPLIT_BYTES / bytes_per_sample;
        splits = samples / per_slice;
        samples = (uint32_t)per_slice;
        uint64_t slice_bits = micro_bits / splits;
        sample_slice = elem / slice_bits;
        elem %= slice_bits;
    }
    elem /= 8;
    uint64_t pipe = pipe_of(x, y), bank = bank_of(x, y);
    uint64_t bank_pipe = pipe + PIPES * bank;
    uint64_t swz = pipe_swizzle + PIPES * bank_swizzle;
    uint64_t slice_in = thick_macro(tm) ? slice / 4 : slice;
    bank_pipe ^= PIPES * sample_slice * ((BANKS >> 1) + 1) ^ (swz + slice_in * rotation(tm));
    bank_pipe %= PIPES * BANKS;
    pipe = bank_pipe % PIPES;
    bank = bank_pipe / PIPES;
    uint64_t slice_bytes = (uint64_t)pitch * height * thick * bpp * samples / 8;
    uint64_t slice_off = slice_bytes * ((sample_slice + splits * slice) / thick);
    uint64_t mtp = 8 * BANKS, mth = 8 * PIPES;
    if (tm == TM_2D_THIN2 || tm == TM_2B_THIN2) {
        mtp /= 2;
        mth *= 2;
    } else if (tm == TM_2D_THIN4 || tm == TM_2B_THIN4) {
        mtp /= 4;
        mth *= 4;
    }
    uint64_t per_row = pitch / mtp;
    uint64_t macro_bytes = (uint64_t)samples * thick * bpp * mth * mtp / 8;
    uint64_t mx = x / mtp, my = y / mth;
    uint64_t macro_off = macro_bytes * (mx + per_row * my);
    if (bank_swapped(tm)) {
        static const uint32_t order[] = {0, 1, 3, 2, 6, 7, 5, 4, 0, 0};
        uint64_t bsw = bank_swapped_width(tm, bpp, samples, pitch);
        uint64_t idx = mtp * mx / bsw;
        bank ^= order[idx & (BANKS - 1)];
    }
    uint64_t gmask = (1ull << group_bits) - 1;
    uint64_t total = elem + ((macro_off + slice_off) >> (bank_bits + pipe_bits));
    uint64_t hi = (total & ~gmask) << (bank_bits + pipe_bits);
    uint64_t lo = total & gmask;
    return bank << (pipe_bits + group_bits) | pipe << group_bits | lo | hi;
}

void rl_wiiu_surface_swizzles(uint32_t base256b, uint32_t *pipe_swizzle, uint32_t *bank_swizzle)
{
    *pipe_swizzle = (base256b / (GROUP_BYTES >> 8)) & (PIPES - 1);
    *bank_swizzle = (base256b / (GROUP_BYTES >> 8) / PIPES) & (BANKS - 1);
}

/** @brief Bits per element of a Latte data format (the low 6 bits of a GX2SurfaceFormat), and the block size. */
uint32_t rl_wiiu_format_bpp(uint32_t format, uint32_t *block)
{
    *block = 1;
    switch (format & 0x3F) {
    case 0x01: /* 8 */
    case 0x02: /* 4_4 */
    case 0x03: /* 3_3_2 */
        return 8;
    case 0x05: /* 16 */
    case 0x06: /* 16_FLOAT */
    case 0x07: /* 8_8 */
    case 0x08: /* 5_6_5 */
    case 0x09: /* 6_5_5 */
    case 0x0A: /* 1_5_5_5 */
    case 0x0B: /* 4_4_4_4 */
    case 0x0C: /* 5_5_5_1 */
        return 16;
    case 0x0D: /* 32 */
    case 0x0E: /* 32_FLOAT */
    case 0x0F: /* 16_16 */
    case 0x10: /* 16_16_FLOAT */
    case 0x11: /* 8_24 */
    case 0x12: /* 8_24_FLOAT */
    case 0x13: /* 24_8 */
    case 0x14: /* 24_8_FLOAT */
    case 0x15: /* 10_11_11 */
    case 0x16: /* 10_11_11_FLOAT */
    case 0x17: /* 11_11_10 */
    case 0x18: /* 11_11_10_FLOAT */
    case 0x19: /* 2_10_10_10 */
    case 0x1A: /* 8_8_8_8 */
    case 0x1B: /* 10_10_10_2 */
        return 32;
    case 0x1C: /* X24_8_32_FLOAT */
    case 0x1D: /* 32_32 */
    case 0x1E: /* 32_32_FLOAT */
    case 0x1F: /* 16_16_16_16 */
    case 0x20: /* 16_16_16_16_FLOAT */
        return 64;
    case 0x22: /* 32_32_32_32 */
    case 0x23: /* 32_32_32_32_FLOAT */
        return 128;
    case 0x31: /* BC1 */
    case 0x34: /* BC4 */
        *block = 4;
        return 64;
    case 0x32: /* BC2 */
    case 0x33: /* BC3 */
    case 0x35: /* BC5 */
        *block = 4;
        return 128;
    default:
        return 0;
    }
}
