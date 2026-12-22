/**
 * @file gx2.c
 * @brief gx2.rpl as host functions: GX2 and GX2R calls write the Latte
 * registers they would write into a register shadow keyed by Latte byte
 * offset (and, as the command processor's shadowing does, into the current
 * GX2ContextState's shadow memory); draws, clears, copies and swaps become
 * records that the GPU side executes at GX2Flush, GX2DrawDone and
 * GX2SwapScanBuffers. No PM4 stream exists (.work/design/wiiu-gx2-plan.md).
 *
 * Clears and the copy to the scan buffer run on the CPU, writing guest
 * memory in the surfaces' tiled layouts (surface.c), and a flip can dump the
 * TV or DRC scan buffer as a PNG. Draws are recorded with the register state
 * the command processor would hold and run on the host's Vulkan device
 * (gx2_vk.c) into the same guest memory.
 *
 * Settings (environment):
 * - RELIFT_WIIU_TV_SCAN: the TV scan mode GX2GetSystemTVScanMode answers,
 *   480p, 720p or 1080p (default 1080p, what Cemu and decaf-emu answer).
 * - RELIFT_WIIU_DUMP=DIR: write DIR/tv-NNNN.png and DIR/drc-NNNN.png of the
 *   scan buffers each flip shows; RELIFT_WIIU_DUMP_FRAMES=a,b,c only those flips.
 * - RELIFT_WIIU_GX2_LOG=FILE: one line per executed record.
 * - RELIFT_WIIU_GX2_REGS=FILE: one line per register write.
 * - RELIFT_WIIU_VSYNC=free: Disable explicit vsync waits and swap pacing.
 */
#include "gx2.h"
#include <relift/finish.h>
#include "frame_pacing.h"
#include "gx2_gpu.h"

#include <relift/ports.h>
#include <relift/screens.h>
#include <relift/settings.h>

#include "png.h"
#include "present.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- arguments ---- */

static uint32_t arg(const rl_ctx *c, unsigned n) { return (uint32_t)c->r[3 + n]; }
static void ret(rl_ctx *c, uint32_t v) { c->r[3] = v; }
/** @brief The n-th floating-point argument (f1 + n), as the single it was passed as. */
static float argf(const rl_ctx *c, unsigned n)
{
    double d;
    uint64_t b = c->f[1 + n];
    memcpy(&d, &b, 8);
    return (float)d;
}
static uint32_t fbits(float f)
{
    uint32_t v;
    memcpy(&v, &f, 4);
    return v;
}

static uint8_t *g_mem;
static uint32_t ld(uint32_t a) { return rl_wiiu_ld32(g_mem, a); }
static void st(uint32_t a, uint32_t v) { rl_wiiu_st32(g_mem, a, v); }

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static FILE *open_env_file(const char *var)
{
    const char *p = getenv(var);
    return p && *p ? fopen(p, "w") : NULL;
}

static FILE *g_log, *g_reglog;
static int g_logs_open;

static void open_logs(void)
{
    if (g_logs_open)
        return;
    g_logs_open = 1;
    g_log = open_env_file("RELIFT_WIIU_GX2_LOG");
    g_reglog = open_env_file("RELIFT_WIIU_GX2_REGS");
}

/* ---- the register shadow ---- */

static uint32_t g_reg[RL_GX2_NREGS];
/** @brief The GX2ContextState register writes are shadowed into, or 0. */
static uint32_t g_state;

/** @brief A shadowed register section: its first Latte offset, its place in GX2ShadowState, and the word ranges the command processor saves and loads. */
typedef struct section {
    uint32_t base, at;
    const uint16_t (*ranges)[2];
    uint32_t nranges;
} section;

/* Word ranges (first, count) of each section, relative to its first register. */
static const uint16_t g_config_ranges[][2] = {{0x300, 6}, {0x900, 0x48}, {0x980, 0x48}, {0xA00, 0x48}, {0x310, 0xC},
                                              {0x542, 1}, {0x235, 1},    {0x232, 2},    {0x23A, 1},    {0x256, 1},
                                              {0x60C, 1}, {0x5C5, 1},    {0x2C8, 1},    {0x363, 1},    {0x404, 2}};
static const uint16_t g_context_ranges[][2] = {
    {0, 2},      {3, 3},      {0xA, 4},     {0x10, 0x38}, {0x50, 0x34}, {0x8E, 4},    {0x94, 0x40}, {0x100, 9},
    {0x10C, 3},  {0x10F, 0x60}, {0x185, 0xA}, {0x191, 0x27}, {0x1E0, 9},  {0x200, 1},    {0x202, 7},  {0xE0, 0x20},
    {0x210, 0x29}, {0x250, 0x34}, {0x290, 1}, {0x292, 2},    {0x2A1, 1},  {0x2A5, 1},    {0x2A8, 2},  {0x2AC, 3},
    {0x2CA, 1},  {0x2CC, 1},    {0x2CE, 1},   {0x300, 9},    {0x30C, 1},  {0x312, 1},    {0x316, 2},  {0x343, 2},
    {0x349, 3},  {0x34C, 2},    {0x351, 1},   {0x37E, 6},    {0x2B4, 3},  {0x2B8, 3},    {0x2BC, 3},  {0x2C0, 3},
    {0x2C8, 1},  {0x29B, 1},    {0x8C, 1},    {0xD5, 1},     {0x284, 0xC}};
static const uint16_t g_alu_ranges[][2] = {{0, 0x800}};
static const uint16_t g_loop_ranges[][2] = {{0, 0x60}};
static const uint16_t g_resource_ranges[][2] = {{0, 0x70},     {0x380, 0x70}, {0x460, 0x70}, {0x7E0, 0x70}, {0x8B9, 7},
                                                {0x8C0, 0x70}, {0x930, 0x70}, {0xCB0, 0x70}, {0xD89, 7}};
static const uint16_t g_sampler_ranges[][2] = {{0, 0x36}, {0x36, 0x36}, {0x6C, 0x36}};

#define NR(a) (sizeof a / sizeof *a)
/* GX2ShadowState: config at 0x0, context at 0x2C00, alu at 0x3C00, loop at 0x5C00, resource at 0x5E00, sampler at 0x9500. */
static const section g_sections[] = {
    {0x08000u, 0x0000u, g_config_ranges, NR(g_config_ranges)},
    {0x28000u, 0x2C00u, g_context_ranges, NR(g_context_ranges)},
    {0x30000u, 0x3C00u, g_alu_ranges, NR(g_alu_ranges)},
    {LATTE_SQ_LOOP_CONST_0, 0x5C00u, g_loop_ranges, NR(g_loop_ranges)},
    {0x38000u, 0x5E00u, g_resource_ranges, NR(g_resource_ranges)},
    {0x3C000u, 0x9500u, g_sampler_ranges, NR(g_sampler_ranges)},
};

/** @brief Where register off lives in a GX2ContextState, or 0 when the command processor does not shadow it. */
static uint32_t shadow_place(uint32_t off)
{
    for (size_t i = 0; i < NR(g_sections); i++) {
        const section *s = &g_sections[i];
        if (off < s->base)
            continue;
        uint32_t w = (off - s->base) / 4;
        for (uint32_t k = 0; k < s->nranges; k++)
            if (w >= s->ranges[k][0] && w < (uint32_t)s->ranges[k][0] + s->ranges[k][1])
                return s->at + 4 * w;
    }
    return 0;
}

uint32_t rl_wiiu_gx2_reg(uint32_t off) { return off < 4 * RL_GX2_NREGS ? g_reg[off / 4] : 0; }

/** @brief Writes a Latte register: the shadow, the context state's shadow memory, the register log. */
static void reg(uint32_t off, uint32_t v)
{
    if (off >= 4 * RL_GX2_NREGS)
        return;
    g_reg[off / 4] = v;
    uint32_t at = g_state ? shadow_place(off) : 0;
    if (at)
        st(g_state + at, v);
    if (g_reglog)
        fprintf(g_reglog, "0x%05x = 0x%08x\n", off, v);
}

/** @brief GX2SetContextState's load: every shadowed register from the state's memory. */
static void state_load(uint32_t state)
{
    for (size_t i = 0; i < NR(g_sections); i++) {
        const section *s = &g_sections[i];
        for (uint32_t k = 0; k < s->nranges; k++)
            for (uint32_t w = s->ranges[k][0]; w < (uint32_t)s->ranges[k][0] + s->ranges[k][1]; w++)
                g_reg[(s->base / 4) + w] = ld(state + s->at + 4 * w);
    }
}

/* ---- GX2Surface ---- */

enum {
    S_DIM = 0x00,
    S_WIDTH = 0x04,
    S_HEIGHT = 0x08,
    S_DEPTH = 0x0C,
    S_MIPS = 0x10,
    S_FORMAT = 0x14,
    S_AA = 0x18,
    S_USE = 0x1C,
    S_IMAGE_SIZE = 0x20,
    S_IMAGE = 0x24,
    S_MIPMAP_SIZE = 0x28,
    S_MIPMAPS = 0x2C,
    S_TILE = 0x30,
    S_SWIZZLE = 0x34,
    S_ALIGN = 0x38,
    S_PITCH = 0x3C,
    S_MIP_OFFSET = 0x40,
};

#define USE_COLOR 2u
#define USE_DEPTH 4u
#define USE_SCAN 8u
#define TILE_DEFAULT 0u
#define TILE_LINEAR_ALIGNED 1u
#define TILE_1D_THIN1 2u
#define TILE_1D_THICK 3u
#define TILE_2D_THIN1 4u
#define TILE_2D_THICK 7u
#define TILE_LINEAR_SPECIAL 0x10u
#define TILE_DEFAULT_BAD_ALIGN 0x20u
#define DIM_1D 0u
#define DIM_2D 1u
#define DIM_3D 2u
#define DIM_CUBE 3u

/** @brief A surface as the layout code sees it (a host copy of the guest fields that matter). */
typedef struct surf {
    uint32_t dim, width, height, depth, mips, format, aa, use, tile, swizzle, image, mipmaps;
} surf;

static surf surf_read(uint32_t s)
{
    return (surf){ld(s + S_DIM),  ld(s + S_WIDTH), ld(s + S_HEIGHT), ld(s + S_DEPTH),   ld(s + S_MIPS),  ld(s + S_FORMAT),
                  ld(s + S_AA),   ld(s + S_USE),   ld(s + S_TILE),   ld(s + S_SWIZZLE), ld(s + S_IMAGE), ld(s + S_MIPMAPS)};
}

static uint32_t umax(uint32_t a, uint32_t b) { return a > b ? a : b; }

/** @brief Lays out level `level` of a surface the way GX2 asks the address library; 0 or -1. */
static int surf_level(const surf *s, uint32_t level, rl_wiiu_surf_info *o)
{
    uint32_t block, bpp = rl_wiiu_format_bpp(s->format, &block);
    if (!bpp)
        return -1;
    uint32_t w = umax(1, s->width >> level), h = 1, slices = 1;
    switch (s->dim) {
    case DIM_2D:
    case 6: /* 2D MSAA */
        h = umax(1, s->height >> level);
        break;
    case DIM_3D:
        h = umax(1, s->height >> level);
        slices = umax(1, s->depth >> level);
        break;
    case DIM_CUBE:
        h = umax(1, s->height >> level);
        slices = umax(6, s->depth);
        break;
    case 4: /* 1D array */
        slices = s->depth;
        break;
    case 5: /* 2D array */
    case 7: /* 2D MSAA array */
        h = umax(1, s->height >> level);
        slices = s->depth;
        break;
    default:
        break;
    }
    if (s->tile == TILE_LINEAR_SPECIAL) {
        uint32_t ew = (w + block - 1) / block, eh = (h + block - 1) / block;
        memset(o, 0, sizeof *o);
        o->tile_mode = 0;
        o->bpp = bpp;
        o->pitch = umax(1, ew);
        o->height = umax(1, eh);
        o->depth = slices;
        o->base_align = o->pitch_align = o->height_align = o->depth_align = 1;
        o->size = (uint64_t)o->height * o->pitch * (1u << s->aa) * slices * (bpp / 8);
        return 0;
    }
    rl_wiiu_surf_in in = {
        .width = (w + block - 1) / block,
        .height = (h + block - 1) / block,
        .slices = slices,
        .bpp = bpp,
        .samples = 1u << s->aa,
        .tile_mode = s->tile & 0xF,
        .level = level,
        .depth = (s->use & USE_DEPTH) != 0,
        .cube = s->dim == DIM_CUBE,
    };
    if (s->dim == DIM_2D && in.width == 0)
        return -1;
    return rl_wiiu_surface_info(&in, o);
}

