/** @file VideoOut.h
 *  @brief The libSceVideoOut functions and records relift's PS4 host and opengnm use.
 */
#ifndef RELIFT_PS4_ORBIS_VIDEOOUT_H
#define RELIFT_PS4_ORBIS_VIDEOOUT_H

#include <stddef.h>
#include <stdint.h>

#include <orbis/libkernel.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ORBIS_VIDEO_USER_MAIN 255
#define ORBIS_VIDEO_OUT_BUS_MAIN 0
#define ORBIS_VIDEO_OUT_ASPECT_RATIO_NONE 0
#define ORBIS_VIDEO_OUT_TILING_MODE_TILE 0
#define ORBIS_VIDEO_OUT_TILING_MODE_LINEAR 1
#define ORBIS_VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB 0x80002200
#define ORBIS_VIDEO_OUT_FLIP_60HZ 0
#define ORBIS_VIDEO_OUT_FLIP_VSYNC 1

typedef struct OrbisVideoOutBufferAttribute {
    int32_t pixelFormat;
    int32_t tilingMode;
    int32_t aspectRatio;
    uint32_t width;
    uint32_t height;
    uint32_t pitchInPixel;
    uint32_t option;
    uint32_t reserved0;
    uint64_t reserved1[4];
} OrbisVideoOutBufferAttribute;

typedef struct OrbisVideoOutFlipStatus {
    uint64_t count;
    uint64_t processTime;
    uint64_t tsc;
    int64_t flipArg;
    uint64_t submitTsc;
    uint64_t reserved0;
    int32_t gcQueueNum;
    int32_t numFlipPending;
    int32_t currentBuffer;
    uint32_t reserved1;
} OrbisVideoOutFlipStatus;

_Static_assert(sizeof(OrbisVideoOutBufferAttribute) == 0x40, "buffer attribute size");
_Static_assert(sizeof(OrbisVideoOutFlipStatus) == 0x40, "flip status size");
_Static_assert(offsetof(OrbisVideoOutFlipStatus, numFlipPending) == 0x34, "flip status: pending count");
_Static_assert(offsetof(OrbisVideoOutFlipStatus, currentBuffer) == 0x38, "flip status: current buffer");

int32_t sceVideoOutOpen(int32_t user, int32_t bus, int32_t index, const void *param);
int32_t sceVideoOutClose(int32_t handle);
void sceVideoOutSetBufferAttribute(OrbisVideoOutBufferAttribute *attribute, uint32_t pixel_format,
                                   uint32_t tiling_mode, uint32_t aspect_ratio, uint32_t width, uint32_t height,
                                   uint32_t pitch_in_pixel);
int32_t sceVideoOutRegisterBuffers(int32_t handle, int32_t start_index, void *const *addresses, int32_t count,
                                   const OrbisVideoOutBufferAttribute *attribute);
int32_t sceVideoOutUnregisterBuffers(int32_t handle, int32_t attribute_index);
int32_t sceVideoOutSetFlipRate(int32_t handle, int32_t rate);
int32_t sceVideoOutSubmitFlip(int32_t handle, int32_t buffer_index, uint32_t flip_mode, int64_t flip_arg);
int32_t sceVideoOutGetFlipStatus(int32_t handle, OrbisVideoOutFlipStatus *status);
int32_t sceVideoOutAddFlipEvent(OrbisKernelEqueue queue, int32_t handle, void *udata);
int32_t sceVideoOutGetBufferLabelAddress(int32_t handle, void **address);

#ifdef __cplusplus
}
#endif

#endif
