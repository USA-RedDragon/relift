/** @file gxgnm.c
 *  @brief Flipper's ordered triangle sink on PS4, using opengnm.
 *
 * The pulling vertex shader and TEV interpreter are compiled by opengnm-psbc.
 * Color and depth live in R32_UINT storage images. Draw groups only run
 * together when their conservative 8x8 tile bounds are disjoint. Copies,
 * clears and CPU access wait for the submitted commands before touching EFB.
 */
#include "ps4host.h"
#include "gxcopy.h"
#include "gxkeys.h"
#include "gxvk.h"

#include <gnm.h>
#include <math.h>
#include <orbis/libkernel.h>
#include <pm4/sid.h>
#include <pm4/amdgfxregs.h>
#include <stdlib.h>
#include <string.h>

#define W RL_GXVK_EFB_W
#define H RL_GXVK_EFB_H
#define EFB_BYTES ((size_t)W * H * 4)

#define ARENA_LEN (48u << 20) /* garlic: DCBs, shaders, regs, vertices, textures */
#define EFBMEM_LEN (8u << 20) /* EFB colour + depth images */
#define LOWLEN (256u << 10)   /* descriptor tables below 4 GiB */
#define TABLE 832u            /* 13 bindings x 64 B: 0 regs, 1-8 maps, 9/10 EFB, 11 PE feedback, 12 vertices */
#define DCB_LEN (128u << 10)
#define TILES_X (W / 8)
#define TILES_Y (H / 8)

static uint8_t *g_mem1;
static size_t g_mem1_size;
static int g_up, g_dead;
static off_t g_arena_dm, g_efb_dm, g_low_dm;
static uint8_t *g_arena, *g_efbmem, *g_low;
static size_t g_arena_off, g_arena_mark, g_low_off;
static uint32_t *efb_c, *efb_z;
static GnmTexture g_efb_tex[2];
static uint64_t g_seq;
static GnmVsShader *g_vs;
static GnmPsShader *g_uber;
static GnmCommandBuffer g_cb;
static void *g_dcb;
static int g_open; /* a DCB is being recorded */
static volatile uint64_t *g_label;
static uint32_t *g_feedback;
static uint8_t g_tiles[TILES_Y][TILES_X];
static struct {
    uint64_t id;
    GnmTexture t;
} g_texc[64];
static unsigned g_ntex;

void ps4_gx_set_mem1(uint8_t *m, size_t n)
{
    g_mem1 = m;
    g_mem1_size = n;
}

static _Noreturn void fail(const char *what, int code)
{
    ps4_say("gnm: FAIL %s\n", what);
    ps4_stop(code);
}

static void *dmap(off_t *dm, size_t len, size_t align, int type, void *want)
{
    int r = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), len, align, type, dm);
    if (r) {
        ps4_say("gnm: alloc direct %zu rc %x\n", len, r);
        return NULL;
    }
    void *p = want;
    r = sceKernelMapDirectMemory(&p, len,
                                 ORBIS_KERNEL_PROT_CPU_READ | ORBIS_KERNEL_PROT_CPU_RW |
                                     ORBIS_KERNEL_PROT_GPU_READ | ORBIS_KERNEL_PROT_GPU_WRITE,
                                 0, *dm, align);
    if (r || (want && p != want)) {
        ps4_say("gnm: map direct %zu rc %x at %p (want %p)\n", len, r, p, want);
        if (!r)
            sceKernelMunmap(p, len);
        sceKernelReleaseDirectMemory(*dm, len);
        *dm = 0;
        return NULL;
    }
    return p;
}

static void *arena(size_t n, size_t align)
{
    size_t o = (g_arena_off + align - 1) & ~(align - 1);
    if (o + n > ARENA_LEN)
        return NULL;
    g_arena_off = o + n;
    return g_arena + o;
}

static void *low_table(void)
{
    if (g_low_off + TABLE > LOWLEN)
        return NULL;
    void *p = g_low + g_low_off;
    g_low_off += TABLE;
    return p;
}