static uint32_t num_levels(const surf *s)
{
    uint32_t m = umax(s->width, s->height);
    if (s->dim == DIM_3D)
        m = umax(m, s->depth);
    uint32_t n = 1;
    while (m > 1) {
        m >>= 1;
        n++;
    }
    return n;
}

/** @brief GX2CalcSurfaceSizeAndAlignment on the guest surface at sa. */
static void calc_surface(uint32_t sa)
{
    surf s = surf_read(sa);
    int depth = (s.use & USE_DEPTH) != 0, color = (s.use & USE_COLOR) != 0;
    int changed = 0, bad_align = s.tile == TILE_DEFAULT_BAD_ALIGN;
    if (s.tile == TILE_DEFAULT || s.tile == TILE_DEFAULT_BAD_ALIGN) {
        if (s.dim || s.aa || depth)
            s.tile = (s.dim != DIM_3D || color) ? TILE_2D_THIN1 : TILE_2D_THICK;
        else
            s.tile = TILE_LINEAR_ALIGNED;
        changed = 1;
    }
    s.mips = umax(s.mips, 1);
    if (s.mips > num_levels(&s))
        s.mips = num_levels(&s);
    uint32_t mip_off[13] = {0};
    s.swizzle &= 0xFF00FFFFu;
    if (s.tile >= TILE_2D_THIN1 && s.tile != TILE_LINEAR_SPECIAL)
        s.swizzle |= 0xD0000u;
    uint32_t block;
    rl_wiiu_format_bpp(s.format, &block);
    uint32_t shift = bad_align && block > 1 ? 2 : 0;
    uint32_t last_tile = s.tile, prev = 0, off0 = 0, image_size = 0, align = 0, pitch = 0;
    rl_wiiu_surf_info o;
    for (uint32_t level = 0; level < s.mips; level++) {
        if (surf_level(&s, level, &o) != 0)
            return;
        if (level) {
            uint32_t padb = 0;
            if (last_tile >= TILE_2D_THIN1 && last_tile != TILE_LINEAR_SPECIAL && o.tile_mode < TILE_2D_THIN1) {
                s.swizzle = (level << 16) | (s.swizzle & 0xFF00FFFFu);
                last_tile = o.tile_mode;
                if (level > 1)
                    padb = s.swizzle & 0xFFFF;
            }
            padb += (o.base_align - prev % o.base_align) % o.base_align;
            if (level == 1)
                off0 = padb + prev;
            else
                mip_off[level - 1] = padb + prev + mip_off[level - 2];
        } else {
            if (changed) {
                if (s.tile != o.tile_mode) {
                    s.tile = o.tile_mode;
                    surf_level(&s, level, &o);
                    if (s.tile < TILE_2D_THIN1 || s.tile == TILE_LINEAR_SPECIAL)
                        s.swizzle &= 0xFF00FFFFu;
                    last_tile = s.tile;
                }
                if (s.width < (o.pitch_align << shift) && s.height < (o.height_align << shift)) {
                    s.tile = s.tile == TILE_2D_THICK ? TILE_1D_THICK : TILE_1D_THIN1;
                    surf_level(&s, level, &o);
                    s.swizzle &= 0xFF00FFFFu;
                    last_tile = s.tile;
                }
            }
            image_size = (uint32_t)o.size;
            align = o.base_align;
            pitch = o.pitch;
        }
        prev = (uint32_t)o.size;
    }
    uint32_t mip_size = s.mips <= 1 ? 0 : prev + mip_off[s.mips - 2];
    mip_off[0] = off0;
    st(sa + S_TILE, s.tile);
    st(sa + S_MIPS, s.mips);
    st(sa + S_SWIZZLE, s.swizzle);
    st(sa + S_IMAGE_SIZE, image_size);
    st(sa + S_ALIGN, align);
    st(sa + S_PITCH, pitch);
    st(sa + S_MIPMAP_SIZE, mip_size);
    for (uint32_t i = 0; i < 13; i++)
        st(sa + S_MIP_OFFSET + 4 * i, mip_off[i]);
}

/* ---- colour and depth buffers ---- */

enum { CB_VIEW_MIP = 0x74, CB_FIRST_SLICE = 0x78, CB_NUM_SLICES = 0x7C, CB_AA_BUFFER = 0x80, CB_REGS = 0x88 };
enum { DB_VIEW_MIP = 0x74, DB_FIRST_SLICE = 0x78, DB_NUM_SLICES = 0x7C, DB_HIZ = 0x80, DB_DEPTH_CLEAR = 0x88, DB_STENCIL_CLEAR = 0x8C, DB_REGS = 0x90 };

/* CB_COLOR0_INFO source format per data format: 1 (EXPORT_NORM) where the format takes normalized exports. */
static uint32_t cb_source_format(uint32_t fmt)
{
    switch (fmt & 0x3F) {
    case 0x01: case 0x02: case 0x06: case 0x07: case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C:
    case 0x10: case 0x16: case 0x19: case 0x1A: case 0x1B: case 0x20:
        return 1;
    default:
        return 0;
    }
}

/** @brief GX2InitColorBufferRegs: CB_COLOR0_SIZE, INFO, MASK and VIEW of the buffer, from its view level's layout. */
static void init_color_regs(uint32_t cb)
{
    surf s = surf_read(cb);
    rl_wiiu_surf_info o;
    if (surf_level(&s, ld(cb + CB_VIEW_MIP), &o) != 0)
        return;
    uint32_t type = s.format >> 8;
    uint32_t number = type == 0 ? 0 : type == 1 ? 4 : type == 2 ? 1 : type == 3 ? 5 : type == 4 ? 6 : 7;
    uint32_t fmt = s.format & 0x3F;
    uint32_t swap = (fmt == 0x0C || fmt == 0x1B) ? 1 : 0; /* COLOR_5_5_5_1 and COLOR_10_10_10_2 take STD_REV */
    int bypass = type == 1 || s.format == 0x011 || s.format == 0x811 || s.format == 0x81C;
    uint32_t round = type == 8 ? 1 : 0;
    uint32_t src = type == 1 ? 1 : cb_source_format(s.format);
    uint32_t size = (o.pitch / 8 - 1) | ((o.pitch * o.height / 64 - 1) << 10);
    /* BLEND_CLAMP: set for a UNORM buffer as Cemu's GX2 sets it (08100468 for 1280x720 RGBA8); the other
     * number types follow the same rule until an oracle shows otherwise. */
    uint32_t clamp = type != 8 && !bypass;
    uint32_t info = fmt << 2 | (o.tile_mode & 0xF) << 8 | number << 12 | swap << 16 | (s.aa ? 1u : 0u) << 18 |
                    clamp << 20 | (uint32_t)bypass << 22 | round << 25 | src << 27;
    uint32_t view = 0;
    if (s.tile != TILE_LINEAR_SPECIAL) {
        uint32_t first = ld(cb + CB_FIRST_SLICE), n = ld(cb + CB_NUM_SLICES);
        view = (first & 0x7FF) | ((first + n - 1) & 0x7FF) << 13;
    }
    st(cb + CB_REGS + 0x0, size);
    st(cb + CB_REGS + 0x4, info);
    st(cb + CB_REGS + 0x8, view);
    st(cb + CB_REGS + 0xC, 0);
}

/** @brief GX2InitDepthBufferRegs. */
static void init_depth_regs(uint32_t db)
{
    surf s = surf_read(db);
    rl_wiiu_surf_info o;
    if (surf_level(&s, ld(db + DB_VIEW_MIP), &o) != 0)
        return;
    uint32_t first = ld(db + DB_FIRST_SLICE), n = ld(db + DB_NUM_SLICES);
    uint32_t fmt, neg_bits, is_float = 0;
    switch (s.format) {
    case 0x005: fmt = 1; neg_bits = 240; break;                  /* UNORM_R16: DEPTH_16 */
    case 0x011: fmt = 3; neg_bits = 232; break;                  /* UNORM_R24_X8: DEPTH_8_24 */
    case 0x80E: fmt = 6; neg_bits = 233; is_float = 1; break;    /* FLOAT_R32: DEPTH_32_FLOAT */
    case 0x811: fmt = 4; neg_bits = 236; is_float = 1; break;    /* FLOAT_D24_S8: DEPTH_8_24_FLOAT */
    case 0x81C: fmt = 7; neg_bits = 233; is_float = 1; break;    /* FLOAT_X8_X24: DEPTH_X24_8_32_FLOAT */
    default: fmt = 0; neg_bits = 0; break;
    }
    uint32_t info = fmt | 1u << 3 /* READ_512_BITS */ | (o.tile_mode & 0xF) << 15 | (ld(db + DB_HIZ) ? 1u : 0u) << 25;
    st(db + DB_REGS + 0x00, (o.pitch / 8 - 1) | ((o.pitch * o.height / 64 - 1) << 10));
    st(db + DB_REGS + 0x04, (first & 0x7FF) | ((first + n - 1) & 0x7FF) << 13);
    st(db + DB_REGS + 0x08, info);
    st(db + DB_REGS + 0x0C, 1u | 1u << 1 | 1u << 2);
    st(db + DB_REGS + 0x10, ((s.height / 8 - 1) & 0x3FF));
    st(db + DB_REGS + 0x14, (s.width / 32 & 0xFF) << 8 | (s.height / 32 & 0xFF) << 24);
    st(db + DB_REGS + 0x18, (neg_bits & 0xFF) | is_float << 8);
}

/* ---- records ---- */

enum { R_CLEAR_COLOR, R_CLEAR_DEPTH, R_DRAW, R_COPY_SCAN, R_SWAP };

typedef struct rec {
    int kind;
    /** @brief A copy of the colour or depth buffer (0x9C or 0xAC bytes, big-endian as in guest memory). */
    uint8_t buf[0xAC];
    uint32_t at;
    float f[4];
    uint32_t u[8];
    /** @brief A draw and its state (gx2_gpu.h). */
    rl_wiiu_draw *draw;
} rec;

static rec *g_recs;
static uint32_t g_nrecs, g_caprecs;

static rec *rec_new(int kind)
{
    if (g_nrecs == g_caprecs) {
        g_caprecs = g_caprecs ? 2 * g_caprecs : 64;
        g_recs = realloc(g_recs, g_caprecs * sizeof *g_recs);
        if (!g_recs)
            rl_stop("wiiu", "cannot grow GX2 command buffer");
    }
    rec *r = &g_recs[g_nrecs++];
    memset(r, 0, sizeof *r);
    r->kind = kind;
    return r;
}

/* ---- display ---- */

