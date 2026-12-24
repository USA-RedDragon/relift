#include "nvn_memory.h"
/**
 * @file nvn_tex.c
 * @brief NVN2 textures, samplers and their descriptor pools: storage layout
 * (block linear and linear), and the state relift keeps for each.
 *
 * Block-linear storage is laid out in GOBs of 64 bytes by 8 rows, stacked
 * into blocks of 1 to 16 GOBs high (and 1 to 16 deep for 3D textures); each
 * mip level picks the tallest block height that its height still fills to
 * more than half, never taller than level 0's.
 */
#include "nvn_priv.h"
#include "nvn_async.h"
#include "nvn_vk.h"

#include <pthread.h>
#include <stdlib.h>

#define GOB_BYTES_W 64u
#define GOB_ROWS 8u
#define GOB_BYTES 512u

/** @brief Bytes per block and block width and height of each NVNformat, read from the SDK driver's format table. */
static const struct fmt_info {
    uint8_t bpb, bw, bh;
} formats[] = {
    { 0, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 }, { 2, 1, 1 },
    { 2, 1, 1 }, { 2, 1, 1 }, { 2, 1, 1 }, { 2, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 },
    { 4, 1, 1 }, { 2, 1, 1 }, { 2, 1, 1 }, { 2, 1, 1 }, { 2, 1, 1 }, { 4, 1, 1 },
    { 4, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 8, 1, 1 }, { 8, 1, 1 },
    { 8, 1, 1 }, { 3, 1, 1 }, { 3, 1, 1 }, { 3, 1, 1 }, { 3, 1, 1 }, { 6, 1, 1 },
    { 6, 1, 1 }, { 6, 1, 1 }, { 6, 1, 1 }, { 6, 1, 1 }, { 12, 1, 1 }, { 12, 1, 1 },
    { 12, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 8, 1, 1 },
    { 8, 1, 1 }, { 8, 1, 1 }, { 8, 1, 1 }, { 8, 1, 1 }, { 16, 1, 1 }, { 16, 1, 1 },
    { 16, 1, 1 }, { 1, 1, 1 }, { 2, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 },
    { 8, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 2, 1, 1 }, { 2, 1, 1 }, { 2, 1, 1 },
    { 2, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 8, 4, 4 },
    { 8, 4, 4 }, { 16, 4, 4 }, { 16, 4, 4 }, { 8, 4, 4 }, { 8, 4, 4 }, { 16, 4, 4 },
    { 16, 4, 4 }, { 8, 4, 4 }, { 8, 4, 4 }, { 16, 4, 4 }, { 16, 4, 4 }, { 16, 4, 4 },
    { 16, 4, 4 }, { 16, 4, 4 }, { 16, 4, 4 }, { 1, 1, 1 }, { 1, 1, 1 }, { 2, 1, 1 },
    { 2, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 2, 1, 1 }, { 2, 1, 1 }, { 4, 1, 1 },
    { 4, 1, 1 }, { 8, 1, 1 }, { 8, 1, 1 }, { 3, 1, 1 }, { 3, 1, 1 }, { 6, 1, 1 },
    { 6, 1, 1 }, { 12, 1, 1 }, { 12, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 8, 1, 1 },
    { 8, 1, 1 }, { 16, 1, 1 }, { 16, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 },
    { 4, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 8, 1, 1 },
    { 8, 1, 1 }, { 8, 1, 1 }, { 8, 1, 1 }, { 8, 1, 1 }, { 16, 1, 1 }, { 16, 1, 1 },
    { 16, 1, 1 }, { 16, 4, 4 }, { 16, 5, 4 }, { 16, 5, 5 }, { 16, 6, 5 }, { 16, 6, 6 },
    { 16, 8, 5 }, { 16, 8, 6 }, { 16, 8, 8 }, { 16, 10, 5 }, { 16, 10, 6 }, { 16, 10, 8 },
    { 16, 10, 10 }, { 16, 12, 10 }, { 16, 12, 12 }, { 16, 4, 4 }, { 16, 5, 4 }, { 16, 5, 5 },
    { 16, 6, 5 }, { 16, 6, 6 }, { 16, 8, 5 }, { 16, 8, 6 }, { 16, 8, 8 }, { 16, 10, 5 },
    { 16, 10, 6 }, { 16, 10, 8 }, { 16, 10, 10 }, { 16, 12, 10 }, { 16, 12, 12 }, { 2, 1, 1 },
    { 2, 1, 1 }, { 2, 1, 1 }, { 2, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 }, { 4, 1, 1 },
    { 4, 1, 1 }, { 8, 4, 4 }, { 16, 4, 4 }, { 8, 4, 4 }, { 16, 4, 4 }, { 8, 1, 1 },
    { 8, 1, 1 }, { 0, 0, 0 },
};

/** @brief NVNtextureTarget values. */
enum {
    TARGET_1D = 0,
    TARGET_2D = 1,
    TARGET_3D = 2,
    TARGET_1D_ARRAY = 3,
    TARGET_2D_ARRAY = 4,
    TARGET_2D_MULTISAMPLE = 5,
    TARGET_2D_MULTISAMPLE_ARRAY = 6,
    TARGET_RECTANGLE = 7,
    TARGET_CUBEMAP = 8,
    TARGET_CUBEMAP_ARRAY = 9,
    TARGET_BUFFER = 10
};

/** @brief NVNtextureFlags bits relift reads. */
enum { FLAG_LINEAR = 1u << 4, FLAG_LINEAR_RENDER_TARGET = 1u << 6 };

typedef struct nvn_texture {
    nvn_obj o;
    nvn_tex_desc d;
    /** @brief The builder's bytes on NVN1 (nvn_texture_record), which the driver's storage class function reads at a call. */
    uint8_t builder[NVN_TEXTURE_BUILDER_BYTES];
    bool has_builder;
    /** @brief The game finalized the texture; its description stays (see nvnh_nvnTextureFinalize). */
    bool finalized;
    /** @brief How many replay items were posted when it was recorded: those items still see prev (texture_as_posted). */
    uint64_t from_seq;
    /** @brief The record this one replaced at the same address while items posted before it were still queued (one
     * reference held), under versions_lock; NULL once no queued item can name it. */
    struct nvn_texture *prev;
} nvn_texture;

/** @brief Guards every nvn_texture.prev. */
static pthread_mutex_t versions_lock = PTHREAD_MUTEX_INITIALIZER;

static void texture_drop(nvn_obj *o)
{
    nvn_texture *t = (nvn_texture *)o;
    pthread_mutex_lock(&versions_lock);
    nvn_texture *p = t->prev;
    t->prev = NULL;
    pthread_mutex_unlock(&versions_lock);
    if (p)
        nvn_obj_release(&p->o);
}

typedef struct nvn_desc_pool {
    nvn_obj o;
    uint64_t pool, offset;
    int32_t count;
} nvn_desc_pool;

typedef struct nvn_sampler {
    nvn_obj o;
    uint64_t builder_copy[16];
} nvn_sampler;

static uint32_t div_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }
static uint64_t align_up(uint64_t a, uint64_t b) { return (a + b - 1) / b * b; }

/** @brief The tallest block (in GOBs, a power of two up to 16) that n GOBs fill to more than half, at most limit. */
static uint32_t block_gobs(uint32_t n, uint32_t limit)
{
    uint32_t b = limit;
    while (b > 1 && n <= b / 2)
        b /= 2;
    return b;
}

/**
 * @brief The driver's block size (in GOBs) for a level 0 of n rows of
 * blocks (or n slices): the tallest of 1 to 16 whose step t (16 rows, or 2
 * slices, for a block of one GOB) the count n + n / 2 reaches, as the
 * driver's layout code chooses it.
 */
static uint32_t driver_block(uint32_t n, uint32_t t)
{
    uint32_t x = n + n / 2, b = 1;
    while (b < 16 && x >= t) {
        b *= 2;
        t *= 2;
    }
    return b;
}

bool nvn_copy_pitch_of(uint32_t format, const nvn_region *rg, uint32_t row_stride, uint32_t image_stride,
                       nvn_copy_pitch *out)
{
    uint32_t bpb, bw, bh;
    if (!nvn_tex_format(format, &bpb, &bw, &bh) || rg->width <= 0 || rg->height <= 0 || rg->depth <= 0)
        return false;
    uint64_t blocks_w = ((uint64_t)rg->width + bw - 1) / bw, blocks_h = ((uint64_t)rg->height + bh - 1) / bh;
    uint64_t row = row_stride ? row_stride : blocks_w * bpb;
    uint64_t image = image_stride ? image_stride : row * blocks_h;
    if (row % bpb || row < blocks_w * bpb || image % row || image < row * blocks_h)
        return false;
    *out = (nvn_copy_pitch){ row,
                             image,
                             (uint32_t)(row / bpb * bw),
                             (uint32_t)(image / row * bh),
                             image * ((uint64_t)rg->depth - 1) + row * (blocks_h - 1) + blocks_w * bpb };
    return true;
}

bool nvn_tex_format(uint32_t format, uint32_t *bpb, uint32_t *bw, uint32_t *bh)
{
    if (format >= sizeof formats / sizeof formats[0] || format >= nvn_format_count() || !formats[format].bpb)
        return false;
    *bpb = formats[format].bpb;
    *bw = formats[format].bw;
    *bh = formats[format].bh;
    return true;
}

/** @brief Width and height multipliers of a sample count in a multisample texture's storage. */
static void sample_grid(uint32_t samples, uint32_t *sx, uint32_t *sy)
{
    *sx = samples >= 2 ? 2 : 1;
    *sy = samples >= 4 ? 2 : 1;
    if (samples >= 8)
        *sx = 4;
    if (samples >= 16)
        *sy = 4;
}

bool nvn_tex_layout(nvn_tex_desc *d) { return nvn_tex_layout_block(d, 0); }

bool nvn_tex_layout_packaged(nvn_tex_desc *d, uint8_t byte0)
{
    /* byte 0 of an NVNpackagedTextureLayout: the low nibble is log2 of the block height in GOBs, the high nibble log2 of the
     * block depth (3D). The hardware's largest block is 32 GOBs. The game's pre-tiled bytes follow exactly this block, which
     * a storage size cannot tell: block heights of 1, 2 and 4 give one size for many shapes. */
    uint32_t lh = byte0 & 15u;
    if (lh > 5)
        lh = 5;
    if (!nvn_tex_layout_block(d, 1u << lh))
        return false;
    return true;
}