static int low_valid(void) { return g_low && (uintptr_t)g_low + LOWLEN - 1 <= UINT32_MAX; }

/* Keep mutable stage registers and their trailing semantic tables in host
 * memory. Place the instructions at a 256-byte aligned GPU address. */
static void *load_shader(const unsigned char *data, size_t len, GnmShaderType type)
{
    GnmShaderMetadata meta;
    if (sceGnmShaderBinaryGetMetadata(data, len, &meta) || meta.type != type || !meta.shadercodesize ||
        meta.numinputusageslots != 1 ||
        !(type == GNM_SHADER_VERTEX ? meta.numexportsemantics : meta.numinputsemantics))
        fail("shader metadata", 96);
    void *code = arena(meta.shadercodesize, 256);
    if (!code)
        fail("shader arena", 96);
    void *stage = malloc(meta.stagesize);
    if (!stage)
        fail("shader memory", 96);
    memcpy(code, meta.shadercode, meta.shadercodesize);
    memcpy(stage, meta.stage, meta.stagesize);
    if (type == GNM_SHADER_VERTEX)
        sceGnmVsRegsSetAddress(&((GnmVsShader *)stage)->registers, code);
    else
        sceGnmPsRegsSetAddress(&((GnmPsShader *)stage)->registers, code);
    return stage;
}

static int make_efb(int i, uint32_t *p)
{
    GnmDataFormat fmt = GNM_DATA_FORMAT_INIT(GNM_IMG_DATA_FORMAT_32, GNM_IMG_NUM_FORMAT_UINT, GNM_CHAN_X,
                                             GNM_CHAN_CONSTANT0, GNM_CHAN_CONSTANT0, GNM_CHAN_CONSTANT1);
    GnmTextureCreateInfo t = {.format = fmt,
                              .texturetype = GNM_TEXTURE_2D,
                              .width = W,
                              .height = H,
                              .depth = 1,
                              .pitch = W,
                              .nummiplevels = 1,
                              .numslices = 1,
                              .numfragments = 1,
                              .tilemodehint = GNM_TM_DISPLAY_LINEAR_ALIGNED,
                              .mingpumode = sceGnmGpuMode()};
    if (sceGnmCreateTexture(&g_efb_tex[i], &t))
        return -1;
    uint64_t n = 0;
    uint32_t al = 0;
    if (sceGnmTexCalcByteSize(&n, &al, &g_efb_tex[i]) || sceGnmTexGetPitch(&g_efb_tex[i]) != W ||
        n > EFB_BYTES + 65536)
        return -1;
    sceGnmTexSetBaseAddress(&g_efb_tex[i], p);
    sceGnmTexSetMemoryType(&g_efb_tex[i], GNM_MEMORY_CACHE_COHERENT, false);
    return sceGnmTexGetBaseAddress(&g_efb_tex[i]) == p ? 0 : -1;
}

static void up(void)
{
    if (g_up)
        return;
    g_up = 1;
    size_t avail = 0;
    /* the OpenOrbis header declares the out parameters as values; the kernel takes pointers */
    typedef int32_t (*avail_fn)(off_t, off_t, size_t, off_t *, size_t *);
    off_t where = 0;
    int r = ((avail_fn)(void *)sceKernelAvailableDirectMemorySize)(0, sceKernelGetDirectMemorySize(), 0, &where,
                                                                   &avail);
    if (r || avail < (size_t)(ARENA_LEN + EFBMEM_LEN + LOWLEN) + (64u << 20))
        fail("direct memory budget", 92);
    g_arena = dmap(&g_arena_dm, ARENA_LEN, 64 << 10, ORBIS_KERNEL_WC_GARLIC, NULL);
    g_efbmem = dmap(&g_efb_dm, EFBMEM_LEN, 64 << 10, ORBIS_KERNEL_WB_ONION, NULL);
    if (!g_arena || !g_efbmem)
        fail("direct map", 93);
    const uintptr_t hints[] = {0x60000000, 0x90000000, 0xc0000000, 0x10000000};
    for (unsigned i = 0; i < 4 && !g_low; i++)
        g_low = dmap(&g_low_dm, LOWLEN, LOWLEN, ORBIS_KERNEL_WC_GARLIC, (void *)hints[i]);
    if (!low_valid())
        fail("low descriptor arena", 94);
    efb_c = (uint32_t *)g_efbmem;
    efb_z = (uint32_t *)(g_efbmem + EFB_BYTES + 65536);
    for (size_t i = 0; i < (size_t)W * H; i++)
        efb_c[i] = 0, efb_z[i] = 0xffffffu;
    if (make_efb(0, efb_c) || make_efb(1, efb_z))
        fail("efb images", 95);
    g_label = arena(64, 64);
    g_label[0] = 0;
    g_feedback = arena(256, 256);
    memset(g_feedback, 0, 256);

    g_vs = load_shader(gx_vs, gx_vs_len, GNM_SHADER_VERTEX);
    g_uber = load_shader(gx_uber_frag, gx_uber_frag_len, GNM_SHADER_PIXEL);
    g_arena_mark = g_arena_off; /* everything below stays for the run */
}

