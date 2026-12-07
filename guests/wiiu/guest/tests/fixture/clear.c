/* A GX2 program that clears a 1280x720 TV colour buffer to blue every frame and shows it: the first frame relift
 * compares with Cemu's, pixel for pixel. It sets 720p itself (WHB would take the system's scan mode, 1080p in
 * Cemu), and prints the layouts GX2 gives its buffers. */
#include <coreinit/debug.h>
#include <coreinit/foreground.h>
#include <coreinit/memdefaultheap.h>
#include <gx2/clear.h>
#include <gx2/context.h>
#include <gx2/display.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/state.h>
#include <gx2/surface.h>
#include <gx2/swap.h>
#include <proc_ui/procui.h>
#include <string.h>

static void saves_done(void) { OSSavesDone_ReadyToRelease(); }

int main(void)
{
    ProcUIInit(saves_done);
    void *pool = MEMAllocFromDefaultHeapEx(0x400000, 0x40);
    uint32_t attrs[] = {GX2_INIT_CMD_BUF_BASE, (uint32_t)pool, GX2_INIT_CMD_BUF_POOL_SIZE, 0x400000,
                        GX2_INIT_ARGC,         0,              GX2_INIT_ARGV,              0,
                        GX2_INIT_END};
    GX2Init(attrs);

    uint32_t scan_size, unk;
    GX2CalcTVSize(GX2_TV_RENDER_MODE_WIDE_720P, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, GX2_BUFFERING_MODE_DOUBLE,
                  &scan_size, &unk);
    void *scan = MEMAllocFromDefaultHeapEx(scan_size, GX2_SCAN_BUFFER_ALIGNMENT);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, scan, scan_size);
    GX2SetTVBuffer(scan, scan_size, GX2_TV_RENDER_MODE_WIDE_720P, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                   GX2_BUFFERING_MODE_DOUBLE);

    static GX2ColorBuffer cb;
    memset(&cb, 0, sizeof cb);
    cb.surface.use = GX2_SURFACE_USE_TEXTURE_COLOR_BUFFER_TV;
    cb.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
    cb.surface.width = 1280;
    cb.surface.height = 720;
    cb.surface.depth = 1;
    cb.surface.mipLevels = 1;
    cb.surface.format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    cb.surface.aa = GX2_AA_MODE1X;
    cb.surface.tileMode = GX2_TILE_MODE_DEFAULT;
    cb.viewNumSlices = 1;
    GX2CalcSurfaceSizeAndAlignment(&cb.surface);
    GX2InitColorBufferRegs(&cb);
    cb.surface.image = MEMAllocFromDefaultHeapEx(cb.surface.imageSize, cb.surface.alignment);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, cb.surface.image, cb.surface.imageSize);
    OSReport("tv scan size %u\n", scan_size);
    OSReport("colour buffer tile %u size %u align %u pitch %u swizzle %08x\n", cb.surface.tileMode,
             cb.surface.imageSize, cb.surface.alignment, cb.surface.pitch, cb.surface.swizzle);
    OSReport("colour regs %08x %08x %08x %08x\n", cb.regs[0], cb.regs[1],
             cb.regs[2], cb.regs[3]);

    GX2ContextState *state = MEMAllocFromDefaultHeapEx(sizeof(GX2ContextState), GX2_CONTEXT_STATE_ALIGNMENT);
    GX2SetupContextStateEx(state, TRUE);
    GX2SetContextState(state);
    GX2SetColorBuffer(&cb, GX2_RENDER_TARGET_0);
    GX2SetViewport(0.0f, 0.0f, 1280.0f, 720.0f, 0.0f, 1.0f);
    GX2SetScissor(0, 0, 1280, 720);
    GX2SetSwapInterval(1);

    while (ProcUIProcessMessages(TRUE) != PROCUI_STATUS_EXITING) {
        GX2ClearColor(&cb, 0.0f, 0.0f, 1.0f, 1.0f);
        GX2SetContextState(state);
        GX2CopyColorBufferToScanBuffer(&cb, GX2_SCAN_TARGET_TV);
        GX2SwapScanBuffers();
        GX2Flush();
        GX2DrawDone();
        GX2SetTVEnable(TRUE);
        GX2WaitForVsync();
    }
    OSReport("done\n");
    GX2Shutdown();
    ProcUIShutdown();
    return 0;
}