bool nvn_tex_layout_block(nvn_tex_desc *d, uint32_t block_h)
{
    uint32_t bpb, bw, bh;
    if (!nvn_tex_format(d->format, &bpb, &bw, &bh))
        return false;
    uint32_t sx, sy;
    sample_grid(d->samples, &sx, &sy);
    uint32_t w = d->width * sx, h = d->height * sy;
    uint32_t depth = d->target == TARGET_3D ? d->depth : 1;
    uint32_t layers = d->target == TARGET_3D ? 1 : d->depth ? d->depth : 1;
    if (d->target == TARGET_CUBEMAP)
        layers = 6;
    uint32_t levels = d->levels ? d->levels : 1;
    d->align = GOB_BYTES;
    if (d->target == TARGET_BUFFER) {
        d->align = bpb == 12 ? 4 : bpb;
        d->size = (uint64_t)w * bpb;
        return true;
    }
    if (d->flags & (FLAG_LINEAR | FLAG_LINEAR_RENDER_TARGET)) {
        d->align = d->flags & FLAG_LINEAR_RENDER_TARGET ? 128 : 32;
        uint64_t stride = d->stride ? d->stride : align_up((uint64_t)div_up(w, bw) * bpb, d->align);
        d->layer_stride = stride * div_up(h, bh) * depth;
        d->size = d->layer_stride * layers;
        d->block_h = d->block_d = 0;
        return true;
    }
    uint32_t hb0 = div_up(h, bh);
    d->block_h = d->target == TARGET_3D ? 1 : block_h ? block_h : driver_block(hb0, 16);
    d->block_d = d->target == TARGET_3D ? driver_block(depth, 2) : 1;
    uint64_t layer = 0;
    for (uint32_t l = 0; l < levels; l++) {
        uint32_t wl = w >> l ? w >> l : 1, hl = h >> l ? h >> l : 1, dl = depth >> l ? depth >> l : 1;
        uint32_t wb = div_up(wl, bw), hb = div_up(hl, bh);
        uint32_t gh = block_gobs(div_up(hb, GOB_ROWS), d->block_h);
        uint32_t gd = d->target == TARGET_3D ? block_gobs(dl, d->block_d) : 1;
        uint64_t row = align_up((uint64_t)wb * bpb, GOB_BYTES_W);
        uint64_t size = row * align_up(hb, (uint64_t)GOB_ROWS * gh) * align_up(dl, gd);
        if (l < NVN_TEX_MAX_LEVELS)
            d->level_offset[l] = layer;
        layer += size;
    }
    if (layers > 1)
        layer = align_up(layer, (uint64_t)GOB_BYTES * d->block_h * d->block_d);
    d->layer_stride = layer;
    d->size = layer * layers;
    return true;
}

/** @brief Reads a texture builder into d through the driver's getters. */
static int read_builder(rl_ctx *c, const uint8_t *mem, uint64_t builder, nvn_tex_desc *d)
{
    static const char *const getters[] = {
        "nvnTextureBuilderGetTarget", "nvnTextureBuilderGetFormat",  "nvnTextureBuilderGetWidth",
        "nvnTextureBuilderGetHeight", "nvnTextureBuilderGetDepth",   "nvnTextureBuilderGetLevels",
        "nvnTextureBuilderGetSamples", "nvnTextureBuilderGetFlags",  "nvnTextureBuilderGetStride",
        "nvnTextureBuilderGetMemoryPool", "nvnTextureBuilderGetMemoryOffset",
    };
    uint64_t v[sizeof getters / sizeof getters[0]];
    for (unsigned i = 0; i < sizeof getters / sizeof getters[0]; i++) {
        int rc = nvn_driver_call(c, mem, getters[i], &builder, 1, &v[i]);
        if (rc != RL_OK)
            return rc;
    }
    uint64_t sp = c->sp, out = (sp - 32) & ~15ull;
    uint64_t sw[5] = { builder, out, out + 4, out + 8, out + 12 };
    c->sp = out;
    int src = nvn_driver_call(c, mem, "nvnTextureBuilderGetSwizzle", sw, 5, NULL);
    c->sp = sp;
    if (src != RL_OK)
        return src;
    uint32_t swz[4];
    memcpy(swz, mem + out, sizeof swz);
    uint64_t ds = 0;
    src = nvn_driver_call(c, mem, "nvnTextureBuilderGetDepthStencilMode", &builder, 1, &ds);
    if (src != RL_OK)
        return src;
    memset(d, 0, sizeof *d);
    d->ds_mode = (uint32_t)ds;
    d->target = (uint32_t)v[0];
    d->format = (uint32_t)v[1];
    d->width = (uint32_t)v[2];
    d->height = (uint32_t)v[3];
    d->depth = (uint32_t)v[4];
    d->levels = (uint32_t)v[5];
    d->samples = (uint32_t)v[6];
    d->flags = (uint32_t)v[7];
    d->stride = v[8];
    d->pool = v[9];
    d->offset = v[10];
    memcpy(d->swizzle, swz, sizeof swz);
    if (!nvn_tex_layout(d))
        return rl_guest_fatal(c, "nvn", "texture format %u is not in relift's format table", d->format);
    return RL_OK;
}

/**
 * @brief The texture the builder at builder describes, with the storage size
 * and alignment the driver's own nvnTextureBuilderGetStorageSize and
 * nvnTextureBuilderGetStorageAlignment answer (on the device fields
 * nvn_builder_device_fields writes): the driver's nvnTextureInitialize
 * refuses storage placed by anything else, such as a compressible texture
 * off its pool's page. The driver's storage must hold the layer's own layout
 * of the texture (its size at least, its alignment a multiple), or the game
 * stops. d keeps the layer's own layout, which is what the host reads. NVN1
 * textures keep the layer's own size and alignment. The driver sometimes
 * takes a shorter block than the usual choice (a 2D array of 64x56 ASTC 5x5
 * texels, 12 block rows, gets blocks one GOB tall, which changes its layer
 * stride); when the usual choice does not give the driver's size and a
 * shorter block gives exactly that size, d takes the shorter block.
 */
static int read_storage(rl_ctx *c, const uint8_t *mem, uint64_t builder, nvn_tex_desc *d, uint64_t *size_out,
                        uint64_t *align_out)
{
    static const char *const procs[2] = { "nvnTextureBuilderGetStorageSize", "nvnTextureBuilderGetStorageAlignment" };
    uint64_t got[2] = { 0, 0 };
    int rc = read_builder(c, mem, builder, d);
    if (rc != RL_OK || nvn_generation() == 1) {
        if (size_out)
            *size_out = d->size;
        if (align_out)
            *align_out = d->align;
        return rc;
    }
    rc = nvn_builder_device_fields(c, mem, builder);
    for (int i = 0; i < 2 && rc == RL_OK; i++) {
        uint64_t a = 0;
        rc = nvn_driver_lookup(c, mem, procs[i], &a);
        if (rc == RL_OK && !a)
            rc = rl_guest_fatal(c, "nvn", "the NVN2 driver has no %s", procs[i]);
        if (rc == RL_OK)
            rc = nvn_guest_call(c, mem, a, &builder, 1, &got[i]);
    }
    if (rc != RL_OK)
        return rc;
    uint64_t size = got[0], align = got[1];
    if (getenv("RELIFT_NVN_LAYOUT_LOG")) {
        /* the builder's own bytes (read only, nothing is called), next to relift's block height: the driver keeps a packaged
         * layout's 8 bytes in the builder, and the bytes differ between textures with and without one */
        char hex[0x80 * 2 + 1];
        for (uint32_t i = 0; i < 0x80; i++)
            snprintf(hex + 2 * i, 3, "%02x", mem[builder + i]);
        rl_log(RL_LOG_INFO, "nvn", "layout: target %u format %u %ux%ux%u levels %u flags 0x%x: driver size 0x%llx, relift block_h %u size 0x%llx, builder %s",
               d->target, d->format, d->width, d->height, d->depth, d->levels, d->flags, (unsigned long long)size, d->block_h,
               (unsigned long long)d->size, hex);
    }
    for (uint32_t b = d->block_h / 2; d->size != size && b; b /= 2) {
        nvn_tex_desc t = *d;
        if (nvn_tex_layout_block(&t, b) && t.size == size)
            *d = t;
    }
    if (size < d->size || !align || align % d->align)
        return rl_guest_fatal(c, "nvn",
                              "texture builder 0x%llx (target %u, format %u, %ux%ux%u, %u levels, flags 0x%x): the driver's "
                              "storage (0x%llx bytes, aligned to 0x%llx) does not hold relift's layout (0x%llx bytes, "
                              "aligned to 0x%llx)",
                              (unsigned long long)builder, d->target, d->format, d->width, d->height, d->depth, d->levels,
                              d->flags,
                              (unsigned long long)size, (unsigned long long)align, (unsigned long long)d->size,
                              (unsigned long long)d->align);
    if (size_out)
        *size_out = size;
    if (align_out)
        *align_out = align;
    if (rl_cfg()->trace_os && (size != d->size || align != d->align))
        rl_log(RL_LOG_INFO, "nvn", "texture builder 0x%llx storage: driver 0x%llx bytes aligned 0x%llx, relift 0x%llx/0x%llx",
               (unsigned long long)builder, (unsigned long long)size, (unsigned long long)align,
               (unsigned long long)d->size, (unsigned long long)d->align);
    return RL_OK;
}

/** @brief nvnTextureBuilderGetStorageSize(const NVNtextureBuilder *): size_t, the driver's (read_storage). */
uint64_t nvnh_nvnTextureBuilderGetStorageSize(rl_ctx *c, const uint8_t *mem)
{
    nvn_tex_desc d;
    uint64_t size = 0;
    int rc = read_storage(c, mem, c->x[0], &d, &size, NULL);
    if (rc != RL_OK)
        return (uint64_t)rc;
    c->x[0] = size;
    return nvn_ret(c);
}

/** @brief nvnTextureBuilderGetStorageAlignment(const NVNtextureBuilder *): size_t, the driver's (read_storage). */
uint64_t nvnh_nvnTextureBuilderGetStorageAlignment(rl_ctx *c, const uint8_t *mem)
{
    nvn_tex_desc d;
    uint64_t align = 0;
    int rc = read_storage(c, mem, c->x[0], &d, NULL, &align);
    if (rc != RL_OK)
        return (uint64_t)rc;
    c->x[0] = align;
    return nvn_ret(c);
}

/**
 * @brief nvnTextureBuilderGetZCullStorageSize(const NVNtextureBuilder *): size_t, the driver's own function on the
 * device fields it reads. The host has no ZCull storage and keeps no layout of it, so a game that places the
 * storage gets the size the console's driver names.
 */
uint64_t nvnh_nvnTextureBuilderGetZCullStorageSize(rl_ctx *c, const uint8_t *mem)
{
    uint64_t builder = c->x[0], fn = 0, size = 0;
    int rc = nvn_builder_device_fields(c, mem, builder);
    if (rc == RL_OK)
        rc = nvn_driver_lookup(c, mem, "nvnTextureBuilderGetZCullStorageSize", &fn);
    if (rc == RL_OK && !fn)
        rc = rl_guest_fatal(c, "nvn", "the NVN2 driver has no nvnTextureBuilderGetZCullStorageSize");
    if (rc == RL_OK)
        rc = nvn_guest_call(c, mem, fn, &builder, 1, &size);
    if (rc != RL_OK)
        return (uint64_t)rc;
    c->x[0] = size;
    return nvn_ret(c);
}