typedef struct scan {
    uint32_t base, size, mode, format, nbuf;
    uint32_t width, height;
    rl_wiiu_surf_info info;
    uint32_t stride;
    /** @brief The buffer the next copy writes, and the one being shown (-1 before the first flip). */
    uint32_t back;
    int32_t front;
    int enabled;
    uint32_t scale_x, scale_y;
    bool gpu[3];
} scan;

static scan g_tv, g_drc;

static pthread_mutex_t g_show_lock = PTHREAD_MUTEX_INITIALIZER;
static rl_window *g_window;
static uint8_t *g_rgb[RL_SCREENS];
static size_t g_rgb_cap[RL_SCREENS];

void rl_wiiu_gx2_window(rl_window *window)
{
    pthread_mutex_lock(&g_show_lock);
    pthread_mutex_lock(&g_lock);
    g_window = window;
    if (!window) {
        rl_wiiu_gpu_scan_reset();
        for (unsigned i = 0; i < RL_SCREENS; i++) {
            free(g_rgb[i]);
            g_rgb[i] = NULL;
            g_rgb_cap[i] = 0;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (!window)
        rl_screens_reset();
    pthread_mutex_unlock(&g_show_lock);
}
rl_screens_pen rl_wiiu_gx2_touch(rl_window *window, const rl_input_snapshot *snapshot)
{
    pthread_mutex_lock(&g_show_lock);
    rl_screens_pen pen = g_window == window ? rl_screens_touch(window, snapshot) : (rl_screens_pen){0};
    pthread_mutex_unlock(&g_show_lock);
    return pen;
}

static uint32_t g_swaps, g_flips, g_swap_interval = 1;
static uint64_t g_t0, g_last_flip_ns;
static bool g_swap_wait_credit; /* Protected by g_lock; only the next explicit wait can use it. */
static uint32_t g_draws, g_draws_logged;
static uint32_t g_alloc_fn, g_free_fn;

uint32_t rl_wiiu_gx2_flips(void) { return __atomic_load_n(&g_flips, __ATOMIC_ACQUIRE); }

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint64_t ticks_of(uint64_t ns) { return (uint64_t)((unsigned __int128)ns * RL_WIIU_TICK_HZ / 1000000000ull); }

static void tv_size(uint32_t mode, uint32_t *w, uint32_t *h)
{
    switch (mode) {
    case 1: *w = 640; *h = 480; break;
    case 2: *w = 854; *h = 480; break;
    case 3:
    case 4: *w = 1280; *h = 720; break;
    case 5: *w = 1920; *h = 1080; break;
    default: *w = 0; *h = 0; break;
    }
}

static uint32_t nbuffers(uint32_t mode) { return mode >= 1 && mode <= 3 ? mode : 0; }

/** @brief A scan buffer's layout: the colour-buffer surface GX2 makes of it (2D, default tiling). */
static int scan_layout(uint32_t w, uint32_t h, uint32_t format, rl_wiiu_surf_info *o)
{
    uint32_t block, bpp = rl_wiiu_format_bpp(format, &block);
    if (!bpp || block != 1 || !w || !h)
        return -1;
    rl_wiiu_surf_in in = {.width = w, .height = h, .slices = 1, .bpp = bpp, .samples = 1, .tile_mode = TILE_2D_THIN1};
    return rl_wiiu_surface_info(&in, o);
}

/** @brief GX2CalcTVSize and GX2CalcDRCSize: the size of the buffers of a scan surface. */
static uint32_t scan_size(uint32_t w, uint32_t h, uint32_t format, uint32_t buffering)
{
    rl_wiiu_surf_info o;
    if (scan_layout(w, h, format, &o) != 0)
        return 0;
    uint32_t per = (uint32_t)((o.size + o.base_align - 1) / o.base_align * o.base_align);
    return per * nbuffers(buffering);
}

static void scan_set(scan *d, uint32_t base, uint32_t size, uint32_t w, uint32_t h, uint32_t mode, uint32_t format,
                     uint32_t buffering)
{
    int enabled = d->enabled;
    memset(d, 0, sizeof *d);
    d->enabled = enabled;
    d->base = base;
    d->size = size;
    d->mode = mode;
    d->format = format;
    d->nbuf = nbuffers(buffering);
    d->width = w;
    d->height = h;
    d->front = -1;
    if (scan_layout(w, h, format, &d->info) == 0)
        d->stride = (uint32_t)((d->info.size + d->info.base_align - 1) / d->info.base_align * d->info.base_align);
}

/* ---- the GPU side (headless, on the CPU) ---- */

static int dump_wanted(uint32_t flip)
{
    const char *f = getenv("RELIFT_WIIU_DUMP_FRAMES");
    if (!f || !*f)
        return 1;
    for (const char *p = f; *p;) {
        char *e;
        unsigned long v = strtoul(p, &e, 10);
        if (e == p)
            break;
        if (v == flip)
            return 1;
        p = *e ? e + 1 : e;
    }
    return 0;
}

static bool detile_scan(const scan *d, uint8_t *pixels, unsigned channels)
{
    uint64_t offset = (uint64_t)d->front * d->stride;
    uint64_t base = (uint64_t)d->base + offset;
    if (d->info.size + offset > d->size || !rl_wiiu_span(base, d->info.size, RL_VM_R))
        return false;
    for (uint32_t y = 0; y < d->height; ++y)
        for (uint32_t x = 0; x < d->width; ++x) {
            uint64_t at = rl_wiiu_surface_addr(x, y, 0, 0, &d->info, 1, 0, 0, 0);
            memcpy(pixels + ((size_t)y * d->width + x) * channels, g_mem + base + at, channels);
        }
    return true;
}

static void dump_scan(const scan *d, const char *name, uint32_t flip)
{
    const char *dir = getenv("RELIFT_WIIU_DUMP");
    if (!dir || !*dir || d->front < 0 || !d->stride || !dump_wanted(flip))
        return;
    if ((d->format & 0x3F) != 0x1A) {
        fprintf(stderr, "wiiu: gx2: no dump of a %s scan buffer of format 0x%x\n", name, d->format);
        return;
    }
    uint8_t *px = malloc((size_t)d->width * d->height * 4);
    char path[4096];
    int len = snprintf(path, sizeof path, "%s/%s-%04u.png", dir, name, flip);
    if (len < 0 || (size_t)len >= sizeof path)
        fprintf(stderr, "wiiu: gx2: dump path is too long\n");
    else if (!px || !detile_scan(d, px, 4) || !rl_png_write_rgb(path, d->width, d->height, px, (size_t)d->width * 4, false))
        fprintf(stderr, "wiiu: gx2: cannot write %s\n", path);
    free(px);
}

/** @brief One colour as the 8-bit unsigned normalized value the colour buffer stores (round to nearest even). */
static uint8_t unorm8(float v)
{
    if (!(v > 0.0f))
        return 0;
    if (v >= 1.0f)
        return 255;
    return (uint8_t)lrintf(v * 255.0f);
}

/** @brief Executes a colour clear: every pixel of the view writes the clear colour in the buffer's layout. */
static int exec_clear_color(rl_ctx *c, const rec *r)
{
    surf s;
    const uint8_t *b = r->buf;
#define BL(o) rl_wiiu_ld32(b, o)
    s = (surf){BL(S_DIM), BL(S_WIDTH), BL(S_HEIGHT), BL(S_DEPTH), BL(S_MIPS), BL(S_FORMAT), BL(S_AA), BL(S_USE), BL(S_TILE), BL(S_SWIZZLE), BL(S_IMAGE), BL(S_MIPMAPS)};
    uint32_t mip = BL(CB_VIEW_MIP), first = BL(CB_FIRST_SLICE), n = BL(CB_NUM_SLICES);
#undef BL
    uint8_t px[4];
    switch (s.format) {
    case 0x01A: /* UNORM_R8_G8_B8_A8 */
        for (int i = 0; i < 4; i++)
            px[i] = unorm8(r->f[i]);
        break;
    default:
        return rl_guest_fatal(c, "wiiu", "gx2: GX2ClearColor of a colour buffer of format 0x%03x is not implemented", s.format);
    }
    if (mip || s.aa)
        return rl_guest_fatal(c, "wiiu", "gx2: GX2ClearColor of mip %u or an AA buffer is not implemented", mip);
    rl_wiiu_surf_info o;
    if (surf_level(&s, 0, &o) != 0)
        return rl_guest_fatal(c, "wiiu", "gx2: GX2ClearColor of a surface with no layout");
    uint32_t ps, bs;
    rl_wiiu_surface_swizzles(s.image >> 8, &ps, &bs);
    rl_wiiu_gpu_written(s.image, (uint32_t)o.size);
    if (n == 0)
        n = 1;
    for (uint32_t z = first; z < first + n; z++)
        for (uint32_t y = 0; y < s.height; y++)
            for (uint32_t x = 0; x < s.width; x++)
                memcpy(g_mem + s.image + rl_wiiu_surface_addr(x, y, z, 0, &o, 1, 0, 0, 0), px, 4);
    if (g_log)
        fprintf(g_log, "clear color 0x%08x %ux%u fmt 0x%03x tile %u pitch %u rgba %g %g %g %g\n", s.image, s.width,
                s.height, s.format, o.tile_mode, o.pitch, r->f[0], r->f[1], r->f[2], r->f[3]);
    return 0;
}

/** @brief Executes a depth/stencil clear of a FLOAT_R32 depth buffer (the formats WHB uses). */
static int exec_clear_depth(rl_ctx *c, const rec *r)
{
    const uint8_t *b = r->buf;
    surf s = {rl_wiiu_ld32(b, S_DIM),  rl_wiiu_ld32(b, S_WIDTH), rl_wiiu_ld32(b, S_HEIGHT), rl_wiiu_ld32(b, S_DEPTH),
              rl_wiiu_ld32(b, S_MIPS), rl_wiiu_ld32(b, S_FORMAT), rl_wiiu_ld32(b, S_AA), rl_wiiu_ld32(b, S_USE),
              rl_wiiu_ld32(b, S_TILE), rl_wiiu_ld32(b, S_SWIZZLE), rl_wiiu_ld32(b, S_IMAGE), rl_wiiu_ld32(b, S_MIPMAPS)};
    uint32_t mode = r->u[1];
    if (!(mode & 1)) {
        if (g_log)
            fprintf(g_log, "clear depth 0x%08x mode %u (stencil only: no stencil in format 0x%03x)\n", s.image, mode, s.format);
        return 0;
    }
    if (s.format != 0x80E || s.aa)
        return rl_guest_fatal(c, "wiiu", "gx2: GX2ClearDepthStencilEx of depth format 0x%03x is not implemented", s.format);
    rl_wiiu_surf_info o;
    if (surf_level(&s, 0, &o) != 0)
        return rl_guest_fatal(c, "wiiu", "gx2: depth buffer with no layout");
    rl_wiiu_gpu_written(s.image, (uint32_t)o.size);
    uint32_t v = fbits(r->f[0]);
    for (uint32_t y = 0; y < s.height; y++)
        for (uint32_t x = 0; x < s.width; x++)
            memcpy(g_mem + s.image + rl_wiiu_surface_addr(x, y, 0, 0, &o, 1, 1, 0, 0), &v, 4); /* GPU byte order */
    if (g_log)
        fprintf(g_log, "clear depth 0x%08x %ux%u fmt 0x%03x tile %u depth %g stencil %u mode %u\n", s.image, s.width,
                s.height, s.format, o.tile_mode, r->f[0], r->u[0], mode);
    return 0;
}

/** @brief Executes GX2CopyColorBufferToScanBuffer: the colour buffer's pixels into the back scan buffer's layout. */
static int exec_copy_scan(rl_ctx *c, const rec *r)
{
    const uint8_t *b = r->buf;
    surf s = {rl_wiiu_ld32(b, S_DIM),  rl_wiiu_ld32(b, S_WIDTH), rl_wiiu_ld32(b, S_HEIGHT), rl_wiiu_ld32(b, S_DEPTH),
              rl_wiiu_ld32(b, S_MIPS), rl_wiiu_ld32(b, S_FORMAT), rl_wiiu_ld32(b, S_AA), rl_wiiu_ld32(b, S_USE),
              rl_wiiu_ld32(b, S_TILE), rl_wiiu_ld32(b, S_SWIZZLE), rl_wiiu_ld32(b, S_IMAGE), rl_wiiu_ld32(b, S_MIPMAPS)};
    uint32_t target = r->u[0];
    scan *d = (target & 3) ? &g_tv : (target & 0xC) ? &g_drc : NULL;
    if (!d || !d->stride)
        return rl_guest_fatal(c, "wiiu", "gx2: GX2CopyColorBufferToScanBuffer to target %u with no scan buffer set", target);
    if (s.format != d->format || s.aa)
        return rl_guest_fatal(c, "wiiu", "gx2: copy of format 0x%03x (aa %u) to a 0x%03x scan buffer is not implemented",
                              s.format, s.aa, d->format);
    if (s.width != d->width || s.height != d->height)
        return rl_guest_fatal(c, "wiiu", "gx2: scaled copy %ux%u to %ux%u is not implemented", s.width, s.height,
                              d->width, d->height);
    rl_wiiu_surf_info o;
    if (surf_level(&s, 0, &o) != 0)
        return rl_guest_fatal(c, "wiiu", "gx2: colour buffer with no layout");
    uint64_t end = ((uint64_t)d->back + 1) * d->stride;
    if (end > d->size || (uint64_t)d->base + end > (1ull << 32))
        return rl_guest_fatal(c, "wiiu", "gx2: scan buffer does not fit its allocation");
    unsigned slot = (d == &g_tv ? 0 : 3) + d->back;
    d->gpu[d->back] = g_window && g_draws && rl_window_presenter(g_window) &&
                     rl_wiiu_gpu_scan_copy(slot, s.image, o.pitch, o.height, o.tile_mode, s.width, s.height);
    const char *dump = getenv("RELIFT_WIIU_DUMP");
    if (d->gpu[d->back] && (!dump || !*dump))
        return 0;
    uint32_t dst = d->base + d->back * d->stride, bpp = o.bpp / 8;
    for (uint32_t y = 0; y < s.height; y++)
        for (uint32_t x = 0; x < s.width; x++)
            memcpy(g_mem + dst + rl_wiiu_surface_addr(x, y, 0, 0, &d->info, 1, 0, 0, 0),
                   g_mem + s.image + rl_wiiu_surface_addr(x, y, 0, 0, &o, 1, 0, 0, 0), bpp);
    if (g_log)
        fprintf(g_log, "copy 0x%08x -> %s buffer %u at 0x%08x %ux%u\n", s.image, d == &g_tv ? "tv" : "drc", d->back, dst,
                s.width, s.height);
    return 0;
}

static void flip(scan *d)
{
    if (!d->stride || !d->nbuf)
        return;
    d->front = (int32_t)d->back;
    d->back = (d->back + 1) % d->nbuf;
}

/* GX2's pacing grid is guest time; neither host presentation nor the 60 Hz
 * last-vsync status should change when the game selects a different interval.
 * Call with g_lock held to sample the interval and previous flip together. */
static uint64_t gx2_vsync_wait_ns(bool swap)
{
    bool credit = !swap && g_swap_wait_credit;
    if (!swap)
        g_swap_wait_credit = false;
    const char *v = getenv("RELIFT_WIIU_VSYNC");
    if (!g_swap_interval || (v && strcmp(v, "free") == 0))
        return 0;
    return gx2_vsync_wait_at_ns(g_t0, g_last_flip_ns, now_ns(), g_swap_interval, swap, credit);
}

static void gx2_sleep_ns(uint64_t ns)
{
    if (!ns)
        return;
    struct timespec ts = {(time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull)};
    nanosleep(&ts, NULL);
}

static bool scan_visible(const scan *d)
{
    return d->enabled && d->stride && d->front >= 0 && (d->format & 0x3f) == 0x1a &&
           ((uint64_t)(uint32_t)d->front + 1) * d->stride <= d->size &&
           (uint64_t)d->base + d->size <= (1ull << 32);
}

static const uint8_t *scan_rgb(const scan *d, unsigned screen, unsigned slot)
{
    size_t need = (size_t)d->width * d->height * 3;
    if (g_rgb_cap[screen] < need) {
        uint8_t *rgb = realloc(g_rgb[screen], need);
        if (!rgb)
            return NULL;
        g_rgb[screen] = rgb;
        g_rgb_cap[screen] = need;
    }
    if (d->gpu[d->front])
        return rl_wiiu_gpu_scan_rgb(slot, g_rgb[screen], d->width, d->height) ? g_rgb[screen] : NULL;
    return detile_scan(d, g_rgb[screen], 3) ? g_rgb[screen] : NULL;
}

typedef struct shown_scan {
    scan state[RL_SCREENS];
    rl_screens_frame cpu[RL_SCREENS];
} shown_scan;

static bool draw_scan(rl_window *window, const rl_screens_picture *plan, rl_screens_frame frames[RL_SCREENS],
                      void *user)
{
    const shown_scan *shown = user;
    int slots[RL_SCREENS] = {-1, -1};
    struct rl_present *presenter = NULL;
    bool checked_presenter = false, resident = false;

    for (unsigned i = 0; i < RL_SCREENS; i++) {
        const scan *d = &shown->state[i];
        if (!plan->place[i].shown || !scan_visible(d))
            continue;
        const unsigned slot = i * 3 + (unsigned)d->front;
        if (d->gpu[d->front] && !checked_presenter) {
            presenter = rl_window_presenter(window);
            checked_presenter = true;
        }
        if (d->gpu[d->front] && presenter) {
            slots[i] = (int)slot;
            resident = true;
        } else if (d->gpu[d->front]) {
            frames[i] = (rl_screens_frame){scan_rgb(d, i, slot), d->width, d->height};
        } else {
            frames[i] = shown->cpu[i];
        }
    }
    if (resident)
        rl_wiiu_gpu_present(presenter, plan, slots, frames);
    return resident;
}

static void present_scan(shown_scan *shown)
{
    if (!g_window)
        return;
    const scan *a = &shown->state[0], *b = &shown->state[1];
    const bool tv = scan_visible(a), drc = scan_visible(b);
    if (!tv && !drc)
        return;
    const uint32_t sizes[RL_SCREENS][2] = {{a->width, a->height}, {b->width, b->height}};
    const bool desktop = g_window->b && g_window->b->open_secondary;
    const bool separate = tv && drc && g_window->b && (desktop || g_window->b->open_display) &&
                          rl_setting_bool("video.wiiu_separate_windows");
    const rl_screens_config cfg = {
        .layout = tv && drc ? RL_SCREENS_AUTO : tv ? RL_SCREENS_TOP_ONLY : RL_SCREENS_BOTTOM_ONLY,
        .displays = separate ? RL_SCREENS_DISPLAYS_AUTO : RL_SCREENS_DISPLAYS_SINGLE,
        .secondary_title = desktop ? "Wii U GamePad" : NULL,
    };
    rl_screens_declare(sizes, 1);
    rl_screens_present_custom(g_window, &cfg, draw_scan, shown);
}

static void exec_swap(void)
{
    uint64_t wait_ns = gx2_vsync_wait_ns(true);
    gx2_sleep_ns(wait_ns);
    g_swap_wait_credit = wait_ns != 0;
    flip(&g_tv);
    flip(&g_drc);
    uint32_t n = __atomic_add_fetch(&g_flips, 1, __ATOMIC_ACQ_REL);
    g_last_flip_ns = now_ns();
    if (g_log)
        fprintf(g_log, "flip %u interval %u (draws so far %u)\n", n, g_swap_interval, g_draws);
    dump_scan(&g_tv, "tv", n);
    dump_scan(&g_drc, "drc", n);
    rl_ports_script_frame(n);
}

/** @brief Runs every queued record in order; nonzero after a fatal stop. */
static int submit(rl_ctx *c)
{
    int rc = 0;
    for (uint32_t i = 0; i < g_nrecs && !rc; i++) {
        rec *r = &g_recs[i];
        switch (r->kind) {
        case R_CLEAR_COLOR:
            rc = exec_clear_color(c, r);
            break;
        case R_CLEAR_DEPTH:
            rc = exec_clear_depth(c, r);
            break;
        case R_COPY_SCAN:
            rc = exec_copy_scan(c, r);
            break;
        case R_SWAP:
            exec_swap();
            break;
        case R_DRAW: {
            const rl_wiiu_draw *d = r->draw;
            g_draws++;
            if (g_log && g_draws_logged < 4) {
                g_draws_logged++;
                fprintf(g_log, "draw prim %u count %u offset %u instances %u%s fs 0x%08x vs 0x%08x ps 0x%08x cb0 0x%08x\n",
                        d->prim, d->count, d->base_vertex, d->instances, d->indices ? " indexed" : "",
                        d->ctx[(LATTE_SQ_PGM_START_FS - 0x28000) / 4] << 8,
                        d->ctx[(LATTE_SQ_PGM_START_VS - 0x28000) / 4] << 8,
                        d->ctx[(LATTE_SQ_PGM_START_PS - 0x28000) / 4] << 8,
                        d->ctx[(LATTE_CB_COLOR_n_BASE(0) - 0x28000) / 4] << 8);
            }
            char why[512];
            if (rl_wiiu_gpu_draw(d, g_mem, why, sizeof why) != 0)
                rc = rl_guest_fatal(c, "wiiu", "gx2: draw %u: %s", g_draws, why);
            break;
        }
        }
    }
    for (uint32_t i = 0; i < g_nrecs; i++)
        if (g_recs[i].draw) {
            free(g_recs[i].draw->indices);
            free(g_recs[i].draw);
            g_recs[i].draw = NULL;
        }
    g_nrecs = 0;
    if (g_log)
        fflush(g_log);
    return rc;
}

/** @brief Ends a host function after submit: RL_PENDING when the GPU side stopped the program. */
static uint64_t done(rl_ctx *c, int rc) { return rc ? (uint64_t)rc : c->lr; }

/* ---- guest calls (GX2R allocator) ---- */

static uint32_t call_guest(rl_ctx *c, uint32_t fn, const uint32_t *args, unsigned n, int *rc)
{
    uint32_t value = 0;
    *rc = rl_wiiu_call_callback(c, g_mem, fn, args, n, &value);
    return value;
}

/* ---- GX2: setup and display ---- */

static uint64_t gx2_init(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    open_logs();
    pthread_mutex_lock(&g_lock);
    g_t0 = now_ns();
    g_swap_wait_credit = false;
    memset(g_reg, 0, sizeof g_reg);
    g_state = 0;
    pthread_mutex_unlock(&g_lock);
    rl_wiiu_gpu_require();
    if (g_log)
        fprintf(g_log, "init attributes 0x%08x\n", arg(c, 0));
    return c->lr;
}

static uint64_t gx2_shutdown(rl_ctx *c, uint8_t *mem)
{
    pthread_mutex_lock(&g_show_lock);
    pthread_mutex_lock(&g_lock);
    g_mem = mem;
    int rc = submit(c);
    pthread_mutex_unlock(&g_lock);
    pthread_mutex_unlock(&g_show_lock);
    return done(c, rc);
}

static uint64_t gx2_reset_gpu(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return c->lr;
}

/** @brief GX2GetSystemTVScanMode: RELIFT_WIIU_TV_SCAN, else 1080p (GX2_TV_SCAN_MODE_1080P, 7). */
static uint64_t gx2_tv_scan_mode(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const char *m = getenv("RELIFT_WIIU_TV_SCAN");
    uint32_t v = 7;
    if (m && strcmp(m, "720p") == 0)
        v = 4;
    else if (m && strcmp(m, "480p") == 0)
        v = 3;
    ret(c, v);
    return c->lr;
}

static uint64_t gx2_tv_aspect(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, 1); /* GX2_ASPECT_RATIO_16_9 */
    return c->lr;
}

static uint64_t gx2_drc_mode(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, 1); /* GX2_DRC_RENDER_MODE_SINGLE: one GamePad, as Cemu answers */
    return c->lr;
}