/* ---- command recording ---- */
static void open_dcb(void)
{
    if (g_open)
        return;
    if (!g_dcb)
        g_dcb = arena(DCB_LEN, 256);
    if (!g_dcb)
        fail("dcb arena", 97);
    g_cb = sceGnmCmdInit(g_dcb, DCB_LEN, NULL, NULL);
    sceGnmDrawCmdInitDefaultHardwareState(&g_cb);
    GnmDbRenderControl db = {0};
    GnmDepthStencilControl ds = {0};
    sceGnmDrawCmdSetDbRenderControl(&g_cb, &db);
    sceGnmDrawCmdSetDepthStencilControl(&g_cb, &ds);
    GnmPrimitiveSetup setup = {.cullmode = GNM_CULL_NONE,
                               .frontface = GNM_FACE_CCW,
                               .frontmode = GNM_FILL_SOLID,
                               .backmode = GNM_FILL_SOLID,
                               .provokemode = GNM_PROVOKINGVTX_FIRST};
    sceGnmDrawCmdSetPrimitiveSetup(&g_cb, &setup);
    sceGnmDrawCmdSetRenderTargetMask(&g_cb, 0);
    GnmViewportTransformControl transform = {
        .scalex = 1,
        .scaley = 1,
        .scalez = 1,
        .offsetx = 1,
        .offsety = 1,
        .offsetz = 1,
        .invertw = 1,
    };
    sceGnmDrawCmdSetViewportTransformControl(&g_cb, &transform);
    GnmSetViewportInfo vp = {.dmin = 0, .dmax = 1, .scale = {2048, -2048, 1}, .offset = {0, 0, 0}};
    sceGnmDrawCmdSetViewport(&g_cb, 0, &vp);
    sceGnmDrawCmdSetHwScreenOffset(&g_cb, 0, 0);
    sceGnmDrawCmdSetGuardBands(&g_cb, 4, 4, 1, 1);
    sceGnmDrawCmdSetVsShader(&g_cb, &g_vs->registers, 0);
    sceGnmDrawCmdSetPrimitiveType(&g_cb, GNM_PT_TRILIST);
    g_open = 1;
}

static int room(unsigned dw) { return g_open && (size_t)(g_cb.cmdptr - g_cb.beginptr) + dw + 64 < DCB_LEN / 4; }

