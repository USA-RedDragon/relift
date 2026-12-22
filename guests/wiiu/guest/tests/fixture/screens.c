#include <coreinit/foreground.h>
#include <coreinit/memdefaultheap.h>
#include <gx2/clear.h>
#include <gx2/context.h>
#include <gx2/display.h>
#include <gx2/event.h>
#include <gx2/state.h>
#include <gx2/surface.h>
#include <gx2/swap.h>
#include <proc_ui/procui.h>

static GX2ColorBuffer tv, drc;

static void setup(GX2ColorBuffer *cb, uint32_t width, uint32_t height)
{
    cb->surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
    cb->surface.width = width;
    cb->surface.height = height;
    cb->surface.depth = 1;
    cb->surface.mipLevels = 1;
    cb->surface.format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    cb->surface.use = GX2_SURFACE_USE_TEXTURE_COLOR_BUFFER_TV;
    cb->viewNumSlices = 1;
    GX2CalcSurfaceSizeAndAlignment(&cb->surface);
    GX2InitColorBufferRegs(cb);
    cb->surface.image = MEMAllocFromDefaultHeapEx(cb->surface.imageSize, cb->surface.alignment);
}

#ifndef SCREENS_NO_PROCUI
static void saves_done(void) { OSSavesDone_ReadyToRelease(); }
#endif

int main(void)
{
#ifndef SCREENS_NO_PROCUI
    ProcUIInit(saves_done);
#endif
    uint32_t attrs[] = {GX2_INIT_END};
    GX2Init(attrs);
    const GX2SurfaceFormat fmt = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    const GX2BufferingMode buffers = GX2_BUFFERING_MODE_DOUBLE;
    uint32_t size, unk;
    GX2CalcTVSize(GX2_TV_RENDER_MODE_WIDE_720P, fmt, buffers, &size, &unk);
    GX2SetTVBuffer(MEMAllocFromDefaultHeapEx(size, GX2_SCAN_BUFFER_ALIGNMENT), size,
                   GX2_TV_RENDER_MODE_WIDE_720P, fmt, buffers);
    GX2CalcDRCSize(GX2_DRC_RENDER_MODE_SINGLE, fmt, buffers, &size, &unk);
    GX2SetDRCBuffer(MEMAllocFromDefaultHeapEx(size, GX2_SCAN_BUFFER_ALIGNMENT), size,
                    GX2_DRC_RENDER_MODE_SINGLE, fmt, buffers);
    setup(&tv, 1280, 720);
    setup(&drc, 854, 480);
    GX2SetTVEnable(TRUE);
    GX2SetDRCEnable(TRUE);
#ifdef SCREENS_NO_PROCUI
    for (;;) {
#else
    while (ProcUIProcessMessages(TRUE) != PROCUI_STATUS_EXITING) {
#endif
        GX2ClearColor(&tv, 0.0f, 0.0f, 1.0f, 1.0f);
        GX2ClearColor(&drc, 1.0f, 0.0f, 0.0f, 1.0f);
        GX2CopyColorBufferToScanBuffer(&tv, GX2_SCAN_TARGET_TV);
        GX2CopyColorBufferToScanBuffer(&drc, GX2_SCAN_TARGET_DRC);
        GX2SwapScanBuffers();
        GX2WaitForVsync();
    }
#ifndef SCREENS_NO_PROCUI
    GX2Shutdown();
    ProcUIShutdown();
    return 0;
#endif
}