/**
 * @brief Runs the NVN2 driver's own nvnTextureInitialize on the texture at
 * tex: it fills the texture object (its getters that stay driver code, such
 * as nvnTextureGetSparseTileLayout, read it back) and decides the result, on
 * the device fields nvn_builder_device_fields writes; *ok tells whether the
 * driver took the builder. NVN1 textures keep the layer's own
 * initialization, and their driver getters that read the texture do not stay
 * driver code (nvn_driver_reads_texture).
 */
static int driver_texture_init(rl_ctx *c, const uint8_t *mem, uint64_t tex, uint64_t builder, bool *ok)
{
    uint64_t args[2] = { tex, builder }, init = 0, ret = 0;
    int rc = nvn_driver_lookup(c, mem, "nvnTextureInitialize", &init);
    if (rc == RL_OK && !init)
        rc = rl_guest_fatal(c, "nvn", "the NVN2 driver has no nvnTextureInitialize");
    if (rc == RL_OK)
        rc = nvn_builder_device_fields(c, mem, builder);
    if (rc == RL_OK)
        rc = nvn_guest_call(c, mem, init, args, 2, &ret);
    *ok = ret & 0xff;
    if (rc == RL_OK && !*ok && rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "nvn", "nvnTextureInitialize(0x%llx): the driver refused the builder", (unsigned long long)tex);
    return rc;
}

/**
 * @brief nvnTextureInitialize(NVNtexture *, const NVNtextureBuilder *):
 * NVNboolean. On NVN2 the driver's own initialization runs first and decides
 * the result (driver_texture_init); the layer then records the texture.
 */
uint64_t nvnh_nvnTextureInitialize(rl_ctx *c, const uint8_t *mem)
{
    uint64_t tex = c->x[0], builder = c->x[1];
    static int stats_slot = -1;
    nvn_drain_count("nvnTextureInitialize", &stats_slot, 0, false);
    bool ok = true;
    int rc = nvn_generation() == 1 ? RL_OK : driver_texture_init(c, mem, tex, builder, &ok);
    if (rc != RL_OK)
        return (uint64_t)rc;
    if (!ok) {
        if (nvn_pool_log_on())
            rl_log(RL_LOG_INFO, "nvn-pool", "tex init 0x%llx: refused by the driver", (unsigned long long)tex);
        c->x[0] = 0;
        return nvn_ret(c);
    }
    nvn_tex_desc d;
    uint64_t dsize = 0, dalign = 0;
    rc = read_storage(c, mem, builder, &d, &dsize, &dalign);
    if (rc != RL_OK)
        return (uint64_t)rc;
    d.storage = nvn_tex_storage(&d);
    bool recorded = nvn_texture_record(tex, &d, nvn_generation() == 1 ? mem + builder : NULL);
    if (nvn_pool_log_on())
        rl_log(RL_LOG_INFO, "nvn-pool",
               "tex init 0x%llx: target %u format %u %ux%ux%u levels %u flags 0x%x pool 0x%llx offset 0x%llx storage "
               "0x%llx size 0x%llx align 0x%llx",
               (unsigned long long)tex, d.target, d.format, d.width, d.height, d.depth, d.levels, d.flags,
               (unsigned long long)d.pool, (unsigned long long)d.offset,
               (unsigned long long)(nvn_pool_memory(d.pool, NULL) + d.offset), (unsigned long long)dsize,
               (unsigned long long)dalign);
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "nvn", "nvnTextureInitialize(0x%llx): target %u format %u %ux%ux%u levels %u flags 0x%x, size 0x%llx",
               (unsigned long long)tex, d.target, d.format, d.width, d.height, d.depth, d.levels, d.flags,
               (unsigned long long)d.size);
    c->x[0] = recorded;
    return nvn_ret(c);
}

/**
 * @brief nvnTextureFinalize(NVNtexture *). The driver's finalize only retires the object; the texture's layout,
 * address and storage stay what the game's own commands and descriptors named, and a command buffer recorded
 * before the finalize (replayed by a CallCommands, or submitted after it) still reads or writes that storage. So
 * the layer keeps the texture's description until the same address is initialized again (nvn_obj_publish replaces it),
 * and only the texture set's slots of it go (nvn_texset_texture_gone). Dropping it here stopped the game with
 * "is not a texture" at the first replay of such a command.
 */
uint64_t nvnh_nvnTextureFinalize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    /* Queued replay reads texture ids as their registration snapshots hold them, which a finalize does not change
     * (nvn_texset_texture_gone is a no-op with snapshots, and snapshots cannot be turned off outside a test hook). */
    if (!nvn_async_narrow_drains() && nvn_async_pending()) {
        nvn_why_proc("nvnTextureFinalize");
        nvn_async_drain();
    }
    nvn_texset_texture_gone(c->x[0]);
    nvn_texture *t = (nvn_texture *)nvn_obj_get(c->x[0], NVN_TEXTURE);
    if (t)
        t->finalized = true;
    return nvn_ret(c);
}

/** @brief The highest NVNtextureTarget value. */
#define TARGET_MAX_NVN1 10u

void nvn_view_settle_target(uint32_t generation, const uint8_t view[NVN_VIEW_BYTES], nvn_view *v)
{
    /* The NVN1 driver reports a target for every view, 0 (1D) for the ones whose game never named one: a sampled
     * 2D texture and a 2D render target both come through as "a 1D view". A view may not change a texture to a
     * dimension that is not its own kind, so a 1D target here is the default, not a request. A view the game left
     * part uninitialized reports whatever its bytes hold (an ASCII word was seen), which no target is. */
    if (generation == 1 && v->has_target && (v->target == 0 || v->target > TARGET_MAX_NVN1))
        v->has_target = false;
    /* The same driver reports a swizzle for every view too: R, R, R, R for a view that never set one (its swizzle
     * bytes are all zero), which turns every colored texture gray when taken as a request; the texture's own
     * swizzle then applies. A view whose bytes name R four times asked for it: Pokemon Scarlet's particle
     * masks are BC4 textures read through such views, and the texture's own swizzle (R, 0, 0, 1) draws them as
     * opaque red squares. */
    static const uint8_t unset[4] = { 0, 0, 0, 0 };
    if (generation == 1 && v->has_swizzle && v->swizzle[0] == 2 && v->swizzle[1] == 2 && v->swizzle[2] == 2 &&
        v->swizzle[3] == 2 && memcmp(view + NVN_VIEW_SWIZZLE_AT, unset, sizeof unset) == 0)
        v->has_swizzle = false;
}

void nvn_view_take(const uint8_t *mem, uint64_t view, uint8_t out[NVN_VIEW_BYTES])
{
    memcpy(out, mem + view, 16);
    uint64_t rest = view + 16;
    bool same_page = ((view + 15) >> 12) == ((view + NVN_VIEW_BYTES - 1) >> 12);
    if (same_page || nvn_guest_access(nvn_guest(mem), rest, NVN_VIEW_BYTES - 16, RL_VM_R))
        memcpy(out + 16, mem + rest, NVN_VIEW_BYTES - 16);
    else
        memset(out + 16, 0, NVN_VIEW_BYTES - 16);
}

int nvn_view_read(rl_ctx *c, const uint8_t *mem, const uint8_t view[NVN_VIEW_BYTES], nvn_view *out)
{
    memset(out, 0, sizeof *out);
    nvn_vk_count_guest_call("nvn_view_read x6");
    uint64_t sp = c->sp, base = (sp - 16 - NVN_VIEW_BYTES - 16) & ~15ull;
    uint64_t o = base, v = base + 16;
    nvn_copy(nvn_guest(mem), v, view, NVN_VIEW_BYTES);
    c->sp = base;
    static const char *const getters[] = { "nvnTextureViewGetLevels",  "nvnTextureViewGetLayers",
                                           "nvnTextureViewGetFormat",  "nvnTextureViewGetSwizzle",
                                           "nvnTextureViewGetDepthStencilMode", "nvnTextureViewGetTarget" };
    bool *has[] = { &out->has_levels, &out->has_layers, &out->has_format,
                    &out->has_swizzle, &out->has_ds_mode, &out->has_target };
    int rc = RL_OK;
    for (unsigned i = 0; i < 6 && rc == RL_OK; i++) {
        nvn_fill(nvn_guest(mem), o, 0, 16);
        uint64_t args[5] = { v, o, o + 4, o + 8, o + 12 }, ret = 0;
        rc = nvn_driver_call(c, mem, getters[i], args, 5, &ret);
        if (rc != RL_OK)
            break;
        *has[i] = (ret & 0xff) != 0;
        uint32_t w[4];
        memcpy(w, mem + o, sizeof w);
        switch (i) {
        case 0: out->base_level = (int32_t)w[0]; out->num_levels = (int32_t)w[1]; break;
        case 1: out->min_layer = (int32_t)w[0]; out->num_layers = (int32_t)w[1]; break;
        case 2: out->format = w[0]; break;
        case 3: memcpy(out->swizzle, w, sizeof w); break;
        case 4: out->ds_mode = w[0]; break;
        default: out->target = w[0]; break;
        }
    }
    c->sp = sp;
    if (rc == RL_OK)
        nvn_view_settle_target(nvn_generation(), view, out);
    return rc;
}

bool nvn_texture_desc(uint64_t tex, nvn_tex_desc *out)
{
    nvn_texture *t = (nvn_texture *)nvn_obj_acquire(tex, NVN_TEXTURE);
    if (!t)
        return false;
    uint64_t seq = nvn_async_replay_seq();
    bool found = true;
    if (seq && t->from_seq >= seq) {
        /* the replay item was posted before t was recorded: it sees what the address held then, or no texture */
        pthread_mutex_lock(&versions_lock);
        const nvn_texture *v = t;
        while (v && v->from_seq >= seq)
            v = v->prev;
        found = v != NULL;
        if (v)
            *out = v->d;
        pthread_mutex_unlock(&versions_lock);
    } else {
        *out = t->d;
    }
    nvn_obj_release(&t->o);
    return found;
}

/**
 * @brief Links the record t, not yet published, to the one it replaces at tex while replay items posted before t still
 * wait, and cuts every older record no item still waiting can name (an item numbered above nvn_async_finished sees a
 * record recorded at or after its post).
 */
static void keep_versions(nvn_texture *t, uint64_t tex)
{
    uint64_t finished = nvn_async_finished();
    nvn_texture *old = t->from_seq > finished ? (nvn_texture *)nvn_obj_acquire(tex, NVN_TEXTURE) : NULL;
    nvn_texture *cut = NULL;
    pthread_mutex_lock(&versions_lock);
    t->prev = old;
    for (nvn_texture *v = t; v; v = v->prev)
        if (v->from_seq <= finished) {
            cut = v->prev;
            v->prev = NULL;
            break;
        }
    pthread_mutex_unlock(&versions_lock);
    if (cut)
        nvn_obj_release(&cut->o);
}