/* submit the recorded DCB and wait for it (bounded); transient memory stays allocated */
static void submit_wait(void)
{
    if (!g_open)
        return;
    g_seq++;
    uint32_t *release = g_cb.cmdptr;
    sceGnmDrawCmdEventWriteEop(&g_cb, GNM_CACHE_FLUSH_TS, (uint64_t)g_label, GNM_DATA_SEL_SEND_DATA64, g_seq);
    /* The EFB is a pair of shader storage images, not render targets.
     * The helper emits only EVENT_TYPE and EVENT_INDEX. Release shader
     * writes and invalidate both texture levels before the CPU sees the
     * fence and reads/clears the EFB or reuses texture upload storage. */
    if (g_cb.cmdptr - release != 6 || ((release[0] >> 8) & 255) != PKT3_EVENT_WRITE_EOP)
        fail("missing EFB release", 105);
    release[1] |= EVENT_TC_WB_ACTION_ENA | EVENT_TC_ACTION_ENA | EVENT_TCL1_ACTION_ENA;
    GnmCommandBufferValidationInfo info = {0};
    if (sceGnmCmdValidate(&g_cb, &info))
        fail("dcb validate", 98);
    if (!low_valid())
        fail("low arena moved", 94);
    uint32_t size = (uint32_t)(g_cb.cmdptr - g_cb.beginptr) * 4;
    void *base = g_dcb;
    __asm__ volatile("sfence" ::: "memory");
    int r = sceGnmSubmitCommandBuffers(1, &base, &size, NULL, NULL);
    g_open = 0;
    if (r) {
        ps4_say("gnm: submit %x\n", r);
        fail("submit", 99);
    }
    unsigned spins = 0;
    while (*g_label != g_seq) {
        if (++spins > 200000) {
            g_dead = 1;
            ps4_say("gnm: fence timeout seq %llu label %llu\n", (unsigned long long)g_seq,
                    (unsigned long long)*g_label);
            fail("fence timeout", 100);
        }
        if (spins > 1000)
            sceKernelUsleep(10);
    }
    sceGnmSubmitDone();
}

/* submit, wait, and free all transient memory */
static void flush(void)
{
    if (!g_open)
        return;
    submit_wait();
    g_dcb = NULL;
    g_arena_off = g_arena_mark;
    g_low_off = 0;
    g_ntex = 0;
    memset(g_tiles, 0, sizeof g_tiles);
}

static void barrier(void)
{
    memset(g_tiles, 0, sizeof g_tiles);
    /* EFB color and depth are pixel-shader storage images. No CB or DB
     * writes are involved. Drain only the producer stage, then make the
     * writes visible to the next pixel shader with the same full acquire.
     * Keep the CPU-visible EOP release in submit_wait unchanged. */
    if (g_cb.endptr - g_cb.cmdptr < 9)
        fail("PE barrier capacity", 105);
    *g_cb.cmdptr++ = PKT3(PKT3_EVENT_WRITE, 0, 0);
    *g_cb.cmdptr++ = EVENT_TYPE(V_028A90_PS_PARTIAL_FLUSH) | EVENT_INDEX(4);
    uint32_t *acquire = g_cb.cmdptr;
    sceGnmDrawCmdWaitGraphicsWrite(&g_cb, 0);
    /* EFB image loads must see preceding pixel shader stores, including
     * non-volatile lines. The helper only targets volatile entries. */
    if (g_cb.cmdptr - acquire != 7 || ((acquire[0] >> 8) & 255) != PKT3_ACQUIRE_MEM)
        fail("missing EFB acquire", 105);
    acquire[1] &= ~(S_0301F0_TCL1_VOL_ACTION_ENA(1) | S_0301F0_TC_VOL_ACTION_ENA(1));
    acquire[1] |= S_0301F0_TCL1_ACTION_ENA(1) | S_0301F0_TC_ACTION_ENA(1) | S_0301F0_TC_WB_ACTION_ENA(1);
}

/* ---- resources ---- */
static int buf_desc(uint8_t *table, int binding, const void *p, size_t n)
{
    GnmBuffer v = sceGnmCreateConstBuffer((void *)p, n);
    v.stride = 0;
    v.numrecords = n;
    if (sceGnmBufGetBaseAddress(&v) != p)
        return -1;
    memcpy(table + 64 * binding, &v, sizeof v);
    return 0;
}

static const void *upload(const void *src, size_t n)
{
    void *p = arena(n, 256);
    if (!p)
        return NULL;
    memcpy(p, src, n);
    return p;
}

