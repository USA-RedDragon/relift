/**
 * @file rsx_tex.c
 * @brief relift's RSX texture test (MIT): one 1280x720 frame cleared to a background colour and four quads, each
 * textured with nearest filtering and clamped coordinates: a swizzled 4x4 A8R8G8B8 texture, a linear 8x2 A8R8G8B8
 * texture with a pitch wider than its rows sampled through texture unit 3 with a projective lookup, a DXT1 8x8 texture
 * of four solid blocks, and a swizzled 4x2 R5G6B5 texture; then a flip. Quad edges and texel edges fall on pixel
 * edges, so every pixel of the frame has one exact colour. The PPU reads four pixels back after the draws into
 * /dev_hdd0/tmp/rsx_tex.txt; the test also checks every pixel of the presented frame.
 */

#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <rsx/rsx.h>
#include <sysutil/video.h>

#include "proj_fpo.h"
#include "quad_vpo.h"
#include "tex_fpo.h"

#define CB_SIZE 0x10000
#define HOST_SIZE (1024 * 1024)

typedef struct vertex {
    float pos[3];
    float uv[4];
} vertex;

static char out[1024];
static unsigned out_len;

static void put(const char *fmt, unsigned a, unsigned b)
{
    int n = snprintf(out + out_len, sizeof out - out_len, fmt, a, b);
    if (n > 0 && (unsigned)n < sizeof out - out_len)
        out_len += (unsigned)n;
}

static void *fragment_copy(rsxFragmentProgram *fp, u32 *offset)
{
    void *ucode;
    u32 size;
    rsxFragmentProgramGetUCode(fp, &ucode, &size);
    void *p = rsxMemalign(64, size);
    if (!p)
        return NULL;
    memcpy(p, ucode, size);
    if (rsxAddressToOffset(p, offset) != 0)
        return NULL;
    return p;
}

/** @brief The element index of texel (x, y) in a swizzled w by h texture: x and y bits interleaved from bit 0. */
static u32 swizzle(u32 x, u32 y, u32 w, u32 h)
{
    u32 off = 0, bit = 0;
    for (u32 m = 1; m < w || m < h; m <<= 1) {
        if (m < w)
            off |= (x & m ? 1u : 0u) << bit++;
        if (m < h)
            off |= (y & m ? 1u : 0u) << bit++;
    }
    return off;
}

/** @brief One quad from window rectangle x0,y0 to x1,y1 (pixels, y down) with texture coordinates 0 to q. */
static void quad(vertex *v, float x0, float y0, float x1, float y1, float q)
{
    const float c[4][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}, t[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int i = 0; i < 4; i++) {
        v[i].pos[0] = c[i][0] / 640.0f - 1.0f;
        v[i].pos[1] = 1.0f - c[i][1] / 360.0f;
        v[i].pos[2] = 0.0f;
        v[i].uv[0] = t[i][0] * q;
        v[i].uv[1] = t[i][1] * q;
        v[i].uv[2] = 0.0f;
        v[i].uv[3] = q;
    }
}

static void texture(gcmContextData *ctx, u8 unit, u8 format, u32 w, u32 h, u32 pitch, u32 offset)
{
    gcmTexture t;
    memset(&t, 0, sizeof t);
    t.format = format;
    t.mipmap = 1;
    t.dimension = GCM_TEXTURE_DIMS_2D;
    t.cubemap = GCM_FALSE;
    t.remap = (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_B_SHIFT) |
              (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_G_SHIFT) |
              (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_R_SHIFT) |
              (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_A_SHIFT) |
              (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_B_SHIFT) |
              (GCM_TEXTURE_REMAP_COLOR_G << GCM_TEXTURE_REMAP_COLOR_G_SHIFT) |
              (GCM_TEXTURE_REMAP_COLOR_R << GCM_TEXTURE_REMAP_COLOR_R_SHIFT) |
              (GCM_TEXTURE_REMAP_COLOR_A << GCM_TEXTURE_REMAP_COLOR_A_SHIFT);
    t.width = (u16)w;
    t.height = (u16)h;
    t.depth = 1;
    t.location = GCM_LOCATION_RSX;
    t.pitch = pitch;
    t.offset = offset;
    rsxInvalidateTextureCache(ctx, GCM_INVALIDATE_TEXTURE);
    rsxLoadTexture(ctx, unit, &t);
    rsxTextureControl(ctx, unit, GCM_TRUE, 0 << 8, 12 << 8, GCM_TEXTURE_MAX_ANISO_1);
    rsxTextureFilter(ctx, unit, 0, GCM_TEXTURE_NEAREST, GCM_TEXTURE_NEAREST, GCM_TEXTURE_CONVOLUTION_QUINCUNX);
    rsxTextureWrapMode(ctx, unit, GCM_TEXTURE_CLAMP_TO_EDGE, GCM_TEXTURE_CLAMP_TO_EDGE, GCM_TEXTURE_CLAMP_TO_EDGE, 0,
                       GCM_TEXTURE_ZFUNC_LESS, 0);
}