bool nvn_texture_record(uint64_t tex, const nvn_tex_desc *d, const uint8_t *builder)
{
    /* a texture initialized again exactly as it is keeps its object, so nothing kept over it is checked again
     * (RELIFT_NVN_GEN_CUTS); a finalized one is made again */
    if (nvn_gen_cuts_on()) {
        nvn_texture *old = (nvn_texture *)nvn_obj_acquire(tex, NVN_TEXTURE);
        if (old) {
            bool same = !old->finalized && !memcmp(&old->d, d, sizeof *d) && old->has_builder == (builder != NULL) &&
                        (!builder || !memcmp(old->builder, builder, sizeof old->builder));
            nvn_obj_release(&old->o);
            if (same) {
                nvn_valid_causes[5]++;
                return true;
            }
        }
    }
    nvn_texture *t = (nvn_texture *)nvn_obj_new(tex, NVN_TEXTURE, sizeof *t);
    if (t) {
        t->o.drop = texture_drop;
        t->from_seq = nvn_async_posted();
        keep_versions(t, tex);
        t->d = *d;
        if (builder) {
            memcpy(t->builder, builder, sizeof t->builder);
            t->has_builder = true;
        }
        /* before the game can write texels into memory the GPU drew before */
        uint64_t storage = nvn_tex_storage(d);
        if (storage)
            nvn_vk_arm_aliases(storage, d->size);
        /* queued replay reaches it through the texture, not an address a command names (pool span waits) */
        if (storage)
            nvn_span_indirect(NVN_IND_TEXTURE, storage, storage + d->size);
        else
            nvn_span_indirect(NVN_IND_TEXTURE, 0, UINT64_MAX);
    }
    return nvn_obj_publish((nvn_obj *)t) != NULL;
}

static bool tex_of(rl_ctx *c, uint64_t a, const char *proc, nvn_tex_desc *out)
{
    bool ok = nvn_texture_desc(a, out);
    if (!ok)
        rl_guest_fatal(c, "nvn", "%s on 0x%llx, not a texture", proc, (unsigned long long)a);
    return ok;
}

/**
 * @brief The SDK's sparse tile shape in GOBs. One tile spans 128 GOBs (64 KiB); a volume spends some on depth.
 * The driver divides a GOB row by the block size before multiplying by the tile width, even for RGB formats.
 */
static void sparse_layout(const nvn_tex_desc *d, uint32_t words[4])
{
    enum { VIDEO_DECODE = 1u << 1, SPARSE = 1u << 5, ROUND_UP = 1u << 11 };
    uint32_t bpb, bw, bh;
    if (!(d->flags & SPARSE) || (d->flags & (VIDEO_DECODE | FLAG_LINEAR)) || d->target == TARGET_1D ||
        d->target == TARGET_1D_ARRAY || d->target == TARGET_BUFFER || !nvn_tex_format(d->format, &bpb, &bw, &bh) || bpb == 12)
        return;

    bool volume = d->target == TARGET_3D;
    uint32_t gx, gy, gz;
    if (volume) {
        gx = bpb >= 8 ? 4 : bpb == 4 ? 2 : 1;
        gy = bpb >= 8 ? 2 : 4;
        gz = bpb == 4 || bpb >= 8 ? 16 : 32;
    } else {
        gx = bpb == 2 || bpb == 4 ? 8 : bpb == 8 || bpb == 16 ? 16 : 4;
        gy = 128 / gx;
        gz = 1;
    }
    uint32_t sx, sy;
    sample_grid(d->samples, &sx, &sy);
    uint32_t tw = (GOB_BYTES_W / bpb * gx / sx) * bw, th = (GOB_ROWS * gy / sy) * bh;
    uint32_t w = d->width, h = d->height, z = d->target == TARGET_CUBEMAP ? 6 : d->depth;
    uint32_t up = nvn_generation() == 2 && (d->flags & ROUND_UP);
    /* Only complete tiles precede the mip tail. Array layers do not shrink. If even level zero is in the tail,
     * the driver clears the dimensions too. */
    while (words[0] < d->levels && w >= tw && h >= th && z >= gz) {
        words[0]++;
        w = (w + up) / 2;
        h = (h + up) / 2;
        if (volume)
            z = (z + up) / 2;
    }
    if (words[0]) {
        words[1] = tw;
        words[2] = th;
        words[3] = gz;
    }
}

/** @brief Answer from the recorded texture when the driver getter cannot be proved pure. Leave reserved bytes alone. */
uint64_t nvnh_nvnTextureGetSparseTileLayout(rl_ctx *c, const uint8_t *mem)
{
    nvn_tex_desc d;
    if (!tex_of(c, c->x[0], "nvnTextureGetSparseTileLayout", &d))
        return RL_PENDING;
    uint32_t words[4] = { 0 };
    sparse_layout(&d, words);
    uint8_t layout[sizeof words];
    for (unsigned i = 0; i < 4; i++)
        rl_st32(layout, 4 * i, words[i]);
    nvn_copy(nvn_guest(mem), c->x[1], layout, sizeof layout);
    return nvn_ret(c);
}

/**
 * @brief nvnTextureGetSwizzle(const NVNtexture *, NVNtextureSwizzle *r, *g, *b, *a): the builder's swizzle. An
 * NVN2 driver's own code reads it back from the texture its nvnTextureInitialize filled; on NVN1, whose textures
 * the layer initializes itself, the driver's getter would read fields nothing wrote, so the layer answers with the
 * swizzle it read from the builder (the driver's NVN1 texture holds a copy of the builder's four words).
 */
uint64_t nvnh_nvnTextureGetSwizzle(rl_ctx *c, const uint8_t *mem)
{
    nvn_tex_desc dd;
    const nvn_tex_desc *d = tex_of(c, c->x[0], "nvnTextureGetSwizzle", &dd) ? &dd : NULL;
    if (!d)
        return RL_PENDING;
    for (unsigned i = 0; i < 4; i++)
        nvn_st32(nvn_guest(mem), c->x[1 + i], d->swizzle[i]);
    return nvn_ret(c);
}

/** @brief nvnTextureGetDepthStencilMode(const NVNtexture *): NVNdepthStencilMode, the builder's word as the driver's NVN1 texture holds it. */
uint64_t nvnh_nvnTextureGetDepthStencilMode(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_tex_desc dd;
    const nvn_tex_desc *d = tex_of(c, c->x[0], "nvnTextureGetDepthStencilMode", &dd) ? &dd : NULL;
    if (!d)
        return RL_PENDING;
    c->x[0] = d->ds_mode;
    return nvn_ret(c);
}

/**
 * @brief nvnTextureGetStorageClass(const NVNtexture *): NVNstorageClass. The NVN1 driver returns 0x100 or a byte its
 * nvnTextureInitialize stores in the texture, from the same inputs its nvnTextureBuilderGetStorageClass reads (0x100
 * for a buffer or a linear texture, else what the format and device give); the layer keeps the builder's bytes and
 * runs the driver's own builder function on a copy of them (inferred to be the same value, see
 * .work/s2-console-questions.md). Stops when the texture has no builder bytes or the build read no driver layout.
 */
uint64_t nvnh_nvnTextureGetStorageClass(rl_ctx *c, const uint8_t *mem)
{
    nvn_texture *t = (nvn_texture *)nvn_obj_get(c->x[0], NVN_TEXTURE);
    if (!t)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnTextureGetStorageClass on 0x%llx, not a texture", (unsigned long long)c->x[0]);
    if (!t->has_builder)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnTextureGetStorageClass: the layer holds no builder for 0x%llx", (unsigned long long)c->x[0]);
    uint64_t sp = c->sp, copy = (sp - NVN_TEXTURE_BUILDER_BYTES) & ~15ull, cls = 0;
    nvn_copy(nvn_guest(mem), copy, t->builder, sizeof t->builder);
    c->sp = copy;
    int rc = nvn_builder_storage_class(c, mem, copy, &cls);
    c->sp = sp;
    if (rc != RL_OK)
        return (uint64_t)rc;
    if (!cls)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnTextureGetStorageClass: the build read no driver layout to answer it from");
    c->x[0] = cls;
    return nvn_ret(c);
}

/**
 * @brief nvnTextureCompare(const NVNtexture *, const NVNtexture *): NVNboolean. The NVN1 driver compares the words
 * of the two texture objects its own nvnTextureInitialize filled: the pool, offset, derived addresses and size,
 * width, height, depth, levels, format, flags, swizzle, depth stencil mode and the 64-byte hardware descriptor. The
 * layer does not run that initialization on NVN1, so it compares what those words are derived from, the values it
 * read from the two builders: textures that differ in one of them differ in a word of the driver's, and the
 * driver's derived words (class, size, descriptor) follow from them and the device, which one program shares. A
 * stride only reaches the driver's words of a linear texture, so it only counts there. (On NVN2 the driver's own
 * function stays, as its nvnTextureInitialize runs.)
 */
uint64_t nvnh_nvnTextureCompare(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_tex_desc ad, bd;
    const nvn_tex_desc *a = tex_of(c, c->x[0], "nvnTextureCompare", &ad) ? &ad : NULL;
    const nvn_tex_desc *b = a && tex_of(c, c->x[1], "nvnTextureCompare", &bd) ? &bd : NULL;
    if (!a || !b)
        return RL_PENDING;
    c->x[0] = a->pool == b->pool && a->offset == b->offset && a->flags == b->flags && a->target == b->target &&
              a->width == b->width && a->height == b->height && a->depth == b->depth && a->levels == b->levels &&
              a->format == b->format && a->samples == b->samples && !memcmp(a->swizzle, b->swizzle, sizeof a->swizzle) &&
              a->ds_mode == b->ds_mode && (!(a->flags & (FLAG_LINEAR | FLAG_LINEAR_RENDER_TARGET)) || a->stride == b->stride);
    return nvn_ret(c);
}

/**
 * @brief nvnTextureGetZCullStorageSize(const NVNtexture *): bytes of coarse-depth metadata, not texel storage.
 * NVN1 never ran the driver's texture initialization. Query its builder function on the saved bytes instead;
 * the game may already have reused the original builder. NVN2 normally gets the driver's getter directly.
 */