static int tex_desc(const rlfl_map *m, GnmTexture *out)
{
    for (unsigned i = 0; i < g_ntex; i++)
        if (g_texc[i].id == m->id) {
            *out = g_texc[i].t;
            return 0;
        }
    unsigned levels = m->levels ? m->levels : 1;
    GnmDataFormat fmt = GNM_DATA_FORMAT_INIT(GNM_IMG_DATA_FORMAT_8_8_8_8, GNM_IMG_NUM_FORMAT_UNORM, GNM_CHAN_X,
                                             GNM_CHAN_Y, GNM_CHAN_Z, GNM_CHAN_W);
    GnmTextureCreateInfo t = {.format = fmt,
                              .texturetype = GNM_TEXTURE_2D,
                              .width = m->width,
                              .height = m->height,
                              .depth = 1,
                              .pitch = 0,
                              .nummiplevels = levels,
                              .numslices = 1,
                              .numfragments = 1,
                              .tilemodehint = GNM_TM_DISPLAY_LINEAR_ALIGNED,
                              .mingpumode = sceGnmGpuMode()};
    /* opengnm only sets selected bitfields; stack bits would extend the VRAM address. */
    GnmTexture tex = {0};
    if (sceGnmCreateTexture(&tex, &t))
        return -1;
    uint64_t total = 0;
    uint32_t al = 0;
    if (sceGnmTexCalcByteSize(&total, &al, &tex))
        return -1;
    uint8_t *p = arena(total, al < 256 ? 256 : al);
    if (!p)
        return -2;
    GpaTextureInfo info = sceGnmTexBuildInfo(&tex);
    const uint8_t *src = m->rgba;
    for (unsigned l = 0; l < levels; l++) {
        uint32_t w = m->width >> l, h = m->height >> l;
        if (!w)
            w = 1;
        if (!h)
            h = 1;
        uint64_t sz = 0, off = 0;
        if (sceGpaComputeSurfaceSizeOffset(&sz, &off, &info, l, 0))
            return -1;
        uint32_t pitch = (uint32_t)(sz / 4 / h);
        if (pitch < w || off + sz > total)
            return -1;
        for (uint32_t y = 0; y < h; y++)
            memcpy(p + off + (size_t)y * pitch * 4, src + (size_t)y * w * 4, (size_t)w * 4);
        src += (size_t)w * h * 4;
    }
    sceGnmTexSetBaseAddress(&tex, p);
    if (sceGnmTexGetBaseAddress(&tex) != p)
        return -1;
    if (g_ntex < 64) {
        g_texc[g_ntex].id = m->id;
        g_texc[g_ntex].t = tex;
        g_ntex++;
    }
    *out = tex;
    return 0;
}

static int user_table(GnmShaderStage stage, const GnmInputUsageSlot *u, unsigned count, void *table)
{
    if (count != 1 || u->usagetype != GNM_SHINPUTUSAGE_PTR_INDIRECTRESOURCETABLE || u->startregister > 14) {
        ps4_say("gnm: stage %d usage slots %u type %u reg %u unsupported\n", stage, count,
                count ? u->usagetype : 0, count ? u->startregister : 0);
        return -1;
    }
    /* 64-bit pointer into SGPR reg, reg+1: the program reads the low word (high = 0: table below 4 GiB) */
    sceGnmDrawCmdSetPointerUserData(&g_cb, stage, u->startregister, table);
    return 0;
}

