/** Test the registered VideoOut pixels, flip ownership and partial-open cleanup. */
#include "ps4host.h"
#include <assert.h>
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>
#include <stdlib.h>

static int pending, shown, closed, unmapped, released, fail_map;
static uint32_t pixels[2][1280 * 720];
int32_t sceVideoOutOpen(int32_t user, int32_t bus, int32_t i, const void *p)
{
    assert(user == ORBIS_VIDEO_USER_MAIN && bus == ORBIS_VIDEO_OUT_BUS_MAIN && !i && !p);
    return 1;
}
int32_t sceVideoOutClose(int32_t h) { assert(h == 1); ++closed; return 0; }
int64_t sceKernelGetDirectMemorySize(void) { return sizeof pixels; }
int32_t sceKernelAllocateDirectMemory(int64_t start, int64_t end, size_t n, size_t align, int32_t type, int64_t *off)
{
    assert(!start && end == sizeof pixels && n == sizeof pixels && align == 16384 && type == 3);
    *off = 0;
    return 0;
}
int32_t sceKernelMapDirectMemory(void **p, size_t n, int32_t prot, int32_t flags, int64_t off, size_t align)
{
    assert(n == sizeof pixels && prot == 0x33 && !flags && !off && align == 16384);
    if (fail_map) return -1;
    *p = pixels;
    return 0;
}
int32_t sceKernelMunmap(void *p, size_t n)
{
    assert(p == pixels && n == sizeof pixels && closed == 1 && released == 0);
    ++unmapped;
    return 0;
}
int32_t sceKernelReleaseDirectMemory(int64_t off, size_t n)
{
    assert(!off && n == sizeof pixels && closed > released);
    ++released;
    return 0;
}
void sceVideoOutSetBufferAttribute(OrbisVideoOutBufferAttribute *a, uint32_t fmt, uint32_t tiling, uint32_t aspect, uint32_t w, uint32_t h, uint32_t pitch)
{
    assert(a && fmt == ORBIS_VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB && tiling == ORBIS_VIDEO_OUT_TILING_MODE_LINEAR);
    assert(!aspect && w == 1280 && h == 720 && pitch == w);
}
int32_t sceVideoOutRegisterBuffers(int32_t h, int32_t first, void *const *buf, int32_t count, const OrbisVideoOutBufferAttribute *a)
{
    assert(h == 1 && !first && count == 2 && a && buf[0] == pixels[0] && buf[1] == pixels[1]);
    return 0;
}
int32_t sceVideoOutGetFlipStatus(int32_t h, OrbisVideoOutFlipStatus *s)
{
    assert(h == 1);
    s->numFlipPending = pending;
    s->currentBuffer = shown & 1;
    return 0;
}
int32_t sceVideoOutSubmitFlip(int32_t h, int32_t index, uint32_t mode, int64_t arg)
{
    assert(h == 1 && index == ((shown + 1) & 1) && mode == ORBIS_VIDEO_OUT_FLIP_VSYNC && arg == shown);
    ++shown;
    return 0;
}
_Noreturn void ps4_stop(int code) { exit(code); }
int main(void)
{
    uint8_t xfb[] = {0, 16, 128, 255, 128, 255, 128, 16, 128};
    ps4_scanout(xfb, 2, 1, 5, 2, 1, 4);
    assert(shown == 1 && pixels[1][160] == 0xff000000 && pixels[1][1119] == 0xffffffff);
    assert(pixels[1][1120] == 0xff000000 && pixels[1][719 * 1280 + 160] == 0xffffffff);
    pending = 1;
    ps4_scanout(xfb, 4, 1, 0, 2, 1, 4);
    assert(shown == 1);
    pending = 0;
    ps4_scanout(xfb, 6, 1, 0, 2, 1, 4);
    assert(shown == 2 && pixels[0][719 * 1280 + 160] == 0xff000000);
    ps4_video_close();
    assert(closed == 1 && released == 1);
    fail_map = 1;
    ps4_scanout(xfb, 8, 1, 0, 2, 1, 4);
    ps4_video_close();
    assert(closed == 2 && released == 2 && unmapped == 1);
}