static uint64_t gx2_calc_tv_size(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t w, h;
    tv_size(arg(c, 0), &w, &h);
    if (arg(c, 3))
        st(arg(c, 3), scan_size(w, h, arg(c, 1), arg(c, 2)));
    if (arg(c, 4))
        st(arg(c, 4), 0);
    return c->lr;
}

static uint64_t gx2_calc_drc_size(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t sz = arg(c, 0) ? scan_size(854, 480, arg(c, 1), arg(c, 2)) : 0;
    if (arg(c, 3))
        st(arg(c, 3), sz);
    if (arg(c, 4))
        st(arg(c, 4), 0);
    return c->lr;
}

static uint64_t gx2_set_tv_buffer(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t w, h;
    tv_size(arg(c, 2), &w, &h);
    pthread_mutex_lock(&g_lock);
    scan_set(&g_tv, arg(c, 0), arg(c, 1), w, h, arg(c, 2), arg(c, 3), arg(c, 4));
    pthread_mutex_unlock(&g_lock);
    if (g_log)
        fprintf(g_log, "tv buffer 0x%08x size %u %ux%u fmt 0x%03x buffers %u stride %u\n", arg(c, 0), arg(c, 1), w, h,
                arg(c, 3), nbuffers(arg(c, 4)), g_tv.stride);
    return c->lr;
}