/* marks the triangle's tiles; returns 1 if one was already marked since the last barrier */
static int mark(const float *v, int sx0, int sy0, int sx1, int sy1)
{
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int k = 0; k < 3; k++) {
        float x = v[k * RLFL_VERTEX_FLOATS] * 2048.0f, y = -v[k * RLFL_VERTEX_FLOATS + 1] * 2048.0f;
        x0 = fminf(x0, x);
        x1 = fmaxf(x1, x);
        y0 = fminf(y0, y);
        y1 = fmaxf(y1, y);
    }
    int a = (int)floorf(x0) - 1, b = (int)ceilf(x1) + 1, c = (int)floorf(y0) - 1, d = (int)ceilf(y1) + 1;
    if (a < sx0)
        a = sx0;
    if (c < sy0)
        c = sy0;
    if (b > sx1 - 1)
        b = sx1 - 1;
    if (d > sy1 - 1)
        d = sy1 - 1;
    if (a > b || c > d)
        return -1; /* nothing to draw */
    int hit = 0;
    for (int ty = c / 8; ty <= d / 8; ty++)
        for (int tx = a / 8; tx <= b / 8; tx++)
            hit |= g_tiles[ty][tx];
    if (hit)
        return 1;
    for (int ty = c / 8; ty <= d / 8; ty++)
        for (int tx = a / 8; tx <= b / 8; tx++)
            g_tiles[ty][tx] = 1;
    return 0;
}

static int g_sc[4];

static void emit_state(void)
{
    sceGnmDrawCmdSetPsShader(&g_cb, &g_uber->registers);
    GnmPixelInputSemantic flat = *sceGnmPsShaderInputSemanticTable(g_uber);
    flat.isflatshaded = 1;
    sceGnmDrawCmdSetPsInputUsage(&g_cb, sceGnmVsShaderExportSemanticTable(g_vs), 1, &flat, 1);
    sceGnmDrawCmdSetScreenScissor(&g_cb, g_sc[0], g_sc[1], g_sc[2], g_sc[3]);
}

/* the DCB or the descriptor tables are full mid-draw: submit what is recorded, wait, reuse both, re-emit the state
 */
static void split(void)
{
    submit_wait();
    g_low_off = 0;
    /* The pending group is already marked but will be recorded into the new
     * DCB. Keep its hazards until the next barrier or complete flush. */
    open_dcb();
    emit_state();
}

static int draw_group(const uint8_t *base_table, const float *verts, uint32_t first, uint32_t count)
{
    if (!room(96))
        split();
    uint8_t *table = low_table();
    if (!table) {
        split();
        table = low_table();
    }
    if (!table)
        return -1;
    memcpy(table, base_table, TABLE);
    if (buf_desc(table, 12, verts + (size_t)first * RLFL_VERTEX_FLOATS, (size_t)count * RLFL_VERTEX_FLOATS * 4))
        return -2;
    if (user_table(GNM_STAGE_PS, sceGnmPsShaderInputUsageSlotTable(g_uber), g_uber->common.numinputusageslots,
                   table))
        return -3;
    if (user_table(GNM_STAGE_VS, sceGnmVsShaderInputUsageSlotTable(g_vs), g_vs->common.numinputusageslots, table))
        return -3;
    sceGnmDrawCmdDrawIndexAuto(&g_cb, count);
    return 0;
}

