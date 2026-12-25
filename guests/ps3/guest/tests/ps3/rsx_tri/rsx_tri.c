/**
 * @file rsx_tri.c
 * @brief relift's RSX draw test (MIT): one 1280x720 frame cleared to a background colour, a flat-coloured triangle
 * drawn from a vertex array (float positions, unsigned normalized byte colours) with a vertex program and a fragment
 * program, and a quad drawn from a 16-bit index array with a second fragment program whose constant the PPU patches in
 * the microcode in RSX memory; then a flip. The PPU reads three pixels back after the draws into
 * /dev_hdd0/tmp/rsx_tri.txt; the test also checks the presented frame.
 */

#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <rsx/rsx.h>
#include <sysutil/video.h>

#include "flat_fpo.h"
#include "tint_fpo.h"
#include "tri_vpo.h"

#define CB_SIZE 0x10000
#define HOST_SIZE (1024 * 1024)

typedef struct vertex {
    float pos[3];
    u8 colour[4];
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

static u32 swap_halves(float f)
{
    u32 v;
    memcpy(&v, &f, 4);
    return v << 16 | v >> 16;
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
    rsxSetClearColor(ctx, 0x00204080);
    rsxClearSurface(ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A);

    f32 scale[4] = {w * 0.5f, h * -0.5f, 0.5f, 0.0f}, bias[4] = {w * 0.5f, h * 0.5f, 0.5f, 0.0f};
    rsxSetViewport(ctx, 0, 0, w, h, 0.0f, 1.0f, scale, bias);
    rsxSetScissor(ctx, 0, 0, w, h);
    rsxSetDepthTestEnable(ctx, GCM_FALSE);
    rsxSetCullFaceEnable(ctx, GCM_FALSE);
    rsxSetBlendEnable(ctx, GCM_FALSE);

    vertex *v = rsxMemalign(128, 7 * sizeof(vertex));
    u16 *idx = rsxMemalign(128, 4 * sizeof(u16));
    if (!v || !idx)
        return 5;
    const vertex init[7] = {
        {{-0.5f, -0.5f, 0.0f}, {255, 128, 64, 255}},
        {{0.5f, -0.5f, 0.0f}, {255, 128, 64, 255}},
        {{0.0f, 0.5f, 0.0f}, {255, 128, 64, 255}},
        {{-0.9f, 0.7f, 0.0f}, {0, 0, 0, 255}},
        {{-0.7f, 0.7f, 0.0f}, {0, 0, 0, 255}},
        {{-0.7f, 0.9f, 0.0f}, {0, 0, 0, 255}},
        {{-0.9f, 0.9f, 0.0f}, {0, 0, 0, 255}},
    };
    memcpy(v, init, sizeof init);
    const u16 quad[4] = {3, 4, 5, 6};
    memcpy(idx, quad, sizeof quad);

    rsxVertexProgram *vpo = (rsxVertexProgram *)tri_vpo;
    rsxFragmentProgram *flat = (rsxFragmentProgram *)flat_fpo, *tint = (rsxFragmentProgram *)tint_fpo;
    void *vp_ucode;
    u32 vp_size, flat_off, tint_off;
    rsxVertexProgramGetUCode(vpo, &vp_ucode, &vp_size);
    if (!fragment_copy(flat, &flat_off))
        return 6;
    u8 *tint_ucode = fragment_copy(tint, &tint_off);
    if (!tint_ucode)
        return 7;
    rsxProgramConst *c = rsxFragmentProgramGetConst(tint, "tint");
    u32 n = 0;
    const u32 *at = c ? rsxFragmentProgramGetConstOffsets(tint, c, &n) : NULL;
    if (!at || !n)
        return 8;
    const float colour[4] = {0.0f, 1.0f, 1.0f, 1.0f};
    for (u32 i = 0; i < n; i++)
        for (int k = 0; k < 4; k++) {
            u32 word = swap_halves(colour[k]);
            memcpy(tint_ucode + at[i] + 4 * k, &word, 4);
        }

    s32 pos = rsxVertexProgramGetAttribIndex(vpo, "position"), col = rsxVertexProgramGetAttribIndex(vpo, "colour");
    if (pos < 0 || col < 0)
        return 9;
    u32 voff = 0, ioff = 0;
    rsxAddressToOffset(&v[0].pos, &voff);
    rsxBindVertexArrayAttrib(ctx, (u8)pos, 0, voff, sizeof(vertex), 3, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    rsxAddressToOffset(&v[0].colour, &voff);
    rsxBindVertexArrayAttrib(ctx, (u8)col, 0, voff, sizeof(vertex), 4, GCM_VERTEX_DATA_TYPE_U8, GCM_LOCATION_RSX);
    rsxLoadVertexProgram(ctx, vpo, vp_ucode);
    rsxLoadFragmentProgramLocation(ctx, flat, flat_off, GCM_LOCATION_RSX);
    rsxDrawVertexArray(ctx, GCM_TYPE_TRIANGLES, 0, 3);
    rsxLoadFragmentProgramLocation(ctx, tint, tint_off, GCM_LOCATION_RSX);
    rsxAddressToOffset(idx, &ioff);
    rsxDrawIndexArray(ctx, GCM_TYPE_QUADS, ioff, 4, GCM_INDEX_TYPE_16B, GCM_LOCATION_RSX);

    gcmResetFlipStatus();
    if (gcmSetFlip(ctx, 0) != 0)
        return 10;
    rsxFlushBuffer(ctx);
    gcmSetWaitFlip(ctx);
    while (gcmGetFlipStatus() != 0)
        usleep(200);
    rsxFinish(ctx, 1);
    put("background %08x triangle %08x\n", buffer[100 * w + 1000] & 0x00FFFFFF, buffer[400 * w + 640] & 0x00FFFFFF);
    put("quad %08x size %u\n", buffer[72 * w + 128] & 0x00FFFFFF, w);

    FILE *fp = fopen("/dev_hdd0/tmp/rsx_tri.txt", "wb");
    if (!fp)
        return 11;
    fwrite(out, 1, out_len, fp);
    fclose(fp);
    return 0;
}
