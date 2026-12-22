/** @file afme_vk.h
 * @brief Share the presenter's own slot images with system GLES via Android hardware buffers.
 */
#ifndef RELIFT_AFME_VK_H
#define RELIFT_AFME_VK_H
#include "afme_gl.h"
#include "vkdev.h"

typedef struct rl_afme_image {
    rlvk_handle image, memory;
    AHardwareBuffer *buffer;
    uint32_t width, height;
    int32_t format;
} rl_afme_image;

bool rl_afme_image_make(const rlvk_dev *d, rl_afme_image *im, uint32_t w, uint32_t h, int32_t format);
void rl_afme_image_free(const rlvk_dev *d, rl_afme_image *im);
bool rl_afme_handoff(const rlvk_dev *d, rlvk_handle cmd, rlvk_handle fence, const rl_afme_image *prev,
                     const rl_afme_image *cur, const rl_afme_image *out, bool to_gl);
#endif