uint64_t nvnh_nvnTextureGetZCullStorageSize(rl_ctx *c, const uint8_t *mem)
{
    uint64_t tex = c->x[0];
    nvn_texture *t = (nvn_texture *)nvn_obj_get(tex, NVN_TEXTURE);
    if (!t)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnTextureGetZCullStorageSize on 0x%llx, not a texture",
                                        (unsigned long long)tex);
    if (nvn_generation() != 1) {
        /* Direct imports reach the layer even when GetProcAddress returns the driver function. */
        uint64_t size = 0;
        int rc = nvn_driver_call(c, mem, "nvnTextureGetZCullStorageSize", &tex, 1, &size);
        if (rc != RL_OK)
            return (uint64_t)rc;
        c->x[0] = size;
        return nvn_ret(c);
    }
    if (!t->has_builder)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnTextureGetZCullStorageSize: no saved builder for 0x%llx",
                                        (unsigned long long)tex);
    uint64_t sp = c->sp, copy = (sp - sizeof t->builder) & ~15ull;
    nvn_copy(nvn_guest(mem), copy, t->builder, sizeof t->builder);
    c->sp = copy;
    c->x[0] = copy;
    uint64_t result = nvnh_nvnTextureBuilderGetZCullStorageSize(c, mem);
    c->sp = sp;
    return result;
}

static uint64_t tex_get(rl_ctx *c, int field)
{
    nvn_texture *t = (nvn_texture *)nvn_obj_get(c->x[0], NVN_TEXTURE);
    if (!t)
        return (uint64_t)rl_guest_fatal(c, "nvn", "texture query on 0x%llx, not a texture", (unsigned long long)c->x[0]);
    const nvn_tex_desc *d = &t->d;
    const uint64_t v[] = { d->width, d->height, d->depth, d->format, d->target, d->flags, d->size, d->levels,
                           d->pool, d->offset, d->samples, d->stride };
    c->x[0] = v[field];
    return nvn_ret(c);
}

uint64_t nvnh_nvnTextureGetWidth(rl_ctx *c, const uint8_t *mem) { (void)mem; return tex_get(c, 0); }
uint64_t nvnh_nvnTextureGetHeight(rl_ctx *c, const uint8_t *mem) { (void)mem; return tex_get(c, 1); }
uint64_t nvnh_nvnTextureGetDepth(rl_ctx *c, const uint8_t *mem) { (void)mem; return tex_get(c, 2); }
uint64_t nvnh_nvnTextureGetFormat(rl_ctx *c, const uint8_t *mem) { (void)mem; return tex_get(c, 3); }
uint64_t nvnh_nvnTextureGetTarget(rl_ctx *c, const uint8_t *mem) { (void)mem; return tex_get(c, 4); }
uint64_t nvnh_nvnTextureGetFlags(rl_ctx *c, const uint8_t *mem) { (void)mem; return tex_get(c, 5); }
uint64_t nvnh_nvnTextureGetStorageSize(rl_ctx *c, const uint8_t *mem) { (void)mem; return tex_get(c, 6); }
uint64_t nvnh_nvnTextureGetLevels(rl_ctx *c, const uint8_t *mem) { (void)mem; return tex_get(c, 7); }
uint64_t nvnh_nvnTextureGetMemoryPool(rl_ctx *c, const uint8_t *mem) { (void)mem; return tex_get(c, 8); }
uint64_t nvnh_nvnTextureGetMemoryOffset(rl_ctx *c, const uint8_t *mem) { (void)mem; return tex_get(c, 9); }
uint64_t nvnh_nvnTextureGetSamples(rl_ctx *c, const uint8_t *mem) { (void)mem; return tex_get(c, 10); }
uint64_t nvnh_nvnTextureGetStride(rl_ctx *c, const uint8_t *mem) { (void)mem; return tex_get(c, 11); }

/**
 * @brief nvnSamplerInitialize(NVNsampler *, const NVNsamplerBuilder *):
 * NVNboolean. The driver's own initialization fills the sampler object (its
 * getters read it back), and the layer keeps the builder's bytes.
 */
uint64_t nvnh_nvnSamplerInitialize(rl_ctx *c, const uint8_t *mem)
{
    uint64_t args[2] = { c->x[0], c->x[1] }, init = 0, ok = 0;
    /* replay reads a sampler through its registered id's address: only a sampler still there can change under it */
    if (nvn_async_pending() && (!nvn_async_narrow_drains() || nvn_obj_get(c->x[0], NVN_SAMPLER))) {
        nvn_why_proc("nvnSamplerInitialize");
        if (nvn_async_narrow_drains())
            nvn_why_set(NVN_WHY_REMADE, 0, 0, c->x[0], "sampler");
        nvn_async_drain();
    }
    int rc = nvn_driver_lookup(c, mem, "nvnSamplerInitialize", &init);
    if (rc == RL_OK && !init)
        rc = rl_guest_fatal(c, "nvn", "the driver has no nvnSamplerInitialize");
    if (rc == RL_OK)
        rc = nvn_guest_call(c, mem, init, args, 2, &ok);
    if (rc != RL_OK)
        return (uint64_t)rc;
    c->x[0] = args[0];
    c->x[1] = args[1];
    nvn_sampler *s = (nvn_sampler *)nvn_obj_new(c->x[0], NVN_SAMPLER, sizeof *s);
    if (s)
        memcpy(s->builder_copy, mem + c->x[1], sizeof s->builder_copy);
    c->x[0] = nvn_obj_publish((nvn_obj *)s) != NULL;
    return nvn_ret(c);
}

/** @brief Register the same builder bytes SamplerInitialize saves, without creating a sampler object. */
uint64_t nvnh_nvnSamplerPoolRegisterSamplerBuilder(rl_ctx *c, const uint8_t *mem)
{
    return nvn_register_sampler(c, mem + c->x[2], 0);
}

/** @brief nvnSamplerFinalize(NVNsampler *). */
static void sampler_free(void *arg) { nvn_obj_free(nvn_obj_get((uint64_t)(uintptr_t)arg, NVN_SAMPLER)); }

uint64_t nvnh_nvnSamplerFinalize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    if (!nvn_async_narrow_drains()) {
        nvn_why_proc("nvnSamplerFinalize");
        nvn_async_drain();
    }
    nvn_async_defer("nvnSamplerFinalize", sampler_free, (void *)(uintptr_t)c->x[0]);
    return nvn_ret(c);
}

static void discard_table(bool sampler, uint64_t pool);

static uint64_t pool_init(rl_ctx *c, uint32_t kind)
{
    nvn_desc_pool *p = (nvn_desc_pool *)nvn_obj_new(c->x[0], kind, sizeof *p);
    if (p) {
        p->pool = c->x[1];
        p->offset = c->x[2];
        p->count = (int32_t)c->x[3];
        /* descriptors replay reads through the pool object (pool span waits): the whole memory pool */
        uint64_t msize = 0, mem0 = nvn_pool_memory(p->pool, &msize);
        if (mem0 && msize)
            nvn_span_indirect(NVN_IND_DESCRIPTORS, mem0, mem0 + msize);
        else
            nvn_span_indirect(NVN_IND_DESCRIPTORS, 0, UINT64_MAX);
        if (rl_cfg()->trace_os)
            rl_log(RL_LOG_INFO, "nvn", "%s pool 0x%llx: %d descriptors", kind == NVN_TEXTURE_POOL ? "texture" : "sampler",
                   (unsigned long long)c->x[0], p->count);
    }
    c->x[0] = nvn_obj_publish((nvn_obj *)p) != NULL;
    return nvn_ret(c);
}

/** @brief nvnTexturePoolInitialize(NVNtexturePool *, const NVNmemoryPool *, ptrdiff_t offset, int count): NVNboolean. */
uint64_t nvnh_nvnTexturePoolInitialize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return pool_init(c, NVN_TEXTURE_POOL);
}

/** @brief nvnSamplerPoolInitialize(NVNsamplerPool *, const NVNmemoryPool *, ptrdiff_t offset, int count): NVNboolean. */
uint64_t nvnh_nvnSamplerPoolInitialize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return pool_init(c, NVN_SAMPLER_POOL);
}

/** @brief nvnTexturePoolFinalize(NVNtexturePool *). */
uint64_t nvnh_nvnTexturePoolFinalize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    discard_table(false, c->x[0]);
    nvn_obj_free(nvn_obj_get(c->x[0], NVN_TEXTURE_POOL));
    return nvn_ret(c);
}

/** @brief nvnSamplerPoolFinalize(NVNsamplerPool *). */
uint64_t nvnh_nvnSamplerPoolFinalize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    discard_table(true, c->x[0]);
    nvn_obj_free(nvn_obj_get(c->x[0], NVN_SAMPLER_POOL));
    return nvn_ret(c);
}

/**
 * @brief The descriptor count a pool was initialized with, or 0 for a pool
 * relift does not know. The driver keeps that count at +16 of the pool and
 * returns it (verified: SDK 22.2.0 nvnTexturePoolGetSize and
 * nvnSamplerPoolGetSize are both ldr w0, [x0, #16]; ret).
 */
static uint64_t pool_size(rl_ctx *c, uint32_t kind)
{
    nvn_desc_pool *p = (nvn_desc_pool *)nvn_obj_get(c->x[0], kind);
    c->x[0] = p ? (uint32_t)p->count : 0;
    return nvn_ret(c);
}

/** @brief nvnTexturePoolGetSize(const NVNtexturePool *): int, the descriptor count. */
uint64_t nvnh_nvnTexturePoolGetSize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return pool_size(c, NVN_TEXTURE_POOL);
}

/** @brief nvnSamplerPoolGetSize(const NVNsamplerPool *): int, the descriptor count. */
uint64_t nvnh_nvnSamplerPoolGetSize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return pool_size(c, NVN_SAMPLER_POOL);
}

/**
 * @brief The memory pool and offset a descriptor pool was initialized with. The driver keeps them at +0 and +8 of
 * the pool object and returns them (SDK 16.2.0 and 22.2.0 getters, one load each); the layer's pool initialization
 * does not write the driver's object, so it answers from its own record.
 */
static uint64_t pool_field(rl_ctx *c, uint32_t kind, bool offset)
{
    nvn_desc_pool *p = (nvn_desc_pool *)nvn_obj_get(c->x[0], kind);
    c->x[0] = p ? (offset ? p->offset : p->pool) : 0;
    return nvn_ret(c);
}

/** @brief nvnTexturePoolGetMemoryPool(const NVNtexturePool *). */
uint64_t nvnh_nvnTexturePoolGetMemoryPool(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return pool_field(c, NVN_TEXTURE_POOL, false);
}

/** @brief nvnTexturePoolGetMemoryOffset(const NVNtexturePool *). */
uint64_t nvnh_nvnTexturePoolGetMemoryOffset(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return pool_field(c, NVN_TEXTURE_POOL, true);
}

/** @brief nvnSamplerPoolGetMemoryPool(const NVNsamplerPool *). */
uint64_t nvnh_nvnSamplerPoolGetMemoryPool(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return pool_field(c, NVN_SAMPLER_POOL, false);
}

/** @brief nvnSamplerPoolGetMemoryOffset(const NVNsamplerPool *). */
uint64_t nvnh_nvnSamplerPoolGetMemoryOffset(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return pool_field(c, NVN_SAMPLER_POOL, true);
}