void ps4_gx_draw(const rlfl_draw *d)
{
    if (!d->vertex_count)
        return;
    if (d->prim != RLFL_TRIANGLES)
        fail("non-triangle draw", 101);
    up();
    uint32_t ntri = d->vertex_count / 3;
    size_t regs_bytes = (size_t)d->regs_words * 4;
    size_t need = regs_bytes + (size_t)d->vertex_count * RLFL_VERTEX_FLOATS * 4 + 4096;
    for (int m = 0; m < RLFL_MAPS; m++)
        if (d->maps[m].used)
            need += (size_t)d->maps[m].width * d->maps[m].height * 4 * 2 + 65536;
    if (g_open && (g_arena_off + need + DCB_LEN > ARENA_LEN || g_low_off + 4 * TABLE > LOWLEN || !room(256))) {
        flush();
    }
    open_dcb();
    if (g_arena_off + need > ARENA_LEN)
        fail("draw exceeds arena", 101);
    uint8_t base_table[TABLE];
    memset(base_table, 0, sizeof base_table);
    const void *regs = upload(d->regs, regs_bytes);
    const float *verts = upload(d->vertices, (size_t)d->vertex_count * RLFL_VERTEX_FLOATS * 4);
    if (!regs || !verts || buf_desc(base_table, 0, regs, regs_bytes))
        fail("upload", 101);
    for (int m = 0; m < RLFL_MAPS; m++) {
        if (!d->maps[m].used)
            continue;
        GnmTexture t;
        int r = tex_desc(&d->maps[m], &t);
        if (r) {
            ps4_say("gnm: texture %d (%ux%u l%u) rc %d\n", m, d->maps[m].width, d->maps[m].height,
                    d->maps[m].levels, r);
            fail("texture", 102);
        }
        memcpy(base_table + 64 * (1 + m), &t, sizeof t);
    }
    memcpy(base_table + 64 * 9, &g_efb_tex[0], sizeof g_efb_tex[0]);
    memcpy(base_table + 64 * 10, &g_efb_tex[1], sizeof g_efb_tex[1]);
    if (buf_desc(base_table, 11, g_feedback, 64))
        fail("feedback desc", 105);
    int sx0 = (int)d->scissor[0], sy0 = (int)d->scissor[1], sx1 = (int)d->scissor[2], sy1 = (int)d->scissor[3];
    if (sx0 < 0)
        sx0 = 0;
    if (sy0 < 0)
        sy0 = 0;
    if (sx1 > W)
        sx1 = W;
    if (sy1 > H)
        sy1 = H;
    if (sx0 >= sx1 || sy0 >= sy1)
        return;
    g_sc[0] = sx0;
    g_sc[1] = sy0;
    g_sc[2] = sx1;
    g_sc[3] = sy1;
    emit_state();
    uint32_t first = 0, t;
    for (t = 0; t < ntri; t++) {
        int r = mark(d->vertices + (size_t)t * 3 * RLFL_VERTEX_FLOATS, sx0, sy0, sx1, sy1);
        if (r <= 0)
            continue;
        if (t > first && (r = draw_group(base_table, verts, first * 3, (t - first) * 3))) {
            ps4_say("gnm: group rc %d\n", r);
            fail("group", 103);
        }
        barrier();
        mark(d->vertices + (size_t)t * 3 * RLFL_VERTEX_FLOATS, sx0, sy0, sx1, sy1);
        first = t;
    }
    int rg;
    if (ntri > first && (rg = draw_group(base_table, verts, first * 3, (ntri - first) * 3))) {
        ps4_say("gnm: group rc %d\n", rg);
        fail("group", 103);
    }
}

/* ---- copies, clears, peeks ---- */
static void pack_clear(uint32_t fmt, uint32_t rgba_abgr, uint32_t *word, uint32_t *mask, int color, int alpha)
{
    /* clear_rgba is A<<24 | B<<16 | G<<8 | R. */
    uint32_t R = rgba_abgr & 255, G = rgba_abgr >> 8 & 255, B = rgba_abgr >> 16 & 255, A = rgba_abgr >> 24;
    if (fmt == 1) {
        *word = (R >> 2) << 18 | (G >> 2) << 12 | (B >> 2) << 6 | A >> 2;
        *mask = (color ? 0xFFFFC0u : 0) | (alpha ? 0x3Fu : 0);
    } else if (fmt == 2) {
        *word = (R >> 3) << 11 | (G >> 2) << 5 | B >> 3;
        *mask = color ? 0xFFFFu : 0;
    } else {
        *word = R << 16 | G << 8 | B;
        *mask = color ? 0xFFFFFFu : 0;
    }
}

