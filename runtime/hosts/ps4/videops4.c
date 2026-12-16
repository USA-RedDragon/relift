/** @file videops4.c
 *  @brief Present the VI-selected XFB in a 4:3 viewport at 720p.
 */
#include "ps4host.h"
#include "gxcopy.h"
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>
#include <stdio.h>

enum { WIDTH = 1280, HEIGHT = 720, VIEW = 960, FRAME = WIDTH * HEIGHT * 4, PAGE = 16384 };
static int video = -1;
static off_t direct;
static bool allocated, failed;
static void *buffers[2];
static int64_t shown;

void ps4_video_close(void)
{
    if (video >= 0)
        sceVideoOutClose(video);
    if (buffers[0])
        sceKernelMunmap(buffers[0], 2 * FRAME);
    buffers[0] = buffers[1] = NULL;
    if (allocated)
        sceKernelReleaseDirectMemory(direct, 2 * FRAME);
    allocated = failed = false;
    video = -1;
    shown = 0;
}

static bool open_video(void)
{
    video = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, NULL);
    if (video < 0 || sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), 2 * FRAME, PAGE, 3, &direct) < 0)
        return false;
    allocated = true;
    void *addr = NULL;
    if (sceKernelMapDirectMemory(&addr, 2 * FRAME, 0x33, 0, direct, PAGE) < 0)
        return false;
    buffers[0] = addr;
    buffers[1] = (uint8_t *)addr + FRAME;
    for (size_t i = 0; i < 2 * WIDTH * HEIGHT; ++i)
        ((uint32_t *)addr)[i] = 0xff000000u;
    OrbisVideoOutBufferAttribute a = {0};
    sceVideoOutSetBufferAttribute(&a, ORBIS_VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB, ORBIS_VIDEO_OUT_TILING_MODE_LINEAR, 0,
                                  WIDTH, HEIGHT, WIDTH);
    return sceVideoOutRegisterBuffers(video, 0, buffers, 2, &a) >= 0;
}

/* machine.c checks both field spans in MEM1 before calling the host. */
void ps4_scanout(void *mem1, uint64_t field, uint32_t addr, uint32_t odd, uint32_t w, uint32_t h, uint32_t stride)
{
    if (failed || (field & 1) || !w || (w & 1) || w > 2032 || !h || h > 1023)
        return;
    if (video < 0 && !open_video()) {
        ps4_video_close();
        failed = true;
        fprintf(stderr, "relift: cannot open VideoOut\n");
        return;
    }
    OrbisVideoOutFlipStatus status = {0};
    if (sceVideoOutGetFlipStatus(video, &status) < 0 || status.numFlipPending)
        return;
    int back = status.currentBuffer == 1 ? 0 : 1;
    uint32_t *dst = buffers[back];
    const uint8_t *mem = mem1;
    uint8_t line[2048 * 4];
    for (unsigned y = 0; y < HEIGHT; y++) {
        unsigned row = y * (odd ? 2 * h : h) / HEIGHT;
        uint32_t start = odd && (row & 1) ? odd : addr;
        gx_scanline(mem + start + (odd ? row / 2 : row) * stride, line, w);
        uint32_t *out = dst + y * WIDTH + (WIDTH - VIEW) / 2;
        for (unsigned x = 0; x < VIEW; x++)
            memcpy(&out[x], line + 4 * (x * w / VIEW), 4);
    }
    if (sceVideoOutSubmitFlip(video, back, ORBIS_VIDEO_OUT_FLIP_VSYNC, shown) < 0) {
        failed = true;
        fprintf(stderr, "relift: VideoOut flip failed\n");
        return;
    }
    ++shown;
}