static uint64_t gx2_set_drc_buffer(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    pthread_mutex_lock(&g_lock);
    scan_set(&g_drc, arg(c, 0), arg(c, 1), 854, 480, arg(c, 2), arg(c, 3), arg(c, 4));
    pthread_mutex_unlock(&g_lock);
    if (g_log)
        fprintf(g_log, "drc buffer 0x%08x size %u 854x480 fmt 0x%03x buffers %u stride %u\n", arg(c, 0), arg(c, 1),
                arg(c, 3), nbuffers(arg(c, 4)), g_drc.stride);
    return c->lr;
}

static uint64_t gx2_set_tv_enable(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&g_lock);
    g_tv.enabled = arg(c, 0) != 0;
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_set_drc_enable(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&g_lock);
    g_drc.enabled = arg(c, 0) != 0;
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_set_tv_scale(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    g_tv.scale_x = arg(c, 0);
    g_tv.scale_y = arg(c, 1);
    return c->lr;
}

static uint64_t gx2_set_drc_scale(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    g_drc.scale_x = arg(c, 0);
    g_drc.scale_y = arg(c, 1);
    return c->lr;
}

static uint64_t gx2_set_swap_interval(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&g_lock);
    if (g_swap_interval != arg(c, 0))
        g_swap_wait_credit = false;
    g_swap_interval = arg(c, 0);
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_copy_to_scan(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    pthread_mutex_lock(&g_lock);
    rec *r = rec_new(R_COPY_SCAN);
    memcpy(r->buf, mem + arg(c, 0), 0x9C);
    r->at = arg(c, 0);
    r->u[0] = arg(c, 1);
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_swap(rl_ctx *c, uint8_t *mem)
{
    pthread_mutex_lock(&g_show_lock);
    pthread_mutex_lock(&g_lock);
    g_mem = mem;
    g_swaps++;
    rec_new(R_SWAP);
    int rc = submit(c);
    shown_scan shown = {.state = {g_tv, g_drc}};
    if (!rc && g_window) {
        for (unsigned i = 0; i < RL_SCREENS && !rc; i++) {
            const scan *d = &shown.state[i];
            if (!d->enabled || !d->stride || d->front < 0)
                continue;
            if (!scan_visible(d)) {
                rc = rl_guest_fatal(c, "wiiu", "gx2: invalid scanout format or allocation");
            } else if (!d->gpu[d->front]) {
                const uint8_t *rgb = scan_rgb(d, i, i * 3 + (unsigned)d->front);
                if (!rgb)
                    rc = rl_guest_fatal(c, "wiiu", "gx2: cannot snapshot mapped scanout pixels");
                shown.cpu[i] = (rl_screens_frame){rgb, d->width, d->height};
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (!rc && g_window)
        present_scan(&shown);
    pthread_mutex_unlock(&g_show_lock);
    if (!rc)
        rc = rl_wiiu_ax_pump(c, mem);
    return done(c, rc);
}

static uint64_t gx2_flush(rl_ctx *c, uint8_t *mem)
{
    pthread_mutex_lock(&g_show_lock);
    pthread_mutex_lock(&g_lock);
    g_mem = mem;
    int rc = submit(c);
    pthread_mutex_unlock(&g_lock);
    pthread_mutex_unlock(&g_show_lock);
    return done(c, rc);
}

static uint64_t gx2_draw_done(rl_ctx *c, uint8_t *mem)
{
    pthread_mutex_lock(&g_show_lock);
    pthread_mutex_lock(&g_lock);
    g_mem = mem;
    int rc = submit(c);
    pthread_mutex_unlock(&g_lock);
    pthread_mutex_unlock(&g_show_lock);
    ret(c, 1);
    return done(c, rc);
}

/** @brief GX2GetSwapStatus(&swaps, &flips, &lastFlip, &lastVsync); flips happen at submit, so they keep up. */
static uint64_t gx2_swap_status(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&g_lock);
    uint64_t vs = gx2_last_vsync_ns(g_t0, now_ns());
    if (arg(c, 0))
        st(arg(c, 0), g_swaps);
    if (arg(c, 1))
        st(arg(c, 1), g_flips);
    if (arg(c, 2)) {
        uint64_t t = ticks_of(g_last_flip_ns);
        st(arg(c, 2), (uint32_t)(t >> 32));
        st(arg(c, 2) + 4, (uint32_t)t);
    }
    if (arg(c, 3)) {
        uint64_t t = ticks_of(vs);
        st(arg(c, 3), (uint32_t)(t >> 32));
        st(arg(c, 3) + 4, (uint32_t)t);
    }
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

/** @brief GX2WaitForVsync: wait for the next boundary unless the swap already paced this frame. */
static uint64_t gx2_wait_vsync(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&g_lock);
    uint64_t wait_ns = gx2_vsync_wait_ns(false);
    pthread_mutex_unlock(&g_lock);
    gx2_sleep_ns(wait_ns);
    return c->lr;
}

static uint64_t gx2_invalidate(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    /* The CPU may have changed bytes mirrored by one of the GPU render targets. */
    if (arg(c, 0) & (1u << 6)) {
        pthread_mutex_lock(&g_lock);
        rl_wiiu_gpu_written(arg(c, 1), arg(c, 2));
        pthread_mutex_unlock(&g_lock);
    }
    return c->lr;
}

/* ---- GX2: state ---- */

/**
 * @brief The registers GX2SetupContextStateEx sets in a new context: its register initialisation and
 * GX2SetDefaultState (values as decaf-emu's GX2 writes them, gx2_contextstate.cpp; fields by the R6xx/R7xx register
 * guide). Only registers the draws read or check are written; the rest stay zero.
 */
static void default_state(void)
{
    const uint32_t xy8192 = 8192u | 8192u << 16;
    reg(LATTE_PA_SC_SCREEN_SCISSOR_TL, 0);
    reg(LATTE_PA_SC_SCREEN_SCISSOR_TL + 4, xy8192);
    reg(LATTE_PA_SU_VTX_CNTL, LATTE_PA_SU_VTX_CNTL__PIX_CENTER(1) | LATTE_PA_SU_VTX_CNTL__ROUND_MODE(0) |
                                  LATTE_PA_SU_VTX_CNTL__QUANT_MODE(5));
    reg(LATTE_PA_CL_VTE_CNTL, 0x3Fu | LATTE_PA_CL_VTE_CNTL__VTX_W0_FMT(1));
    reg(LATTE_PA_CL_NANINF_CNTL, 0);
    reg(LATTE_PA_SC_WINDOW_OFFSET, 0);
    reg(LATTE_PA_SC_WINDOW_SCISSOR_TL, LATTE_PA_SC_WINDOW_SCISSOR_TL__WINDOW_OFFSET_DISABLE(1));
    reg(LATTE_PA_SC_WINDOW_SCISSOR_TL + 4, xy8192);
    reg(LATTE_PA_SC_VPORT_SCISSOR_n_TL(0), LATTE_PA_SC_WINDOW_SCISSOR_TL__WINDOW_OFFSET_DISABLE(1));
    reg(LATTE_PA_SC_VPORT_SCISSOR_n_TL(0) + 4, xy8192);
    reg(LATTE_PA_SC_CLIPRECT_RULE, LATTE_PA_SC_CLIPRECT_RULE__CLIP_RULE(0xFFFF));
    /* GX2SetDepthStencilControl(TRUE, TRUE, LESS, FALSE, FALSE, ALWAYS, REPLACE x3, ALWAYS, REPLACE x3). */
    reg(LATTE_DB_DEPTH_CONTROL,
        LATTE_DB_DEPTH_CONTROL__Z_ENABLE(1) | LATTE_DB_DEPTH_CONTROL__Z_WRITE_ENABLE(1) |
            LATTE_DB_DEPTH_CONTROL__ZFUNC(1) | LATTE_DB_DEPTH_CONTROL__STENCILFUNC(7) |
            LATTE_DB_DEPTH_CONTROL__STENCILFAIL(2) | LATTE_DB_DEPTH_CONTROL__STENCILZPASS(2) |
            LATTE_DB_DEPTH_CONTROL__STENCILZFAIL(2) | LATTE_DB_DEPTH_CONTROL__STENCILFUNC_BF(7) |
            LATTE_DB_DEPTH_CONTROL__STENCILFAIL_BF(2) | LATTE_DB_DEPTH_CONTROL__STENCILZPASS_BF(2) |
            LATTE_DB_DEPTH_CONTROL__STENCILZFAIL_BF(2));
    /* GX2SetPolygonControl(CCW, no culling, triangles front and back, no offsets). */
    reg(LATTE_PA_SU_SC_MODE_CNTL, LATTE_PA_SU_SC_MODE_CNTL__POLYMODE_FRONT_PTYPE(2) |
                                      LATTE_PA_SU_SC_MODE_CNTL__POLYMODE_BACK_PTYPE(2));
    /* GX2SetStencilMask(0xff, 0xff, 1, 0xff, 0xff, 1). */
    reg(LATTE_DB_STENCILREFMASK, LATTE_DB_STENCILREFMASK__STENCILREF(1) | LATTE_DB_STENCILREFMASK__STENCILMASK(0xFF) |
                                     LATTE_DB_STENCILREFMASK__STENCILWRITEMASK(0xFF));
    reg(LATTE_DB_STENCILREFMASK_BF, LATTE_DB_STENCILREFMASK_BF__STENCILREF_BF(1) |
                                        LATTE_DB_STENCILREFMASK_BF__STENCILMASK_BF(0xFF) |
                                        LATTE_DB_STENCILREFMASK_BF__STENCILWRITEMASK_BF(0xFF));
    /* GX2SetAlphaTest(FALSE, LESS, 0). */
    reg(LATTE_SX_ALPHA_TEST_CONTROL, LATTE_SX_ALPHA_TEST_CONTROL__ALPHA_FUNC(1));
    reg(LATTE_SX_ALPHA_REF, 0);
    /* GX2SetTargetChannelMasks(RGBA x8), GX2SetColorControl(COPY, 0, FALSE, TRUE). */
    reg(LATTE_CB_TARGET_MASK, 0xFFFFFFFFu);
    reg(LATTE_CB_COLOR_CONTROL, LATTE_CB_COLOR_CONTROL__ROP3(0xCC));
    /* GX2SetBlendControl(target, SRC_ALPHA, INV_SRC_ALPHA, ADD, TRUE, SRC_ALPHA, INV_SRC_ALPHA, ADD) for each. */
    for (uint32_t i = 0; i < 8; i++)
        reg(LATTE_CB_BLEND_n_CONTROL(i),
            LATTE_CB_BLEND_CONTROL__COLOR_SRCBLEND(4) | LATTE_CB_BLEND_CONTROL__COLOR_DESTBLEND(5) |
                LATTE_CB_BLEND_CONTROL__ALPHA_SRCBLEND(4) | LATTE_CB_BLEND_CONTROL__ALPHA_DESTBLEND(5) |
                LATTE_CB_BLEND_CONTROL__SEPARATE_ALPHA_BLEND(1));
    reg(LATTE_CB_BLEND_RED, 0);
    reg(LATTE_CB_BLEND_GREEN, 0);
    reg(LATTE_CB_BLEND_BLUE, 0);
    reg(LATTE_CB_BLEND_ALPHA, 0);
    /* GX2SetRasterizerClipControl(TRUE, TRUE). */
    reg(LATTE_PA_CL_CLIP_CNTL, 0);
}

static uint64_t gx2_setup_context_state(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t s = arg(c, 0);
    pthread_mutex_lock(&g_lock);
    memset(mem + s, 0, 0xA100);
    g_state = s;
    default_state();
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_set_context_state(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t s = arg(c, 0);
    pthread_mutex_lock(&g_lock);
    g_state = s;
    if (s)
        state_load(s);
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_calc_surface(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    calc_surface(arg(c, 0));
    return c->lr;
}

static uint64_t gx2_init_color_regs(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    init_color_regs(arg(c, 0));
    return c->lr;
}

static uint64_t gx2_init_depth_regs(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    init_depth_regs(arg(c, 0));
    return c->lr;
}

/** @brief The base address register value of a colour or depth buffer's view (256-byte units, with the bank swizzle). */
static uint32_t view_base(uint32_t b, uint32_t view_mip)
{
    uint32_t addr = ld(b + S_IMAGE), tile = ld(b + S_TILE), swz = ld(b + S_SWIZZLE), mip = ld(b + view_mip);
    if (mip) {
        addr = ld(b + S_MIPMAPS);
        if (mip > 1)
            addr += ld(b + S_MIP_OFFSET + 4 * (mip - 1));
    }
    if (tile >= TILE_2D_THIN1 && tile != TILE_LINEAR_SPECIAL && mip < ((swz >> 16) & 0xFF))
        addr ^= swz & 0xFFFF;
    return addr >> 8;
}

static uint64_t gx2_set_color_buffer(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t cb = arg(c, 0), t = arg(c, 1) & 7;
    pthread_mutex_lock(&g_lock);
    uint32_t frag = 0, tile = 0;
    if (ld(cb + S_AA)) {
        frag = ld(cb + CB_AA_BUFFER);
        tile = frag + ld(cb + CB_REGS + 0x10);
    }
    reg(LATTE_CB_COLOR_n_BASE(0) + 4 * t, view_base(cb, CB_VIEW_MIP));
    reg(LATTE_CB_COLOR_n_SIZE(0) + 4 * t, ld(cb + CB_REGS + 0x0));
    reg(LATTE_CB_COLOR_n_INFO(0) + 4 * t, ld(cb + CB_REGS + 0x4));
    reg(LATTE_CB_COLOR_n_TILE(0) + 4 * t, tile >> 8);
    reg(LATTE_CB_COLOR_n_FRAG(0) + 4 * t, frag >> 8);
    reg(LATTE_CB_COLOR_n_VIEW(0) + 4 * t, ld(cb + CB_REGS + 0x8));
    reg(LATTE_CB_COLOR_n_MASK(0) + 4 * t, ld(cb + CB_REGS + 0xC));
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_set_depth_buffer(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t db = arg(c, 0);
    pthread_mutex_lock(&g_lock);
    reg(LATTE_DB_DEPTH_SIZE, ld(db + DB_REGS + 0x00));
    reg(LATTE_DB_DEPTH_VIEW, ld(db + DB_REGS + 0x04));
    reg(LATTE_DB_DEPTH_BASE, view_base(db, DB_VIEW_MIP));
    reg(LATTE_DB_DEPTH_INFO, ld(db + DB_REGS + 0x08));
    reg(LATTE_DB_HTILE_DATA_BASE, ld(db + DB_HIZ) >> 8);
    reg(LATTE_DB_HTILE_SURFACE, ld(db + DB_REGS + 0x0C));
    reg(LATTE_DB_PREFETCH_LIMIT, ld(db + DB_REGS + 0x10));
    reg(LATTE_DB_PRELOAD_CONTROL, ld(db + DB_REGS + 0x14));
    reg(LATTE_PA_SU_POLY_OFFSET_DB_FMT_CNTL, ld(db + DB_REGS + 0x18));
    reg(LATTE_DB_STENCIL_CLEAR, ld(db + DB_STENCIL_CLEAR));
    reg(LATTE_DB_DEPTH_CLEAR, ld(db + DB_DEPTH_CLEAR));
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_set_viewport(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    float x = argf(c, 0), y = argf(c, 1), w = argf(c, 2), h = argf(c, 3), n = argf(c, 4), f = argf(c, 5);
    pthread_mutex_lock(&g_lock);
    reg(LATTE_PA_CL_VPORT_XSCALE_n(0), fbits(w * 0.5f));
    reg(LATTE_PA_CL_VPORT_XOFFSET_n(0), fbits(x + w * 0.5f));
    reg(LATTE_PA_CL_VPORT_YSCALE_n(0), fbits(h * -0.5f));
    reg(LATTE_PA_CL_VPORT_YOFFSET_n(0), fbits(y + h * 0.5f));
    reg(LATTE_PA_CL_VPORT_ZSCALE_n(0), fbits((f - n) * 0.5f));
    reg(LATTE_PA_CL_VPORT_ZOFFSET_n(0), fbits((f + n) * 0.5f));
    reg(LATTE_PA_SC_VPORT_ZMIN_n(0), fbits(n < f ? n : f));
    reg(LATTE_PA_SC_VPORT_ZMAX_n(0), fbits(n < f ? f : n));
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_set_scissor(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t x = arg(c, 0), y = arg(c, 1), w = arg(c, 2), h = arg(c, 3);
    pthread_mutex_lock(&g_lock);
    reg(LATTE_PA_SC_GENERIC_SCISSOR_TL, (x & 0x3FFF) | (y & 0x3FFF) << 16);
    reg(LATTE_PA_SC_GENERIC_SCISSOR_BR, ((x + w) & 0x3FFF) | ((y + h) & 0x3FFF) << 16);
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_set_depth_only_control(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    pthread_mutex_lock(&g_lock);
    uint32_t v = rl_wiiu_gx2_reg(LATTE_DB_DEPTH_CONTROL) & ~0x76u;
    v |= (arg(c, 0) ? 1u : 0u) << 1 | (arg(c, 1) ? 1u : 0u) << 2 | (arg(c, 2) & 7) << 4;
    reg(LATTE_DB_DEPTH_CONTROL, v);
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

/** @brief GX2SetCullOnlyControl(frontFace, cullFront, cullBack): GX2SetPolygonControl with polygon mode and offsets
 * off and both polygon types 0 (decaf-emu gx2_registers.cpp:724-737, as fact); PA_SU_SC_MODE_CNTL FACE is 1 for
 * GX2_FRONT_FACE_CW. */
static uint64_t gx2_set_cull_only_control(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    pthread_mutex_lock(&g_lock);
    uint32_t v = rl_wiiu_gx2_reg(LATTE_PA_SU_SC_MODE_CNTL) &
                 ~(LATTE_PA_SU_SC_MODE_CNTL__CULL_FRONT_MASK | LATTE_PA_SU_SC_MODE_CNTL__CULL_BACK_MASK |
                   LATTE_PA_SU_SC_MODE_CNTL__FACE_MASK | LATTE_PA_SU_SC_MODE_CNTL__POLY_MODE_MASK |
                   LATTE_PA_SU_SC_MODE_CNTL__POLYMODE_FRONT_PTYPE_MASK |
                   LATTE_PA_SU_SC_MODE_CNTL__POLYMODE_BACK_PTYPE_MASK |
                   LATTE_PA_SU_SC_MODE_CNTL__POLY_OFFSET_FRONT_ENABLE_MASK |
                   LATTE_PA_SU_SC_MODE_CNTL__POLY_OFFSET_BACK_ENABLE_MASK |
                   LATTE_PA_SU_SC_MODE_CNTL__POLY_OFFSET_PARA_ENABLE_MASK);
    v |= LATTE_PA_SU_SC_MODE_CNTL__FACE(arg(c, 0) & 1) | LATTE_PA_SU_SC_MODE_CNTL__CULL_FRONT(arg(c, 1) ? 1 : 0) |
         LATTE_PA_SU_SC_MODE_CNTL__CULL_BACK(arg(c, 2) ? 1 : 0);
    reg(LATTE_PA_SU_SC_MODE_CNTL, v);
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

/** @brief GX2SetColorControl(rop3, targetBlendEnable, multiWriteEnable, colorWriteEnable): CB_COLOR_CONTROL's ROP3,
 * TARGET_BLEND_ENABLE, MULTIWRITE_ENABLE and SPECIAL_OP (NORMAL, or DISABLE without colorWriteEnable), the other
 * fields zero (decaf-emu gx2_registers.cpp:365-385, as fact). */
static uint64_t gx2_set_color_control(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    pthread_mutex_lock(&g_lock);
    reg(LATTE_CB_COLOR_CONTROL,
        LATTE_CB_COLOR_CONTROL__ROP3(arg(c, 0) & 0xFF) | LATTE_CB_COLOR_CONTROL__TARGET_BLEND_ENABLE(arg(c, 1) & 0xFF) |
            LATTE_CB_COLOR_CONTROL__MULTIWRITE_ENABLE(arg(c, 2) ? 1 : 0) |
            LATTE_CB_COLOR_CONTROL__SPECIAL_OP(arg(c, 3) ? 0 : 1));
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

/** @brief GX2SetBlendControl(target, colorSrc, colorDst, colorCombine, useAlpha, alphaSrc, alphaDst, alphaCombine):
 * CB_BLEND<target>_CONTROL (decaf-emu gx2_registers.cpp:294-317, as fact). */
static uint64_t gx2_set_blend_control(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t t = arg(c, 0);
    pthread_mutex_lock(&g_lock);
    if (t < LATTE_CB_BLEND_n_CONTROL_COUNT)
        reg(LATTE_CB_BLEND_n_CONTROL(t),
            LATTE_CB_BLEND_CONTROL__COLOR_SRCBLEND(arg(c, 1)) | LATTE_CB_BLEND_CONTROL__COLOR_COMB_FCN(arg(c, 3)) |
                LATTE_CB_BLEND_CONTROL__COLOR_DESTBLEND(arg(c, 2)) |
                LATTE_CB_BLEND_CONTROL__SEPARATE_ALPHA_BLEND(arg(c, 4) ? 1 : 0) |
                LATTE_CB_BLEND_CONTROL__ALPHA_SRCBLEND(arg(c, 5)) | LATTE_CB_BLEND_CONTROL__ALPHA_DESTBLEND(arg(c, 6)) |
                LATTE_CB_BLEND_CONTROL__ALPHA_COMB_FCN(arg(c, 7)));
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

/** @brief GX2SetBlendConstantColor(red, green, blue, alpha): CB_BLEND_RED..ALPHA. */
static uint64_t gx2_set_blend_constant_color(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    pthread_mutex_lock(&g_lock);
    reg(LATTE_CB_BLEND_RED, fbits(argf(c, 0)));
    reg(LATTE_CB_BLEND_GREEN, fbits(argf(c, 1)));
    reg(LATTE_CB_BLEND_BLUE, fbits(argf(c, 2)));
    reg(LATTE_CB_BLEND_ALPHA, fbits(argf(c, 3)));
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

/* ---- GX2: shaders and vertex data ---- */

static uint64_t gx2_calc_fetch_size(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t attribs = arg(c, 0), type = arg(c, 1);
    if (type != 0)
        return (uint64_t)rl_guest_fatal(c, "wiiu", "gx2: GX2CalcFetchShaderSizeEx of tessellation type %u is not implemented", type);
    /* One 16-byte vertex fetch per attribute, one 8-byte control-flow word per 16 fetches plus the end. */
    uint32_t cf = (attribs + 15) / 16 + 1;
    ret(c, 16 * attribs + ((8 * cf + 15) & ~15u));
    return c->lr;
}

/** @brief An R700 SQ DATA_FORMAT and its size in bytes for a GX2 attribute format's type (low 5 bits); 0 for none. */
static uint32_t attrib_data_format(uint32_t type, uint32_t *bytes)
{
    static const uint8_t df[20] = {1, 2, 5, 6, 7, 13, 14, 15, 16, 22, 26, 27, 29, 30, 31, 32, 47, 48, 34, 35};
    static const uint8_t sz[20] = {1, 1, 2, 2, 2, 4, 4, 4, 4, 4, 4, 4, 8, 8, 8, 8, 12, 12, 16, 16};
    if (type >= 20)
        return 0;
    *bytes = sz[type];
    return df[type];
}

/** @brief The ENDIAN_SWAP GX2's default (GX2_ENDIAN_SWAP_DEFAULT) gives a format: by its element size. */
static uint32_t attrib_default_swap(uint32_t type)
{
    switch (type) {
    case 0x00: case 0x01: case 0x04: case 0x0A: return 0; /* 8-bit elements: none */
    case 0x02: case 0x03: case 0x07: case 0x08: case 0x0E: case 0x0F: return 1; /* 16-bit: 8IN16 */
    default: return 2; /* 32-bit: 8IN32 */
    }
}

/** @brief Stores a GPU word (little-endian in memory, as the GPU reads program words). */
static void st_gpu(uint8_t *mem, uint32_t a, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        mem[a + i] = (uint8_t)(v >> (8 * i));
}

static uint64_t gx2_init_fetch_shader(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t fs = arg(c, 0), buf = arg(c, 1), n = arg(c, 2), attribs = arg(c, 3), type = arg(c, 4);
    if (type != 0 || arg(c, 5) != 0)
        return (uint64_t)rl_guest_fatal(c, "wiiu", "gx2: GX2InitFetchShaderEx with tessellation is not implemented");
    if (n > 32)
        return (uint64_t)rl_guest_fatal(c, "wiiu", "gx2: fetch shader of %u attributes", n);
    /*
     * The program GX2 builds (R700 ISA §10: CF_WORD0/1, VTX_WORD0..2): one VTX_TC clause per 16 attributes, then a
     * RETURN, then the vertex fetches from the next 16-byte boundary, one SEMANTIC fetch per attribute stream
     * (semantic = its location) from attribute buffer `buffer` (fetch resource 160 + buffer of the vertex stage),
     * indexed by R0.x for vertex data or by R0.w (the instance) for instance data with divisor 1.
     */
    uint32_t cf = (n + 15) / 16 + 1, size = 16 * n + ((8 * cf + 15) & ~15u);
    uint32_t fetch_at = (8 * cf + 15) & ~15u;
    memset(mem + buf, 0, size);
    uint32_t divisors[2] = {0, 0}, ndiv = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t a = attribs + 0x20 * i;
        uint32_t loc = ld(a + 0x00), buffer = ld(a + 0x04), offset = ld(a + 0x08), format = ld(a + 0x0C);
        uint32_t itype = ld(a + 0x10), divisor = ld(a + 0x14), mask = ld(a + 0x18), swap = ld(a + 0x1C);
        uint32_t bytes, df = attrib_data_format(format & 0x1F, &bytes);
        if (!df || buffer >= 16)
            return (uint64_t)rl_guest_fatal(c, "wiiu", "gx2: fetch shader attribute of format 0x%x, buffer %u", format,
                                            buffer);
        uint32_t fetch_type = 0, sel_x = 0; /* VERTEX_DATA from R0.x */
        if (itype) {
            if (divisor != 1)
                return (uint64_t)rl_guest_fatal(c, "wiiu", "gx2: instance attribute with divisor %u", divisor);
            fetch_type = 1; /* INSTANCE_DATA */
            sel_x = 3;      /* R0.w, the instance */
        }
        uint32_t num = (format & 0x800) ? 2 : (format & 0x100) ? 1 : 0; /* SCALED, INT, NORM */
        uint32_t comp = (format & 0x200) ? 1 : 0;                       /* SIGNED */
        uint32_t endian = (swap & 3) == 3 ? attrib_default_swap(format & 0x1F) : (swap & 3);
        uint32_t w0 = 1u /* SEMANTIC */ | fetch_type << 5 | (160u + buffer) << 8 | sel_x << 24 | (bytes - 1) << 26;
        uint32_t w1 = (loc & 0xFF) | (mask >> 24 & 7) << 9 | (mask >> 16 & 7) << 12 | (mask >> 8 & 7) << 15 |
                      (mask & 7) << 18 | df << 22 | num << 28 | comp << 30;
        uint32_t w2 = (offset & 0xFFFF) | endian << 16 | 1u << 19 /* MEGA_FETCH */;
        st_gpu(mem, buf + fetch_at + 16 * i + 0, w0);
        st_gpu(mem, buf + fetch_at + 16 * i + 4, w1);
        st_gpu(mem, buf + fetch_at + 16 * i + 8, w2);
    }
    for (uint32_t k = 0; k + 1 < cf; k++) {
        uint32_t m = n - 16 * k < 16 ? n - 16 * k : 16;
        st_gpu(mem, buf + 8 * k, (fetch_at + 16 * 16 * k) / 8);
        st_gpu(mem, buf + 8 * k + 4, ((m - 1) & 7) << 10 | ((m - 1) >> 3 & 1) << 19 | 3u << 23 /* VTX_TC */);
    }
    st_gpu(mem, buf + 8 * (cf - 1) + 4, 20u << 23 /* RETURN */ | 1u << 31 /* BARRIER */);
    st(fs + 0x00, 0);              /* type: no tessellation */
    st(fs + 0x04, 0);              /* sq_pgm_resources_fs: no GPRs */
    st(fs + 0x08, size);
    st(fs + 0x0C, buf);
    st(fs + 0x10, n);
    st(fs + 0x14, ndiv);
    st(fs + 0x18, divisors[0]);
    st(fs + 0x1C, divisors[1]);
    return c->lr;
}

static uint64_t gx2_set_fetch_shader(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t fs = arg(c, 0);
    pthread_mutex_lock(&g_lock);
    reg(LATTE_SQ_PGM_START_FS, ld(fs + 0x0C) >> 8);
    reg(LR_SQ_PGM_SIZE_FS, ld(fs + 0x08) >> 3);
    reg(LATTE_SQ_PGM_RESOURCES_FS, ld(fs + 0x04));
    reg(LATTE_VGT_INSTANCE_STEP_RATE_0, ld(fs + 0x18));
    reg(LATTE_VGT_INSTANCE_STEP_RATE_1, ld(fs + 0x1C));
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_set_vertex_shader(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t vs = arg(c, 0);
    pthread_mutex_lock(&g_lock);
    uint32_t prog = ld(vs + 0xD4);
    reg(LATTE_SQ_PGM_START_VS, prog >> 8);
    reg(LR_SQ_PGM_SIZE_VS, ld(vs + 0xD0) >> 3);
    reg(LATTE_SQ_PGM_RESOURCES_VS, ld(vs + 0x00));
    reg(LATTE_VGT_PRIMITIVEID_EN, ld(vs + 0x04));
    reg(LATTE_SPI_VS_OUT_CONFIG, ld(vs + 0x08));
    uint32_t nid = ld(vs + 0x0C);
    for (uint32_t i = 0; i < 10; i++)
        reg(LATTE_SPI_VS_OUT_ID_n(0) + 4 * i, i < nid ? ld(vs + 0x10 + 4 * i) : 0xFFFFFFFFu);
    reg(LATTE_PA_CL_VS_OUT_CNTL, ld(vs + 0x38));
    reg(LATTE_SQ_VTX_SEMANTIC_CLEAR, ld(vs + 0x3C));
    uint32_t nsem = ld(vs + 0x40);
    for (uint32_t i = 0; i < 32; i++)
        reg(LATTE_SQ_VTX_SEMANTIC_n(0) + 4 * i, i < nsem ? ld(vs + 0x44 + 4 * i) : 0xFFu);
    reg(LATTE_VGT_STRMOUT_BUFFER_EN, ld(vs + 0xC4));
    reg(LATTE_VGT_VERTEX_REUSE_BLOCK_CNTL, ld(vs + 0xC8));
    reg(LATTE_VGT_HOS_REUSE_DEPTH, ld(vs + 0xCC));
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_set_pixel_shader(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t ps = arg(c, 0);
    pthread_mutex_lock(&g_lock);
    reg(LATTE_SQ_PGM_START_PS, ld(ps + 0xA8) >> 8);
    reg(LR_SQ_PGM_SIZE_PS, ld(ps + 0xA4) >> 3);
    reg(LATTE_SQ_PGM_RESOURCES_PS, ld(ps + 0x00));
    reg(LATTE_SQ_PGM_EXPORTS_PS, ld(ps + 0x04));
    reg(LATTE_SPI_PS_IN_CONTROL_0, ld(ps + 0x08));
    reg(LATTE_SPI_PS_IN_CONTROL_1, ld(ps + 0x0C));
    uint32_t n = ld(ps + 0x10);
    for (uint32_t i = 0; i < 32; i++)
        reg(LATTE_SPI_PS_INPUT_CNTL_n(0) + 4 * i, i < n ? ld(ps + 0x14 + 4 * i) : 0);
    reg(LATTE_CB_SHADER_MASK, ld(ps + 0x94));
    reg(LR_CB_SHADER_CONTROL, ld(ps + 0x98));
    reg(LATTE_DB_SHADER_CONTROL, ld(ps + 0x9C));
    reg(LATTE_SPI_INPUT_Z, ld(ps + 0xA0));
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_set_vertex_uniform_reg(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t off = arg(c, 0), n = arg(c, 1), data = arg(c, 2);
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < n; i++)
        reg(LR_SQ_ALU_CONSTANT0_256 + 4 * (off + i), ld(data + 4 * i));
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

/** @brief GX2SetAttribBuffer's registers: the 7-word vertex fetch resource of attribute buffer `index`. */
static void set_attrib_buffer(uint32_t index, uint32_t size, uint32_t stride, uint32_t buffer)
{
    uint32_t r = LATTE_SQ_VTX_CONSTANT_WORD0_0 + 4 * 7 * (LR_VS_ATTRIB_RESOURCE_0 + index);
    reg(r + 0x00, buffer);
    reg(r + 0x04, size - 1);
    reg(r + 0x08, (stride & 0x7FF) << 8);
    reg(r + 0x0C, 0);
    reg(r + 0x10, 0);
    reg(r + 0x14, 0);
    reg(r + 0x18, 3u << 30); /* SQ_TEX_VTX_VALID_BUFFER */
}

/**
 * @brief Records a draw with the state the command processor would hold for it. An immediate index list is copied
 * now, as GX2 copies it into the command buffer; index types (GX2IndexType): 0 U16_LE, 1 U32_LE, 4 U16, 9 U32.
 */
static int draw_record(rl_ctx *c, uint32_t mode, uint32_t count, uint32_t offset, uint32_t instances, uint32_t indices,
                       uint32_t index_type)
{
    reg(LATTE_SQ_VTX_BASE_VTX_LOC, offset);
    reg(LATTE_VGT_PRIMITIVE_TYPE, mode);
    reg(LATTE_VGT_DMA_NUM_INSTANCES, instances);
    reg(LATTE_VGT_NUM_INDICES, count);
    rl_wiiu_draw *d = calloc(1, sizeof *d);
    if (!d)
        rl_stop("wiiu", "cannot allocate GX2 draw record");
    memcpy(d->ctx, &g_reg[0x28000 / 4], sizeof d->ctx);
    memcpy(d->ps_consts, &g_reg[LATTE_SQ_ALU_CONSTANT0_0 / 4], sizeof d->ps_consts);
    memcpy(d->vs_consts, &g_reg[LR_SQ_ALU_CONSTANT0_256 / 4], sizeof d->vs_consts);
    for (uint32_t i = 0; i < RL_GX2_ATTRIB_BUFFERS; i++)
        memcpy(d->attrib[i], &g_reg[(LATTE_SQ_VTX_CONSTANT_WORD0_0 + 4 * 7 * (LR_VS_ATTRIB_RESOURCE_0 + i)) / 4],
               sizeof d->attrib[i]);
    d->base_vertex = offset;
    d->start_instance = g_reg[LATTE_SQ_VTX_START_INST_LOC / 4];
    d->prim = mode;
    d->count = count;
    d->instances = instances;
    if (indices) {
        d->indices = malloc(4ull * (count ? count : 1));
        if (!d->indices)
            rl_stop("wiiu", "cannot allocate GX2 draw indices for %u elements", count);
        for (uint32_t i = 0; i < count; i++) {
            switch (index_type) {
            case 0: d->indices[i] = g_mem[indices + 2 * i] | (uint32_t)g_mem[indices + 2 * i + 1] << 8; break;
            case 4: d->indices[i] = (uint32_t)g_mem[indices + 2 * i] << 8 | g_mem[indices + 2 * i + 1]; break;
            case 1: memcpy(&d->indices[i], g_mem + indices + 4 * i, 4); break;
            case 9: d->indices[i] = ld(indices + 4 * i); break;
            default:
                free(d->indices);
                free(d);
                return rl_guest_fatal(c, "wiiu", "gx2: index type %u", index_type);
            }
            if (d->indices[i] == 0xFFFFFFFFu) {
                free(d->indices);
                free(d);
                return rl_guest_fatal(c, "wiiu", "gx2: an index list with the restart index");
            }
        }
    }
    rec *r = rec_new(R_DRAW);
    r->draw = d;
    return 0;
}

static uint64_t gx2_draw_ex(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    pthread_mutex_lock(&g_lock);
    int rc = draw_record(c, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3), 0, 0);
    pthread_mutex_unlock(&g_lock);
    return done(c, rc);
}

static uint64_t gx2_draw_indexed_immediate_ex(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    pthread_mutex_lock(&g_lock);
    int rc = draw_record(c, arg(c, 0), arg(c, 1), arg(c, 4), arg(c, 5), arg(c, 3), arg(c, 2));
    pthread_mutex_unlock(&g_lock);
    return done(c, rc);
}

/* ---- GX2: clears ---- */

static uint64_t gx2_clear_color(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    pthread_mutex_lock(&g_lock);
    rec *r = rec_new(R_CLEAR_COLOR);
    memcpy(r->buf, mem + arg(c, 0), 0x9C);
    r->at = arg(c, 0);
    for (int i = 0; i < 4; i++)
        r->f[i] = argf(c, (unsigned)i);
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t gx2_clear_depth_stencil_ex(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    pthread_mutex_lock(&g_lock);
    rec *r = rec_new(R_CLEAR_DEPTH);
    memcpy(r->buf, mem + arg(c, 0), 0xAC);
    r->at = arg(c, 0);
    r->f[0] = argf(c, 0);
    r->u[0] = arg(c, 1) & 0xFF;
    r->u[1] = arg(c, 2);
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

/* ---- GX2R ---- */

#define GX2R_LOCKED (1u << 30)
#define GX2R_GX2R_ALLOCATED (1u << 29)

static uint64_t gx2r_set_allocator(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    g_alloc_fn = arg(c, 0);
    g_free_fn = arg(c, 1);
    return c->lr;
}

static uint64_t gx2r_create_buffer(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t b = arg(c, 0);
    uint32_t flags = ld(b + 0x00), size = (ld(b + 0x04) * ld(b + 0x08) + 63) & ~63u;
    flags = (flags & ~GX2R_LOCKED) | GX2R_GX2R_ALLOCATED;
    st(b + 0x00, flags);
    if (!g_alloc_fn)
        return (uint64_t)rl_guest_fatal(c, "wiiu", "gx2: GX2RCreateBuffer with no allocator (the default is not implemented)");
    int rc = 0;
    uint32_t args[3] = {flags, size, 256};
    uint32_t p = call_guest(c, g_alloc_fn, args, 3, &rc);
    if (rc)
        return (uint64_t)rc;
    st(b + 0x0C, p);
    ret(c, p ? 1 : 0);
    return c->lr;
}

static uint64_t gx2r_destroy_buffer(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t b = arg(c, 0), p = ld(b + 0x0C), flags = ld(b + 0x00);
    if (p && (flags & GX2R_GX2R_ALLOCATED) && g_free_fn) {
        int rc = 0;
        uint32_t args[2] = {flags, p};
        call_guest(c, g_free_fn, args, 2, &rc);
        if (rc)
            return (uint64_t)rc;
    }
    st(b + 0x0C, 0);
    return c->lr;
}

static uint64_t gx2r_lock_buffer(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t b = arg(c, 0);
    st(b, ld(b) | GX2R_LOCKED);
    ret(c, ld(b + 0x0C));
    return c->lr;
}

static uint64_t gx2r_unlock_buffer(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t b = arg(c, 0);
    st(b, ld(b) & ~GX2R_LOCKED);
    return c->lr;
}

static uint64_t gx2r_set_attribute_buffer(rl_ctx *c, uint8_t *mem)
{
    g_mem = mem;
    uint32_t b = arg(c, 0);
    pthread_mutex_lock(&g_lock);
    set_attrib_buffer(arg(c, 1), ld(b + 0x04) * ld(b + 0x08), arg(c, 2), ld(b + 0x0C) + arg(c, 3));
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

/* ---- the table ---- */

static const struct {
    const char *name;
    rl_fn fn;
} g_fns[] = {
    {"GX2Init", gx2_init},
    {"GX2Shutdown", gx2_shutdown},
    {"GX2ResetGPU", gx2_reset_gpu},
    {"GX2GetSystemTVScanMode", gx2_tv_scan_mode},
    {"GX2GetSystemTVAspectRatio", gx2_tv_aspect},
    {"GX2GetSystemDRCMode", gx2_drc_mode},
    {"GX2CalcTVSize", gx2_calc_tv_size},
    {"GX2CalcDRCSize", gx2_calc_drc_size},
    {"GX2SetTVBuffer", gx2_set_tv_buffer},
    {"GX2SetDRCBuffer", gx2_set_drc_buffer},
    {"GX2SetTVEnable", gx2_set_tv_enable},
    {"GX2SetDRCEnable", gx2_set_drc_enable},
    {"GX2SetTVScale", gx2_set_tv_scale},
    {"GX2SetDRCScale", gx2_set_drc_scale},
    {"GX2SetSwapInterval", gx2_set_swap_interval},
    {"GX2CopyColorBufferToScanBuffer", gx2_copy_to_scan},
    {"GX2SwapScanBuffers", gx2_swap},
    {"GX2Flush", gx2_flush},
    {"GX2DrawDone", gx2_draw_done},
    {"GX2GetSwapStatus", gx2_swap_status},
    {"GX2WaitForVsync", gx2_wait_vsync},
    {"GX2Invalidate", gx2_invalidate},
    {"GX2SetupContextStateEx", gx2_setup_context_state},
    {"GX2SetContextState", gx2_set_context_state},
    {"GX2CalcSurfaceSizeAndAlignment", gx2_calc_surface},
    {"GX2InitColorBufferRegs", gx2_init_color_regs},
    {"GX2InitDepthBufferRegs", gx2_init_depth_regs},
    {"GX2SetColorBuffer", gx2_set_color_buffer},
    {"GX2SetDepthBuffer", gx2_set_depth_buffer},
    {"GX2SetViewport", gx2_set_viewport},
    {"GX2SetScissor", gx2_set_scissor},
    {"GX2SetDepthOnlyControl", gx2_set_depth_only_control},
    {"GX2SetCullOnlyControl", gx2_set_cull_only_control},
    {"GX2SetColorControl", gx2_set_color_control},
    {"GX2SetBlendControl", gx2_set_blend_control},
    {"GX2SetBlendConstantColor", gx2_set_blend_constant_color},
    {"GX2CalcFetchShaderSizeEx", gx2_calc_fetch_size},
    {"GX2InitFetchShaderEx", gx2_init_fetch_shader},
    {"GX2SetFetchShader", gx2_set_fetch_shader},
    {"GX2SetVertexShader", gx2_set_vertex_shader},
    {"GX2SetPixelShader", gx2_set_pixel_shader},
    {"GX2SetVertexUniformReg", gx2_set_vertex_uniform_reg},
    {"GX2DrawEx", gx2_draw_ex},
    {"GX2DrawIndexedImmediateEx", gx2_draw_indexed_immediate_ex},
    {"GX2ClearColor", gx2_clear_color},
    {"GX2ClearDepthStencilEx", gx2_clear_depth_stencil_ex},
    {"GX2RSetAllocator", gx2r_set_allocator},
    {"GX2RCreateBuffer", gx2r_create_buffer},
    {"GX2RDestroyBufferEx", gx2r_destroy_buffer},
    {"GX2RLockBufferEx", gx2r_lock_buffer},
    {"GX2RUnlockBufferEx", gx2r_unlock_buffer},
    {"GX2RSetAttributeBuffer", gx2r_set_attribute_buffer},
};

rl_fn rl_wiiu_gx2_find(const char *name)
{
    for (size_t i = 0; i < sizeof g_fns / sizeof *g_fns; i++)
        if (strcmp(g_fns[i].name, name) == 0)
            return g_fns[i].fn;
    return NULL;
}