void ps4_gx_copy(const rlfl_copy *c)
{
    up();
    flush();
    int rx = (int)c->src[0], ry = (int)c->src[1], rwid = (int)c->src[2], rh = (int)c->src[3];
    if (rx < 0)
        rx = 0;
    if (ry < 0)
        ry = 0;
    if (rx + rwid > W)
        rwid = W - rx;
    if (ry + rh > H)
        rh = H - ry;
    int write_ram = g_mem1 && c->stride && rwid > 0 && rh > 0;
    unsigned top = write_ram && !(c->clamp & 1) && ry > 0;
    unsigned bottom = write_ram && !(c->clamp & 2) && (unsigned)(ry + rh) < H;
    if (write_ram) {
        unsigned rows = rh + top + bottom;
        uint32_t *words = malloc((size_t)rwid * rows * 4);
        if (!words)
            fail("copy malloc", 104);
        const uint32_t *srcimg = c->depth ? efb_z : efb_c;
        for (unsigned yy = 0; yy < rows; yy++) {
            int sy = ry - (int)top + (int)yy;
            memcpy(words + (size_t)yy * rwid, srcimg + (size_t)sy * W + rx, (size_t)rwid * 4);
        }
        gx_memory mem = {.bytes = g_mem1, .size = g_mem1_size};
        gx_source src = {(const uint8_t *)words, (uint32_t)rwid, (uint32_t)rh, top, bottom, c};
        if (c->to_texture)
            gx_texture_copy(mem, &src);
        else
            gx_display_copy(mem, &src);
        free(words);
    }
    if (c->clear_color || c->clear_alpha || c->clear_z) {
        uint32_t word, mask;
        pack_clear(c->pixel_format, c->clear_rgba, &word, &mask, c->clear_color, c->clear_alpha);
        uint32_t z = c->clear_zvalue & 0xffffff;
        for (int yy = ry; yy < ry + rh; yy++) {
            uint32_t *pc = efb_c + (size_t)yy * W, *pz = efb_z + (size_t)yy * W;
            for (int xx = rx; xx < rx + rwid; xx++) {
                if (mask)
                    pc[xx] = (pc[xx] & ~mask) | (word & mask);
                if (c->clear_z)
                    pz[xx] = z;
            }
        }
    }
}

void ps4_gx_sync(void) { flush(); }

/* The interpreter does not implement PE counters or bounding-box feedback. */
void ps4_gx_feedback(uint32_t reg, uint32_t v)
{
    (void)reg;
    (void)v;
}
uint16_t ps4_gx_pe_read(uint32_t off)
{
    (void)off;
    return 0;
}

uint32_t ps4_gx_efb(uint32_t zc, const rl_gc_efb *op)
{
    up();
    flush();
    if (op->x >= W || op->y >= H)
        return 0;
    size_t i = (size_t)op->y * W + op->x;
    if (op->depth) {
        if (op->write)
            efb_z[i] = op->value & 0xffffff;
        return efb_z[i];
    }
    uint32_t fmt = zc & 7;
    if (op->write) {
        uint32_t v = op->value, R = v >> 16 & 255, G = v >> 8 & 255, B = v & 255, A = v >> 24, word, mask;
        pack_clear(fmt, A << 24 | B << 16 | G << 8 | R, &word, &mask, 1, 1);
        efb_c[i] = word;
        return op->value;
    }
    uint8_t p[4];
    gx_efb_rgba(efb_c[i], fmt, p);
    return (uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}

void ps4_gx_release(void)
{
    if (g_dead) {
        ps4_say("gnm: GPU work may be in flight: direct memory left mapped (close the app to retire it)\n");
        return;
    }
    g_open = 0; /* recorded, never submitted: nothing in flight */
    free(g_uber);
    g_uber = NULL;
    free(g_vs);
    g_vs = NULL;
    if (g_low) {
        sceKernelMunmap(g_low, LOWLEN);
        sceKernelReleaseDirectMemory(g_low_dm, LOWLEN);
        g_low = NULL;
    }
    if (g_efbmem) {
        sceKernelMunmap(g_efbmem, EFBMEM_LEN);
        sceKernelReleaseDirectMemory(g_efb_dm, EFBMEM_LEN);
        g_efbmem = NULL;
    }
    if (g_arena) {
        sceKernelMunmap(g_arena, ARENA_LEN);
        sceKernelReleaseDirectMemory(g_arena_dm, ARENA_LEN);
        g_arena = NULL;
    }
    g_dcb = NULL;
    g_arena_mark = g_arena_off = g_low_off = g_ntex = 0;
    memset(g_tiles, 0, sizeof g_tiles);
    efb_c = efb_z = NULL;
    g_up = 0;
}