/** @brief One descriptor table per guest pool. A handle's two indices select independent tables. */
typedef struct descriptor_table {
    struct descriptor_table *next;
    uint64_t pool;
    uint64_t *tex;
    struct sampler_slot {
        uint64_t address;
        bool present;
        uint8_t bytes[128];
    } *sampler;
    uint8_t (*view)[NVN_VIEW_KEPT];
    bool *image;
    nvn_tex_desc *desc;
    bool *has_desc;
    uint32_t ntex, nsampler;
} descriptor_table;

static descriptor_table *tables[2];
static uint64_t selected[2];
static uint64_t registration_gen[2] = { 1, 1 };

static void registration_changed(bool sampler)
{
    __atomic_add_fetch(&registration_gen[sampler], 1, __ATOMIC_RELEASE);
}


static struct {
    /* A switch can dirty the same slot repeatedly before the next bindless draw. */
    uint64_t textures[1u << 14], samplers[1u << 6];
    uint32_t first[2], end[2];
} reg;

/** @brief Called under reg_lock. Registration can precede the first selection of a pool. */
static descriptor_table *table_for(bool sampler, uint64_t pool, bool create)
{
    for (descriptor_table *p = tables[sampler]; p; p = p->next)
        if (p->pool == pool)
            return p;
    if (!create)
        return NULL;
    descriptor_table *p = calloc(1, sizeof *p);
    if (p) {
        p->pool = pool;
        p->next = tables[sampler];
        tables[sampler] = p;
    }
    return p;
}

static void *grow(void *a, size_t elem, uint32_t old, uint32_t cap)
{
    uint8_t *p = realloc(a, cap * elem);
    if (p)
        memset(p + (size_t)old * elem, 0, (size_t)(cap - old) * elem);
    return p;
}

static uint32_t cap_for(uint32_t have, uint32_t want)
{
    uint32_t cap = have ? have : 1024;
    while (cap < want)
        cap *= 2;
    return cap;
}

static bool tex_room(descriptor_table *table, uint32_t id)
{
    if (id < table->ntex)
        return true;
    uint32_t cap = cap_for(table->ntex, id + 1);
    uint64_t *t = grow(table->tex, sizeof *t, table->ntex, cap);
    if (t)
        table->tex = t;
    uint8_t (*v)[NVN_VIEW_KEPT] = grow(table->view, sizeof *v, table->ntex, cap);
    if (v)
        table->view = v;
    bool *im = grow(table->image, sizeof *im, table->ntex, cap);
    if (im)
        table->image = im;
    nvn_tex_desc *dd = grow(table->desc, sizeof *dd, table->ntex, cap);
    if (dd)
        table->desc = dd;
    bool *hd = grow(table->has_desc, sizeof *hd, table->ntex, cap);
    if (hd)
        table->has_desc = hd;
    if (!t || !v || !im || !dd || !hd)
        return false;
    table->ntex = cap;
    return true;
}

static pthread_mutex_t reg_lock = PTHREAD_MUTEX_INITIALIZER;

/** @brief Mark a physical slot for refresh on the next register-handle draw. Held under reg_lock. */
static void note_pending(bool sampler, uint32_t id)
{
    uint32_t word = id >> 6;
    (sampler ? reg.samplers : reg.textures)[word] |= 1ull << (id & 63);
    if (word < reg.first[sampler])
        reg.first[sampler] = word;
    if (word >= reg.end[sampler])
        reg.end[sampler] = word + 1;
}

static void dirty_table(bool sampler, descriptor_table *p)
{
    if (!p)
        return;
    for (uint32_t i = 0; i < (sampler ? p->nsampler : p->ntex); i++)
        if (sampler ? p->sampler[i].present : p->tex[i] != 0)
            note_pending(sampler, i);
}

void nvn_texset_select_pools(uint64_t texture_pool, uint64_t sampler_pool)
{
    /* Only replay selects tables. Registration reads the selection under the lock. */
    if (selected[0] == texture_pool && selected[1] == sampler_pool)
        return;
    if (NVN_OWNER("change the selected texture pools"))
        return;
    pthread_mutex_lock(&reg_lock);
    for (unsigned k = 0; k < 2; k++) {
        uint64_t pool = k ? sampler_pool : texture_pool;
        if (pool == selected[k])
            continue;
        /* Also clear slots present only in the previous pool. */
        dirty_table(k, table_for(k, selected[k], false));
        selected[k] = pool;
        registration_changed(k);
        dirty_table(k, table_for(k, pool, false));
    }
    nvn_valid_touch();
    nvn_texset_touch_rare();
    pthread_mutex_unlock(&reg_lock);
}

static void discard_table(bool sampler, uint64_t pool)
{
    pthread_mutex_lock(&reg_lock);
    descriptor_table **link = &tables[sampler];
    while (*link && (*link)->pool != pool)
        link = &(*link)->next;
    descriptor_table *p = *link;
    if (p) {
        if (pool == selected[sampler]) {
            dirty_table(sampler, p);
            nvn_valid_touch();
            nvn_texset_touch_rare();
        }
        *link = p->next;
        if (pool == selected[sampler])
            registration_changed(sampler);
        free(p->tex);
        free(p->sampler);
        free(p->view);
        free(p->image);
        free(p->desc);
        free(p->has_desc);
        free(p);
    }
    pthread_mutex_unlock(&reg_lock);
}

uint32_t nvn_tex_pending(bool sampler, uint32_t *ids, uint32_t max)
{
    pthread_mutex_lock(&reg_lock);
    uint64_t *bits = sampler ? reg.samplers : reg.textures;
    uint32_t n = 0, i = reg.first[sampler];
    while (i < reg.end[sampler] && n < max) {
        if (!bits[i]) {
            i++;
            continue;
        }
        ids[n++] = 64 * i + (uint32_t)__builtin_ctzll(bits[i]);
        bits[i] &= bits[i] - 1;
    }
    reg.first[sampler] = i;
    pthread_mutex_unlock(&reg_lock);
    return n;
}

bool nvn_tex_is_pending(uint32_t id)
{
    pthread_mutex_lock(&reg_lock);
    bool got = id < (1u << 20) && (reg.textures[id >> 6] & (1ull << (id & 63)));
    pthread_mutex_unlock(&reg_lock);
    return got;
}

static int snap_on = -1;

int nvn_tex_snapshot_on(void) { return snap_on < 0 ? 1 : snap_on; }

void nvn_tex_snapshot_force(int on) { snap_on = on; }

static _Thread_local uint64_t registration_reads;

uint64_t nvn_registration_reads(void) { return registration_reads; }

bool nvn_tex_registered_desc(uint32_t id, nvn_tex_desc *out)
{
    static _Thread_local struct tex_answer {
        uint64_t gen;
        uint32_t id;
        bool present;
        nvn_tex_desc desc;
    } answers[64];
    struct tex_answer *a = &answers[id & 63];
    if (a->id == id && a->gen == __atomic_load_n(&registration_gen[0], __ATOMIC_ACQUIRE)) {
        if (a->present)
            *out = a->desc;
        return a->present;
    }
    registration_reads++;
    pthread_mutex_lock(&reg_lock);
    descriptor_table *table = table_for(false, selected[0], false);
    bool got = table && id < table->ntex && table->tex[id] && table->has_desc[id];
    if (got)
        *out = table->desc[id];
    a->gen = __atomic_load_n(&registration_gen[0], __ATOMIC_RELAXED);
    a->id = id;
    a->present = got;
    if (got)
        a->desc = *out;
    pthread_mutex_unlock(&reg_lock);
    return got;
}

/** @brief One texture registration, taken on the game's thread and applied to the registry in queue order. */
typedef struct reg_job {
    uint32_t id;
    bool image, has_snap;
    uint64_t pool, tex;
    uint8_t view[NVN_VIEW_KEPT];
    nvn_tex_desc snap;
} reg_job;

/** @brief Each texture id's registration serial (nvn_tex_reg_serial), for all 2^20 ids a handle names; NULL until the first. */
static uint32_t *reg_serials;

/** @brief Moves id's registration serial, after the registry holds its new registration; the registry lock is held. */
static void reg_serial_bump(uint32_t id)
{
    uint32_t *s = __atomic_load_n(&reg_serials, __ATOMIC_ACQUIRE);
    if (!s) {
        s = calloc(1u << 20, sizeof *s);
        if (!s) {
            nvn_texset_touch_rare();
            return;
        }
        __atomic_store_n(&reg_serials, s, __ATOMIC_RELEASE);
    }
    __atomic_add_fetch(&s[id & 0xfffffu], 1, __ATOMIC_RELEASE);
}

uint32_t nvn_tex_reg_serial(uint32_t id)
{
    uint32_t *s = __atomic_load_n(&reg_serials, __ATOMIC_ACQUIRE);
    return s ? __atomic_load_n(&s[id & 0xfffffu], __ATOMIC_ACQUIRE) : 0;
}

/** @brief Applies a registration; false when out of memory. */
static bool reg_apply(const reg_job *j)
{
    uint32_t id = j->id;
    pthread_mutex_lock(&reg_lock);
    descriptor_table *table = table_for(false, j->pool, true);
    if (!table || id >= (1u << 20) || !tex_room(table, id)) {
        pthread_mutex_unlock(&reg_lock);
        return false;
    }
    /* the same texture object, view and kind registered again changes nothing a kept check read (RELIFT_NVN_GEN_CUTS) */
    bool same = table->tex[id] == j->tex && table->image[id] == j->image && !memcmp(table->view[id], j->view, sizeof j->view);
    if (same)
        nvn_valid_causes[5]++;
    if (!same || !nvn_gen_cuts_on())
        nvn_valid_touch_by(0);
    bool same_snap = same && table->has_desc[id] == j->has_snap &&
                     (!j->has_snap || !memcmp(&table->desc[id], &j->snap, sizeof j->snap));
    table->tex[id] = j->tex;
    memcpy(table->view[id], j->view, sizeof j->view);
    table->image[id] = j->image;
    table->has_desc[id] = j->has_snap;
    if (j->has_snap)
        table->desc[id] = j->snap;
    if (!same_snap)
        reg_serial_bump(id);
    if (selected[0] == j->pool) {
        if (!same_snap)
            registration_changed(false);
        note_pending(0, id);
    }
    pthread_mutex_unlock(&reg_lock);
    return true;
}

static void reg_job_run(void *arg)
{
    reg_job *j = arg;
    if (!reg_apply(j))
        rl_log(RL_LOG_ERROR, "nvn", "out of memory registering texture %u", j->id);
    free(j);
}

static bool tex_overlaps(const nvn_tex_desc *d, uint64_t lo, uint64_t hi)
{
    uint64_t storage = nvn_tex_storage(d);
    /* a texture whose storage is unknown may lie anywhere */
    return !storage || (storage < hi && lo < storage + d->size);
}