int main(void)
{
    gcmContextData *ctx = NULL;
    void *host = memalign(1024 * 1024, HOST_SIZE);
    if (rsxInit(&ctx, CB_SIZE, HOST_SIZE, host) != 0 || !ctx)
        return 1;
    videoState state;
    videoResolution res;
    if (videoGetState(VIDEO_PRIMARY, 0, &state) != 0 || videoGetResolution(state.displayMode.resolution, &res) != 0)
        return 2;
    videoConfiguration vc;
    memset(&vc, 0, sizeof vc);
    vc.resolution = state.displayMode.resolution;
    vc.format = VIDEO_BUFFER_FORMAT_XRGB;
    vc.pitch = res.width * 4;
    if (videoConfigure(VIDEO_PRIMARY, &vc, NULL, 0) != 0)
        return 3;
    gcmSetFlipMode(GCM_FLIP_VSYNC);

    u32 w = res.width, h = res.height, pitch = w * 4, offset = 0;
    if (w != 1280 || h != 720)
        return 4;
    u32 *buffer = rsxMemalign(64, pitch * h);
    if (!buffer || rsxAddressToOffset(buffer, &offset) != 0)
        return 4;
    gcmSetDisplayBuffer(0, offset, pitch, w, h);

    gcmSurface s;
    memset(&s, 0, sizeof s);
    s.colorFormat = GCM_SURFACE_X8R8G8B8;
    s.colorTarget = GCM_SURFACE_TARGET_0;
    for (int i = 0; i < GCM_MAX_MRT_COUNT; i++) {
        s.colorLocation[i] = GCM_LOCATION_RSX;
        s.colorOffset[i] = offset;
        s.colorPitch[i] = 64;
    }
    s.colorPitch[0] = pitch;
    s.depthFormat = GCM_SURFACE_ZETA_Z24S8;
    s.depthLocation = GCM_LOCATION_RSX;
    s.depthOffset = 0;
    s.depthPitch = 64;
    s.type = GCM_SURFACE_TYPE_LINEAR;
    s.antiAlias = GCM_SURFACE_CENTER_1;
    s.width = w;
    s.height = h;
    rsxSetSurface(ctx, &s);
    rsxSetColorMask(ctx, GCM_COLOR_MASK_R | GCM_COLOR_MASK_G | GCM_COLOR_MASK_B | GCM_COLOR_MASK_A);
    rsxSetClearColor(ctx, 0x00102030);
    rsxClearSurface(ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A);

    f32 scale[4] = {w * 0.5f, h * -0.5f, 0.5f, 0.0f}, bias[4] = {w * 0.5f, h * 0.5f, 0.5f, 0.0f};
    rsxSetViewport(ctx, 0, 0, w, h, 0.0f, 1.0f, scale, bias);
    rsxSetScissor(ctx, 0, 0, w, h);
    rsxSetDepthTestEnable(ctx, GCM_FALSE);
    rsxSetCullFaceEnable(ctx, GCM_FALSE);
    rsxSetBlendEnable(ctx, GCM_FALSE);

    u32 *swz = rsxMemalign(128, 4 * 16);
    u8 *lin = rsxMemalign(128, 64 * 2);
    u8 *dxt = rsxMemalign(128, 8 * 4);
    u8 *r565 = rsxMemalign(128, 2 * 8);
    vertex *v = rsxMemalign(128, 16 * sizeof(vertex));
    if (!swz || !lin || !dxt || !r565 || !v)
        return 5;
    for (u32 y = 0; y < 4; y++)
        for (u32 x = 0; x < 4; x++)
            swz[swizzle(x, y, 4, 4)] = 0xFF0000C0u | (0x10u + 0x40u * x) << 16 | (0x10u + 0x40u * y) << 8;
    memset(lin, 0xEE, 64 * 2);
    for (u32 y = 0; y < 2; y++)
        for (u32 x = 0; x < 8; x++) {
            u8 *p = lin + 64 * y + 4 * x;
            p[0] = 0xFF;
            p[1] = (u8)(0x20 * x);
            p[2] = (u8)(0x30 + 0x80 * y);
            p[3] = 0x55;
        }
    const u16 solid[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
    for (u32 b = 0; b < 4; b++) {
        u8 *p = dxt + 8 * b;
        p[0] = p[2] = (u8)solid[b];
        p[1] = p[3] = (u8)(solid[b] >> 8);
        p[4] = p[5] = p[6] = p[7] = 0;
    }
    for (u32 y = 0; y < 2; y++)
        for (u32 x = 0; x < 4; x++) {
            u16 c = (u16)((8 * x + 3) << 11 | (32 * y + 11) << 5 | (31 - 8 * x));
            u8 *p = r565 + 2 * swizzle(x, y, 4, 2);
            p[0] = (u8)(c >> 8);
            p[1] = (u8)c;
        }
    quad(v, 64, 64, 320, 320, 1.0f);
    quad(v + 4, 384, 64, 640, 128, 2.0f);
    quad(v + 8, 704, 64, 832, 192, 1.0f);
    quad(v + 12, 384, 256, 640, 384, 1.0f);

    rsxVertexProgram *vpo = (rsxVertexProgram *)quad_vpo;
    rsxFragmentProgram *tex = (rsxFragmentProgram *)tex_fpo, *proj = (rsxFragmentProgram *)proj_fpo;
    void *vp_ucode;
    u32 vp_size, tex_off, proj_off;
    rsxVertexProgramGetUCode(vpo, &vp_ucode, &vp_size);
    if (!fragment_copy(tex, &tex_off) || !fragment_copy(proj, &proj_off))
        return 6;
    s32 tex_unit = rsxFragmentProgramGetAttribIndex(tex, "tex"), proj_unit = rsxFragmentProgramGetAttribIndex(proj, "tex");
    if (tex_unit != 0 || proj_unit != 3)
        return 7;
    s32 pos = rsxVertexProgramGetAttribIndex(vpo, "position"), uv = rsxVertexProgramGetAttribIndex(vpo, "uv");
    if (pos < 0 || uv < 0)
        return 8;
    u32 voff = 0, swz_off = 0, lin_off = 0, dxt_off = 0, r565_off = 0;
    rsxAddressToOffset(swz, &swz_off);
    rsxAddressToOffset(lin, &lin_off);
    rsxAddressToOffset(dxt, &dxt_off);
    rsxAddressToOffset(r565, &r565_off);
    rsxAddressToOffset(&v[0].pos, &voff);
    rsxBindVertexArrayAttrib(ctx, (u8)pos, 0, voff, sizeof(vertex), 3, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    rsxAddressToOffset(&v[0].uv, &voff);
    rsxBindVertexArrayAttrib(ctx, (u8)uv, 0, voff, sizeof(vertex), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    rsxLoadVertexProgram(ctx, vpo, vp_ucode);

    rsxLoadFragmentProgramLocation(ctx, tex, tex_off, GCM_LOCATION_RSX);
    texture(ctx, 0, GCM_TEXTURE_FORMAT_A8R8G8B8 | GCM_TEXTURE_FORMAT_SWZ, 4, 4, 0, swz_off);
    rsxDrawVertexArray(ctx, GCM_TYPE_QUADS, 0, 4);
    texture(ctx, 0, GCM_TEXTURE_FORMAT_DXT1 | GCM_TEXTURE_FORMAT_LIN, 8, 8, 16, dxt_off);
    rsxDrawVertexArray(ctx, GCM_TYPE_QUADS, 8, 4);
    texture(ctx, 0, GCM_TEXTURE_FORMAT_R5G6B5 | GCM_TEXTURE_FORMAT_SWZ, 4, 2, 0, r565_off);
    rsxDrawVertexArray(ctx, GCM_TYPE_QUADS, 12, 4);
    rsxTextureControl(ctx, 0, GCM_FALSE, 0 << 8, 12 << 8, GCM_TEXTURE_MAX_ANISO_1);
    rsxLoadFragmentProgramLocation(ctx, proj, proj_off, GCM_LOCATION_RSX);
    texture(ctx, 3, GCM_TEXTURE_FORMAT_A8R8G8B8 | GCM_TEXTURE_FORMAT_LIN, 8, 2, 64, lin_off);
    rsxDrawVertexArray(ctx, GCM_TYPE_QUADS, 4, 4);

    gcmResetFlipStatus();
    if (gcmSetFlip(ctx, 0) != 0)
        return 10;
    rsxFlushBuffer(ctx);
    gcmSetWaitFlip(ctx);
    while (gcmGetFlipStatus() != 0)
        usleep(200);
    rsxFinish(ctx, 1);
    put("background %08x swizzled %08x\n", buffer[10 * w + 10] & 0x00FFFFFF, buffer[200 * w + 160] & 0x00FFFFFF);
    put("linear %08x dxt1 %08x\n", buffer[100 * w + 600] & 0x00FFFFFF, buffer[150 * w + 800] & 0x00FFFFFF);
    put("r5g6b5 %08x size %u\n", buffer[300 * w + 450] & 0x00FFFFFF, w);

    FILE *fp = fopen("/dev_hdd0/tmp/rsx_tex.txt", "wb");
    if (!fp)
        return 11;
    fwrite(out, 1, out_len, fp);
    fclose(fp);
    return 0;
}
