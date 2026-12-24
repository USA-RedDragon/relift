/**
 * @file rsx_clear.c
 * @brief relift's RSX command path test (MIT): two display buffers in RSX
 * local memory, three frames each cleared to a known colour and flipped, the
 * third colour set through a FIFO call into a subroutine that returns, many
 * NOPs so the command buffer wraps (the firmware callback), a reference value and a backend label
 * written by the RSX, and what the PPU reads back in
 * /dev_hdd0/tmp/rsx_clear.txt.
 */

#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <rsx/rsx.h>
#include <sysutil/video.h>

#define CB_SIZE 0x10000
#define HOST_SIZE (1024 * 1024)
#define SUB_OFFSET 0x80000
#define LABEL 64

static const u32 colours[3] = {0x00FF0000, 0x0000FF00, 0x002040C0};

static char out[2048];
static unsigned out_len;

static void put(const char *fmt, unsigned a, unsigned b)
{
    int n = snprintf(out + out_len, sizeof out - out_len, fmt, a, b);
    if (n > 0 && (unsigned)n < sizeof out - out_len)
        out_len += (unsigned)n;
}

static void wait_flip(void)
{
    while (gcmGetFlipStatus() != 0)
        usleep(200);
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

    u32 pitch = res.width * 4, offset[2], depth_offset = 0;
    u32 *buffer[2];
    for (int i = 0; i < 2; i++) {
        buffer[i] = rsxMemalign(64, pitch * res.height);
        if (!buffer[i] || rsxAddressToOffset(buffer[i], &offset[i]) != 0)
            return 4;
        gcmSetDisplayBuffer(i, offset[i], pitch, res.width, res.height);
    }
    u32 *depth = rsxMemalign(64, pitch * res.height);
    if (!depth || rsxAddressToOffset(depth, &depth_offset) != 0)
        return 5;

    u32 *sub = (u32 *)((char *)host + SUB_OFFSET), sub_offset = 0;
    if (rsxAddressToOffset(sub, &sub_offset) != 0)
        return 6;
    sub[0] = (1 << 18) | 0x1d90;
    sub[1] = colours[2];
    sub[2] = 0x00020000;

    gcmSurface s;
    memset(&s, 0, sizeof s);
    s.colorFormat = GCM_SURFACE_X8R8G8B8;
    s.colorTarget = GCM_SURFACE_TARGET_0;
    for (int i = 0; i < GCM_MAX_MRT_COUNT; i++) {
        s.colorLocation[i] = GCM_LOCATION_RSX;
        s.colorOffset[i] = offset[0];
        s.colorPitch[i] = 64;
    }
    s.colorPitch[0] = pitch;
    s.depthFormat = GCM_SURFACE_ZETA_Z24S8;
    s.depthLocation = GCM_LOCATION_RSX;
    s.depthOffset = depth_offset;
    s.depthPitch = pitch;
    s.type = GCM_SURFACE_TYPE_LINEAR;
    s.antiAlias = GCM_SURFACE_CENTER_1;
    s.width = res.width;
    s.height = res.height;

    for (int f = 0; f < 3; f++) {
        s.colorOffset[0] = offset[f & 1];
        rsxSetSurface(ctx, &s);
        rsxSetColorMask(ctx, GCM_COLOR_MASK_R | GCM_COLOR_MASK_G | GCM_COLOR_MASK_B | GCM_COLOR_MASK_A);
        if (f == 2)
            rsxSetCallCommand(ctx, sub_offset);
        else
            rsxSetClearColor(ctx, colours[f]);
        rsxSetClearDepthStencil(ctx, 0xFFFFFF00);
        rsxClearSurface(ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A | GCM_CLEAR_Z | GCM_CLEAR_S);
        gcmResetFlipStatus();
        if (gcmSetFlip(ctx, f & 1) != 0)
            return 7;
        rsxFlushBuffer(ctx);
        gcmSetWaitFlip(ctx);
        wait_flip();
        put("frame %u buffer %u", (unsigned)f, (unsigned)(f & 1));
        put(" pixel %08x depth %08x\n", buffer[f & 1][res.width * (res.height / 2) + res.width / 2] & 0x00FFFFFF,
            depth[7]);
    }

    for (int i = 0; i < 40; i++)
        rsxSetNopCommand(ctx, 512);
    rsxSetWriteBackendLabel(ctx, LABEL, 0x12345678);
    rsxFinish(ctx, 7);
    gcmControlRegister volatile *ctrl = gcmGetControlRegister();
    vu32 *label = (vu32 *)gcmGetLabelAddress(LABEL);
    put("ref %u label %08x\n", ctrl->ref, *label);
    put("size %ux%u\n", res.width, res.height);
    u32 cur = 0;
    rsxAddressToOffset(ctx->current, &cur);
    put("wrapped %u current %05x\n", cur < CB_SIZE / 2, cur);

    FILE *fp = fopen("/dev_hdd0/tmp/rsx_clear.txt", "wb");
    if (!fp)
        return 8;
    fwrite(out, 1, out_len, fp);
    fclose(fp);
    return 0;
}