uint32_t *nvn_tex_ids_in(uint64_t lo, uint64_t hi, uint32_t *n)
{
    uint32_t cap = 64, k = 0;
    uint32_t *ids = malloc(cap * sizeof *ids);
    *n = UINT32_MAX;
    if (!ids)
        return NULL;
    pthread_mutex_lock(&reg_lock);
    /* The span walk can resume any queue, so include every pool that can name the id. */
    for (descriptor_table *table = tables[0]; table; table = table->next)
        for (uint32_t id = 0; id < table->ntex; id++) {
            if (!table->tex[id])
                continue;
            nvn_tex_desc d;
            bool in = table->has_desc[id] ? tex_overlaps(&table->desc[id], lo, hi)
                                       : !nvn_texture_desc(table->tex[id], &d) || tex_overlaps(&d, lo, hi);
            if (!in)
                continue;
            if (k == cap) {
                uint32_t *nv = realloc(ids, 2 * cap * sizeof *ids);
                if (!nv) {
                    pthread_mutex_unlock(&reg_lock);
                    free(ids);
                    return NULL;
                }
                ids = nv;
                cap *= 2;
            }
            ids[k++] = id;
        }
    pthread_mutex_unlock(&reg_lock);
    *n = k;
    return ids;
}

int nvn_tex_obj_in(uint64_t tex, uint64_t lo, uint64_t hi)
{
    nvn_tex_desc d;
    if (!tex || !nvn_texture_desc(tex, &d))
        return -1;
    return tex_overlaps(&d, lo, hi);
}

bool nvn_tex_reg_item(nvn_async_fn run, void *arg, uint32_t *id, uint64_t *tex, int *in, uint64_t lo, uint64_t hi)
{
    if (run != reg_job_run || !arg)
        return false;
    const reg_job *j = arg;
    *id = j->id;
    *tex = j->tex;
    *in = j->has_snap ? tex_overlaps(&j->snap, lo, hi) : 1;
    return true;
}

static int reg_queue_force = -1;

void nvn_reg_queued_force(int on) { reg_queue_force = on; }

/**
 * @brief Measuring switch RELIFT_NVN_REG_QUEUED=0: registrations wait for the render thread to be idle and apply at
 * once, as before they were queued.
 */
static bool reg_queued_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return reg_queue_force >= 0 ? reg_queue_force != 0 : nvn_flag_on("RELIFT_NVN_REG_QUEUED", &on, &is_ab);
}

/**
 * @brief A registration writes the pool entry the GPU reads when it runs later work: with the render thread on it is
 * an item of the render thread, behind the replays submitted before it, so they read the entry as it was and later
 * ones read it as written, as when the game's thread waited for the render thread to be idle first. With nothing
 * queued it applies at once. The game's thread goes on without waiting for the item.
 */
static uint64_t register_texture(rl_ctx *c, const uint8_t *mem, bool image)
{
    reg_job j = { .pool = c->x[0], .id = (uint32_t)c->x[1], .image = image, .tex = c->x[2] };
    /* the console's register copies the texture's descriptor into the pool entry: a later finalize or initialize of
     * the NVNtexture leaves what the id samples alone */
    j.has_snap = nvn_texture_desc(c->x[2], &j.snap);
    j.view[NVN_VIEW_BYTES] = c->x[3] != 0;
    if (c->x[3])
        nvn_view_take(mem, c->x[3], j.view);
    bool posted = false;
    if (reg_queued_on() && !nvn_async_on_worker() && nvn_async_pending() && nvn_render_thread_on() && nvn_async_enabled()) {
        reg_job *q = malloc(sizeof *q);
        if (q) {
            *q = j;
            posted = nvn_async_post_at("nvnTexturePoolRegisterTexture", reg_job_run, q);
            if (!posted)
                free(q);
        }
    }
    if (!posted) {
        if (!nvn_async_on_worker())
            nvn_async_drain();
        if (!reg_apply(&j))
            return (uint64_t)rl_guest_fatal(c, "nvn", "out of memory registering texture %u", j.id);
    }
    if (nvn_pool_log_on()) {
        nvn_tex_desc d;
        bool known = nvn_texture_desc(c->x[2], &d);
        rl_log(RL_LOG_INFO, "nvn-pool", "tex %s %u: texture 0x%llx storage 0x%llx format %u %ux%u", image ? "image" : "id",
               j.id, (unsigned long long)c->x[2],
               (unsigned long long)(known ? nvn_pool_memory(d.pool, NULL) + d.offset : 0), known ? d.format : 0,
               known ? d.width : 0, known ? d.height : 0);
    }
    return nvn_ret(c);
}

uint64_t nvn_tex_registered(uint32_t id, uint8_t view[NVN_VIEW_BYTES], bool *has_view, bool *image)
{
    nvn_lookups[3]++;
    pthread_mutex_lock(&reg_lock);
    descriptor_table *table = table_for(false, selected[0], false);
    uint64_t t = table && id < table->ntex ? table->tex[id] : 0;
    if (t) {
        memcpy(view, table->view[id], NVN_VIEW_BYTES);
        *has_view = table->view[id][NVN_VIEW_BYTES] != 0;
        *image = table->image[id];
    }
    pthread_mutex_unlock(&reg_lock);
    return t;
}

uint64_t nvn_sampler_address(uint32_t id)
{
    pthread_mutex_lock(&reg_lock);
    descriptor_table *table = table_for(true, selected[1], false);
    uint64_t addr = table && id < table->nsampler ? table->sampler[id].address : 0;
    pthread_mutex_unlock(&reg_lock);
    return addr;
}

bool nvn_sampler_registered(uint32_t id, uint8_t out[128])
{
    static _Thread_local struct sampler_answer {
        uint64_t gen;
        uint32_t id;
        bool present;
        uint8_t bytes[128];
    } answers[64];
    struct sampler_answer *a = &answers[id & 63];
    if (a->id == id && a->gen == __atomic_load_n(&registration_gen[1], __ATOMIC_ACQUIRE)) {
        if (a->present)
            memcpy(out, a->bytes, 128);
        return a->present;
    }
    registration_reads++;
    pthread_mutex_lock(&reg_lock);
    descriptor_table *table = table_for(true, selected[1], false);
    bool found = table && id < table->nsampler && table->sampler[id].present;
    if (found)
        memcpy(out, table->sampler[id].bytes, 128);
    a->gen = __atomic_load_n(&registration_gen[1], __ATOMIC_RELAXED);
    a->id = id;
    a->present = found;
    if (found)
        memcpy(a->bytes, out, 128);
    pthread_mutex_unlock(&reg_lock);
    return found;
}

/** @brief nvnTexturePoolRegisterTexture(const NVNtexturePool *, int id, const NVNtexture *, const NVNtextureView *). */
uint64_t nvnh_nvnTexturePoolRegisterTexture(rl_ctx *c, const uint8_t *mem)
{
    return register_texture(c, mem, false);
}

/** @brief nvnTexturePoolRegisterImage(const NVNtexturePool *, int id, const NVNtexture *, const NVNtextureView *). */
uint64_t nvnh_nvnTexturePoolRegisterImage(rl_ctx *c, const uint8_t *mem)
{
    return register_texture(c, mem, true);
}

static bool sampler_grow_fail;

void nvn_sampler_grow_fail_force(bool on)
{
    pthread_mutex_lock(&reg_lock);
    sampler_grow_fail = on;
    pthread_mutex_unlock(&reg_lock);
}

static bool sampler_apply(uint64_t pool, uint32_t id, const uint8_t builder[128], uint64_t address)
{
    pthread_mutex_lock(&reg_lock);
    descriptor_table *table = table_for(true, pool, true);
    if (table && id >= table->nsampler && id < (1u << 12)) {
        uint32_t cap = cap_for(table->nsampler, id + 1);
        struct sampler_slot *sm = sampler_grow_fail ? NULL : grow(table->sampler, sizeof *sm, table->nsampler, cap);
        if (sm) {
            table->sampler = sm;
            table->nsampler = cap;
        }
    }
    if (!table || id >= table->nsampler) {
        pthread_mutex_unlock(&reg_lock);
        return false;
    }
    table->sampler[id].address = address;
    table->sampler[id].present = builder != NULL;
    if (builder)
        memcpy(table->sampler[id].bytes, builder, 128);
    nvn_valid_touch_by(1);
    if (selected[1] == pool) {
        registration_changed(true);
        note_pending(1, id);
    }
    pthread_mutex_unlock(&reg_lock);
    return true;
}

uint64_t nvn_register_sampler(rl_ctx *c, const uint8_t builder[128], uint64_t address)
{
    if (!sampler_apply(c->x[0], (uint32_t)c->x[1], builder, address))
        return (uint64_t)rl_guest_fatal(c, "nvn", "cannot register sampler %u", (uint32_t)c->x[1]);
    return nvn_ret(c);
}

/** The worker must not dereference a guest builder or acquire a live sampler object. */
typedef struct sampler_reg_job {
    uint64_t pool, address;
    uint32_t id;
    bool present;
    uint8_t bytes[128];
} sampler_reg_job;

typedef struct queued_sampler_reg {
    sampler_reg_job job;
    uint64_t pc, link;
} queued_sampler_reg;

static void sampler_reg_run(void *arg)
{
    queued_sampler_reg *q = arg;
    const sampler_reg_job *j = &q->job;
    if (!sampler_apply(j->pool, j->id, j->present ? j->bytes : NULL, j->address)) {
        /* Report the call without borrowing its thread, scheduler state, or dispatch table. */
        rl_ctx diagnostic = { .x = { j->pool, j->id, j->address, [30] = q->link }, .pc = q->pc };
        rl_guest_fatal(&diagnostic, "nvn", "cannot register sampler %u", j->id);
        free(q);
        /* No guest thread runs the diagnostic context to deliver the pending process exit. */
        rl_process_exit(diagnostic.pend.code);
        return;
    }
    free(q);
}

/** @brief nvnSamplerPoolRegisterSampler(const NVNsamplerPool *, int id, const NVNsampler *). */
uint64_t nvnh_nvnSamplerPoolRegisterSampler(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    sampler_reg_job j = { .pool = c->x[0], .id = (uint32_t)c->x[1] };
    if (j.id >= (1u << 12))
        return (uint64_t)rl_guest_fatal(c, "nvn", "cannot register sampler %u", j.id);
    nvn_sampler *o = (nvn_sampler *)nvn_obj_acquire(c->x[2], NVN_SAMPLER);
    if (o) {
        j.present = true;
        j.address = c->x[2];
        memcpy(j.bytes, o->builder_copy, sizeof j.bytes);
        nvn_obj_release(&o->o);
    }
    if (reg_queued_on() && !nvn_async_on_worker() && nvn_async_pending() && nvn_render_thread_on() && nvn_async_enabled()) {
        queued_sampler_reg *q = malloc(sizeof *q);
        if (q) {
            q->job = j;
            q->pc = c->pc;
            q->link = c->x[30];
            if (nvn_async_post_at("nvnSamplerPoolRegisterSampler", sampler_reg_run, q))
                return nvn_ret(c);
            free(q);
        }
    }
    if (!nvn_async_on_worker())
        nvn_async_drain();
    return nvn_register_sampler(c, j.present ? j.bytes : NULL, j.address);
}

/** @brief The first level and layer a texture view selects (0 and 0 for no view), read through the driver's getters. */
static int view_base(rl_ctx *c, const uint8_t *mem, uint64_t view, uint32_t *level, uint32_t *layer)
{
    *level = *layer = 0;
    if (!view)
        return RL_OK;
    uint64_t sp = c->sp;
    c->sp = (sp - 32) & ~15ull;
    uint64_t out = c->sp, ok = 0;
    uint64_t a[3] = { view, out, out + 4 };
    int rc = nvn_driver_call(c, mem, "nvnTextureViewGetLevels", a, 3, &ok);
    if (rc == RL_OK && (ok & 0xff))
        *level = rl_ld32(mem, out);
    uint64_t b[3] = { view, out + 8, out + 12 };
    if (rc == RL_OK)
        rc = nvn_driver_call(c, mem, "nvnTextureViewGetLayers", b, 3, &ok);
    if (rc == RL_OK && (ok & 0xff))
        *layer = rl_ld32(mem, out + 8);
    c->sp = sp;
    return rc;
}

/* The offset is relative to texture storage, not the memory pool. */
static uint64_t view_offset(rl_ctx *c, const uint8_t *mem, bool builder)
{
    uint64_t object = c->x[0], view = c->x[1];
    nvn_tex_desc d;
    if (builder) {
        int rc = read_storage(c, mem, object, &d, NULL, NULL);
        if (rc != RL_OK)
            return (uint64_t)rc;
    } else if (!nvn_texture_desc(object, &d)) {
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnTextureGetViewOffset on 0x%llx, not a texture",
                                        (unsigned long long)object);
    }
    uint32_t level, layer;
    int rc = view_base(c, mem, view, &level, &layer);
    if (rc != RL_OK)
        return (uint64_t)rc;
    uint32_t layers = d.target == TARGET_3D ? 1 : d.target == TARGET_CUBEMAP ? 6 : d.depth ? d.depth : 1;
    if (level >= NVN_TEX_MAX_LEVELS || level >= (d.levels ? d.levels : 1) || layer >= layers)
        return (uint64_t)rl_guest_fatal(c, "nvn", "view level %u layer %u outside texture layout", level, layer);
    c->x[0] = d.level_offset[level] + d.layer_stride * layer;
    return nvn_ret(c);
}

uint64_t nvnh_nvnTextureBuilderGetViewOffset(rl_ctx *c, const uint8_t *mem) { return view_offset(c, mem, true); }
uint64_t nvnh_nvnTextureGetViewOffset(rl_ctx *c, const uint8_t *mem) { return view_offset(c, mem, false); }

static uint64_t texels(rl_ctx *c, const uint8_t *mem, bool write, bool strided, const char *proc)
{
    nvn_tex_desc d;
    uint64_t tex = c->x[0], view = c->x[1], region = c->x[2], data = c->x[3];
    uint64_t row_pitch = strided ? c->x[4] : 0, slice_pitch = strided ? c->x[5] : 0;
    if (!nvn_texture_desc(tex, &d))
        return (uint64_t)rl_guest_fatal(c, "nvn", "%s on 0x%llx, not a texture", proc, (unsigned long long)tex);
    uint32_t level, layer;
    int rc = view_base(c, mem, view, &level, &layer);
    if (rc != RL_OK)
        return (uint64_t)rc;
    nvn_region r;
    nvn_guest_view guest = nvn_guest(mem);
    if (!nvn_guest_access(guest, region, sizeof r, RL_VM_R))
        return (uint64_t)rl_guest_fatal(c, "nvn", "%s: unreadable copy region", proc);
    memcpy(&r, mem + region, sizeof r);
    uint64_t storage = nvn_tex_storage(&d), absolute;
    uint32_t bpb, bw, bh;
    if (!storage || !nvn_guest_range(guest, storage, d.size, &absolute) ||
        !nvn_tex_format(d.format, &bpb, &bw, &bh) || level >= NVN_TEX_MAX_LEVELS ||
        level >= (d.levels ? d.levels : 1) || r.x < 0 || r.y < 0 || r.z < 0 ||
        r.width < 0 || r.height < 0 || r.depth < 0)
        goto invalid;
    if (!r.width || !r.height || !r.depth)
        return nvn_ret(c);
    uint64_t bytes = (uint64_t)div_up((uint32_t)r.width, bw) * bpb;
    uint32_t rows = div_up((uint32_t)r.height, bh), slices = (uint32_t)r.depth;
    if (!row_pitch)
        row_pitch = bytes;
    if (row_pitch < bytes || row_pitch > UINT64_MAX / rows)
        goto invalid;
    if (!slice_pitch)
        slice_pitch = row_pitch * rows;
    uint64_t used = (rows - 1) * row_pitch + bytes;
    if (slices > 1 && (slice_pitch < used || slice_pitch > (UINT64_MAX - used) / (slices - 1)))
        goto invalid;
    uint64_t span = (slices - 1) * slice_pitch + used;
    if (!nvn_guest_access(guest, data, span, write ? RL_VM_R : RL_VM_W))
        goto invalid;
    if (d.target == TARGET_3D) {
        if (layer || !nvn_tex_guest_transfer(&d, mem, storage, level, 0, &r, data, write, row_pitch, slice_pitch))
            goto invalid;
    } else {
        uint32_t layers = d.target == TARGET_CUBEMAP ? 6 : d.depth ? d.depth : 1;
        uint64_t first = (uint64_t)layer + (uint32_t)r.z;
        if (first + slices > layers)
            goto invalid;
        nvn_region one = r;
        one.z = 0;
        one.depth = 1;
        for (uint32_t z = 0; z < slices; ++z)
            if (!nvn_tex_guest_transfer(&d, mem, storage, level, (uint32_t)first + z, &one,
                                        data + z * slice_pitch, write, row_pitch, slice_pitch))
                goto invalid;
    }
    if (write) {
        nvn_mark_dirty(guest, storage, d.size);
    } else if (row_pitch == bytes && slice_pitch == used) {
        nvn_mark_dirty(guest, data, span);
    } else {
        for (uint32_t z = 0; z < slices; ++z)
            for (uint32_t y = 0; y < rows; ++y)
                nvn_mark_dirty(guest, data + z * slice_pitch + y * row_pitch, bytes);
    }
    return nvn_ret(c);
invalid:
    return (uint64_t)rl_guest_fatal(c, "nvn", "%s: invalid region %d,%d,%d %dx%dx%d or strides at level %u layer %u of texture 0x%llx",
                                    proc, r.x, r.y, r.z, r.width, r.height, r.depth, level, layer,
                                    (unsigned long long)tex);
}

uint64_t nvnh_nvnTextureWriteTexels(rl_ctx *c, const uint8_t *mem)
{
    return texels(c, mem, true, false, "nvnTextureWriteTexels");
}

uint64_t nvnh_nvnTextureWriteTexelsStrided(rl_ctx *c, const uint8_t *mem)
{
    return texels(c, mem, true, true, "nvnTextureWriteTexelsStrided");
}

uint64_t nvnh_nvnTextureReadTexels(rl_ctx *c, const uint8_t *mem)
{
    return texels(c, mem, false, false, "nvnTextureReadTexels");
}

uint64_t nvnh_nvnTextureReadTexelsStrided(rl_ctx *c, const uint8_t *mem)
{
    return texels(c, mem, false, true, "nvnTextureReadTexelsStrided");
}

/** @brief nvnTextureFlushTexels(const NVNtexture *, const NVNtextureView *, const NVNcopyRegion *): the storage is guest memory. */
uint64_t nvnh_nvnTextureFlushTexels(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return nvn_ret(c);
}

/** @brief nvnTextureInvalidateTexels(const NVNtexture *, const NVNtextureView *, const NVNcopyRegion *). */
uint64_t nvnh_nvnTextureInvalidateTexels(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return nvn_ret(c);
}

bool nvn_copy_plan_of(const nvn_region *sr, const nvn_region *dr, uint32_t flags, uint32_t sb, uint32_t sw, uint32_t sh,
                      uint32_t db, uint32_t dw, uint32_t dh, bool same_aspect, bool color, nvn_copy_plan *out,
                      const char **why)
{
    memset(out, 0, sizeof *out);
    const uint32_t known = NVN_COPY_LINEAR_FILTER | NVN_COPY_MIRROR_X | NVN_COPY_MIRROR_Y | NVN_COPY_MIRROR_Z;
    if (flags & ~known) {
        *why = "flags";
        return false;
    }
    bool texel_blocks = sw == 1 && sh == 1;
    bool mx = texel_blocks && (flags & NVN_COPY_MIRROR_X), my = texel_blocks && (flags & NVN_COPY_MIRROR_Y);
    bool same = sr->width == dr->width && sr->height == dr->height && sr->depth == dr->depth &&
                sb == db && sw == dw && sh == dh && same_aspect;
    if (same && !mx && !my) {
        out->texel_copy = true;
        return true;
    }
    if (!texel_blocks || dw != 1 || dh != 1 || !same_aspect) {
        *why = "formats";
        return false;
    }
    out->src[0][0] = mx ? sr->x + sr->width : sr->x;
    out->src[1][0] = mx ? sr->x : sr->x + sr->width;
    out->src[0][1] = my ? sr->y + sr->height : sr->y;
    out->src[1][1] = my ? sr->y : sr->y + sr->height;
    out->dst[0][0] = dr->x;
    out->dst[0][1] = dr->y;
    out->dst[1][0] = dr->x + dr->width;
    out->dst[1][1] = dr->y + dr->height;
    out->linear = (flags & NVN_COPY_LINEAR_FILTER) && color;
    return true;
}
bool nvn_copy_reinterprets(uint32_t sf, uint32_t df)
{
    if ((sf == NVN_FORMAT_DEPTH32F) == (df == NVN_FORMAT_DEPTH32F))
        return false;
    uint32_t other = sf == NVN_FORMAT_DEPTH32F ? df : sf, bpb, bw, bh;
    return other != 50 && other != 53 && other != 54 && nvn_tex_format(other, &bpb, &bw, &bh) && bpb == 4 &&
           bw == 1 && bh == 1;
}

#ifdef NVN_SPEC_CHECK
uint64_t nvn_spec_registry(void)
{
    uint64_t h = 0;
    pthread_mutex_lock(&reg_lock);
    SNAP(selected);
    SNAP_ARRAY(reg_serials, 1u << 20);
    pthread_mutex_unlock(&reg_lock);
    return h;
}
#endif
